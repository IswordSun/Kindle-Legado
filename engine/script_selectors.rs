// Selectors and parsed documents belong to a single QuickJS evaluation.
use crate::parser::{html, jsonpath, rule_analyzer, rule_engine};
use rquickjs::{function::Opt, Ctx, Exception, Function};
use scraper::ElementRef;
use serde_json::{json, Value};
use std::cell::{Cell, OnceCell, RefCell};
use std::collections::{HashMap, HashSet};
use std::rc::Rc;
use ego_tree::NodeId;

fn html_elements(ctx: &Ctx<'_>, doc: &scraper::Html, rule: &str) -> rquickjs::Result<String> {
    // Descendant selections can duplicate markup many times. Bound the
    // serialized result before handing it back to the 16 MiB script heap.
    let mut output = String::from("[");
    for node in html::select_list(doc, rule) {
        if super::js_eval_interrupt() {
            return Err(Exception::throw_message(ctx, "selector interrupted"));
        }
        let attrs = node.value().attrs().collect::<std::collections::BTreeMap<_, _>>();
        let item = json!([
            node.value().name(), attrs, html::extract_text(&node, "text").unwrap_or_default(),
            html::extract_text(&node, "ownText").unwrap_or_default(), node.inner_html(), node.html()
        ]);
        if output.len() > 1 {
            output.push(',');
        }
        output.push_str(&item.to_string());
        if output.len() > super::JS_HEAP_LIMIT / 4 {
            return Err(Exception::throw_message(ctx, "element selection too large"));
        }
    }
    output.push(']');
    Ok(output)
}

pub(super) fn query(
    ctx: Ctx<'_>, input: String, rule: String, kind: String, base: String, urls: bool,
) -> rquickjs::Result<String> {
    let input = input.trim();
    let rule = rule.trim();
    let rule = rule.strip_prefix("@@").unwrap_or(rule);
    if input.is_empty() || rule.is_empty() {
        return Ok("[]".into());
    }
    if rule_analyzer::requires_webview(rule) {
        super::JS_REQUIRES_WEBVIEW.with(|flag| flag.set(true));
        return Err(Exception::throw_message(&ctx, "the book source requires a WebView"));
    }
    let (selector, replace) = rule.split_at(rule.find("##").unwrap_or(rule.len()));
    let selector = selector.trim();
    let elements = matches!(kind.as_str(), "element" | "elements");
    let json = input.starts_with(['{', '[']).then(|| serde_json::from_str::<Value>(input).ok()).flatten();
    let mut values = if let Some(path) = html::explicit_xpath(selector)
        .or_else(|| selector.starts_with('/').then_some(selector)) {
        html::select_xpath(input, path)
    } else if let Some(value) = json {
        if kind == "element" {
            let rows = jsonpath::select_elements(&value, selector);
            return Ok(json!({"json":rows}).to_string());
        }
        let rows = jsonpath::jsonpath_rows(&value, selector);
        if elements {
            // Distinguish JSON objects from HTML node snapshots.
            return Ok(json!({"json":rows}).to_string());
        }
        rows.iter().filter_map(|item| jsonpath::value_to_string(item)).collect()
    } else {
        let doc = html::parse_document(input);
        if elements {
            return html_elements(&ctx, &doc, selector);
        }
        html::select_text_list(&doc, selector)
    };
    if !replace.is_empty() {
        for value in &mut values {
            if super::js_eval_interrupt() {
                return Err(Exception::throw_message(&ctx, "selector interrupted"));
            }
            *value = rule_engine::apply_legado_regex(value, replace);
        }
    }
    if urls {
        let mut seen = HashSet::new();
        values.retain_mut(|value| {
            if value.trim().is_empty() { return false; }
            *value = rule_engine::resolve_url(&base, value);
            !value.is_empty() && seen.insert(value.clone())
        });
    }
    Ok(Value::from(values).to_string())
}

