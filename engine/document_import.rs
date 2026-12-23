use super::{covers, epub::{self, escape, write_member}};
use sha2::{Digest, Sha256};
use std::collections::HashMap;
use std::error::Error;
use std::fmt::Write as _;
use std::fs::File;
use std::io::Write;
use std::path::Path;
use zip::{CompressionMethod, ZipWriter, write::SimpleFileOptions};

#[path = "kindle_document_html.rs"]
mod html;
#[path = "kindle_document_docx.rs"]
mod docx;
#[path = "kindle_document_rtf.rs"]
mod rtf;

pub(super) const MAX_FILE: u64 = 16 * 1024 * 1024;
const CHAPTER_TARGET: usize = 128 * 1024;
const NOTE_TARGET: usize = 256 * 1024;
const MAX_IMAGES_BYTES: usize = 32 * 1024 * 1024;

type Result<T> = std::result::Result<T, Box<dyn Error>>;

#[derive(Clone, Copy)]
pub(super) enum Kind { Html, Docx, Rtf }

#[derive(Default)]
pub(super) struct Metadata {
    pub title: String,
    pub author: String,
    pub description: String,
    pub language: String,
}

struct Heading {
    chapter: usize,
    level: u8,
    title: String,
}

enum ImageRole { Cover, Document, Cached }

