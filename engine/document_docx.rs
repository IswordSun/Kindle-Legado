use super::{epub::{self, child, children, escape, xml_root}, label, note_reference, Book, Metadata, Result};
use std::collections::HashMap;
use std::fmt::Write as _;
use std::fs::File;
use std::io::BufReader;
use std::path::Path;
use sxd_document::{dom::{ChildOfElement, Element}, parser, Package};
use zip::ZipArchive;

const XML_LIMIT: usize = 8 * 1024 * 1024;
const MAX_DEPTH: usize = 48;
const WORD_NS: &str = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
const STRICT_WORD_NS: &str = "http://purl.oclc.org/ooxml/wordprocessingml/main";

type Archive = ZipArchive<BufReader<File>>;
type Relationships = HashMap<String, (String, String)>;

fn xml(zip: &mut Archive, path: &str, limit: usize) -> Result<Package> {
    let text = epub::text_member(zip, path, limit)?;
    if text.contains("<!DOCTYPE") || text.matches('<').take(160_001).count() > 160_000 {
        return Err("DOCX XML contains too many nodes or a DTD".into());
    }
    Ok(parser::parse(&text)?)
}

fn relationships(zip: &mut Archive, from: &str) -> Result<Relationships> {
    let name = if from.is_empty() { "_rels/.rels".into() }
        else if let Some((dir, name)) = from.rsplit_once('/') { format!("{dir}/_rels/{name}.rels") }
        else { format!("_rels/{from}.rels") };
    let mut result = HashMap::new();
    if zip.index_for_name(&name).is_none() { return Ok(result); }
    let package = xml(zip, &name, epub::MAX_MARKUP)?;
    for rel in children(xml_root(&package, "Relationships")?) {
        let (Some(id), Some(target), Some(kind)) =
            (rel.attribute_value("Id"), rel.attribute_value("Target"), rel.attribute_value("Type")) else { continue; };
        if rel.attribute_value("TargetMode").is_some_and(|mode| mode != "Internal") || target.starts_with("//") { continue; }
        let (base, href) = target.strip_prefix('/').map_or((from, target), |href| ("", href));
        let Some((path, fragment)) = epub::reference(base, href) else { continue; };
        if !fragment.is_empty() || id.len() > 128 { continue; }
        let kind = kind.rsplit('/').next().unwrap_or(kind);
        if result.insert(id.to_owned(), (kind.to_owned(), path)).is_some() {
            return Err("duplicate DOCX relationship".into());
        }
    }
    Ok(result)
}

fn part<'a>(relationships: &'a Relationships, kind: &str) -> Option<&'a str> {
    relationships.values().filter(|(ty, _)| ty == kind).map(|(_, path)| path.as_str()).min()
}

fn attribute<'a>(node: Element<'a>, name: &str) -> Option<&'a str> {
    node.attributes().into_iter().find(|attr| attr.name().local_part() == name).map(|attr| attr.value())
}

fn value<'a>(node: Option<Element<'a>>, name: &str) -> Option<&'a str> {
    node.and_then(|node| child(node, name)).and_then(|node| attribute(node, "val"))
}

fn text(node: Element<'_>) -> String {
    node.children().into_iter().filter_map(ChildOfElement::text).map(|t| t.text()).collect()
}

#[derive(Clone, Copy, Default)]
struct Run {
    bold: Option<bool>,
    italic: Option<bool>,
    strike: Option<bool>,
    vertical: Option<&'static str>,
}

fn run_properties(node: Option<Element<'_>>) -> Run {
    let flag = |name| node.and_then(|node| child(node, name)).map(|tag| {
        !matches!(attribute(tag, "val"), Some("0" | "false" | "off"))
    });
    let vertical = value(node, "vertAlign").map(|value| match value {
        "superscript" => "sup", "subscript" => "sub", _ => "",
    });
    Run { bold: flag("b"), italic: flag("i"), strike: flag("strike"), vertical }
}

impl Run {
    fn overlay(self, base: Self) -> Self {
        Self { bold: self.bold.or(base.bold), italic: self.italic.or(base.italic),
            strike: self.strike.or(base.strike), vertical: self.vertical.or(base.vertical) }
    }
}

