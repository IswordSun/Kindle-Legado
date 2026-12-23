use super::{cache_book_index, catalog_cache_scope, chapter_cache_scope, document_import, epub::escape,
            local_books, read_shelf, state_lock, sync_kindle_fat, validate_toc, ShelfBook};
use reader_core::ReaderCore;
use serde::Deserialize;
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::error::Error;
use std::fs::{self, File};
use std::io::{self, BufWriter, Write};
use std::path::{Path, PathBuf};
use tempfile::Builder;

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const PENDING_PREFIX: &str = ".kindle-export-";

#[derive(Clone, Copy, Deserialize)]
#[serde(rename_all = "lowercase")]
pub(super) enum Format { Txt, Epub }

impl Format {
    fn extension(self) -> &'static str {
        match self { Self::Txt => "txt", Self::Epub => "epub" }
    }
}

#[derive(Deserialize)]
struct Span { start: usize, end: usize }

#[derive(Deserialize)]
struct Reference {
    #[serde(flatten)]
    span: Span,
    text: String,
}

#[derive(Default, Deserialize)]
struct Notes { references: Vec<Reference>, hidden: Vec<Span> }

enum Output {
    Txt(BufWriter<File>),
    Epub(Box<document_import::Book>),
}

impl Output {
    fn new(file: File, format: Format, book: &ShelfBook) -> Result<Self> {
        match format {
            Format::Txt => {
                let mut writer = BufWriter::new(file);
                writeln!(writer, "{}", book.name)?;
                if !book.author.is_empty() { writeln!(writer, "作者　{}", book.author)?; }
                Ok(Self::Txt(writer))
            }
            Format::Epub => Ok(Self::Epub(Box::new(document_import::Book::new(file)?))),
        }
    }

