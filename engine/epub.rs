use super::{covers, fixed_epub, local_books, sync, BASE64};
use base64::Engine as _;
use scraper::{ElementRef, Html, Selector};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::borrow::Cow;
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::error::Error;
use std::fs::{self, File};
use std::io::{BufReader, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use sxd_document::{dom::{ChildOfElement, Element}, parser};
use zip::{CompressionMethod, ZipArchive, ZipWriter, write::SimpleFileOptions};

#[path = "kindle_epub_sections.rs"]
mod sections;
pub(super) use sections::{mobi_sections, Part as MobiPart};

pub(super) const MAX_EPUB: u64 = u32::MAX as u64; // Maximum file size on FAT32.
pub(super) const MAX_MARKUP: usize = 1024 * 1024;
// Fixed pages go directly to kindle-pages, never into a JSON chapter reply.
pub(super) const MAX_FIXED_MARKUP: usize = 16 * 1024 * 1024;
pub(super) const MAX_IMAGE: usize = 2 * 1024 * 1024;
pub(super) const MAX_RASTER: usize = 32 * 1024 * 1024;
const MAX_IMAGE_PIXELS: usize = 8 * 1024 * 1024;
const MAX_IMAGES_PER_CHAPTER: usize = 64;
pub(super) const MAX_CHAPTERS: usize = 4096;
pub(super) const FIXED_INDEX: &str = "epub-fixed.json";
const MAX_NAVIGATION_SCAN: usize = 8 * 1024 * 1024;
const NAVIGATION_VERSION: u8 = 7;
const MAX_OPENING_MARKUP: usize = 32 * 1024;
const MAX_NOTE_REFERENCES: usize = 512;
const MAX_NOTE_MEMBERS: usize = 8;
const MAX_NOTE_BYTES: usize = 4096;
const MAX_NOTES_BYTES: usize = 64 * 1024;

#[derive(Deserialize, Serialize)]
pub(super) struct Chapter {
    pub path: String,
    pub title: String,
    #[serde(default)]
    orientation: u8,
    #[serde(default, skip_serializing_if = "is_zero")]
    reading_bytes: usize,
}

fn is_zero(value: &usize) -> bool { *value == 0 }
fn is_false(value: &bool) -> bool { !*value }

#[derive(Deserialize, Serialize)]
struct NavigationHeading {
    title: String,
    depth: usize,
}

#[derive(Deserialize, Serialize)]
struct ChapterOpening {
    number: String,
    title: String,
}

#[derive(Deserialize, Serialize)]
pub(super) struct SupplementalChapter {
    chapter: Chapter,
    before: usize,
    pub page: Option<fixed_epub::Page>,
}

#[derive(Deserialize, Serialize)]
pub(super) struct Navigation {
    pub index: usize,
    pub title: String,
    pub fragment: String,
    pub depth: usize,
    #[serde(default)]
    numbered_heading: bool,
    // Older readers still read the linked entries from this index.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    headings: Vec<NavigationHeading>,
}

// Only these two manifest types can supply linked styles and external notes.
// Keep exact normalized names so undeclared ZIP entries stay inaccessible.
#[derive(Default, Deserialize, Serialize)]
struct ReadingResources {
    css: BTreeSet<String>,
    xhtml: BTreeSet<String>,
}

impl ReadingResources {
    fn insert(&mut self, path: String, media: &str) {
        match media {
            "text/css" => { self.css.insert(path); }
            "application/xhtml+xml" => { self.xhtml.insert(path); }
            _ => {}
        }
    }
}

#[derive(Deserialize, Serialize)]
pub(super) struct Publication {
    pub title: String,
    pub author: String,
    pub chapters: Vec<Chapter>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    supplemental: Vec<SupplementalChapter>,
    pub navigation: Vec<Navigation>,
    #[serde(default)]
    navigation_version: u8,
    // Indexed by the spine member containing the prose. Its title-only member precedes it.
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    reflow_openings: BTreeMap<usize, ChapterOpening>,
    #[serde(default = "import_stylesheet")]
    pub stylesheet: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    reading_resources: Option<ReadingResources>,
    images: HashMap<String, String>,
    cover: Option<String>,
    #[serde(default, skip_serializing_if = "is_false")]
    rtl: bool,
}

impl Publication {
    pub fn index_bytes(&mut self) -> Result<Vec<u8>, serde_json::Error> {
        let bytes = serde_json::to_vec(&self)?;
        if bytes.len() <= super::MAX_RESPONSE || self.reading_resources.is_none() {
            return Ok(bytes);
        }
        // An optional accelerator must never lower the book import limit.
        drop(bytes);
        self.reading_resources = None;
        serde_json::to_vec(self)
    }

    pub fn supplemental(&self, index: usize) -> Option<&SupplementalChapter> {
        self.supplemental.get(index.checked_sub(self.chapters.len())?)
    }

    pub fn chapter_paths(&self) -> HashMap<&str, usize> {
        let mut indices = HashMap::new();
        for (index, chapter) in self.chapters.iter()
            .chain(self.supplemental.iter().map(|item| &item.chapter)).enumerate()
        {
            indices.entry(chapter.path.as_str()).or_insert(index);
        }
        indices
    }

    pub fn link_fragment(&self, index: usize, fragment: String) -> String {
        if self.reflow_openings.contains_key(&(index + 1)) { String::new() } else { fragment }
    }
}

fn import_stylesheet() -> String {
    include_str!("imported-epub.css").to_owned()
}

struct ManifestItem {
    path: String,
    media_type: String,
    properties: String,
}

pub(super) fn escape(text: &str) -> String {
    let mut output = String::new();
    for ch in text.chars() {
        match ch {
            '&' => output.push_str("&amp;"),
            '<' => output.push_str("&lt;"),
            '>' => output.push_str("&gt;"),
            '"' => output.push_str("&quot;"),
            '\u{fffe}' | '\u{ffff}' => (),
            ch if !ch.is_control() || matches!(ch, '\n' | '\r' | '\t') => output.push(ch),
            _ => (),
        }
    }
    output
}

pub(super) fn write_member<W: Write + Seek>(zip: &mut ZipWriter<W>, path: &str, bytes: &[u8]) -> Result<(), Box<dyn Error>> {
    zip.start_file(path, SimpleFileOptions::default().compression_method(CompressionMethod::Deflated))?;
    zip.write_all(bytes)?;
    Ok(())
}

// ZipArchive builds the entire directory before len() is available. Check
// every EOCD the reader can fall back to, including those before trailing
// data. This limits metadata only, never the book or its individual pages.
fn check_directory<R: Read + Seek>(input: &mut R, limit: usize) -> Result<(), Box<dyn Error>> {
    const END: usize = 22;
    const LOCATOR: usize = 20;
    const MAX_DIRECTORY: u64 = 16 * 1024 * 1024;
    let length = input.seek(SeekFrom::End(0))?;
    let size = length.min((END + 65536 + LOCATOR) as u64) as usize;
    let start = length - size as u64;
    input.seek(SeekFrom::Start(start))?;
    let mut tail = vec![0; size];
    input.read_exact(&mut tail)?;
    let mut found = false;
    for (at, end) in tail.windows(END).enumerate().rev() {
        if &end[..4] != b"PK\x05\x06" || at + END + u16::from_le_bytes([end[20], end[21]]) as usize > size {
            continue;
        }
        found = true;
        let disk_count = u16::from_le_bytes(end[8..10].try_into()?);
        let count = u16::from_le_bytes(end[10..12].try_into()?);
        let bytes = u32::from_le_bytes(end[12..16].try_into()?);
        let offset = u32::from_le_bytes(end[16..20].try_into()?);
        if disk_count != count || (count != u16::MAX && count as usize > limit) {
            return Err("invalid or excessive ZIP member count".into());
        }
        if bytes != u32::MAX && u64::from(bytes) > MAX_DIRECTORY {
            return Err("ZIP directory too large".into());
        }
        if count == u16::MAX || bytes == u32::MAX || offset == u32::MAX {
            // A signature in a comment is not a ZIP64 end record. Resolve
            // the locator, even when the actual record is outside the tail.
            let loc = at.checked_sub(LOCATOR).ok_or("missing ZIP64 locator")?;
            if &tail[loc..loc + 4] != b"PK\x06\x07" { return Err("missing ZIP64 locator".into()); }
            let pos = u64::from_le_bytes(tail[loc + 8..loc + 16].try_into()?);
            let span = (start + loc as u64).checked_sub(pos).ok_or("bad ZIP64 offset")?;
            if span < 56 { return Err("short ZIP64 end record".into()); }
            let mut wide = [0; 56];
            input.seek(SeekFrom::Start(pos))?;
            input.read_exact(&mut wide)?;
            if &wide[..4] != b"PK\x06\x06" || u64::from_le_bytes(wide[4..12].try_into()?) != span - 12
                || wide[24..32] != wide[32..40] || u64::from_le_bytes(wide[32..40].try_into()?) > limit as u64
                || u64::from_le_bytes(wide[40..48].try_into()?) > MAX_DIRECTORY {
                return Err("invalid or excessive ZIP64 directory".into());
            }
        }
    }
    if !found { return Err("missing ZIP directory".into()); }
    input.rewind()?;
    Ok(())
}

pub(super) fn bounded_archive<R: Read + Seek>(mut input: R, limit: usize) -> Result<ZipArchive<R>, Box<dyn Error>> {
    check_directory(&mut input, limit)?;
    let zip = ZipArchive::new(input)?;
    if zip.len() > limit { return Err("too many ZIP members".into()); }
    Ok(zip)
}

pub(super) fn archive<R: Read + Seek>(input: R) -> Result<ZipArchive<R>, Box<dyn Error>> {
    bounded_archive(input, 16384)
}

pub(super) fn member<R: Read + Seek>(zip: &mut ZipArchive<R>, name: &str, limit: usize) -> Result<Vec<u8>, Box<dyn Error>> {
    let mut file = zip.by_name(name)?;
    if !file.is_file() || file.encrypted() || file.size() > limit as u64 ||
        !matches!(file.compression(), CompressionMethod::Stored | CompressionMethod::Deflated) {
        return Err("unsupported or oversized EPUB member".into());
    }
    let expected = file.size() as usize;
    let mut bytes = Vec::with_capacity(expected);
    (&mut file).take(limit as u64 + 1).read_to_end(&mut bytes)?;
    if bytes.len() != expected { return Err("inconsistent EPUB member length".into()); }
    Ok(bytes)
}

pub(super) fn text_member<R: Read + Seek>(zip: &mut ZipArchive<R>, name: &str, limit: usize) -> Result<String, Box<dyn Error>> {
    let bytes = member(zip, name, limit)?;
    let text = if let Some((codec, bom)) = encoding_rs::Encoding::for_bom(&bytes) {
        codec.decode_without_bom_handling_and_without_replacement(&bytes[bom..])
            .ok_or("invalid EPUB encoding")?.into_owned()
    } else {
        String::from_utf8(bytes)?
    };
    if text.len() > limit || text.contains('\0') { return Err("invalid or oversized EPUB text".into()); }
    Ok(text)
}

pub(super) fn children<'a>(node: Element<'a>) -> impl Iterator<Item = Element<'a>> {
    node.children().into_iter().filter_map(ChildOfElement::element)
}