struct Style {
    parent: Option<String>,
    heading: Option<u8>,
    run: Run,
}

fn styles(package: Option<&Package>) -> Result<HashMap<String, Style>> {
    let mut styles = HashMap::new();
    let Some(package) = package else { return Ok(styles); };
    for node in children(xml_root(package, "styles")?) {
        let Some(id) = attribute(node, "styleId") else { continue; };
        let name = value(Some(node), "name").unwrap_or(id).to_ascii_lowercase();
        let inferred = if matches!(name.as_str(), "title" | "标题") { Some(1) } else {
            name.strip_prefix("heading").or_else(|| name.strip_prefix("标题"))
                .and_then(|n| n.trim().parse().ok()).filter(|n| (1..=6).contains(n))
        };
        let outline = value(child(node, "pPr"), "outlineLvl").and_then(|n| n.parse::<u8>().ok())
            .map(|n| n.saturating_add(1));
        styles.insert(id.to_owned(), Style { parent: value(Some(node), "basedOn").map(str::to_owned),
            heading: outline.or(inferred), run: run_properties(child(node, "rPr")) });
    }
    Ok(styles)
}

fn style<'a>(styles: &'a HashMap<String, Style>, mut id: Option<&'a str>) -> (Option<u8>, Run) {
    let mut level = None;
    let mut run = Run::default();
    for _ in 0..16 {
        let Some(entry) = id.and_then(|name| styles.get(name)) else { break; };
        level = level.or(entry.heading);
        run = run.overlay(entry.run);
        id = entry.parent.as_deref();
    }
    (level, run)
}

#[derive(Clone, Copy, PartialEq)]
enum Story { Body = 0, Footnotes = 1, Endnotes = 2 }

struct Reader<'a, 'b> {
    zip: &'b mut Archive,
    book: &'b mut Book,
    relations: [Relationships; 3],
    styles: HashMap<String, Style>,
    definitions: HashMap<(bool, i32), Element<'a>>,
    notes: HashMap<(bool, i32), (String, usize)>,
    images: HashMap<String, Option<String>>,
}

impl Reader<'_, '_> {
    fn image(&mut self, node: Element<'_>, story: Story, out: &mut String, depth: usize) -> Result<()> {
        if depth > MAX_DEPTH { return Err("DOCX drawing is nested too deeply".into()); }
        let id = match node.name().local_part() {
            "blip" => attribute(node, "embed"),
            "imagedata" => attribute(node, "id"),
            _ => None,
        };
        if let Some(path) = id.and_then(|id| self.relations[story as usize].get(id))
            .filter(|(kind, _)| kind == "image").map(|(_, path)| path.clone()) {
            if !self.images.contains_key(&path) {
                let image = epub::member(self.zip, &path, epub::MAX_IMAGE).ok();
                let asset = if let Some(bytes) = image { self.book.image(&bytes, false)? } else { None };
                self.images.insert(path.clone(), asset);
            }
            if let Some(Some(asset)) = self.images.get(&path) {
                write!(out, "<img src=\"{asset}\" alt=\"\"/>")?;
            }
        } else {
            for child in children(node) { self.image(child, story, out, depth + 1)?; }
        }
        Ok(())
    }

    fn footnote(&mut self, node: Element<'_>, endnote: bool, out: &mut String) -> Result<()> {
        let Some(id) = attribute(node, "id").and_then(|id| id.parse::<i32>().ok()) else { return Ok(()); };
        let key = (endnote, id);
        if !self.notes.contains_key(&key) {
            let Some(definition) = self.definitions.get(&key).copied() else { return Ok(()); };
            let story = if endnote { Story::Endnotes } else { Story::Footnotes };
            let mut body = String::new();
            for node in children(definition).filter(|node| node.name().local_part() == "p") {
                let (text, _, _) = self.paragraph(node, story)?;
                write!(body, "<p>{text}</p>")?;
                if body.len() > 256 * 1024 { return Err("oversized DOCX footnote".into()); }
            }
            if body.is_empty() { return Ok(()); }
            let target = self.book.note(&body)?;
            self.notes.insert(key, (target, self.book.note_count));
        }
        let (target, number) = &self.notes[&key];
        out.push_str(&note_reference(target, &number.to_string()));
        Ok(())
    }

