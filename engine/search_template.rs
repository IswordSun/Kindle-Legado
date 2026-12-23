//! Keep a search term out of the rule language until the request has been split.
use super::{encoded_bytes, parse_url_options, AppError, Encoding, Regex, Value};
use std::{borrow::Cow, sync::LazyLock};

pub(super) const KEY: &str = "{{key}}";

// Old imports saved e.g. "?{{key}}={{key}}". Only repair exact repeated
// pairs in a search query at request time. Never rewrite the stored source.
pub(super) fn restore_query(rule: &str) -> Option<String> {
    if !rule.contains("}}={{") {
        return None;
    }
    let (address, _) = super::split_url_options(rule);
    let (path, query) = address.split_once('?')?;
    let query = query.split('#').next()?;
    let fields = query.split('&').map(|field| match field {
        "{{key}}={{key}}" => "searchKey={{key}}",
        "{{page}}={{page}}" => "searchPage={{page}}",
        _ => field,
    }).collect::<Vec<_>>().join("&");
    let suffix = &rule[path.len() + 1 + query.len()..];
    (fields != query).then(|| format!("{path}?{fields}{suffix}"))
}

// Legacy placeholders appear as values in URLs and form bodies. Skip expressions,
// parameter names, longer identifiers and JSON field names.
pub(crate) fn normalize_legacy(rule: &str) -> Cow<'_, str> {
    if !rule.contains("searchKey") && !rule.contains("searchPage") {
        return Cow::Borrowed(rule);
    }
    static TOKENS: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?s)\{\{.*?\}\}|\bsearch(?:Key|Page)\b").unwrap()
    });
    let mut out = String::new();
    let mut start = 0;
    for token in TOKENS.find_iter(rule) {
        let name = token.as_str();
        if name.starts_with("{{") {
            continue;
        }
        let before = rule[..token.start()].trim_end();
        let after = rule[token.end()..].trim_start();
        if !(before.is_empty() || before.ends_with(['=', '/'])) || after.starts_with(['=', ':']) {
            continue;
        }
        out.push_str(&rule[start..token.start()]);
        out.push_str(match name {
            "searchKey" => KEY,
            _ => "{{page}}",
        });
        start = token.end();
    }
    if start == 0 {
        return Cow::Borrowed(rule);
    }
    out.push_str(&rule[start..]);
    Cow::Owned(out)
}

pub(super) fn address<'a>(raw: &'a str, key: &str, charset: Option<&str>) -> Cow<'a, str> {
    if !raw.contains(KEY) {
        return Cow::Borrowed(raw);
    }
    let encoding = charset.and_then(|s| Encoding::for_label_no_replacement(s.trim().as_bytes()))
        .unwrap_or(encoding_rs::UTF_8);
    let bytes = encoded_bytes(key, encoding);
    Cow::Owned(raw.replace(KEY, &urlencoding::encode_binary(&bytes)))
}

// An object body can contain a bare placeholder. Quote it so the outer options
// parse before inserting the term. Unquoted page numbers stay numeric.
pub(super) fn options(raw: &str) -> Result<Value, AppError> {
    match parse_url_options(raw) {
        Err(_) if raw.contains(KEY) => parse_url_options(&json(raw, KEY)),
        result => result,
    }
}

// JSON bodies can be nested objects or verbatim JSON strings. Preserve original
// whitespace and escaping, including when an explicit content type is supplied.
fn json(raw: &str, key: &str) -> String {
    static TOKENS: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r#""(?:[^"\\]|\\[\s\S])*"|\{\{key\}\}"#).unwrap()
    });
    let quoted = Value::String(key.to_owned()).to_string();
    TOKENS.replace_all(raw, |token: &regex::Captures<'_>| {
        if &token[0] == KEY {
            quoted.clone()
        } else {
            token[0].replace(KEY, &quoted[1..quoted.len() - 1])
        }
    }).into_owned()
}

pub(super) fn body(raw: String, key: &str, charset: Option<&str>, mime: Option<&str>) -> String {
    if !raw.contains(KEY) {
        return raw;
    }
    if raw.trim_start().starts_with(['{', '[']) {
        return json(&raw, key);
    }
    if raw.trim_start().starts_with('<') {
        return raw.replace(KEY, key);
    }
    if let Some(mime) = mime {
        if mime.split(';').next().unwrap_or_default().trim()
            .eq_ignore_ascii_case("application/x-www-form-urlencoded") {
            return raw.replace(KEY, &super::encode_uri(key, charset));
        }
        return raw.replace(KEY, key);
    }
    // The default form encoder substitutes within each component after splitting.
    raw
}