pub(super) fn child<'a>(node: Element<'a>, local: &str) -> Option<Element<'a>> {
    children(node).find(|element| element.name().local_part() == local)
}

pub(super) fn xml_root<'a>(package: &'a sxd_document::Package, local: &str) -> Result<Element<'a>, Box<dyn Error>> {
    package.as_document().root().children().into_iter().filter_map(|node| node.element())
        .find(|node| node.name().local_part() == local).ok_or_else(|| "invalid EPUB XML root".into())
}

fn xml_text(node: Element<'_>) -> String {
    node.children().into_iter().filter_map(ChildOfElement::text).map(|text| text.text()).collect()
}

fn caption(text: &str, limit: usize) -> String {
    let title = text.split_whitespace().collect::<Vec<_>>().join(" ");
    title[..title.floor_char_boundary(limit)].to_owned()
}

// Resolve publication-relative links against the container root without using the host filesystem.
pub(super) fn reference(base: &str, href: &str) -> Option<(String, String)> {
    let href = href.trim();
    let (raw_path, raw_fragment) = href.split_once('#').unwrap_or((href, ""));
    if href.is_empty() || raw_path.contains('?') { return None; }
    let path = urlencoding::decode(raw_path).ok()?;
    let fragment = urlencoding::decode(raw_fragment).ok()?;
    if path.starts_with('/') || path.split('/').next().is_some_and(|part| part.contains(':')) ||
        path.contains('\\') || path.chars().any(char::is_control) ||
        fragment.chars().any(char::is_control) { return None; }
    if path.is_empty() { return (!base.is_empty()).then(|| (base.to_owned(), fragment.into_owned())); }
    let mut parts = Vec::new();
    if let Some((parent, _)) = base.rsplit_once('/') { parts.extend(parent.split('/')); }
    for part in path.split('/') {
        match part {
            "" | "." => (),
            ".." => { parts.pop()?; }
            part => parts.push(part),
        }
    }
    let path = parts.join("/");
    (!path.is_empty() && path.len() <= 512).then(|| (path, fragment.into_owned()))
}

fn navigation_link(find: &mut impl FnMut(&str) -> Option<usize>, base: &str, href: &str, title: String, depth: usize)
    -> Option<Navigation>
{
    if title.is_empty() { return None; }
    let (path, fragment) = reference(base, href)?;
    Some(Navigation { index: find(&path)?, title, fragment, depth: depth.min(6),
        numbered_heading: false, headings: Vec::new() })
}

fn navigation_caption(anchor: ElementRef<'_>) -> String {
    let title = caption(&anchor.text().collect::<String>(), 180);
    if !title.is_empty() { return title; }
    let alternative = anchor.descendent_elements().filter(|element| element.value().name() == "img")
        .filter_map(|image| image.attr("alt")).collect::<Vec<_>>().join(" ");
    for label in [anchor.attr("aria-label").unwrap_or(""), &alternative, anchor.attr("title").unwrap_or("")] {
        let title = caption(label, 180);
        if !title.is_empty() { return title; }
    }
    String::new()
}

fn from_nav(text: &str, base: &str, find: &mut impl FnMut(&str) -> Option<usize>) -> Vec<Navigation> {
    let html = Html::parse_document(text);
    let nav = Selector::parse("nav").expect("constant selector");
    let link = Selector::parse("a[href]").expect("constant selector");
    let mut entries = Vec::new();
    if let Some(toc) = html.select(&nav).find(|element| element.attr("epub:type").unwrap_or("")
        .split_ascii_whitespace().any(|value| value == "toc") || element.attr("role") == Some("doc-toc")) {
        let depth = |element: ElementRef<'_>| element.ancestors().filter_map(ElementRef::wrap)
            .take_while(|parent| *parent != toc).filter(|parent| parent.value().name() == "ol")
            .count().saturating_sub(1);
        let mut seen_headings = HashSet::new();
        for anchor in toc.select(&link) {
            if entries.len() >= MAX_CHAPTERS { break; }
            let title = navigation_caption(anchor);
            let Some(mut entry) = navigation_link(find, base, anchor.attr("href").unwrap_or_default(), title,
                                                  depth(anchor)) else { continue; };
            // Attach each group heading to its first linked descendant in the supported reading order.
            for item in anchor.ancestors().filter_map(ElementRef::wrap).take_while(|parent| *parent != toc)
                .filter(|parent| parent.value().name() == "li") {
                if let Some(heading) = item.child_elements().next().filter(|child| child.value().name() == "span") {
                    if seen_headings.insert(heading.id()) {
                        let title = caption(&heading.text().collect::<String>(), 180);
                        if !title.is_empty() { entry.headings.push(NavigationHeading { title, depth: depth(heading).min(6) }); }
                    }
                }
            }
            entry.headings.reverse();
            entries.push(entry);
        }
    }
    entries
}

fn without_ncx_public_doctype(text: &str) -> Cow<'_, str> {
    // The shared XML parser handles SYSTEM declarations but not the EPUB 2 PUBLIC declaration.
    // An NCX catalogue never needs to load the external DTD.
    if let Some(start) = text.find("<!DOCTYPE ncx") {
        if let Some(end) = text[start..].find('>').map(|end| start + end) {
            let declaration = &text[start..end];
            if declaration.split_ascii_whitespace().nth(2) == Some("PUBLIC") &&
                !declaration.contains('[') {
                return Cow::Owned(format!("{}{}", &text[..start], &text[end + 1..]));
            }
        }
    }
    Cow::Borrowed(text)
}