    fn inline(&mut self, node: Element<'_>, style_run: Run, story: Story, out: &mut String,
              plain: &mut String, depth: usize) -> Result<()> {
        if depth > MAX_DEPTH || out.len() > epub::MAX_MARKUP { return Err("oversized or nested DOCX paragraph".into()); }
        match node.name().local_part() {
            "t" => {
                let text = text(node);
                plain.push_str(&text);
                out.push_str(&escape(&text));
            }
            "tab" => { out.push_str("　"); plain.push(' '); }
            "br" | "cr" => { out.push_str("<br/>"); plain.push(' '); }
            "noBreakHyphen" => { out.push('‑'); plain.push('‑'); }
            "footnoteReference" | "endnoteReference" if story == Story::Body => {
                self.footnote(node, node.name().local_part() == "endnoteReference", out)?;
            }
            "drawing" | "pict" => self.image(node, story, out, 0)?,
            "r" => {
                let properties = child(node, "rPr");
                let run = run_properties(properties).overlay(style(&self.styles, value(properties, "rStyle")).1)
                    .overlay(style_run);
                let active = [(run.bold == Some(true), "strong"), (run.italic == Some(true), "em"),
                    (run.strike == Some(true), "s"), (run.vertical.is_some_and(|tag| !tag.is_empty()), run.vertical.unwrap_or(""))];
                for &(_, tag) in active.iter().filter(|(enabled, _)| *enabled) { write!(out, "<{tag}>")?; }
                for node in children(node) { self.inline(node, style_run, story, out, plain, depth + 1)?; }
                for &(_, tag) in active.iter().rev().filter(|(enabled, _)| *enabled) { write!(out, "</{tag}>")?; }
            }
            "hyperlink" | "ins" | "moveTo" | "smartTag" | "sdt" | "sdtContent" | "fldSimple" | "customXml" |
            "Choice" | "Fallback" => {
                for node in children(node) { self.inline(node, style_run, story, out, plain, depth + 1)?; }
            }
            "AlternateContent" => {
                let selected = child(node, "Choice").or_else(|| child(node, "Fallback"));
                if let Some(selected) = selected { self.inline(selected, style_run, story, out, plain, depth + 1)?; }
            }
            _ => (),
        }
        Ok(())
    }

    fn paragraph(&mut self, node: Element<'_>, story: Story) -> Result<(String, String, Option<u8>)> {
        let properties = child(node, "pPr");
        let (level, run) = style(&self.styles, value(properties, "pStyle"));
        let level = value(properties, "outlineLvl").and_then(|n| n.parse::<u8>().ok()).map(|n| n.saturating_add(1))
            .or(level).filter(|n| *n <= 6);
        let mut out = String::new();
        let mut plain = String::new();
        if properties.and_then(|n| child(n, "numPr")).is_some() &&
            value(properties.and_then(|n| child(n, "numPr")), "numId") != Some("0") {
            out.push_str("• ");
        }
        for node in children(node) { self.inline(node, run, story, &mut out, &mut plain, 0)?; }
        Ok((out, plain, level))
    }

    fn row(&mut self, row: Element<'_>, out: &mut String, depth: usize) -> Result<()> {
        if depth > MAX_DEPTH { return Err("DOCX table is nested too deeply".into()); }
        for (index, cell) in children(row).filter(|node| node.name().local_part() == "tc").enumerate() {
            if index != 0 { out.push_str("　｜　"); }
            let start = out.len();
            for node in children(cell) {
                let mut markup = String::new();
                match node.name().local_part() {
                    "p" => markup = self.paragraph(node, Story::Body)?.0,
                    "tbl" => {
                        for child in children(node).filter(|node| node.name().local_part() == "tr") {
                            if !markup.is_empty() { markup.push_str("<br/>"); }
                            self.row(child, &mut markup, depth + 1)?;
                        }
                    }
                    _ => (),
                }
                if !markup.is_empty() {
                    if out.len() > start { out.push_str("<br/>"); }
                    out.push_str(&markup);
                }
                if out.len() > epub::MAX_MARKUP { return Err("oversized DOCX table row".into()); }
            }
        }
        Ok(())
    }

