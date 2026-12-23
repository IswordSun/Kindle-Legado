use super::{epub::{self, child, children, escape, write_member, xml_root}, BASE64};
use base64::Engine as _;
use encoding_rs::Encoding;
use std::collections::HashMap;
use std::error::Error;
use std::fmt::Write as _;
use std::io::{Cursor, Read, Seek, Write};
use std::path::Path;
use sxd_document::{dom::{ChildOfElement, Element}, parser};
use zip::{CompressionMethod, ZipWriter, write::SimpleFileOptions};

pub(super) const MAX_FILE: u64 = 16 * 1024 * 1024;
const MAX_TAGS: usize = 120_000;
const MAX_DEPTH: usize = 48;
const XLINK: &str = "http://www.w3.org/1999/xlink";

fn unpack(bytes: &[u8]) -> Result<Vec<u8>, Box<dyn Error>> {
    let mut zip = epub::bounded_archive(Cursor::new(bytes), 128)?;
    let mut book = None;
    for index in 0..zip.len() {
        let mut member = zip.by_index(index)?;
        if !member.is_file() || !Path::new(member.name()?.as_ref()).extension()
            .is_some_and(|ext| ext.eq_ignore_ascii_case("fb2")) { continue; }
        if book.is_some() { return Err("expected one FB2 book per archive".into()); }
        if member.encrypted() || member.size() > MAX_FILE ||
            !matches!(member.compression(), CompressionMethod::Stored | CompressionMethod::Deflated) {
            return Err("encrypted or oversized FB2 archive member".into());
        }
        let expected = member.size();
        let mut xml = Vec::with_capacity(expected as usize);
        member.by_ref().take(MAX_FILE + 1).read_to_end(&mut xml)?;
        if xml.len() as u64 != expected { return Err("inconsistent FB2 archive member size".into()); }
        book = Some(xml);
    }
    book.ok_or_else(|| "missing FB2 book in archive".into())
}

fn decode(bytes: &[u8]) -> Result<std::borrow::Cow<'_, str>, Box<dyn Error>> {
    let (encoding, skip) = if let Some(bom) = Encoding::for_bom(bytes) {
        bom
    } else {
        let declaration = bytes.get(..bytes.len().min(512)).and_then(|start| {
            let end = start.windows(2).position(|pair| pair == b"?>")?;
            std::str::from_utf8(&start[..end]).ok()?.strip_prefix("<?xml ")
        });
        let label = declaration.and_then(|decl| {
            let (_, value) = decl.split_once("encoding")?;
            let value = value.trim_start().strip_prefix('=')?.trim_start();
            let quote = value.chars().next().filter(|ch| matches!(ch, '\'' | '"'))?;
            value[1..].split_once(quote).map(|(label, _)| label)
        });
        (match label {
            Some(label) => Encoding::for_label(label.as_bytes()).ok_or("unknown FB2 encoding")?,
            None => encoding_rs::UTF_8,
        }, 0)
    };
    let text = encoding.decode_without_bom_handling_and_without_replacement(&bytes[skip..])
        .ok_or("invalid FB2 encoding")?;
    // The XML DOM lives only during import. Bound both its text and node count on older devices.
    if text.len() as u64 > MAX_FILE || text.contains("<!DOCTYPE") ||
        text.matches('<').take(MAX_TAGS + 1).count() > MAX_TAGS {
        return Err("oversized FB2 document or unsupported DTD".into());
    }
    Ok(text)
}

fn plain(node: Element<'_>, output: &mut String, depth: usize) {
    if depth > MAX_DEPTH || output.len() >= 4096 { return; }
    for child in node.children() {
        if let Some(text) = child.text() {
            let text = text.text();
            output.push_str(&text[..text.floor_char_boundary((4096 - output.len()).min(text.len()))]);
        } else if let Some(element) = child.element() {
            plain(element, output, depth + 1);
            if matches!(element.name().local_part(), "p" | "subtitle") && output.len() < 4096 {
                output.push(' ');
            }
        }
    }
}

fn label(node: Element<'_>, limit: usize) -> String {
    let mut value = String::new();
    plain(node, &mut value, 0);
    let value = value.split_whitespace().collect::<Vec<_>>().join(" ");
    value[..value.floor_char_boundary(limit.min(value.len()))].to_owned()
}

fn target(node: Element<'_>) -> Option<&str> {
    node.attribute_value((XLINK, "href")).or_else(|| node.attribute_value("href"))?.strip_prefix('#')
}

fn note_body(node: Element<'_>) -> bool {
    node.attribute_value("name").is_some_and(|name| {
        name.eq_ignore_ascii_case("notes") || name.eq_ignore_ascii_case("comments")
    })
}

struct Contents<'a> {
    images: HashMap<&'a str, String>,
    notes: HashMap<&'a str, usize>,
    section: usize,
}