fn from_ncx(text: &str, base: &str, find: &mut impl FnMut(&str) -> Option<usize>) -> Result<Vec<Navigation>, Box<dyn Error>> {
    let text = without_ncx_public_doctype(text);
    let xml = parser::parse(&text)?;
    let map = child(xml_root(&xml, "ncx")?, "navMap").ok_or("missing NCX map")?;
    let mut stack: Vec<_> = children(map).collect::<Vec<_>>().into_iter().rev().map(|node| (node, 0)).collect();
    let mut entries = Vec::new();
    while let Some((node, depth)) = stack.pop() {
        if entries.len() >= MAX_CHAPTERS { break; }
        if node.name().local_part() != "navPoint" { continue; }
        let title = child(node, "navLabel").and_then(|label| child(label, "text"))
            .map(|text| caption(&xml_text(text), 180)).unwrap_or_default();
        if let Some(href) = child(node, "content").and_then(|content| content.attribute_value("src")) {
            if let Some(entry) = navigation_link(find, base, href, title, depth) { entries.push(entry); }
        }
        stack.extend(children(node).collect::<Vec<_>>().into_iter().rev().map(|node| (node, depth + 1)));
    }
    Ok(entries)
}

fn complete_navigation<R: Read + Seek>(book: &mut Publication, zip: &mut ZipArchive<R>) {
    // Some exports include only a title page or license in the authored directory.
    if book.navigation.len() > 1 && book.navigation.iter().any(|point| point.index < book.chapters.len()) {
        return;
    }
    let authored_entry = !book.navigation.is_empty();

    let headings = Selector::parse("p[id], h1[id], h2[id], h3[id], h4[id], h5[id], h6[id]")
        .expect("constant selector");
    let mut remaining = MAX_NAVIGATION_SCAN;
    for (index, chapter) in book.chapters.iter().enumerate() {
        let Ok(file) = zip.by_name(&chapter.path) else { continue; };
        let size = file.size();
        drop(file);
        if size > remaining as u64 || book.navigation.len() == MAX_CHAPTERS { break; }
        remaining -= size as usize;
        let Ok(text) = text_member(zip, &chapter.path, MAX_MARKUP) else { continue; };
        let document = Html::parse_document(&text);
        let mut seen = HashSet::new();
        for entry in document.select(&headings) {
            if book.navigation.len() == MAX_CHAPTERS { break; }
            let fragment = entry.attr("id").unwrap_or_default();
            if fragment.is_empty() || fragment.chars().any(char::is_control) {
                continue;
            }
            let text = entry.text().collect::<String>();
            let title = text.lines().rev().filter_map(local_books::chapter_heading).find(|title| {
                title.starts_with('第') && !title.chars().any(char::is_control) &&
                    (entry.value().name() != "p" || title.contains(['：', ':']))
            });
            if let Some(title) = title.filter(|_| seen.insert(fragment)) {
                if authored_entry && book.navigation[0].index == index && book.navigation[0].fragment == fragment {
                    book.navigation[0].numbered_heading = true;
                } else {
                    book.navigation.push(Navigation { index, title: title.into(), fragment: fragment.into(),
                        depth: 0, numbered_heading: true, headings: Vec::new() });
                }
            }
        }
    }
    if book.navigation.is_empty() { return; }
    let covered: HashSet<_> = book.navigation.iter().map(|point| point.index).collect();
    for (index, chapter) in book.chapters.iter().enumerate() {
        if book.navigation.len() == MAX_CHAPTERS { break; }
        if !covered.contains(&index) {
            book.navigation.push(Navigation { index, title: chapter.title.clone(), fragment: String::new(),
                depth: 0, numbered_heading: false, headings: Vec::new() });
        }
    }
    book.navigation.sort_by_key(|point| point.index);
}

fn chapter_openings<R: Read + Seek>(book: &Publication, zip: &mut ZipArchive<R>)
    -> BTreeMap<usize, ChapterOpening>
{
    let body = Selector::parse("body").expect("constant selector");
    let headings = Selector::parse("h1, h2").expect("constant selector");
    let prose_blocks = Selector::parse("h1, h2, h3, h4, h5, h6, p").expect("constant selector");
    let normalized_heading = |element: ElementRef<'_>| {
        element.text().collect::<String>().split_whitespace().collect::<Vec<_>>().join(" ")
    };
    let nonspace = |text: &str| text.chars().filter(|ch| !ch.is_whitespace()).collect::<String>();
    // Joining title-only pages to prose is optional. Bound the combined
    // parsing work independently of the number of navigation points.
    let mut remaining = 2 * MAX_NAVIGATION_SCAN;
    let mut openings = BTreeMap::new();
    for point in &book.navigation {
        if remaining < MAX_OPENING_MARKUP { break; }
        let Some(numbered) = local_books::chapter_heading(&point.title).filter(|title| title.starts_with('第'))
            else { continue; };
        let Some(next) = book.chapters.get(point.index + 1) else { continue; };
        let chapter = &book.chapters[point.index];
        if openings.contains_key(&(point.index + 1)) || chapter.orientation != next.orientation { continue; }
        let Ok(markup) = text_member(zip, &chapter.path, MAX_OPENING_MARKUP) else { continue; };
        remaining -= markup.len();
        let document = Html::parse_document(&markup);
        let Some(container) = document.select(&body).next() else { continue; };
        if container.descendent_elements().any(|element| !matches!(element.value().name(),
            "body" | "div" | "section" | "header" | "h1" | "h2" | "span" | "br" | "b" | "strong" | "i" | "em" | "u")) {
            continue;
        }
        let mut titles = container.select(&headings).map(normalized_heading);
        let (Some(number), Some(title), None) = (titles.next(), titles.next(), titles.next()) else { continue; };
        let mut units = number.match_indices(|ch: char| "章节節回卷集部篇话話".contains(ch));
        let label_only = units.next().is_some_and(|(offset, unit)| offset + unit.len() == number.len());
        if !label_only || !number.starts_with('第') || local_books::chapter_heading(&number).is_none() ||
            number.len() >= 64 || title.is_empty() || title.len() >= 256 ||
            number.chars().chain(title.chars()).any(char::is_control) { continue; }
        let combined = format!("{number}{title}");
        if nonspace(numbered) != nonspace(&combined) ||
            nonspace(&container.text().collect::<String>()) != nonspace(&combined) { continue; }

        // The next member must begin with a subsection or prose, and contain prose.
        if remaining < MAX_OPENING_MARKUP { break; }
        let mut prefix = Vec::new();
        let Ok(member) = zip.by_name(&next.path) else { continue; };
        if member.take(MAX_OPENING_MARKUP as u64).read_to_end(&mut prefix).is_err() { continue; }
        remaining -= prefix.len();
        let following = Html::parse_document(&String::from_utf8_lossy(&prefix));
        let mut blocks = following.select(&prose_blocks).filter(|node| node.text().any(|text| !text.trim().is_empty()));
        let Some(first) = blocks.next() else { continue; };
        if matches!(first.value().name(), "h1" | "h2") ||
            !std::iter::once(first).chain(blocks).any(|node| node.value().name() == "p" &&
                node.text().map(str::len).sum::<usize>() >= 32) { continue; }
        openings.insert(point.index + 1, ChapterOpening { number, title });
    }
    openings
}

fn package_path<R: Read + Seek>(zip: &mut ZipArchive<R>) -> Result<String, Box<dyn Error>> {
    let container = text_member(zip, "META-INF/container.xml", MAX_MARKUP)?;
    let xml = parser::parse(&container)?;
    let rootfiles = child(xml_root(&xml, "container")?, "rootfiles").ok_or("missing EPUB rootfiles")?;
    let path = children(rootfiles).filter(|node| node.name().local_part() == "rootfile")
        .find_map(|node| node.attribute_value("full-path").and_then(|href| reference("", href)).map(|part| part.0))
        .ok_or("missing EPUB package location")?;
    Ok(path)
}

pub(super) fn description(path: &Path) -> Result<Option<String>, Box<dyn Error>> {
    let file = File::open(path)?;
    if file.metadata()?.len() > MAX_EPUB { return Err("oversized EPUB".into()); }
    let mut zip = archive(BufReader::new(file))?;
    let opf_path = package_path(&mut zip)?;
    let package_text = text_member(&mut zip, &opf_path, MAX_MARKUP)?;
    let package = parser::parse(&package_text)?;
    let metadata = child(xml_root(&package, "package")?, "metadata").ok_or("missing EPUB metadata")?;
    let description = children(metadata)
        .filter(|node| node.name().namespace_uri() == Some("http://purl.org/dc/elements/1.1/") &&
            node.name().local_part() == "description")
        .map(xml_text).find(|value| !value.trim().is_empty());
    Ok(description)
}