// Native trees are outside QuickJS's heap. Account for their markup, nodes
// and handle tables across all live documents in this evaluation.
struct ParsedDocument {
    tree: RefCell<Rc<scraper::Html>>,
    used: Rc<Cell<usize>>,
    cost: Cell<usize>,
}

const DOM_NODE_COST: usize = std::mem::size_of::<scraper::Node>() + 96;

impl Drop for ParsedDocument {
    fn drop(&mut self) {
        self.used.set(self.used.get() - self.cost.get());
    }
}

// Account for the native attribute map as well as the original input. A
// single JS string may be assigned to thousands of different elements.
fn attr_cost(key: &str, value: &str) -> usize {
    64 + key.len() + value.len()
}

impl ParsedDocument {
    fn charge_node(&self, ctx: &Ctx<'_>, bytes: usize) -> rquickjs::Result<()> {
        let extra = DOM_NODE_COST + bytes;
        if self.used.get() + extra > super::JS_HEAP_LIMIT {
            return Err(Exception::throw_message(ctx, "parsed document budget exceeded"));
        }
        self.used.set(self.used.get() + extra);
        self.cost.set(self.cost.get() + extra);
        Ok(())
    }

    fn edit_attr(&self, ctx: &Ctx<'_>, element: &mut scraper::node::Element, key: &str,
                 value: Option<&str>) -> rquickjs::Result<()> {
        if key.is_empty() || key.chars().any(|c| c.is_control() || c.is_whitespace() ||
            matches!(c, '"' | '\'' | '<' | '>' | '/' | '=')) {
            return Err(Exception::throw_message(ctx, "invalid attribute name"));
        }
        let current = element.attr(key);
        if current == value { return Ok(()); }
        let old = current.map_or(0, |v| attr_cost(key, v));
        let new = value.map_or(0, |v| attr_cost(key, v));
        let used = self.used.get() - old + new;
        if used > super::JS_HEAP_LIMIT {
            return Err(Exception::throw_message(ctx, "parsed document budget exceeded"));
        }
        // scraper caches ID/class lookups. Reset those caches without
        // invalidating existing handles, children or detached selections.
        if matches!(key, "id" | "class") {
            let attrs = std::mem::take(&mut element.attrs);
            *element = scraper::node::Element::new(element.name.clone(), Vec::new());
            element.attrs = attrs;
        }
        let mut name = element.name.clone();
        name.prefix = None;
        name.ns = Default::default();
        name.local = key.into();
        if let Some(value) = value {
            element.attrs.insert(name, value.into());
        } else {
            element.attrs.remove(&name);
        }
        self.used.set(used);
        self.cost.set(self.cost.get() - old + new);
        Ok(())
    }
}

type Handles = (Vec<NodeId>, HashMap<NodeId, usize>);
pub(crate) type SavedRows = Rc<RefCell<Option<(RowDocument, Vec<NodeId>)>>>;

#[derive(Clone)]
pub(crate) enum RowSelection {
    One(NodeId),
    List(Rc<Vec<NodeId>>),
}

// Search and TOC rows belong to an already parsed page. Index its elements
// once, on demand. Cloning the two Rc handles does not copy the page.
#[derive(Clone)]
pub(crate) struct RowDocument {
    tree: Rc<scraper::Html>,
    bytes: usize,
    index: Rc<OnceCell<(usize, Rc<Handles>)>>,
}

impl std::ops::Deref for RowDocument {
    type Target = scraper::Html;
    fn deref(&self) -> &Self::Target { &self.tree }
}

impl RowDocument {
    pub(crate) fn new(doc: scraper::Html, bytes: usize) -> Self {
        Self { tree: Rc::new(doc), bytes, index: Rc::default() }
    }

