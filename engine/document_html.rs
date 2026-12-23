use super::{epub, label, note_reference, Book, Metadata, Result, MAX_FILE};
use crate::BASE64;
use base64::Engine as _;
use encoding_rs::{Encoding, GB18030, UTF_8, WINDOWS_1252};
use scraper::{ElementRef, Html, Selector};
use std::borrow::Cow;
use std::collections::{HashMap, HashSet};
use std::fmt::Write as _;

const MAX_DEPTH: usize = 64;

fn declared_encoding(bytes: &[u8]) -> Option<&'static Encoding> {
    let preview = String::from_utf8_lossy(&bytes[..bytes.len().min(1024)]);
    let document = Html::parse_document(&preview);
    let meta = Selector::parse("meta").expect("static selector");
    document.select(&meta).find_map(|node| {
        let charset = node.attr("charset").or_else(|| {
            if !node.attr("http-equiv")?.eq_ignore_ascii_case("content-type") { return None; }
            node.attr("content")?.split(';').skip(1).find_map(|item| {
                let (key, value) = item.split_once('=')?;
                key.trim().eq_ignore_ascii_case("charset").then(|| value.trim().trim_matches(['\'', '"']))
            })
        })?;
        let encoding = Encoding::for_label(charset.as_bytes())?;
        Some(if matches!(encoding.name(), "UTF-16LE" | "UTF-16BE") { UTF_8 } else { encoding })
    })
}

fn decode(bytes: &[u8]) -> Result<Cow<'_, str>> {
    let text = if let Some((codec, bom)) = Encoding::for_bom(bytes) {
        codec.decode_without_bom_handling_and_without_replacement(&bytes[bom..])
    } else if let Some(codec) = declared_encoding(bytes) {
        codec.decode_without_bom_handling_and_without_replacement(bytes)
    } else if let Ok(text) = std::str::from_utf8(bytes) {
        Some(Cow::Borrowed(text))
    } else {
        GB18030.decode_without_bom_handling_and_without_replacement(bytes)
            .or_else(|| WINDOWS_1252.decode_without_bom_handling_and_without_replacement(bytes))
    }.ok_or("invalid HTML encoding")?;
    if text.len() as u64 > MAX_FILE || text.contains('\0') || !text.contains('<') ||
        text.matches('<').take(120_001).count() > 120_000 {
        return Err("invalid or oversized HTML document".into());
    }
    Ok(text)
}

fn ignored(node: ElementRef<'_>) -> bool {
    node.attr("hidden").is_some() || matches!(node.value().name(),
        "script" | "style" | "template" | "noscript" | "iframe" | "object" | "nav" |
        "form" | "input" | "button" | "audio" | "video" | "svg" | "math")
}

fn embedded_image(source: &str) -> Option<Vec<u8>> {
    let (header, payload) = source.strip_prefix("data:")?.split_once(',')?;
    if !matches!(header.to_ascii_lowercase().as_str(),
        "image/png;base64" | "image/jpeg;base64" | "image/gif;base64") ||
        payload.len() > epub::MAX_IMAGE.div_ceil(3) * 4 + 4096 {
        return None;
    }
    let payload: Vec<_> = payload.bytes().filter(|byte| !byte.is_ascii_whitespace()).collect();
    let bytes = BASE64.decode(payload).ok()?;
    (bytes.len() <= epub::MAX_IMAGE).then_some(bytes)
}

fn fragment(href: &str) -> Option<String> {
    if !href.starts_with('#') { return None; }
    epub::reference("chapter.xhtml", href).map(|(_, id)| id).filter(|id| !id.is_empty())
}

fn anchor(node: ElementRef<'_>) -> Option<&str> {
    node.attr("id").or_else(|| (node.value().name() == "a").then(|| node.attr("name")).flatten())
}

fn numeric(text: &str) -> bool {
    let value = text.trim_matches(['[', ']', '(', ')', '［', '］', '（', '）']);
    !value.is_empty() && value.chars().count() <= 5 &&
        value.chars().all(|ch| matches!(ch, '0'..='9' | '０'..='９'))
}

#[derive(Default)]
struct Notes {
    links: HashMap<String, (String, usize)>,
    definitions: HashSet<String>,
}