pub(super) enum Inspected {
    Flow(Publication),
    Fixed(Publication, fixed_epub::Index, Option<fixed_epub::Page>),
}

pub(super) fn inspect(file: &mut File, fallback_title: &str) -> Result<Inspected, Box<dyn Error>> {
    inspect_archive(archive(BufReader::new(file))?, fallback_title, None)
}

fn comic_page_image(markup: &str, path: &str) -> Option<String> {
    let doc = Html::parse_document(markup);
    let body = doc.select(&Selector::parse("body").expect("constant selector")).next()?;
    if body.text().any(|text| !text.trim().is_empty()) { return None; }
    let mut image = None;
    for node in body.descendent_elements().skip(1) {
        match node.value().name() {
            "img" if image.is_none() => {
                if node.attr("usemap").is_some_and(|name| name.contains('#')) { return None; }
                let (target, fragment) = reference(path, node.attr("src")?)?;
                if !fragment.is_empty() { return None; }
                image = Some(target);
            }
            "a" if node.attr("href").is_some_and(|href| !href.trim().is_empty()) => return None,
            "div" | "p" | "center" | "span" | "a" | "br" => {}
            _ => return None,
        }
    }
    image
}

pub(super) fn inspect_import(file: &mut File, stage: &Path, title: &str) -> Result<Inspected, Box<dyn Error>> {
    inspect_archive(archive(BufReader::new(file))?, title, Some(stage))
}

fn inspect_archive<R: Read + Seek>(mut zip: ZipArchive<R>, fallback_title: &str, stage: Option<&Path>)
    -> Result<Inspected, Box<dyn Error>>
{
    // Some EPUB 2 exporters wrote the media type with a trailing line ending.
    if !matches!(member(&mut zip, "mimetype", 22)?.as_slice(),
        b"application/epub+zip" | b"application/epub+zip\n" | b"application/epub+zip\r\n") {
        return Err("missing EPUB media type".into());
    }
    if zip.index_for_name("META-INF/encryption.xml").is_some() {
        let encryption = text_member(&mut zip, "META-INF/encryption.xml", MAX_MARKUP)?;
        let xml = parser::parse(&encryption)?;
        let mut nodes = vec![xml_root(&xml, "encryption")?];
        while let Some(node) = nodes.pop() {
            if node.name().local_part() == "EncryptionMethod" && !matches!(node.attribute_value("Algorithm"),
                Some("http://www.idpf.org/2008/embedding" | "http://ns.adobe.com/pdf/enc#RC")) {
                return Err("encrypted EPUB publications are unsupported".into());
            }
            nodes.extend(children(node));
        }
    }
    let opf_path = package_path(&mut zip)?;
    let package_text = text_member(&mut zip, &opf_path, MAX_MARKUP)?;
    let package = parser::parse(&package_text)?;
    let root = xml_root(&package, "package")?;
    let metadata = child(root, "metadata").ok_or("missing EPUB metadata")?;
    let rendition = |property| children(metadata).find(|node| node.name().local_part() == "meta" &&
        node.attribute_value("property") == Some(property)).map(xml_text);
    // libmobi emits EPUB 2 metadata from the Kindle fixed-layout EXTH records.
    let legacy = |name| children(metadata).find(|node| node.name().local_part() == "meta" &&
        node.attribute_value("name") == Some(name)).and_then(|node| node.attribute_value("content"));
    let legacy_fixed = legacy("fixed-layout") == Some("true");
    let declared_comic = legacy("book-type") == Some("comic");
    let global_fixed = rendition("rendition:layout")
        .map_or(legacy_fixed, |layout| layout.trim() == "pre-paginated");
    let title = child(metadata, "title").map(|node| caption(&xml_text(node), 255))
        .filter(|title| !title.is_empty()).unwrap_or_else(|| fallback_title.to_owned());
    let author = caption(&children(metadata).filter(|node| node.name().local_part() == "creator")
        .map(xml_text).collect::<Vec<_>>().join(" · "), 255);
    let old_cover = children(metadata).find(|node| node.attribute_value("name") == Some("cover"))
        .and_then(|node| node.attribute_value("content"));
    let manifest = child(root, "manifest").ok_or("missing EPUB manifest")?;
    let mut resources = Vec::new();
    let mut reading = ReadingResources::default();
    for node in children(manifest).filter(|node| node.name().local_part() == "item") {
        let (Some(href), Some(media_type)) =
            (node.attribute_value("href"), node.attribute_value("media-type")) else { continue };
        if let Some((path, _)) = reference(&opf_path, href) {
            // Some publishers omit IDs for secondary resources. A CSS or
            // note link still resolves by href, just as it does on old books.
            let Some(id) = node.attribute_value("id") else {
                reading.insert(path, media_type);
                continue;
            };
            resources.push((id, ManifestItem { path, media_type: media_type.to_owned(),
                properties: node.attribute_value("properties").unwrap_or("").to_owned() }));
        }
    }
    let by_id: HashMap<_, _> = resources.iter().map(|(id, item)| (*id, item)).collect();
    if by_id.len() != resources.len() { return Err("duplicate EPUB manifest ID".into()); }
    let comic_rasters: HashSet<_> = if declared_comic {
        resources.iter().filter(|(_, item)| matches!(fixed_epub::Media::from_type(&item.media_type), Some(fixed_epub::Media::Image)))
            .map(|(_, item)| item.path.as_str()).collect()
    } else { HashSet::new() };
    let has_property = |item: &ManifestItem, key: &str| item.properties.split_ascii_whitespace().any(|value| value == key);
    let spine = child(root, "spine").ok_or("missing EPUB reading order")?;
    if let Some(directory) = stage {
        if sections::prepare(&mut zip, directory, &opf_path, manifest, spine, global_fixed, &by_id)? {
            return inspect(&mut File::open(directory.join("book.epub"))?, fallback_title);
        }
    }
    let spread = rendition("rendition:spread").as_deref()
        .and_then(|value| fixed_epub::Spread::from_value(value.trim())).unwrap_or(fixed_epub::Spread::Auto);
    let orientation = rendition("rendition:orientation").as_deref()
        .or_else(|| legacy_fixed.then(|| legacy("orientation-lock")).flatten())
        .and_then(|value| fixed_epub::Orientation::from_value(value.trim())).unwrap_or(fixed_epub::Orientation::Auto);
    let read_spine = |zip: &mut ZipArchive<R>, item: &ManifestItem, properties: &str, index: usize|
        -> Result<(Chapter, Option<fixed_epub::Page>), Box<dyn Error>> {
        let fixed_page = properties.split_ascii_whitespace().find_map(|value| match value {
            "rendition:layout-pre-paginated" => Some(true), "rendition:layout-reflowable" => Some(false), _ => None,
        }).unwrap_or(global_fixed);
        let media = fixed_epub::Media::from_type(&item.media_type);
        let member_limit = match (fixed_page, media) {
            (true, Some(fixed_epub::Media::Image)) => MAX_RASTER,
            (true, _) => MAX_FIXED_MARKUP,
            _ => MAX_MARKUP,
        };
        let file = zip.by_name_raw(item.path.as_bytes())?;
        if (if fixed_page { media.is_none() } else { item.media_type != "application/xhtml+xml" }) ||
            !file.is_file() || file.encrypted() ||
            !matches!(file.compression(), CompressionMethod::Stored | CompressionMethod::Deflated) ||
            file.size() > member_limit as u64 {
            return Err("encrypted, oversized or unsupported EPUB spine member".into());
        }
        let size = file.size() as usize;
        let reading_bytes = if fixed_page { 0 } else { size };
        drop(file);
        let page_orientation = orientation.for_spine(properties);
        let page = if fixed_page {
            let media = media.ok_or("unsupported fixed EPUB media type")?;
            // Kindle comic wrappers sometimes position a full-page image on a canvas
            // larger than the declared viewport. Fit that raster directly.
            // Only parse small, simple comic wrappers into a DOM. Larger pages
            // retain all positioning and hit regions in the fixed renderer.
            let image = if size <= MAX_MARKUP && !comic_rasters.is_empty() && matches!(media, fixed_epub::Media::Html) {
                comic_page_image(&text_member(zip, &item.path, MAX_MARKUP)?, &item.path)
                    .filter(|path| comic_rasters.contains(path.as_str()))
            } else { None };
            let (path, media) = image.as_deref().map_or((item.path.as_str(), media),
                                                       |path| (path, fixed_epub::Media::Image));
            Some(fixed_epub::Page::read(zip, path, media,
                                        properties, spread, page_orientation)?)
        } else { None };
        let unit = if fixed_page { "页" } else { "节" };
        Ok((Chapter { path: item.path.clone(), title: format!("第 {} {unit}", index + 1),
                      orientation: page_orientation.code(), reading_bytes }, page))
    };
    let mut fixed = Vec::new();
    let mut chapters = Vec::new();
    let mut candidates = HashMap::new();
    let mut supplemental_order = Vec::new();
    for node in children(spine).filter(|node| node.name().local_part() == "itemref") {
        let properties = node.attribute_value("properties").unwrap_or("");
        let item = node.attribute_value("idref").and_then(|id| by_id.get(id)).copied();
        if node.attribute_value("linear") == Some("no") {
            if let Some(item) = item {
                if let std::collections::hash_map::Entry::Vacant(slot) = candidates.entry(item.path.as_str()) {
                    slot.insert((item, properties, chapters.len()));
                    supplemental_order.push(item.path.as_str());
                }
            }
            continue;
        }
        if chapters.len() == MAX_CHAPTERS { return Err("too many EPUB spine members".into()); }
        let (chapter, page) = read_spine(&mut zip, item.ok_or("missing EPUB spine member")?, properties, chapters.len())?;
        fixed.push(page);
        chapters.push(chapter);
    }
    if chapters.is_empty() { return Err("empty EPUB reading order".into()); }
    let mut indices = HashMap::new();
    for (index, chapter) in chapters.iter().enumerate() { indices.entry(chapter.path.as_str()).or_insert(index); }
    let mut supplemental = Vec::new();
    let mut read_navigation = |zip: &mut ZipArchive<R>, nav: &ManifestItem, ncx: bool|
        -> Result<Vec<Navigation>, Box<dyn Error>> {
        let text = text_member(zip, &nav.path, MAX_MARKUP)?;
        let mut find = |path: &str| {
            if let Some(index) = indices.get(path) { return Some(*index); }
            let index = chapters.len() + supplemental.len();
            if index >= MAX_CHAPTERS { return None; }
            let (item, properties, before) = candidates.remove(path)?;
            let (chapter, page) = read_spine(zip, item, properties, index).ok()?;
            indices.insert(&item.path, index);
            supplemental.push(SupplementalChapter { chapter, before, page });
            Some(index)
        };
        if ncx { from_ncx(&text, &nav.path, &mut find) }
        else { Ok(from_nav(&text, &nav.path, &mut find)) }
    };
    let mut navigation = Vec::new();
    if let Some((_, nav)) = resources.iter().find(|(_, item)| has_property(item, "nav")) {
        navigation = read_navigation(&mut zip, nav, false)?;
    }
    if navigation.is_empty() {
        if let Some(ncx) = spine.attribute_value("toc").and_then(|id| by_id.get(id)) {
            navigation = read_navigation(&mut zip, ncx, true)?;
        }
    }
    // Preserve the addresses already assigned to published directory entries.
    // The remaining supplemental documents are addressable from the body.
    for path in supplemental_order {
        let index = chapters.len() + supplemental.len();
        if index >= MAX_CHAPTERS { break; }
        if indices.contains_key(path) { continue; }
        let Some((item, properties, before)) = candidates.remove(path) else { continue; };
        if let Ok((chapter, page)) = read_spine(&mut zip, item, properties, index) {
            supplemental.push(SupplementalChapter { chapter, before, page });
        }
    }
    let mut named = HashSet::new();
    for point in &navigation {
        if named.insert(point.index) {
            let chapter = if point.index < chapters.len() { &mut chapters[point.index] }
                else { &mut supplemental[point.index - chapters.len()].chapter };
            chapter.title.clone_from(&point.title);
        }
    }
    let images = resources.iter().filter_map(|(_, item)| match item.media_type.as_str() {
        "image/jpeg" => Some((item.path.clone(), "jpg".to_owned())),
        "image/png" => Some((item.path.clone(), "png".to_owned())),
        "image/gif" => Some((item.path.clone(), "gif".to_owned())),
        _ => None,
    }).collect::<HashMap<_, _>>();
    let cover = resources.iter().find(|(id, item)| (has_property(item, "cover-image") || Some(*id) == old_cover)
        && matches!(item.media_type.as_str(), "image/jpeg" | "image/png")).map(|(_, item)| item.path.clone());
    let rtl = spine.attribute_value("page-progression-direction")
        .or_else(|| legacy_fixed.then(|| legacy("page-progression-direction")).flatten()) == Some("rtl");
    let mut book = Publication { title, author, chapters, supplemental, navigation, navigation_version: NAVIGATION_VERSION,
        reflow_openings: BTreeMap::new(), stylesheet: import_stylesheet(), reading_resources: None, images, cover, rtl };
    if fixed.iter().any(Option::is_some) {
        let cover = resources.iter().find(|(id, item)| has_property(item, "cover-image") || Some(*id) == old_cover)
            .and_then(|(_, item)| match fixed_epub::Media::from_type(&item.media_type) {
                Some(media @ (fixed_epub::Media::Image | fixed_epub::Media::Svg)) =>
                    Some(fixed_epub::Page::cover(&item.path, media)),
                _ => None,
            });
        let index = fixed_epub::Index { rtl, pages: fixed, linked_wrappers: true,
            comic: Some(declared_comic) };
        return Ok(Inspected::Fixed(book, index, cover));
    }
    complete_navigation(&mut book, &mut zip);
    book.reflow_openings = chapter_openings(&book, &mut zip);
    for (_, item) in resources {
        reading.insert(item.path, &item.media_type);
    }
    book.reading_resources = Some(reading);
    Ok(Inspected::Flow(book))
}