    fn indexed(&self) -> (usize, Rc<Handles>) {
        self.index.get_or_init(|| {
            let mut cost = self.bytes;
            let mut ids = Vec::new();
            for node in self.tree.tree.nodes() {
                cost += DOM_NODE_COST;
                if let Some(el) = node.value().as_element() {
                    cost += el.attrs().map(|(k, v)| attr_cost(k, v)).sum::<usize>();
                    ids.push(node.id());
                }
            }
            let slots = ids.iter().copied().enumerate().map(|(i, id)| (id, i)).collect();
            (cost, Rc::new((ids, slots)))
        }).clone()
    }
}

fn open_dom(ctx: Ctx<'_>, page: RowDocument, used: Rc<Cell<usize>>, row: Option<RowSelection>,
            saved: Option<SavedRows>)
    -> rquickjs::Result<Function<'_>>
{
    // An init selector with no matches yields a document without a root element.
    let html_name = page.tree.tree.root().children().find_map(ElementRef::wrap)
        .map(|el| el.value().name.clone());
    let (cost, handles) = page.indexed();
    let doc = page.tree;
    // A discarded JS wrapper can still be awaiting cycle collection.
    if used.get() + cost > super::JS_HEAP_LIMIT {
        ctx.run_gc();
    }
    if used.get() + cost > super::JS_HEAP_LIMIT {
        return Err(Exception::throw_message(&ctx, "parsed document budget exceeded"));
    }
    // Detaching a subtree preserves its arena handles. Existing selections
    // can still read it, but a traversal starting at the document cannot.
    let handles = RefCell::new(handles);
    used.set(used.get() + cost);
    let document = ParsedDocument { tree: RefCell::new(doc), used, cost: Cell::new(cost) };
    Function::new(ctx, move |ctx: Ctx<'_>, slot: Option<usize>, op: String, arg: String, value: Opt<String>|
        -> rquickjs::Result<Option<String>> {
        if super::js_eval_interrupt() {
            return Err(Exception::throw_message(&ctx, "selector interrupted"));
        }
        let mut doc = document.tree.borrow_mut();
        let mut handles = handles.borrow_mut();
        if op == "row" {
            return Ok(match &row {
                Some(RowSelection::One(id)) => handles.1.get(id).map(|i| i.to_string()),
                Some(RowSelection::List(ids)) => {
                    let selected: Vec<_> = ids.iter().filter_map(|id| handles.1.get(id)).collect();
                    Some(json!(selected).to_string())
                }
                None => None,
            });
        }
        // A script can filter, reorder or edit existing elements. Keep their
        // actual parent/sibling relationships for the following field rules.
        if op == "saveRows" {
            let Some(saved) = &saved else { return Ok(None) };
            if arg.len() > super::JS_HTTP_BODY_LIMIT {
                return Err(Exception::throw_message(&ctx, "element selection too large"));
            }
            let ids = serde_json::from_str::<Vec<usize>>(&arg).ok()
                .and_then(|keys| keys.into_iter().map(|i| handles.0.get(i).copied()).collect::<Option<Vec<_>>>())
                .ok_or_else(|| Exception::throw_message(&ctx, "invalid row selection"))?;
            // Count repeated nodes too. Returning handles instead of serialized
            // HTML must not bypass the list script's output limit.
            let mut bytes = 0;
            let mut sizes = HashMap::new();
            for id in &ids {
                if super::js_eval_interrupt() {
                    return Err(Exception::throw_message(&ctx, "selector interrupted"));
                }
                // One large link can occur many times. Serialize it only once.
                let size = sizes.entry(*id).or_insert_with(|| {
                    doc.tree.get(*id).and_then(ElementRef::wrap).map(|el| el.html().len())
                });
                bytes += size.ok_or_else(|| Exception::throw_message(&ctx, "invalid row element"))?;
                if bytes > super::JS_HTTP_BODY_LIMIT {
                    return Err(Exception::throw_message(&ctx, "element selection too large"));
                }
            }
            let page = RowDocument {
                tree: Rc::clone(&doc), bytes: 0,
                index: Rc::new(OnceCell::from((document.cost.get(), Rc::clone(&handles)))),
            };
            saved.replace(Some((page, ids)));
            return Ok(Some(String::new()));
        }
        if op == "createElement" {
            if !arg.starts_with(|c: char| c.is_ascii_lowercase()) ||
                !arg.bytes().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == b'-') {
                return Err(Exception::throw_message(&ctx, "invalid tag"));
            }
            // Use the HTML namespace, without parsing the tag as markup or
            // adding a subtree to the document's visible search results.
            let mut name = html_name.clone()
                .ok_or_else(|| Exception::throw_message(&ctx, "missing HTML root"))?;
            document.charge_node(&ctx, arg.len())?;
            name.local = arg.as_str().into();
            let el = scraper::node::Element::new(name, Vec::new());
            let id = Rc::make_mut(&mut doc).tree.orphan(scraper::Node::Element(el)).id();
            let (ids, slots) = Rc::make_mut(&mut handles);
            let slot = ids.len();
            ids.push(id);
            slots.insert(id, slot);
            return Ok(Some(slot.to_string()));
        }
        let (ids, slots) = &**handles;
        let id = match slot {
            Some(i) => ids.get(i).copied(),
            None => doc.tree.root().children().find(|n| n.value().is_element()).map(|n| n.id()),
        };
        let value = if slot.is_none() && op == "html" {
            doc.html()
        } else if let Some(id) = id {
            if op == "setText" {
                // Detached children still belong to the arena and may have
                // outstanding handles. Charge the new text before any edits.
                if let Some(mut node) = Rc::make_mut(&mut doc).tree.get_mut(id) {
                    document.charge_node(&ctx, arg.len())?;
                    while let Some(mut child) = node.first_child() {
                        child.detach();
                    }
                    node.append(scraper::Node::Text(scraper::node::Text { text: arg.into() }));
                }
                return Ok(None);
            }
            if matches!(op.as_str(), "setAttr" | "removeAttr") {
                if let Some(mut node) = Rc::make_mut(&mut doc).tree.get_mut(id) {
                    if let scraper::Node::Element(el) = node.value() {
                        document.edit_attr(&ctx, el, &arg, value.0.as_deref())?;
                    }
                }
                return Ok(None);
            }
            if op == "remove" {
                if let Some(mut node) = Rc::make_mut(&mut doc).tree.get_mut(id) {
                    node.detach();
                }
                return Ok(None);
            }
            let Some(el) = doc.tree.get(id).and_then(ElementRef::wrap) else { return Ok(None) };
            let index = |n: ElementRef<'_>| slots.get(&n.id()).copied();
            match op.as_str() {
                "parent" => return Ok(el.parent().and_then(ElementRef::wrap).and_then(index).map(|i| i.to_string())),
                "parents" => {
                    let ids: Vec<_> = el.ancestors().filter_map(ElementRef::wrap)
                        .take_while(|e| e.value().name() != "html").filter_map(index).collect();
                    json!(ids).to_string()
                }
                "children" => json!(el.child_elements().filter_map(index).collect::<Vec<_>>()).to_string(),
                "elementSiblingIndex" => el.prev_siblings().filter_map(ElementRef::wrap).count().to_string(),
                "previousElementSibling" | "nextElementSibling" => {
                    let sibling = if op == "previousElementSibling" {
                        el.prev_siblings().find_map(ElementRef::wrap)
                    } else {
                        el.next_siblings().find_map(ElementRef::wrap)
                    };
                    return Ok(sibling.and_then(index).map(|i| i.to_string()));
                }
                "select" => {
                    let matches = html::select_css_in_scope(el, &arg);
                    let indices: Vec<_> = matches.iter().filter_map(|node| slots.get(&node.id())).collect();
                    json!(indices).to_string()
                }
                "attr" => return Ok(el.attr(&arg).map(str::to_owned)),
                "tagName" => el.value().name().to_owned(),
                "text" | "ownText" => html::extract_text(&el, &op).unwrap_or_default(),
                "html" => el.inner_html(),
                "outerHtml" => el.html(),
                _ => return Ok(None),
            }
        } else {
            return Ok(None);
        };
        if value.len() > super::JS_HTTP_BODY_LIMIT {
            return Err(Exception::throw_message(&ctx, "element selection too large"));
        }
        Ok(Some(value))
    })
}

