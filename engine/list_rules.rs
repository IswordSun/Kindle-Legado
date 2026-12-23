// Search and catalogue list rules alternate selectors with JS. Only the
// authored rule may supply steps. A downloaded string always stays data.
use super::{chapter_js_step, html, jsonpath, parse_js_output_items, strip_mode_prefix, ParseMode,
            RowDocument, RuleEngine, Variables};
use crate::parser::js::{eval_js_list, js_has_timed_out, ListInput, ListOutput};
use serde_json::Value;

pub(super) enum Scope<'a> {
    Page,
    Html(&'a RowDocument),
    Json(&'a Value),
}

pub(super) enum Rows {
    Nodes(RowDocument, Vec<ego_tree::NodeId>),
    Data(Vec<Value>),
    XPath(String, String),
}

pub(super) fn select(
    initial: Scope<'_>, mut rule: &str, source: &str, base: &str, ctx: &mut Variables,
) -> anyhow::Result<Rows> {
    // Each iteration consumes a script from rule. Do not recurse on input
    // supplied by a book source or retain every intermediate document.
    let mut transformed: Option<String> = None;
    loop {
        let step = chapter_js_step(rule);
        let selector = step.map_or(rule, |(s, _, _)| s).trim();
        let input = transformed.as_deref().unwrap_or(source);
        let scope = if transformed.is_some() { &Scope::Page } else { &initial };
        let page;
        let data;
        let json;
        let selected = if step.is_some() && selector.is_empty() {
            ListInput::Text(input)
        } else {
            let scope = match scope {
                Scope::Page if selector.is_empty() => {
                    if let Some(items) = parse_js_output_items(input) {
                        return Ok(Rows::Data(items));
                    }
                    page = RowDocument::new(html::parse_document(input), input.len());
                    Scope::Html(&page)
                }
                Scope::Page => match RuleEngine.detect_mode(selector, input) {
                    ParseMode::JsonPath => {
                        data = serde_json::from_str(input)
                            .map_err(|_| anyhow::anyhow!("JS Exception: expected JSON list input"))?;
                        Scope::Json(&data)
                    }
                    ParseMode::XPath if step.is_none() => {
                        return Ok(Rows::XPath(input.to_owned(), selector.to_owned()));
                    }
                    ParseMode::XPath | ParseMode::Regex | ParseMode::Js => {
                        anyhow::bail!("JS Exception: unsupported list selector");
                    }
                    ParseMode::Css => {
                        page = RowDocument::new(html::parse_document(input), input.len());
                        Scope::Html(&page)
                    }
                },
                Scope::Html(doc) => Scope::Html(doc),
                Scope::Json(value) => Scope::Json(value),
            };
            match scope {
                Scope::Html(doc) => {
                    let sel = if selector.is_empty() { "@css:body > *" } else { selector };
                    let ids = html::select_list(doc, sel).into_iter().map(|el| el.id()).collect();
                    if step.is_none() { return Ok(Rows::Nodes(doc.clone(), ids)); }
                    ListInput::Nodes(doc, ids)
                }
                Scope::Json(value) => {
                    let path = strip_mode_prefix(selector);
                    if step.is_none() { return Ok(Rows::Data(jsonpath::jsonpath_query(value, path))); }
                    json = serde_json::to_string(&jsonpath::jsonpath_rows(value, path))?;
                    ListInput::Json(&json)
                }
                Scope::Page => unreachable!(),
            }
        };
        let (_, script, tail) = step.expect("a terminal selector already returned its rows");
        let result = ctx.script(|| eval_js_list(script, selected, source, base, tail.is_empty()))?;
        anyhow::ensure!(!js_has_timed_out(), "JS execution interrupted");
        match result {
            ListOutput::Rows(doc, ids) => return Ok(Rows::Nodes(doc, ids)),
            ListOutput::Text(text) => transformed = Some(text),
        }
        rule = tail;
    }
}