pub(super) fn load(directory: &Path) -> Result<Publication, Box<dyn Error>> {
    load_index(&directory.join("epub.json"))
}

pub(super) fn load_index(path: &Path) -> Result<Publication, Box<dyn Error>> {
    let file = File::open(path)?;
    let mut bytes = Vec::new();
    file.take(super::MAX_RESPONSE as u64 + 1).read_to_end(&mut bytes)?;
    if bytes.len() > super::MAX_RESPONSE { return Err("EPUB index is too large".into()); }
    Ok(serde_json::from_slice(&bytes)?)
}

pub(super) fn load_toc(directory: &Path, url: &str) -> Result<Value, Box<dyn Error>> {
    let mut book = load(directory)?;
    refresh_navigation(&mut book, directory, url, false)?;
    if book.chapters.iter().any(|chapter| chapter.reading_bytes == 0) {
        // Older indexes lack sizes. Reading just the archive directory avoids laying out anything.
        if let Ok(mut zip) = open_archive(directory) {
            for chapter in &mut book.chapters {
                if let Ok(member) = zip.by_name_raw(chapter.path.as_bytes()) {
                    chapter.reading_bytes = member.size().min(MAX_MARKUP as u64) as usize;
                }
            }
        }
    }
    Ok(toc(&book, url))
}

pub(super) fn refresh_navigation(book: &mut Publication, directory: &Path, url: &str, fixed: bool)
    -> Result<(), Box<dyn Error>>
{
    if book.navigation_version < NAVIGATION_VERSION {
        let updated = File::open(directory.join("book.epub")).ok()
            .and_then(|file| archive(BufReader::new(file)).ok())
            .and_then(|zip| match inspect_archive(zip, &book.title, None).ok()? {
                Inspected::Flow(book) if !fixed => Some(book),
                Inspected::Fixed(book, ..) if fixed => Some(book),
                _ => None,
            });
        if let Some(updated) = updated.filter(|updated| {
            updated.chapters.iter().map(|chapter| &chapter.path).eq(book.chapters.iter().map(|chapter| &chapter.path))
        }) {
            let original = std::mem::replace(&mut book.navigation, updated.navigation);
            let original_openings = std::mem::replace(&mut book.reflow_openings, updated.reflow_openings);
            let original_supplemental = std::mem::replace(&mut book.supplemental, updated.supplemental);
            let original_rtl = std::mem::replace(&mut book.rtl, updated.rtl);
            if super::fits_response(&toc(book, url))? && serde_json::to_vec(book)?.len() <= super::MAX_RESPONSE {
                book.navigation_version = updated.navigation_version;
                let filename = if fixed { FIXED_INDEX } else { "epub.json" };
                if let Err(error) = sync::save(&directory.join(filename), book) {
                    eprintln!("could not save recovered EPUB navigation: {error}");
                }
                return Ok(());
            }
            book.navigation = original;
            book.reflow_openings = original_openings;
            book.supplemental = original_supplemental;
            book.rtl = original_rtl;
        }
    }
    Ok(())
}

