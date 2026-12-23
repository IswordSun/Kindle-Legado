//! Legado's HTML rules use Jsoup predicates in otherwise ordinary CSS.
//! Let the existing CSS engine handle combinators, lists, :not and :has.
//! Predicate slots are evaluated on the element being matched, so a filter
//! on an ancestor never accidentally runs on the selected descendant.
use crate::kindle_java_regex;
use scraper::{selector::{CssLocalName, CssString, NonTSPseudoClass, Parser, PseudoElement, Simple}, ElementRef};
use selectors::{
    attr::{AttrSelectorOperation, AttrSelectorOperator, CaseSensitivity, NamespaceConstraint},
    matching::{self, MatchingContext},
    parser::{ParseRelative, SelectorImpl, SelectorList},
    Element, NthIndexCache, OpaqueElement,
};
use std::fmt::Write;

type Namespace = <Simple as SelectorImpl>::NamespaceUrl;
const SLOT: &str = "-kl-jsoup-filter";

#[derive(Debug)]
enum Filter {
    Attribute(String, fancy_regex::Regex),
    Contains { own: bool, needle: String },
    Matches { own: bool, regex: fancy_regex::Regex },
}

impl Filter {
    fn matches(&self, node: &ElementRef<'_>) -> bool {
        let text = |own| super::extract_text(node, if own { "ownText" } else { "text" })
            .unwrap_or_default();
        match self {
            Self::Attribute(name, regex) => node.value().attr(name)
                .is_some_and(|value| regex.is_match(value).unwrap_or(false)),
            Self::Contains { own, needle } => text(*own).to_lowercase().contains(needle),
            Self::Matches { own, regex } => regex.is_match(&text(*own)).unwrap_or(false),
        }
    }
}

// Return the end of a bracket or parenthesis expression. Regex character
// classes and escaped delimiters are part of its argument.
fn balanced(input: &str, open: char, close: char) -> Option<usize> {
    let (mut depth, mut quote, mut escaped) = (0, None, false);
    for (at, ch) in input.char_indices() {
        if escaped {
            escaped = false;
        } else if ch == '\\' {
            escaped = true;
        } else if let Some(q) = quote {
            if ch == q { quote = None; }
        } else if (ch == '\'' || ch == '"') && open == '[' && depth == 1 && input[..at].trim_end().ends_with('=') {
            quote = Some(ch);
        } else if ch == open {
            depth += 1;
        } else if ch == close {
            depth -= 1;
            if depth == 0 { return Some(at); }
        }
    }
    None
}

fn slot(css: &mut String, filters: &mut Vec<Filter>, filter: Filter) {
    let _ = write!(css, "[{SLOT}=\"{}\"]", filters.len());
    filters.push(filter);
}

fn attribute(css: &mut String, filters: &mut Vec<Filter>, token: &str) -> Option<()> {
    let Some((lhs, value)) = token[1..token.len()-1].split_once('=') else {
        css.push_str(token);
        return Some(());
    };
    let value = value.trim();
    let lhs = lhs.trim();
    if value.starts_with(['\'', '"']) {
        // Preserve standard quoted CSS strings and case flags.
        css.push_str(token);
    } else if let Some(name) = lhs.strip_suffix('~') {
        let regex = kindle_java_regex::compile(value)?;
        slot(css, filters, Filter::Attribute(name.trim().to_ascii_lowercase(), regex));
    } else if value.is_empty() || value.contains('\\') || value.ends_with(" i") || value.ends_with(" s") {
        css.push_str(token);
    } else {
        // Jsoup accepts unquoted values such as og:novel:book_name.
        css.push('[');
        css.push_str(lhs);
        css.push('=');
        cssparser::serialize_string(value, css).ok()?;
        css.push(']');
    }
    Some(())
}

fn rewrite(mut input: &str) -> Option<(String, Vec<Filter>)> {
    let mut css = String::with_capacity(input.len());
    let mut filters = Vec::new();
    while let Some(pos) = input.find(['[', ':', '\\']) {
        css.push_str(&input[..pos]);
        input = &input[pos..];
        if input.starts_with('\\') {
            let len = 1 + input[1..].chars().next()?.len_utf8();
            css.push_str(&input[..len]);
            input = &input[len..];
        } else if input.starts_with('[') {
            let end = balanced(input, '[', ']')? + 1;
            attribute(&mut css, &mut filters, &input[..end])?;
            input = &input[end..];
        } else {
            let name = input[1..].split(|c: char| !c.is_ascii_alphabetic()).next()?;
            let tail = &input[1+name.len()..];
            let name = name.to_ascii_lowercase();
            if !tail.starts_with('(') || !matches!(name.as_str(),
                "contains" | "containsown" | "matches" | "matchesown" | "eq" | "gt" | "lt") {
                css.push(':');
                input = &input[1..];
                continue;
            }
            let end = balanced(tail, '(', ')')?;
            let arg = &tail[1..end];
            let own = name.ends_with("own");
            match name.as_str() {
                "contains" | "containsown" => {
                    if arg.is_empty() { return None; }
                    slot(&mut css, &mut filters, Filter::Contains { own, needle: arg.to_lowercase() });
                }
                "matches" | "matchesown" => {
                    let regex = kindle_java_regex::compile(arg)?;
                    slot(&mut css, &mut filters, Filter::Matches { own, regex });
                }
                _ => {
                    let n = arg.trim().parse::<u32>().ok()?;
                    // Jsoup compares the zero-based index among element siblings.
                    match name.as_str() {
                        "eq" => write!(css, ":nth-child({})", n.checked_add(1)?),
                        "gt" => write!(css, ":nth-child(n+{})", n.checked_add(2)?),
                        _ => write!(css, ":nth-child(-n+{n})"),
                    }.ok()?;
                }
            }
            input = &tail[end+1..];
        }
    }
    css.push_str(input);
    Some((css, filters))
}