impl Notes {
    fn parse(document: &Html, book: &mut Book) -> Result<Self> {
        let ids = Selector::parse("[id], a[name]").expect("static selector");
        let anchors = Selector::parse("a[href]").expect("static selector");
        let mut elements = HashMap::new();
        for node in document.select(&ids) {
            if let Some(id) = anchor(node) { elements.entry(id).and_modify(|value| *value = None).or_insert(Some(node)); }
        }
        let mut notes = Self::default();
        for link in document.select(&anchors) {
            let parent = link.parent().and_then(ElementRef::wrap);
            let marked = epub::typed_note_reference(link);
            let raised = parent.is_some_and(|node| node.value().name() == "sup") ||
                link.child_elements().any(|node| node.value().name() == "sup");
            if !marked && !raised { continue; }
            if link.ancestors().filter_map(ElementRef::wrap).any(epub::note_definition) { continue; }
            let Some(id) = link.attr("href").and_then(fragment) else { continue; };
            if notes.links.contains_key(&id) { continue; }
            let Some(Some(target)) = elements.get(id.as_str()) else { continue; };
            let reference = link.attr("id").or_else(|| parent.and_then(|node| node.attr("id")));
            let Some(definition) = epub::note_container(*target, "chapter.xhtml", "chapter.xhtml", reference, marked, raised)
                else { continue; };
            let text = epub::note_content(definition, "chapter.xhtml", "chapter.xhtml", reference);
            if text.is_empty() { continue; }
            let address = book.note(&format!("<p>{}</p>", epub::escape(&text)))?;
            notes.definitions.insert(anchor(definition).unwrap_or(&id).to_owned());
            notes.links.insert(id, (address, book.note_count));
        }
        Ok(notes)
    }

    fn hidden(&self, node: ElementRef<'_>) -> bool {
        anchor(node).is_some_and(|id| self.definitions.contains(id)) ||
            (epub::note_definition(node) && node.descendants().filter_map(ElementRef::wrap)
                .any(|child| anchor(child).is_some_and(|id| self.definitions.contains(id))))
    }
}

fn heading(node: ElementRef<'_>) -> Option<u8> {
    let name = node.value().name().as_bytes();
    match name { [b'h', level @ b'1'..=b'6'] => Some(level - b'0'), _ => None }
}

fn render(node: ElementRef<'_>, book: &mut Book, notes: &Notes, output: &mut String,
          depth: usize, inline: bool) -> Result<()> {
    if depth > MAX_DEPTH || output.len() > epub::MAX_MARKUP { return Err("oversized or nested HTML block".into()); }
    if ignored(node) || notes.hidden(node) { return Ok(()); }
    let name = node.value().name();
    if name == "img" {
        let alt = epub::escape(&label(node.attr("alt").unwrap_or(""), 512));
        if let Some(image) = node.attr("src").and_then(embedded_image) {
            let cover = node.attr("id") == Some("cover") || epub::has_token(node, "epub:type", &["cover"]);
            if let Some(path) = book.image(&image, cover)? {
                write!(output, "<img src=\"{path}\" alt=\"{alt}\"/>")?;
                return Ok(());
            }
        }
        output.push_str(&alt);
        return Ok(());
    }
    if name == "a" {
        if let Some((target, number)) = node.attr("href").and_then(fragment).and_then(|id| notes.links.get(&id)) {
            let value = node.text().collect::<String>();
            let value = value.trim();
            let value = if numeric(value) { value.to_owned() } else { number.to_string() };
            output.push_str(&note_reference(target, &value));
            return Ok(());
        }
    }
    if matches!(name, "br" | "hr") {
        output.push_str(if name == "hr" && !inline { "<hr/>" } else { "<br/>" });
        return Ok(());
    }
    let tag = match name {
        "b" | "strong" => "strong",
        "i" | "em" | "cite" | "var" => "em",
        "s" | "del" => "s",
        "u" | "sup" | "sub" | "code" => name,
        "p" | "pre" | "blockquote" | "figure" | "figcaption" | "li" | "ul" | "ol" if !inline => name,
        "dt" if !inline => "p",
        "dd" if !inline => "blockquote",
        _ => "",
    };
    if !tag.is_empty() { write!(output, "<{tag}>")?; }
    let flatten_block = inline && matches!(name, "p" | "div" | "br" | "li");
    if flatten_block && !output.is_empty() { output.push(' '); }
    inner(node, book, notes, output, depth, inline)?;
    if !tag.is_empty() { write!(output, "</{tag}>")?; }
    Ok(())
}

fn inner(node: ElementRef<'_>, book: &mut Book, notes: &Notes, output: &mut String,
         depth: usize, inline: bool) -> Result<()> {
    for child in node.children() {
        if let Some(text) = child.value().as_text() { output.push_str(&epub::escape(text)); }
        else if let Some(element) = ElementRef::wrap(child) { render(element, book, notes, output, depth + 1, inline)?; }
        if output.len() > epub::MAX_MARKUP { return Err("oversized HTML block".into()); }
    }
    Ok(())
}