pub(super) fn loader(ctx: Ctx<'_>, row: Option<(RowDocument, RowSelection)>,
                     saved: Option<SavedRows>) -> rquickjs::Result<Function<'_>> {
    let factory: Function = ctx.eval(include_str!("kindle_script_selectors.js"))?;
    let used = Rc::new(Cell::new(0));
    let open = Function::new(ctx, move |ctx, input: Option<String>| {
        if let Some(input) = input {
            if input.len() > super::JS_HTTP_BODY_LIMIT {
                return Err(Exception::throw_message(&ctx, "parsed document too large"));
            }
            let page = RowDocument::new(html::parse_document(&input), input.len());
            open_dom(ctx, page, used.clone(), None, saved.clone())
        } else {
            let (page, id) = row.as_ref().ok_or_else(|| Exception::throw_message(&ctx, "no HTML row"))?;
            open_dom(ctx, page.clone(), used.clone(), Some(id.clone()), saved.clone())
        }
    })?;
    factory.call((open,))
}

// The caller usually passes this return value to String.replace. Only the
// matched chapter label belongs here, not the surrounding title.
pub(super) fn chapter_number(title: Option<String>) -> Option<String> {
    let title = title?;
    let Some((_, tail)) = title.split_once('第') else { return Some(title) };
    let Some((number, _)) = tail.split_once('章') else { return Some(title) };
    if number.is_empty() || number.contains(['\n', '\r']) {
        return Some(title);
    }
    Some(format!("第{}章", parse_number(number).unwrap_or(-1)))
}