    fn chapter(&mut self, title: &str, body: &str, notes: Option<Value>) -> Result<()> {
        let notes: Notes = notes.and_then(|notes| serde_json::from_value(notes).ok()).unwrap_or_default();
        let mut ranges: Vec<_> = notes.references.iter().map(|note| (&note.span, Some(note.text.as_str())))
            .chain(notes.hidden.iter().map(|span| (span, None))).collect();
        ranges.sort_by_key(|(span, _)| span.start);
        let mut paragraph = String::new();
        match self {
            Self::Txt(writer) => writeln!(writer, "\n{title}\n")?,
            Self::Epub(book) => book.block(&escape(title), Some((1, title)))?,
        }
        let mut offset = 0;
        let mut text_notes = Vec::new();
        for (span, note) in ranges {
            if span.start < offset || span.start >= span.end ||
                !body.is_char_boundary(span.start) || !body.is_char_boundary(span.end) {
                continue;
            }
            self.body(&mut paragraph, &body[offset..span.start])?;
            if let Some(note) = note {
                let marker = &body[span.start..span.end];
                match self {
                    Self::Txt(writer) => {
                        writer.write_all(marker.as_bytes())?;
                        text_notes.push(note);
                    }
                    Self::Epub(book) => {
                        let target = book.note(&escape(note))?;
                        paragraph.push_str(&format!(r#"<a epub:type="noteref" href="{target}">{}</a>"#, escape(marker)));
                    }
                }
            }
            offset = span.end;
        }
        self.body(&mut paragraph, &body[offset..])?;
        match self {
            Self::Txt(writer) => {
                writeln!(writer)?;
                if !text_notes.is_empty() {
                    writeln!(writer, "\n脚注")?;
                    for note in text_notes { writeln!(writer, "{note}")?; }
                }
            }
            Self::Epub(book) => flush_paragraph(book, &mut paragraph)?,
        }
        Ok(())
    }

    fn body(&mut self, paragraph: &mut String, mut text: &str) -> Result<()> {
        match self {
            Self::Txt(writer) => writer.write_all(text.as_bytes())?,
            Self::Epub(book) => {
                while !text.is_empty() {
                    // Escaping one slice adds at most six bytes for each input byte.
                    // Keep even a chapter with no line breaks within the XHTML reader's limit.
                    let limit = text.floor_char_boundary(text.len().min(16 * 1024));
                    let line = text[..limit].find('\n');
                    let end = line.unwrap_or(limit);
                    paragraph.push_str(&escape(&text[..end]));
                    text = &text[end + usize::from(line.is_some())..];
                    if line.is_some() || paragraph.len() >= 96 * 1024 {
                        flush_paragraph(book, paragraph)?;
                    }
                }
            }
        }
        Ok(())
    }

    fn finish(self, book: &ShelfBook, exported: usize, total: usize) -> Result<()> {
        let coverage = format!("已导出 {exported} / {total} 章");
        match self {
            Self::Txt(mut writer) => {
                if exported < total { writeln!(writer, "\n{coverage}，其余章节没有可用缓存。")?; }
                writer.flush()?;
            }
            Self::Epub(writer) => {
                let fingerprint = format!("{:x}", Sha256::digest(book.binding.id()?));
                writer.finish(document_import::Metadata {
                    title: book.name.clone(), author: book.author.clone(), description: coverage,
                    language: "und".into(),
                }, &book.name, &fingerprint)?;
            }
        }
        Ok(())
    }
}

fn flush_paragraph(book: &mut document_import::Book, paragraph: &mut String) -> Result<()> {
    if !paragraph.trim().is_empty() {
        book.block(&format!("<p>{paragraph}</p>"), None)?;
    }
    paragraph.clear();
    Ok(())
}

fn output_path(directory: &Path, book: &ShelfBook, binding: &str, format: Format, partial: bool) -> io::Result<PathBuf> {
    let base: String = book.name.chars().map(|ch|
        if ch.is_control() || "\\/:*?\"<>|".contains(ch) { '＿' } else { ch }).collect();
    let stem = base[..base.floor_char_boundary(base.len().min(144))].trim_matches(['.', ' ']);
    let stem = if stem.is_empty() { "离线书籍" } else { stem };
    let coverage = if partial { "（部分缓存）" } else { "" };
    let extension = format.extension();
    for n in 1..=10_000 {
        let sequence = if n == 1 { String::new() } else { format!("-{n}") };
        let path = directory.join(format!("{stem}{coverage}-{}{sequence}.{extension}", &binding[..8]));
        match path.symlink_metadata() {
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(path),
            Err(error) => return Err(error),
            Ok(_) => (),
        }
    }
    Err(io::Error::new(io::ErrorKind::AlreadyExists, "too many exports with the same title"))
}

pub(super) async fn export(core: &ReaderCore, state: &Path, inbox: &Path, id: &str, binding: &str, format: Format) -> Result<Value> {
    let directory = inbox.parent().filter(|_| inbox.is_absolute()).ok_or("invalid inbox")?.join("exports");
    let _export = state_lock(state, "kindle-cache-export.lock")?;
    let shelf = read_shelf(state)?;
    let Some(book) = shelf.iter().find(|book| book.id == id) else { return Ok(json!({"status":"changed"})); };
    let target = &book.binding;
    if target.id()? != binding { return Ok(json!({"status":"changed"})); }
    if target.source == local_books::SOURCE { return Ok(json!({"status":"local"})); }
    let books = cache_book_index(state)?;
    let scope = catalog_cache_scope(&books, &target.source, &target.toc_url, Some(&target.book_url));
    let Some(chapters) = core.kindle_cached_catalog(&target.source, &target.toc_url, scope).await? else {
        return Ok(json!({"status":"empty"}));
    };
    validate_toc(&chapters)?;
    fs::create_dir_all(&directory)?;
    // A worker killed while exporting can leave a temporary file. The export lock
    // ensures that no other process in this installation is still using it.
    for entry in fs::read_dir(&directory)? {
        let entry = entry?;
        let name = entry.file_name();
        if name.to_str().is_some_and(|name| name.starts_with(PENDING_PREFIX) && name.ends_with(".part")) &&
            entry.file_type()?.is_file() {
            fs::remove_file(entry.path())?;
        }
    }
    let staged = Builder::new().prefix(PENDING_PREFIX).suffix(".part").tempfile_in(&directory)?;
    let mut output = Output::new(staged.as_file().try_clone()?, format, book)?;
    let mut exported = 0;
    for (index, chapter) in chapters.iter().enumerate() {
        let scope = chapter_cache_scope(core, state, &target.source, Some(&target.book_url), Some(&target.toc_url), &chapter.url).await;
        if let Some(content) = core.kindle_cached_chapter(&target.source, &chapter.url, scope).await {
            if content.body.trim().is_empty() { continue; }
            let fallback;
            let title = if chapter.name.trim().is_empty() {
                fallback = format!("第 {} 章", index + 1);
                &fallback
            } else { &chapter.name };
            output.chapter(title, &content.body, content.footnotes)?;
            exported += 1;
        }
    }
    if exported == 0 { return Ok(json!({"status":"empty"})); }
    output.finish(book, exported, chapters.len())?;
    staged.as_file().sync_all()?;
    let _shelf = state_lock(state, "kindle-shelf.lock")?;
    let current = read_shelf(state)?.into_iter().find(|row| row.id == id);
    if current.is_none_or(|row| row.binding != *target) { return Ok(json!({"status":"changed"})); }
    let final_path = output_path(&directory, book, binding, format, exported < chapters.len())?;
    staged.persist(&final_path)?;
    File::open(&directory)?.sync_all()?;
    sync_kindle_fat(&directory)?;
    Ok(json!({"status":"exported","file":final_path.file_name().and_then(|name| name.to_str()),
              "exported":exported,"total":chapters.len()}))
}