fn plain_paragraph(text: &str, book: &mut Book) -> Result<bool> {
    if !text.lines().skip(1).any(super::inferred_heading) { return Ok(false); }
    let mut pending = String::new();
    for line in text.lines() {
        if super::inferred_heading(line) {
            if !pending.trim().is_empty() { book.block(&format!("<p>{}</p>", epub::escape(&pending)), None)?; }
            pending.clear();
            book.block(&epub::escape(line.trim()), Some((2, line.trim())))?;
        } else {
            pending.push_str(line);
            pending.push('\n');
        }
    }
    if !pending.trim().is_empty() { book.block(&format!("<p>{}</p>", epub::escape(&pending)), None)?; }
    Ok(true)
}

fn flow(node: ElementRef<'_>, book: &mut Book, notes: &Notes, depth: usize) -> Result<()> {
    if depth > MAX_DEPTH { return Err("HTML is nested too deeply".into()); }
    let mut inline = String::new();
    for child in node.children() {
        if let Some(text) = child.value().as_text() {
            if !inline.is_empty() || !text.trim().is_empty() { inline.push_str(&epub::escape(text)); }
            continue;
        }
        let Some(element) = ElementRef::wrap(child) else { continue; };
        if ignored(element) || notes.hidden(element) { continue; }
        let name = element.value().name();
        let inferred = name == "p" && super::inferred_heading(&element.text().collect::<String>());
        let level = heading(element).or(inferred.then_some(2));
        let container = matches!(name, "article" | "section" | "main" | "header" | "footer" | "div" | "aside" | "dl" |
            "table" | "thead" | "tbody" | "tfoot");
        if !container && level.is_none() && !matches!(name,
            "p" | "blockquote" | "pre" | "figure" | "figcaption" | "ul" | "ol" | "hr" | "dd" | "dt" | "tr") {
            render(element, book, notes, &mut inline, depth + 1, true)?;
            continue;
        }
        if !inline.trim().is_empty() { book.block(&format!("<p>{inline}</p>"), None)?; }
        inline.clear();
        if container {
            flow(element, book, notes, depth + 1)?;
        } else if let Some(level) = level {
            let mut markup = String::new();
            inner(element, book, notes, &mut markup, depth + 1, true)?;
            let title = label(&element.text().collect::<String>(), 180);
            if !title.is_empty() { book.block(&markup, Some((level, &title)))?; }
        } else if name == "p" && element.child_elements().next().is_none() &&
            plain_paragraph(&element.text().collect::<String>(), book)? {
            continue;
        } else if name == "tr" {
            let mut row = String::new();
            for cell in element.child_elements().filter(|cell| matches!(cell.value().name(), "th" | "td")) {
                if !row.is_empty() { row.push_str("　｜　"); }
                inner(cell, book, notes, &mut row, depth + 1, true)?;
            }
            if !row.is_empty() { book.block(&format!("<p>{row}</p>"), None)?; }
        } else {
            let mut markup = String::new();
            render(element, book, notes, &mut markup, depth + 1, false)?;
            book.block(&markup, None)?;
        }
    }
    if !inline.trim().is_empty() { book.block(&format!("<p>{inline}</p>"), None)?; }
    Ok(())
}

pub(super) fn import(bytes: &[u8], book: &mut Book) -> Result<Metadata> {
    let text = decode(bytes)?;
    let document = Html::parse_document(&text);
    let selector = Selector::parse("meta[name][content]").expect("static selector");
    let meta = |keys: &[&str]| -> String {
        document.select(&selector).find(|node| node.attr("name").is_some_and(|name| keys.iter().any(|key| name.eq_ignore_ascii_case(key))))
            .and_then(|node| node.attr("content")).unwrap_or_default().to_owned()
    };
    let first = |tag: &str| document.select(&Selector::parse(tag).expect("static selector")).next();
    let body = first("body").ok_or("missing HTML body")?;
    let notes = Notes::parse(&document, book)?;
    flow(body, book, &notes, 0)?;
    let title = first("title").or_else(|| first("h1")).map(|node| node.text().collect()).unwrap_or_else(|| meta(&["dc.title"]));
    Ok(Metadata { title, author: meta(&["author", "dc.creator"]), description: meta(&["description", "dc.description"]),
        language: document.root_element().attr("lang").unwrap_or_default().to_owned() })
}