#[derive(Clone, Debug)]
struct Node<'a, 'f> {
    el: ElementRef<'a>,
    filters: &'f [Filter],
}

impl Element for Node<'_, '_> {
    type Impl = Simple;
    fn attr_matches(&self, ns: &NamespaceConstraint<&Namespace>, name: &CssLocalName,
                    op: &AttrSelectorOperation<&CssString>) -> bool {
        if &*name.0 == SLOT {
            if let AttrSelectorOperation::WithValue { operator: AttrSelectorOperator::Equal, value, .. } = op {
                if let Some(filter) = value.0.parse::<usize>().ok().and_then(|i| self.filters.get(i)) {
                    return filter.matches(&self.el);
                }
            }
        }
        self.el.attr_matches(ns, name, op)
    }

    // Preserve the parser's scope and predicate table while traversing the DOM.
    fn parent_element(&self) -> Option<Self> {
        self.el.parent_element().map(|el| Self { el, ..*self })
    }
    fn first_element_child(&self) -> Option<Self> {
        self.el.first_element_child().map(|el| Self { el, ..*self })
    }
    fn next_sibling_element(&self) -> Option<Self> {
        self.el.next_sibling_element().map(|el| Self { el, ..*self })
    }
    fn prev_sibling_element(&self) -> Option<Self> {
        self.el.prev_sibling_element().map(|el| Self { el, ..*self })
    }
    fn containing_shadow_host(&self) -> Option<Self> {
        self.el.containing_shadow_host().map(|el| Self { el, ..*self })
    }
    fn opaque(&self) -> OpaqueElement { self.el.opaque() }
    fn parent_node_is_shadow_root(&self) -> bool { self.el.parent_node_is_shadow_root() }
    fn is_pseudo_element(&self) -> bool { self.el.is_pseudo_element() }
    fn is_html_element_in_html_document(&self) -> bool { self.el.is_html_element_in_html_document() }
    fn has_local_name(&self, name: &CssLocalName) -> bool { self.el.has_local_name(name) }
    fn has_namespace(&self, ns: &Namespace) -> bool { self.el.has_namespace(ns) }
    fn is_same_type(&self, other: &Self) -> bool { self.el.is_same_type(&other.el) }
    fn is_link(&self) -> bool { self.el.is_link() }
    fn is_html_slot_element(&self) -> bool { self.el.is_html_slot_element() }
    fn is_empty(&self) -> bool { self.el.is_empty() }
    fn is_root(&self) -> bool { self.el.is_root() }
    fn has_id(&self, id: &CssLocalName, case: CaseSensitivity) -> bool { self.el.has_id(id, case) }
    fn has_class(&self, name: &CssLocalName, case: CaseSensitivity) -> bool { self.el.has_class(name, case) }
    fn is_part(&self, name: &CssLocalName) -> bool { self.el.is_part(name) }
    fn imported_part(&self, name: &CssLocalName) -> Option<CssLocalName> { self.el.imported_part(name) }
    fn apply_selector_flags(&self, flags: matching::ElementSelectorFlags) { self.el.apply_selector_flags(flags) }
    fn match_non_ts_pseudo_class(&self, pc: &NonTSPseudoClass, ctx: &mut MatchingContext<Simple>) -> bool {
        self.el.match_non_ts_pseudo_class(pc, ctx)
    }
    fn match_pseudo_element(&self, pe: &PseudoElement, ctx: &mut MatchingContext<Simple>) -> bool {
        self.el.match_pseudo_element(pe, ctx)
    }
}

struct Query {
    selectors: SelectorList<Simple>,
    filters: Vec<Filter>,
}

impl Query {
    fn compile(rule: &str) -> Option<Self> {
        let (css, filters) = rewrite(rule)?;
        let mut input = cssparser::ParserInput::new(&css);
        let mut parser = cssparser::Parser::new(&mut input);
        let selectors = SelectorList::parse(&Parser, &mut parser, ParseRelative::No).ok()?;
        Some(Self { selectors, filters })
    }

    fn select<'a>(&self, nodes: impl Iterator<Item = ElementRef<'a>>,
                  scope: Option<ElementRef<'a>>) -> Vec<ElementRef<'a>> {
        let mut indices = NthIndexCache::default();
        nodes.filter(|el| {
            let mut ctx = MatchingContext::new(
                matching::MatchingMode::Normal, None, &mut indices,
                matching::QuirksMode::NoQuirks, matching::NeedsSelectorFlags::No,
                matching::IgnoreNthChildForInvalidation::No,
            );
            ctx.scope_element = scope.map(|root| root.opaque());
            let node = Node { el: *el, filters: &self.filters };
            self.selectors.0.iter().any(|s| matching::matches_selector(s, 0, None, &node, &mut ctx))
        }).collect()
    }
}

// Reuse the compiled predicate for repeated chapter rows without retaining
// pages, DOM nodes or chapter text. Invalid patterns never broaden a search.
pub(super) fn select<'a>(rule: &str, nodes: impl Iterator<Item = ElementRef<'a>>,
                        scope: Option<ElementRef<'a>>) -> Vec<ElementRef<'a>> {
    thread_local! {
        static LAST: std::cell::RefCell<Option<(String, Option<Query>)>> = const { std::cell::RefCell::new(None) };
    }
    LAST.with_borrow_mut(|cache| {
        if cache.as_ref().is_none_or(|(key, _)| key != rule) {
            *cache = Some((rule.to_owned(), Query::compile(rule)));
        }
        cache.as_ref().and_then(|(_, query)| query.as_ref())
            .map(|query| query.select(nodes, scope)).unwrap_or_default()
    })
}