pub(super) fn toc(book: &Publication, url: &str) -> Value {
    let mut chapters = Vec::with_capacity(book.chapters.len());
    let mut reading_indices = Vec::with_capacity(book.chapters.len());
    for (i, chapter) in book.chapters.iter().enumerate() {
        reading_indices.push(chapters.len());
        if book.reflow_openings.contains_key(&(i + 1)) && i + 1 < book.chapters.len() { continue; }
        let mut item = json!({"name": chapter.title, "url": format!("{url}/{i}")});
        if i > 0 && book.reflow_openings.contains_key(&i) {
            item["openingUrl"] = json!(format!("{url}/{}", i - 1));
        }
        if chapter.orientation != 0 { item["orientation"] = json!(chapter.orientation); }
        if chapter.reading_bytes != 0 { item["readingBytes"] = json!(chapter.reading_bytes); }
        chapters.push(item);
    }
    let linear_count = chapters.len();
    let mut has_fixed_supplement = false;
    for (offset, supplement) in book.supplemental.iter().enumerate() {
        let index = book.chapters.len() + offset;
        let before = if supplement.before < book.chapters.len() { reading_indices[supplement.before] }
            else { linear_count };
        reading_indices.push(chapters.len());
        let mut item = json!({"name": supplement.chapter.title, "url": format!("{url}/{index}"),
                              "linearBefore": before});
        if supplement.chapter.orientation != 0 { item["orientation"] = json!(supplement.chapter.orientation); }
        if let Some(page) = &supplement.page {
            has_fixed_supplement = true;
            item["fixedPage"] = json!(true);
            item["fixedOrientation"] = json!(page.orientation.code());
        }
        chapters.push(item);
    }
    // A recovered directory includes fallback sections and the publisher's cover or license links.
    let numbered = book.navigation.iter().any(|point| point.index < book.chapters.len() && point.numbered_heading);
    let mut chapter_number = 0;
    let mut navigation = Vec::with_capacity(book.navigation.len());
    let mut heading_budget = MAX_CHAPTERS.saturating_sub(book.navigation.len());
    for point in &book.navigation {
        let Some(&chapter) = reading_indices.get(point.index) else { continue; };
        for heading in point.headings.iter().take(heading_budget) {
            navigation.push(json!({"name": heading.title, "chapter": null, "fragment": "",
                                   "depth": heading.depth, "chapterNumber": 0}));
            heading_budget -= 1;
        }
        let number = if point.index < book.chapters.len() && (!numbered || point.numbered_heading) {
            chapter_number += 1;
            chapter_number
        } else { 0 };
        let merged = book.reflow_openings.contains_key(&(point.index + 1)) && point.index + 1 < book.chapters.len();
        let fragment = if merged { "" } else { point.fragment.as_str() };
        navigation.push(json!({"name": point.title, "chapter": chapter, "fragment": fragment,
                              "depth": point.depth, "chapterNumber": number}));
    }
    let mut result = json!({"chapters": chapters, "navigation": navigation});
    if !book.supplemental.is_empty() { result["linearChapterCount"] = json!(linear_count); }
    if has_fixed_supplement {
        result["fixedEpub"] = json!(true);
        result["fixedRtl"] = json!(book.rtl);
    }
    result
}

struct Raster {
    bytes: usize,
    width: usize,
    height: usize,
}

fn raster_info<R: Read + Seek>(zip: &mut ZipArchive<R>, path: &str) -> Result<Raster, Box<dyn Error>> {
    let mut file = zip.by_name(path)?;
    if !file.is_file() || file.encrypted() || file.size() > MAX_RASTER as u64 ||
        !matches!(file.compression(), CompressionMethod::Stored | CompressionMethod::Deflated) {
        return Err("unsupported EPUB raster".into());
    }
    let bytes = file.size() as usize;
    // Most headers fit in the first read. JPEG metadata may precede the dimensions.
    let mut prefix = Vec::new();
    for limit in [8192, 128 * 1024, MAX_IMAGE] {
        let at = prefix.len();
        prefix.resize(bytes.min(limit), 0);
        file.read_exact(&mut prefix[at..])?;
        if let Some((width, height)) = covers::image_dimensions(&prefix) {
            if width >= 2 && height >= 2 && width <= 65535 && height <= 65535 {
                return Ok(Raster { bytes, width, height });
            }
            break;
        }
        if prefix.len() == bytes { break; }
    }
    Err("invalid EPUB raster header".into())
}

fn cache_image<R: Read + Seek>(zip: &mut ZipArchive<R>, directory: &Path, path: &str, image: &Raster,
                               budget: usize, base: &Path, extension: &str, cover: bool)
    -> Result<PathBuf, Box<dyn Error>>
{
    let pixels = image.width * image.height;
    let scaled = image.bytes > MAX_IMAGE || pixels > budget;
    let (target, width, height) = if scaled {
        let ratio = ((budget.min(1986 * 2648) as f64 / pixels as f64).sqrt())
            .min(4096. / image.width.max(image.height) as f64).min(1.);
        let width = ((image.width as f64 * ratio) as usize).max(1);
        let height = ((image.height as f64 * ratio) as usize).max(1);
        let target = if cover { base.with_extension("png") }
                     else { base.with_extension(format!("{width}x{height}.png")) };
        (target, width, height)
    } else { (base.with_extension(extension), image.width, image.height) };
    if target.is_file() { return Ok(target); }
    let bytes = if scaled {
        let png = super::fixed_pages::epub_image(directory, path, width, height)?;
        if !covers::image_dimensions(&png).is_some_and(|(w, h)| w <= width && h <= height) {
            return Err("invalid scaled EPUB image".into());
        }
        png
    } else {
        let bytes = member(zip, path, MAX_IMAGE)?;
        if !covers::decodes_at_limit(&bytes, budget) { return Err("unsupported EPUB image".into()); }
        bytes
    };
    let parent = target.parent().ok_or("invalid EPUB image path")?;
    fs::create_dir_all(parent)?;
    let mut temp = tempfile::NamedTempFile::new_in(parent)?;
    temp.write_all(&bytes)?;
    temp.as_file().sync_all()?;
    temp.persist(&target)?;
    Ok(target)
}

pub(super) fn cover_file(directory: &Path, state: &Path, book: &Publication, fingerprint: &str) -> Option<String> {
    let path = book.cover.as_ref()?;
    let extension = book.images.get(path)?;
    let base = state.join("reader/cache/covers").join(reader_core::util::hash::md5_hex(fingerprint));
    let mut zip = open_archive(directory).ok()?;
    let image = raster_info(&mut zip, path).ok()?;
    let target = cache_image(&mut zip, directory, path, &image, 1024 * 1536, &base, extension, true).ok()?;
    Some(target.file_name()?.to_str()?.to_owned())
}

pub(super) fn markup(directory: &Path, book: &Publication, index: usize) -> Result<String, Box<dyn Error>> {
    let chapter = book.chapters.get(index).ok_or("EPUB chapter is missing")?;
    let mut zip = archive(BufReader::new(File::open(directory.join("book.epub"))?))?;
    text_member(&mut zip, &chapter.path, MAX_MARKUP)
}

pub(super) fn open_archive(directory: &Path) -> Result<ZipArchive<BufReader<File>>, Box<dyn Error>> {
    archive(BufReader::new(File::open(directory.join("book.epub"))?))
}

pub(super) fn android_author(directory: &Path) -> Result<Option<String>, Box<dyn Error>> {
    let mut zip = open_archive(directory)?;
    let path = package_path(&mut zip)?;
    let opf = text_member(&mut zip, &path, MAX_MARKUP)?;
    let xml = parser::parse(&opf)?;
    let metadata = child(xml_root(&xml, "package")?, "metadata").ok_or("missing EPUB metadata")?;
    // Android's EPUB importer uses its first non-blank Dublin Core creator, formatted by ePublib.
    let author = children(metadata)
        .filter(|node| node.name().namespace_uri() == Some("http://purl.org/dc/elements/1.1/") &&
            node.name().local_part() == "creator")
        .map(xml_text).find(|text| !text.trim().is_empty());
    Ok(author.map(|text| {
        let name = text.trim_matches(|c: char| c <= ' ');
        match name.rsplit_once(' ') {
            Some((first, last)) => format!("{last}, {first}"),
            None => name.to_owned(),
        }
    }))
}

pub(super) fn markup_member<R: Read + Seek>(zip: &mut ZipArchive<R>, path: &str) -> Result<String, Box<dyn Error>> {
    text_member(zip, path, MAX_MARKUP)
}