pub(super) struct Book {
    zip: ZipWriter<File>,
    chapter: String,
    chapters: usize,
    body_started: bool,
    headings: Vec<Heading>,
    notes: String,
    note_count: usize,
    note_files: usize,
    images: Vec<(&'static str, String)>,
    image_keys: HashMap<[u8; 32], usize>,
    image_bytes: usize,
    cover: Option<usize>,
}

fn label(text: &str, limit: usize) -> String {
    let cleaned = text.split_whitespace().collect::<Vec<_>>().join(" ");
    cleaned[..cleaned.floor_char_boundary(cleaned.len().min(limit))].to_owned()
}

fn inferred_heading(text: &str) -> bool {
    let text = text.trim();
    let Some((prefix, _)) = text.split_once(['：', ':', ' ', '　']) else { return false; };
    prefix.ends_with(|ch| "章节節回卷集部篇话話".contains(ch)) &&
        crate::local_books::chapter_heading(text).is_some()
}

fn xhtml(zip: &mut ZipWriter<File>, path: &str, title: &str, content: &str) -> Result<()> {
    let markup = format!(r#"<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"><head><title>{}</title></head><body>{content}</body></html>"#, escape(title));
    if markup.len() > epub::MAX_MARKUP { return Err("document EPUB member is too large".into()); }
    write_member(zip, path, markup.as_bytes())
}

fn mime(bytes: &[u8]) -> Option<(&'static str, &'static str)> {
    if bytes.starts_with(b"\x89PNG\r\n\x1a\n") { Some(("image/png", "png")) }
    else if bytes.starts_with(b"\xff\xd8\xff") { Some(("image/jpeg", "jpg")) }
    else if bytes.starts_with(b"GIF87a") || bytes.starts_with(b"GIF89a") { Some(("image/gif", "gif")) }
    else { None }
}

impl Book {
    pub(super) fn new(file: File) -> Result<Self> {
        let mut zip = ZipWriter::new(file);
        zip.start_file("mimetype", SimpleFileOptions::default().compression_method(CompressionMethod::Stored))?;
        zip.write_all(b"application/epub+zip")?;
        write_member(&mut zip, "META-INF/container.xml", br#"<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="book.opf" media-type="application/oebps-package+xml"/></rootfiles></container>"#)?;
        Ok(Self { zip, chapter: String::new(), chapters: 0, body_started: false, headings: Vec::new(),
            notes: String::new(), note_count: 0, note_files: 0,
            images: Vec::new(), image_keys: HashMap::new(), image_bytes: 0, cover: None })
    }

    fn image(&mut self, bytes: &[u8], cover: bool) -> Result<Option<String>> {
        self.store_image(bytes, if cover { ImageRole::Cover } else { ImageRole::Document })
    }

    pub(super) fn cached_image(&mut self, bytes: &[u8]) -> Result<Option<String>> {
        let Some(image) = covers::epub_illustration(bytes)? else { return Ok(None); };
        self.store_image(&image, ImageRole::Cached)
    }

    fn store_image(&mut self, bytes: &[u8], role: ImageRole) -> Result<Option<String>> {
        let Some((media_type, extension)) = mime(bytes) else { return Ok(None); };
        if bytes.len() > epub::MAX_IMAGE || covers::image_dimensions(bytes)
            .and_then(|(w, h)| w.checked_mul(h)).is_none_or(|pixels| pixels == 0 || pixels > 8 * 1024 * 1024) {
            return Ok(None);
        }
        let key: [u8; 32] = Sha256::digest(bytes).into();
        let index = match self.image_keys.get(&key).copied() {
            Some(index) => index,
            None => {
                // Offline exports stream one cached chapter at a time. The original
                // aggregate input limit still applies to HTML, DOCX and RTF.
                if matches!(role, ImageRole::Cached) {
                    if self.images.len() >= epub::MAX_CHAPTERS { return Ok(None); }
                } else if self.images.len() >= epub::MAX_CHAPTERS || self.image_bytes + bytes.len() > MAX_IMAGES_BYTES {
                    return Err("document contains too many images".into());
                } else {
                    self.image_bytes += bytes.len();
                }
                let index = self.images.len();
                let path = format!("image-{index}.{extension}");
                write_member(&mut self.zip, &path, bytes)?;
                self.image_keys.insert(key, index);
                self.images.push((media_type, path));
                index
            }
        };
        if matches!(role, ImageRole::Cover) && self.cover.is_none() && extension != "gif" { self.cover = Some(index); }
        Ok(Some(self.images[index].1.clone()))
    }

    fn save_chapter(&mut self) -> Result<()> {
        if self.chapter.is_empty() { return Ok(()); }
        if self.chapters >= epub::MAX_CHAPTERS { return Err("document has too many chapters".into()); }
        let number = self.chapters;
        xhtml(&mut self.zip, &format!("chapter-{number}.xhtml"), "正文", &self.chapter)?;
        self.chapter.clear();
        self.body_started = false;
        self.chapters += 1;
        Ok(())
    }

    // The converter passes complete, sanitized blocks, so EPUB splits never cut tags or attributes.
    pub(super) fn block(&mut self, markup: &str, heading: Option<(u8, &str)>) -> Result<()> {
        if markup.is_empty() { return Ok(()); }
        if self.chapter.len() + markup.len() > CHAPTER_TARGET ||
            (self.body_started && heading.is_some_and(|(level, _)| level <= 2)) {
            self.save_chapter()?;
        }
        if let Some((level, name)) = heading.filter(|(_, name)| !name.is_empty()) {
            if self.headings.len() >= epub::MAX_CHAPTERS { return Err("document has too many headings".into()); }
            let index = self.headings.len();
            let level = level.clamp(1, 6);
            write!(self.chapter, "<h{level} id=\"h{index}\">{markup}</h{level}>")?;
            self.headings.push(Heading { chapter: self.chapters, level, title: label(name, 180) });
        } else {
            self.chapter.push_str(markup);
            self.body_started = true;
        }
        if self.chapter.len() > epub::MAX_MARKUP - 512 { return Err("oversized document paragraph or table row".into()); }
        Ok(())
    }

    fn save_notes(&mut self) -> Result<()> {
        if self.notes.is_empty() { return Ok(()); }
        xhtml(&mut self.zip, &format!("notes-{}.xhtml", self.note_files), "脚注", &self.notes)?;
        self.notes.clear();
        self.note_files += 1;
        Ok(())
    }

    pub(super) fn note(&mut self, markup: &str) -> Result<String> {
        if self.notes.len() + markup.len() > NOTE_TARGET { self.save_notes()?; }
        if self.note_count >= epub::MAX_CHAPTERS || markup.len() > NOTE_TARGET {
            return Err("too many or oversized document footnotes".into());
        }
        let index = self.note_count + 1;
        write!(self.notes, "<aside id=\"n{index}\" epub:type=\"footnote\">{markup}</aside>")?;
        self.note_count = index;
        Ok(format!("notes-{}.xhtml#n{index}", self.note_files))
    }

    pub(super) fn finish(mut self, metadata: Metadata, fallback: &str, fingerprint: &str) -> Result<()> {
        self.save_chapter()?;
        self.save_notes()?;
        if self.chapters == 0 { return Err("document has no readable content".into()); }
        let mut nav = String::from("<nav epub:type=\"toc\"><ol>");
        if self.headings.is_empty() {
            nav.push_str("<li><a href=\"chapter-0.xhtml\">正文</a></li>");
        } else {
            let mut levels = Vec::new();
            for (index, heading) in self.headings.iter().enumerate() {
                while levels.len() > 1 && levels.last().is_some_and(|&level| level > heading.level) {
                    nav.push_str("</li></ol>");
                    levels.pop();
                }
                if let Some(&level) = levels.last() {
                    if level < heading.level {
                        nav.push_str("<ol>");
                        levels.push(heading.level);
                    } else {
                        nav.push_str("</li>");
                        *levels.last_mut().unwrap() = heading.level;
                    }
                } else {
                    levels.push(heading.level);
                }
                write!(nav, "<li><a href=\"chapter-{}.xhtml#h{index}\">{}</a>", heading.chapter, escape(&heading.title))?;
            }
            for _ in 1..levels.len() { nav.push_str("</li></ol>"); }
            nav.push_str("</li>");
        }
        nav.push_str("</ol></nav>");
        xhtml(&mut self.zip, "nav.xhtml", "目录", &nav)?;

        let mut manifest = String::from(r#"<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>"#);
        let mut spine = String::new();
        for index in 0..self.chapters {
            write!(manifest, r#"<item id="c{index}" href="chapter-{index}.xhtml" media-type="application/xhtml+xml"/>"#)?;
            write!(spine, r#"<itemref idref="c{index}"/>"#)?;
        }
        for index in 0..self.note_files {
            write!(manifest, r#"<item id="n{index}" href="notes-{index}.xhtml" media-type="application/xhtml+xml"/>"#)?;
            write!(spine, r#"<itemref idref="n{index}" linear="no"/>"#)?;
        }
        for (index, (media_type, path)) in self.images.iter().enumerate() {
            let cover = if Some(index) == self.cover { r#" properties="cover-image""# } else { "" };
            write!(manifest, r#"<item id="i{index}" href="{path}" media-type="{media_type}"{cover}/>"#)?;
        }
        let title = label(&metadata.title, 255);
        let fallback = label(fallback, 255);
        let title = [&title, &fallback].into_iter().find(|title| !title.is_empty()).map(String::as_str).unwrap_or("本地文档");
        let author = label(&metadata.author, 255);
        let description = label(&metadata.description, 2000);
        let mut optional = String::new();
        if !author.is_empty() { write!(optional, "<dc:creator>{}</dc:creator>", escape(&author))?; }
        if !description.is_empty() { write!(optional, "<dc:description>{}</dc:description>", escape(&description))?; }
        let language = label(&metadata.language, 32);
        let language = if language.is_empty() { "und" } else { &language };
        let opf = format!(r#"<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="id">
          <metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:identifier id="id">urn:sha256:{fingerprint}</dc:identifier>
          <dc:title>{}</dc:title>{optional}<dc:language>{}</dc:language>
          <meta property="dcterms:modified">2000-01-01T00:00:00Z</meta></metadata><manifest>{manifest}</manifest><spine>{spine}</spine></package>"#,
          escape(title), escape(language));
        if opf.len() > epub::MAX_MARKUP { return Err("document EPUB manifest is too large".into()); }
        write_member(&mut self.zip, "book.opf", opf.as_bytes())?;
        self.zip.finish()?;
        Ok(())
    }
}

fn note_reference(target: &str, label: &str) -> String {
    format!("<sup><a epub:type=\"noteref\" href=\"{target}\">{}</a></sup>", escape(label))
}

pub(super) fn convert(path: &Path, file: File, kind: Kind, fallback: &str, fingerprint: &str) -> Result<()> {
    let mut book = Book::new(file)?;
    let metadata = match kind {
        Kind::Html => html::import(&std::fs::read(path)?, &mut book)?,
        Kind::Docx => docx::import(path, &mut book)?,
        Kind::Rtf => rtf::import(&std::fs::read(path)?, &mut book)?,
    };
    book.finish(metadata, fallback, fingerprint)
}