fn parse_number(text: &str) -> Option<i64> {
    let mut total = 0i64;
    let mut group = 0i64;
    let mut number = 0i64;
    let mut last_unit = 0i64;
    let mut chars = text.chars().filter(|c| !c.is_whitespace()).peekable();
    while let Some(c) = chars.next() {
        let value = match c {
            '零' | '〇' => 0,
            '一' | '壹' => 1,
            '二' | '两' | '兩' | '贰' | '貳' => 2,
            '三' | '叁' | '參' => 3,
            '四' | '肆' => 4,
            '五' | '伍' => 5,
            '六' | '陆' | '陸' => 6,
            '七' | '柒' => 7,
            '八' | '捌' => 8,
            '九' | '玖' => 9,
            '０'..='９' => i64::from(c as u32 - '０' as u32),
            '十' | '拾' => 10,
            '百' | '佰' => 100,
            '千' | '仟' => 1000,
            '万' | '萬' => 10000,
            '亿' | '億' => 100000000,
            _ => i64::from(c.to_digit(10)?),
        };
        if value < 10 {
            // "一千二" means 1200. An intervening 零 makes "一千零二" 1002.
            number = if last_unit > 10 && chars.peek().is_none() {
                value * (last_unit / 10)
            } else {
                number.checked_mul(10)?.checked_add(value)?
            };
        } else {
            if value < 10000 {
                group = group.checked_add(number.max(1).checked_mul(value)?)?;
            } else {
                group = group.checked_add(number)?;
                if value == 10000 {
                    group = group.checked_mul(value)?;
                } else {
                    total = total.checked_add(group)?.checked_mul(value)?;
                    group = 0;
                }
            }
            number = 0;
        }
        last_unit = value;
    }
    total.checked_add(group)?.checked_add(number)
}