pub(super) fn raster_dimensions<R: Read + Seek>(zip: &mut ZipArchive<R>, book: &Publication, path: &str)
    -> Result<(usize, usize), Box<dyn Error>>
{
    if !book.images.contains_key(path) { return Err("EPUB image is not a supported raster member".into()); }
    let image = raster_info(zip, path)?;
    Ok((image.width, image.height))
}

pub(super) fn has_token(element: ElementRef<'_>, attribute: &str, names: &[&str]) -> bool {
    element.attr(attribute).is_some_and(|value| value.split_ascii_whitespace().any(|word| names.contains(&word)))
}

pub(super) fn note_definition(element: ElementRef<'_>) -> bool {
    has_token(element, "epub:type", &["footnote", "endnote", "rearnote"]) ||
        has_token(element, "role", &["doc-footnote", "doc-endnote", "doc-rearnote"]) ||
        has_token(element, "class", &["footnote", "endnote", "duokan-footnote-item"]) ||
        (element.value().name() == "p" && has_token(element, "class", &["note", "fncontent"])) ||
        (element.value().name() == "aside" && element.attr("id").is_some_and(|id| id.starts_with("footnote")))
}

pub(super) fn typed_note_reference(link: ElementRef<'_>) -> bool {
    has_token(link, "epub:type", &["noteref"]) || has_token(link, "role", &["doc-noteref"]) ||
        has_token(link, "class", &["duokan-footnote", "noteref", "fnanchor"])
}

fn marker_text(label: &str) -> bool {
    let digits = [("[", "]"), ("(", ")"), ("［", "］"), ("（", "）"), ("〔", "〕")].into_iter()
        .find_map(|(left, right)| label.strip_prefix(left)?.strip_suffix(right)).unwrap_or(label);
    (!digits.is_empty() && digits.chars().count() <= 5 &&
        digits.chars().all(|ch| matches!(ch, '0'..='9' | '０'..='９'))) ||
        (digits.chars().count() == 1 && digits.starts_with(|ch: char|
            matches!(ch, '①'..='⑳' | '*' | '＊' | '†' | '‡' | '注')))
}

fn note_label(link: ElementRef<'_>, explicit: bool) -> Option<String> {
    let label: String = link.text().flat_map(str::chars).filter(|c| !c.is_whitespace()).collect();
    if label.is_empty() && explicit &&
        link.descendent_elements().any(|node| matches!(node.value().name(), "img" | "image")) {
        return Some("注".into());
    }
    marker_text(&label).then_some(label)
}

struct NoteLink<'a> {
    href: &'a str,
    label: String,
    fragment: String,
    reference_id: Option<&'a str>,
    explicit: bool,
    raised: bool,
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
struct ChapterNote<'a> {
    target: &'a str,
    label: &'a str,
    text: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    local_id: Option<String>,
    #[serde(skip_serializing_if = "is_false")]
    local_paragraph: bool,
}

// Older indexes and mixed-layout books have no saved list. Read the OPF on
// first use only, even when a search scans hundreds of chapters at once.
fn read_resources<R: Read + Seek>(zip: &mut ZipArchive<R>) -> Result<ReadingResources, Box<dyn Error>> {
    let path = package_path(zip)?;
    let opf = text_member(zip, &path, MAX_MARKUP)?;
    let xml = parser::parse(&opf)?;
    let manifest = child(xml_root(&xml, "package")?, "manifest").ok_or("missing EPUB manifest")?;
    let mut members = ReadingResources::default();
    for item in children(manifest).filter(|entry| entry.name().local_part() == "item") {
        let Some(media @ ("text/css" | "application/xhtml+xml")) = item.attribute_value("media-type") else { continue };
        if let Some((name, _)) = item.attribute_value("href").and_then(|href| reference(&path, href)) {
            members.insert(name, media);
        }
    }
    Ok(members)
}

fn publisher_styles<R: Read + Seek>(zip: &mut ZipArchive<R>, doc: &Html, origin: &str,
                                   resources: &mut Option<ReadingResources>) -> String {
    let selector = Selector::parse("link[rel][href]").expect("constant selector");
    let mut members = doc.select(&selector)
        .filter(|link| has_token(*link, "rel", &["stylesheet"]))
        .filter_map(|link| reference(origin, link.attr("href")?))
        .filter(|(_, fragment)| fragment.is_empty()).map(|(path, _)| path).peekable();
    if members.peek().is_none() { return String::new(); }
    let manifest = &resources.get_or_insert_with(|| read_resources(zip).unwrap_or_default()).css;
    let mut seen = HashSet::new();
    let mut css = String::new();
    const LIMIT: usize = 96 * 1024;
    for member in members.filter(|member| manifest.contains(member) && seen.insert(member.clone())).take(12) {
        let remaining = LIMIT.saturating_sub(css.len() + 1);
        if remaining == 0 { break; }
        if let Ok(sheet) = text_member(zip, &member, remaining) {
            css.push_str(sheet.trim_start_matches('\u{feff}'));
            css.push('\n');
        }
    }
    css
}

fn declared_backlink(link: ElementRef<'_>) -> bool {
    has_token(link, "role", &["doc-backlink"]) || has_token(link, "epub:type", &["backlink"])
}

fn points_to(link: ElementRef<'_>, member: &str, origin: &str, id: Option<&str>) -> bool {
    id.is_some() && link.attr("href").and_then(|href| reference(member, href))
        .is_some_and(|(path, fragment)| path == origin && Some(fragment.as_str()) == id)
}

fn backlink_control(link: ElementRef<'_>) -> bool {
    let label = link.text().collect::<String>();
    let label = label.trim();
    marker_text(label) || matches!(label, "" | "↩" | "↵" | "↑" | "⇧" | "⏎" | "返回" | "返回正文" | "back" | "Back")
}

pub(super) fn note_content(definition: ElementRef<'_>, member: &str, origin: &str, id: Option<&str>) -> String {
    let mut content = String::new();
    for node in definition.descendants() {
        if let Some(element) = node.value().as_element() {
            if matches!(element.name(), "p" | "br" | "li" | "div") { content.push(' '); }
        } else if let Some(text) = node.value().as_text() {
            let skip = node.ancestors().filter_map(ElementRef::wrap).take_while(|parent| *parent != definition)
                .any(|parent| matches!(parent.value().name(), "script" | "style" | "template") ||
                    declared_backlink(parent) ||
                    (points_to(parent, member, origin, id) && backlink_control(parent)));
            if !skip { content.push_str(text); }
        }
    }
    content.retain(|ch| !ch.is_control() || ch.is_whitespace());
    // Some notes contain invisible padding, which cannot be shown on its own.
    let visible = content.trim_matches(|ch: char| ch.is_whitespace() ||
        matches!(ch, '\u{200b}' | '\u{2060}' | '\u{feff}'));
    visible.split_whitespace().collect::<Vec<_>>().join(" ")
}

pub(super) fn note_container<'a>(target: ElementRef<'a>, member: &str, origin: &str,
                                reference_id: Option<&str>, explicit: bool, raised: bool) -> Option<ElementRef<'a>> {
    let links = Selector::parse("a[href]").expect("constant selector");
    let ancestors = std::iter::once(target).chain(target.ancestors().filter_map(ElementRef::wrap));
    let declared = ancestors.clone().find(|node| note_definition(*node));
    let paragraph = ancestors.clone().find(|node| matches!(node.value().name(), "p" | "li" | "dd"));
    let returns = |link: ElementRef<'_>| points_to(link, member, origin, reference_id);
    if let Some(definition) = declared {
        if has_token(definition, "class", &["fncontent"]) &&
            !definition.select(&links).any(returns) && !returns(definition) { return None; }
        // A shared note container may hold one reciprocal anchor per paragraph.
        return Some(paragraph.filter(|p| *p != definition && returns(target) &&
            p.ancestors().filter_map(ElementRef::wrap).any(|node| node == definition) &&
            definition.select(&links).filter(|a| a.attr("id").is_some() &&
                (declared_backlink(*a) || backlink_control(*a))).take(2).count() == 2)
            .unwrap_or(definition));
    }
    // A compact reciprocal marker provides evidence when a publisher omitted note roles.
    if let Some(block) = paragraph {
        if (explicit && target == block) || ((explicit || raised) && block.select(&links).any(|back| returns(back) &&
            !typed_note_reference(back) && (declared_backlink(back) || marker_text(back.text().collect::<String>().trim())))) {
            return Some(block);
        }
    }
    (explicit && matches!(target.value().name(), "aside" | "div")).then_some(target)
}

