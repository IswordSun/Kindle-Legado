//! Source request charsets describe URL/form bytes. A response has its own
//! encoding, which may change between search, detail, catalog and content.
use encoding_rs::{Encoding, GB18030, UTF_8};
use once_cell::sync::Lazy;
use regex::Regex;
use scraper::{Html, Selector};

fn label(value: &str) -> Option<&'static Encoding> {
    Encoding::for_label_no_replacement(value.trim().trim_matches(['"', '\'']).as_bytes())
}

fn content_charset(value: &str) -> Option<&'static Encoding> {
    value.split(';').skip(1).find_map(|part| {
        let (name, value) = part.split_once('=')?;
        if name.trim().eq_ignore_ascii_case("charset") {
            label(value)
        } else {
            None
        }
    })
}

fn document_charset(bytes: &[u8]) -> Option<&'static Encoding> {
    // Only inspect a bounded prefix of markup. Never interpret a string inside
    // a JSON response, script or comment as an encoding declaration.
    let prefix = bytes[..bytes.len().min(8192)].trim_ascii_start();
    if !prefix.starts_with(b"<") {
        return None;
    }
    let head = String::from_utf8_lossy(prefix);
    if head.starts_with("<?xml") {
        static XML: Lazy<Regex> = Lazy::new(|| {
            Regex::new(r#"^<\?xml\s[^?>]*?\bencoding\s*=\s*["']([^"']+)["']"#).unwrap()
        });
        if let Some(enc) = XML.captures(&head).and_then(|m| label(&m[1])) {
            return Some(enc);
        }
    }
    if !prefix.windows(5).any(|s| s.eq_ignore_ascii_case(b"<meta")) {
        return None;
    }
    static META: Lazy<Selector> = Lazy::new(|| Selector::parse("head meta").unwrap());
    let doc = Html::parse_document(&head);
    for meta in doc.select(&META) {
        if let Some(enc) = meta.attr("charset").and_then(label) {
            return Some(enc);
        }
        if meta.attr("http-equiv").is_some_and(|s| s.trim().eq_ignore_ascii_case("content-type")) {
            if let Some(enc) = meta.attr("content").and_then(content_charset) {
                return Some(enc);
            }
        }
    }
    None
}

pub(crate) fn decode_body(
    bytes: &[u8],
    request_charset: Option<&str>,
    content_type: Option<&str>,
) -> String {
    if let Some((enc, skip)) = Encoding::for_bom(bytes) {
        return enc.decode_without_bom_handling(&bytes[skip..]).0.into_owned();
    }
    // A known label can still be wrong. Only trust it when the entire response
    // decodes cleanly. Keep the common HTTP case free of HTML parsing.
    let header = content_type.and_then(content_charset);
    if let Some(enc) = header {
        if let Some(text) = enc.decode_without_bom_handling_and_without_replacement(bytes) {
            return text.into_owned();
        }
    }
    let document = document_charset(bytes);
    let hint = request_charset.and_then(label);
    let candidates = [header, document, Some(UTF_8), hint, Some(GB18030)];
    for (i, &candidate) in candidates.iter().enumerate().skip(1) {
        let Some(enc) = candidate else { continue };
        if candidates[..i].contains(&candidate) {
            continue;
        }
        if let Some(text) = enc.decode_without_bom_handling_and_without_replacement(bytes) {
            return text.into_owned();
        }
    }
    // Preserve the original best-effort rendering of genuinely damaged pages.
    header.or(document).unwrap_or(UTF_8).decode_without_bom_handling(bytes).0.into_owned()
}