impl Contents<'_> {
    fn markup(&self, node: Element<'_>, output: &mut String, depth: usize) -> Result<(), Box<dyn Error>> {
        if depth > MAX_DEPTH || output.len() > epub::MAX_MARKUP { return Err("oversized FB2 chapter".into()); }
        let name = node.name().local_part();
        if name == "image" {
            if let Some(path) = target(node).and_then(|id| self.images.get(id)) {
                let alt = escape(node.attribute_value("alt").unwrap_or_default());
                write!(output, "<img src=\"{path}\" alt=\"{alt}\"/>")?;
            }
            return Ok(());
        }
        if name == "empty-line" {
            output.push_str("<p><br/></p>");
            return Ok(());
        }
        let tag = match name {
            "p" | "strong" | "code" | "sub" | "sup" | "table" | "tr" | "th" | "td" => name,
            "emphasis" => "em",
            "strikethrough" => "s",
            "subtitle" => "h3",
            "cite" | "epigraph" => "blockquote",
            "poem" | "stanza" | "text-author" => "div",
            "title" => "h2",
            "v" => "p",
            _ => "",
        };
        let note = (name == "a" && node.attribute_value("type") == Some("note"))
            .then(|| target(node).and_then(|id| self.notes.get(id))).flatten();
        if let Some(index) = note {
            write!(output, "<sup><a epub:type=\"noteref\" href=\"notes.xhtml#n{index}\">")?;
        } else if !tag.is_empty() {
            write!(output, "<{tag}>")?;
        }
        self.inner(node, output, depth)?;
        if note.is_some() { output.push_str("</a></sup>"); }
        else if !tag.is_empty() { write!(output, "</{tag}>")?; }
        Ok(())
    }

    fn inner(&self, node: Element<'_>, output: &mut String, depth: usize) -> Result<(), Box<dyn Error>> {
        for child in node.children() {
            match child {
                ChildOfElement::Element(element) => self.markup(element, output, depth + 1)?,
                ChildOfElement::Text(text) => output.push_str(&escape(text.text())),
                _ => (),
            }
            if output.len() > epub::MAX_MARKUP { return Err("oversized FB2 chapter".into()); }
        }
        Ok(())
    }

    fn chapter(&mut self, node: Element<'_>, path: &str, output: &mut String,
               nav: &mut String, depth: usize) -> Result<(), Box<dyn Error>> {
        if depth > MAX_DEPTH || self.section >= epub::MAX_CHAPTERS { return Err("too many or deeply nested FB2 sections".into()); }
        self.section += 1;
        let id = self.section;
        let title = child(node, "title").map(|node| label(node, 180)).filter(|title| !title.is_empty());
        let entry = title.is_some() || depth == 0;
        if entry {
            let caption = title.clone().unwrap_or_else(|| format!("第 {id} 节"));
            write!(nav, "<li><a href=\"{path}#s{id}\">{}</a>", escape(&caption))?;
        }
        if let Some(title) = title {
            let heading = (depth + 1).min(6);
            write!(output, "<h{heading} id=\"s{id}\">{}</h{heading}>", escape(&title))?;
        } else {
            write!(output, "<div id=\"s{id}\"></div>")?;
        }
        let mut subnav = String::new();
        for element in children(node) {
            match element.name().local_part() {
                "title" => (),
                "section" => self.chapter(element, path, output, &mut subnav, depth + 1)?,
                _ => self.markup(element, output, 0)?,
            }
        }
        if !subnav.is_empty() {
            if entry { write!(nav, "<ol>{subnav}</ol>")?; }
            else { nav.push_str(&subnav); }
        }
        if entry { nav.push_str("</li>"); }
        Ok(())
    }
}

fn xhtml<W: Write + Seek>(zip: &mut ZipWriter<W>, path: &str, body: &str) -> Result<(), Box<dyn Error>> {
    let document = format!("<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\"><head><title>正文</title></head><body>{body}</body></html>");
    if document.len() > epub::MAX_MARKUP { return Err("oversized FB2 chapter or directory".into()); }
    write_member(zip, path, document.as_bytes())
}