fn notes_in<'a>(doc: &Html, member: &str, origin: &str, links: &'a [NoteLink<'a>],
                output: &mut Vec<ChapterNote<'a>>, remaining: &mut usize) {
    let ids = Selector::parse("[id], a[name]").expect("constant selector");
    let mut definitions = HashMap::new();
    for node in doc.select(&ids) {
        let Some(id) = node.attr("id").or_else(|| node.attr("name")) else { continue; };
        definitions.entry(id).and_modify(|item| *item = None).or_insert(Some(node));
    }
    for link in links {
        let Some(Some(node)) = definitions.get(link.fragment.as_str()) else { continue; };
        let Some(definition) = note_container(*node, member, origin, link.reference_id, link.explicit, link.raised)
            else { continue; };
        let text = note_content(definition, member, origin, link.reference_id);
        let size = text.len() + link.label.len() + 1;
        if text.is_empty() || size > MAX_NOTE_BYTES || size > *remaining { continue; }
        *remaining -= size;
        output.push(ChapterNote {
            target: link.href, label: &link.label,
            text: if link.label == "注" { text } else { format!("{} {text}", link.label) },
            local_id: (member == origin).then(|| definition.attr("id")
                .unwrap_or(link.fragment.as_str()).to_owned()),
            local_paragraph: member == origin && !note_definition(definition) &&
                matches!(definition.value().name(), "p" | "li" | "dd"),
        });
    }
}

fn chapter_notes<R: Read + Seek>(zip: &mut ZipArchive<R>, doc: &Html, origin: &str,
                                 resources: &mut Option<ReadingResources>) -> Value {
    let anchors = Selector::parse("a[href]").expect("constant selector");
    let mut links = BTreeMap::<String, Vec<NoteLink<'_>>>::new();
    let mut seen = HashSet::new();
    for link in doc.select(&anchors) {
        let parent = link.parent().and_then(ElementRef::wrap);
        if declared_backlink(link) || link.ancestors().filter_map(ElementRef::wrap).any(note_definition) { continue; }
        let explicit = typed_note_reference(link);
        let raised = parent.is_some_and(|node| node.value().name() == "sup") ||
            link.child_elements().any(|node| node.value().name() == "sup");
        let Some(href) = link.attr("href").filter(|href| href.len() < 1024) else { continue; };
        let Some((path, fragment)) = reference(origin, href) else { continue; };
        if fragment.is_empty() { continue; }
        let Some(label) = note_label(link, explicit) else { continue; };
        if !seen.insert((href, label.clone())) { continue; }
        links.entry(path).or_default().push(NoteLink { href, label, fragment,
            reference_id: link.attr("id").or_else(|| link.attr("name"))
                .or_else(|| parent.and_then(|node| node.attr("id"))),
            explicit, raised });
        if seen.len() == MAX_NOTE_REFERENCES { break; }
    }
    let mut remaining = MAX_NOTES_BYTES;
    let mut notes = Vec::new();
    if let Some(local) = links.get(origin) {
        notes_in(doc, origin, origin, local, &mut notes, &mut remaining);
    }
    if links.keys().any(|path| path != origin) {
        let members = &resources.get_or_insert_with(|| read_resources(zip).unwrap_or_default()).xhtml;
        let mut markup_left = 2 * MAX_MARKUP;
        for (member, group) in links.iter().filter(|(path, _)| *path != origin && members.contains(*path))
            .take(MAX_NOTE_MEMBERS) {
            let Ok(html) = text_member(zip, member, MAX_MARKUP.min(markup_left)) else { continue; };
            markup_left -= html.len();
            let target = Html::parse_document(&html);
            notes_in(&target, member, origin, group, &mut notes, &mut remaining);
        }
    }
    json!(notes)
}

pub(super) fn content(directory: &Path, mut book: Publication, index: usize) -> Result<Value, Box<dyn Error>> {
    let mut zip = archive(BufReader::new(File::open(directory.join("book.epub"))?))?;
    read_chapter(&mut zip, &mut book, index, Some(directory))
}

pub(super) fn read_chapter<R: Read + Seek>(zip: &mut ZipArchive<R>, book: &mut Publication, index: usize,
                                            directory: Option<&Path>) -> Result<Value, Box<dyn Error>> {
    let origin = book.chapters.get(index).or_else(|| {
        book.supplemental(index).filter(|item| item.page.is_none()).map(|item| &item.chapter)
    }).ok_or("reflowable EPUB chapter is missing")?.path.clone();
    let html = text_member(zip, &origin, MAX_MARKUP)?;
    let doc = Html::parse_document(&html);
    let mut images = HashMap::<String, PathBuf>::new();
    // A text scan needs the original markup and note anchors, but never decodes or caches images.
    if let Some(directory) = directory {
        let links = Selector::parse("img, image").expect("constant selector");
        let mut candidates = HashMap::new();
        for node in doc.select(&links) {
            let href = node.attr("src").or_else(|| node.attr("data-src")).or_else(|| node.attr("xlink:href"))
                .or_else(|| node.attr("href")).or_else(|| {
                    // The HTML parser stores SVG xlink:href with a namespace and local name href.
                    node.value().attrs().find_map(|(name, value)| (name == "href").then_some(value))
                });
            let Some(href) = href else { continue };
            if candidates.len() >= MAX_IMAGES_PER_CHAPTER { break; }
            if candidates.contains_key(href) { continue; }
            if let Some((path, _)) = reference(&origin, href) {
                if let Some(extension) = book.images.get(&path) {
                    if let Ok(info) = raster_info(zip, &path) {
                        candidates.insert(href, (path, extension, info));
                    }
                }
            }
        }
        // Match the native reader's per-chapter pixel budget. Keep small art
        // unchanged and share the remaining space among the larger images.
        let mut candidates: Vec<_> = candidates.into_iter().collect();
        candidates.sort_by_key(|(_, (_, _, info))| info.width * info.height);
        let mut left = MAX_IMAGE_PIXELS;
        for (i, (href, (path, extension, info))) in candidates.iter().enumerate() {
            let budget = left / (candidates.len() - i);
            let base = directory.join("images").join(reader_core::util::hash::md5_hex(path));
            if let Ok(file) = cache_image(zip, directory, path, info, budget, &base, extension, false) {
                left -= (info.width * info.height).min(budget);
                images.insert((*href).to_owned(), file);
            }
        }
    }
    let images = images.into_iter().map(|(target, file)| json!({"target": target, "file": file}))
        .collect::<Vec<_>>();
    let notes = chapter_notes(zip, &doc, &origin, &mut book.reading_resources);
    let links = if directory.is_some() { chapter_links(book, index, &origin, &doc, &notes) } else { Vec::new() };
    let publisher_css = publisher_styles(zip, &doc, &origin, &mut book.reading_resources);
    let mut result = json!({"format": "epub", "bodyBase64": BASE64.encode(html), "css": book.stylesheet,
                            "publisherCss": publisher_css, "images": images, "epubNotes": notes});
    if !links.is_empty() { result["epubLinks"] = json!(links); }
    if let Some(opening) = book.reflow_openings.get(&index) {
        result["chapterOpening"] = json!(opening);
    }
    Ok(result)
}

fn chapter_links(book: &Publication, index: usize, origin: &str, doc: &Html, notes: &Value) -> Vec<Value> {
    let anchors = Selector::parse("a[href]").expect("constant selector");
    let mut anchors = doc.select(&anchors).peekable();
    if anchors.peek().is_none() { return Vec::new(); }
    let note_targets: HashSet<_> = notes.as_array().into_iter().flatten()
        .filter_map(|note| note["target"].as_str()).collect();
    let indices = book.chapter_paths();
    let mut links = Vec::new();
    let mut seen = HashSet::new();
    let mut bytes = 0;
    for anchor in anchors {
        let Some(href) = anchor.attr("href") else { continue; };
        if note_targets.contains(href) || typed_note_reference(anchor) || !seen.insert(href) { continue; }
        let Some((path, fragment)) = reference(origin, href) else { continue; };
        let Some(&first) = indices.get(path.as_str()) else { continue; };
        let destination = if href.trim_start().starts_with('#') { index } else { first };
        let fragment = book.link_fragment(destination, fragment);
        let link = json!({"href": href, "spine": destination, "fragment": fragment});
        let length = serde_json::to_vec(&link).map_or(MAX_MARKUP, |encoded| encoded.len() + 1);
        if length > MAX_MARKUP - bytes { continue; }
        bytes += length;
        links.push(link);
    }
    links
}