    fn flow(&mut self, node: Element<'_>, depth: usize) -> Result<()> {
        if depth > MAX_DEPTH { return Err("DOCX body is nested too deeply".into()); }
        for element in children(node) {
            match element.name().local_part() {
                "p" => {
                    let (markup, plain, heading) = self.paragraph(element, Story::Body)?;
                    if let Some(level) = heading.filter(|_| !plain.trim().is_empty()) {
                        self.book.block(&markup, Some((level, &plain)))?;
                    } else if !markup.is_empty() {
                        self.book.block(&format!("<p>{markup}</p>"), None)?;
                    }
                }
                "tr" => {
                    let mut row = String::new();
                    self.row(element, &mut row, 0)?;
                    if !row.is_empty() { self.book.block(&format!("<p>{row}</p>"), None)?; }
                }
                "tbl" | "sdt" | "sdtContent" | "customXml" | "ins" | "moveTo" => self.flow(element, depth + 1)?,
                _ => (),
            }
        }
        Ok(())
    }
}

pub(super) fn import(path: &Path, book: &mut Book) -> Result<Metadata> {
    let mut zip = epub::archive(BufReader::new(File::open(path)?))?;
    let package = relationships(&mut zip, "")?;
    let main = part(&package, "officeDocument").ok_or("missing DOCX main document relationship")?;
    let document = xml(&mut zip, main, XML_LIMIT)?;
    let root = xml_root(&document, "document")?;
    if !matches!(root.name().namespace_uri(), Some(WORD_NS | STRICT_WORD_NS)) {
        return Err("invalid WordprocessingML document".into());
    }
    let content = child(root, "body").ok_or("missing DOCX body")?;
    let body = relationships(&mut zip, main)?;
    let style_xml = part(&body, "styles").map(|part| xml(&mut zip, part, 2 * epub::MAX_MARKUP)).transpose()?;
    let mut footnote_relations = HashMap::new();
    let mut endnote_relations = HashMap::new();
    let footnotes = if let Some(part) = part(&body, "footnotes") {
        footnote_relations = relationships(&mut zip, part)?;
        Some(xml(&mut zip, part, 2 * epub::MAX_MARKUP)?)
    } else { None };
    let endnotes = if let Some(part) = part(&body, "endnotes") {
        endnote_relations = relationships(&mut zip, part)?;
        Some(xml(&mut zip, part, 2 * epub::MAX_MARKUP)?)
    } else { None };
    let mut definitions = HashMap::new();
    for (package, endnote, root, tag) in [(&footnotes, false, "footnotes", "footnote"), (&endnotes, true, "endnotes", "endnote")] {
        let Some(package) = package else { continue; };
        for note in children(xml_root(package, root)?).filter(|node| node.name().local_part() == tag) {
            if attribute(note, "type").is_some_and(|value| value != "normal") { continue; }
            if let Some(id) = attribute(note, "id").and_then(|id| id.parse::<i32>().ok()) {
                definitions.entry((endnote, id)).or_insert(note);
            }
        }
    }
    let mut metadata = Metadata::default();
    if let Some(path) = part(&package, "core-properties") {
        let meta = xml(&mut zip, path, epub::MAX_MARKUP)?;
        let root = xml_root(&meta, "coreProperties")?;
        let field = |name| child(root, name).map(text).unwrap_or_default();
        metadata.title = label(&field("title"), 255);
        metadata.author = label(&field("creator"), 255);
        metadata.description = label(&field("description"), 2000);
        metadata.language = label(&field("language"), 32);
    }
    let mut reader = Reader { zip: &mut zip, book, relations: [body, footnote_relations, endnote_relations],
        styles: styles(style_xml.as_ref())?, definitions, notes: HashMap::new(), images: HashMap::new() };
    reader.flow(content, 0)?;
    Ok(metadata)
}