pub(super) fn convert<W: Write + Seek>(bytes: &[u8], compressed: bool, writer: W,
                                     fallback_title: &str) -> Result<(), Box<dyn Error>> {
    let unpacked;
    let bytes = if compressed { unpacked = unpack(bytes)?; &unpacked } else { bytes };
    let xml = decode(bytes)?;
    let package = parser::parse(&xml)?;
    let root = xml_root(&package, "FictionBook")?;
    let info = child(root, "description").and_then(|node| child(node, "title-info"));
    let title = info.and_then(|node| child(node, "book-title"))
        .map(|node| label(node, 255)).filter(|value| !value.is_empty())
        .unwrap_or_else(|| fallback_title.to_owned());
    let author = info.into_iter().flat_map(children).filter(|node| node.name().local_part() == "author")
        .map(|node| ["first-name", "middle-name", "last-name", "nickname"].into_iter()
             .filter_map(|name| child(node, name)).map(|part| label(part, 100))
             .filter(|part| !part.is_empty()).collect::<Vec<_>>().join(" "))
        .filter(|name| !name.is_empty()).take(16).collect::<Vec<_>>().join(" · ");
    let description = info.and_then(|node| child(node, "annotation")).map(|node| label(node, 2000)).unwrap_or_default();
    let language = info.and_then(|node| child(node, "lang")).map(|node| label(node, 24))
        .filter(|lang| !lang.is_empty()).unwrap_or_else(|| "und".into());
    let cover = info.and_then(|node| child(node, "coverpage")).and_then(|node| child(node, "image")).and_then(target);

    let mut zip = ZipWriter::new(writer);
    zip.start_file("mimetype", SimpleFileOptions::default().compression_method(CompressionMethod::Stored))?;
    zip.write_all(b"application/epub+zip")?;
    write_member(&mut zip, "META-INF/container.xml", br#"<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="book.opf" media-type="application/oebps-package+xml"/></rootfiles></container>"#)?;
    let mut manifest = String::from(r#"<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>"#);
    let mut spine = String::new();
    let mut contents = Contents { images: HashMap::new(), notes: HashMap::new(), section: 0 };
    for binary in children(root).filter(|node| node.name().local_part() == "binary") {
        let Some(id) = binary.attribute_value("id") else { continue; };
        let Some(mime @ ("image/jpeg" | "image/png" | "image/gif")) = binary.attribute_value("content-type") else { continue; };
        if contents.images.contains_key(id) { continue; }
        let encoded: Vec<_> = binary.children().into_iter().filter_map(ChildOfElement::text)
            .flat_map(|text| text.text().bytes()).filter(|ch| !ch.is_ascii_whitespace())
            .take(epub::MAX_IMAGE.div_ceil(3) * 4 + 1).collect();
        let Ok(image) = BASE64.decode(&encoded) else { continue; };
        if image.is_empty() || image.len() > epub::MAX_IMAGE { continue; }
        let index = contents.images.len();
        if index >= epub::MAX_CHAPTERS { return Err("too many FB2 images".into()); }
        let path = format!("image-{index}.{}", &mime[6..]);
        let properties = if Some(id) == cover && mime != "image/gif" { " properties=\"cover-image\"" } else { "" };
        write!(manifest, "<item id=\"i{index}\" href=\"{path}\" media-type=\"{mime}\"{properties}/>")?;
        write_member(&mut zip, &path, &image)?;
        contents.images.insert(id, path);
    }

    let bodies: Vec<_> = children(root).filter(|node| node.name().local_part() == "body").collect();
    let mut notes = Vec::new();
    let mut pending: Vec<_> = bodies.iter().copied().filter(|node| note_body(*node)).flat_map(children).collect();
    while let Some(node) = pending.pop() {
        if node.name().local_part() != "section" { continue; }
        if let Some(id) = node.attribute_value("id") {
            if notes.len() >= epub::MAX_CHAPTERS { return Err("too many FB2 footnotes".into()); }
            if contents.notes.insert(id, notes.len()).is_some() { return Err("duplicate FB2 footnote ID".into()); }
            notes.push(node);
        }
        pending.extend(children(node).filter(|child| child.name().local_part() == "section"));
    }
    if !notes.is_empty() {
        let mut markup = String::new();
        for (index, note) in notes.into_iter().enumerate() {
            write!(markup, "<aside id=\"n{index}\" epub:type=\"footnote\">")?;
            for node in children(note).filter(|node| !matches!(node.name().local_part(), "title" | "section")) {
                contents.markup(node, &mut markup, 0)?;
            }
            markup.push_str("</aside>");
        }
        xhtml(&mut zip, "notes.xhtml", &markup)?;
        manifest.push_str(r#"<item id="notes" href="notes.xhtml" media-type="application/xhtml+xml"/>"#);
    }

    let mut nav = String::from("<nav epub:type=\"toc\"><ol>");
    let mut index = 0;
    for body in bodies.into_iter().filter(|node| !note_body(*node)) {
        let mut markup = String::new();
        for node in children(body) {
            if node.name().local_part() != "section" {
                contents.markup(node, &mut markup, 0)?;
                continue;
            }
            let path = format!("chapter-{index}.xhtml");
            contents.chapter(node, &path, &mut markup, &mut nav, 0)?;
            xhtml(&mut zip, &path, &markup)?;
            write!(manifest, "<item id=\"c{index}\" href=\"{path}\" media-type=\"application/xhtml+xml\"/>")?;
            write!(spine, "<itemref idref=\"c{index}\"/>")?;
            markup.clear();
            index += 1;
        }
    }
    if index == 0 { return Err("empty FB2 reading order".into()); }
    nav.push_str("</ol></nav>");
    xhtml(&mut zip, "nav.xhtml", &nav)?;
    let opf = format!(r#"<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="id">
        <metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:identifier id="id">kindle-legado-fb2</dc:identifier>
        <dc:title>{}</dc:title><dc:creator>{}</dc:creator><dc:description>{}</dc:description><dc:language>{}</dc:language>
        <meta property="dcterms:modified">2000-01-01T00:00:00Z</meta></metadata>
        <manifest>{manifest}</manifest><spine>{spine}</spine></package>"#,
        escape(&title), escape(&author), escape(&description), escape(&language));
    if opf.len() > epub::MAX_MARKUP { return Err("oversized FB2 manifest".into()); }
    write_member(&mut zip, "book.opf", opf.as_bytes())?;
    zip.finish()?;
    Ok(())
}
