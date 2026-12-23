use super::{document_import, epub, fb2, fixed_pages, mobi, open_state_lock, read_shelf, state_lock, sync_kindle_fat, update_shelf, BookBinding, ShelfBook, ShelfUpdate};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::error::Error;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

#[path = "kindle_txt_import.rs"]
mod txt_import;

pub(super) const SOURCE: &str = "local-book";
const URL_PREFIX: &str = "local://";
const MAX_TXT: u64 = 256 * 1024 * 1024;
const MAX_CHAPTER: usize = 96 * 1024;
const MAX_CHAPTERS: usize = 16_384; // CHAPTER_COUNT_LIMIT in native/book.c

#[derive(Clone, Copy, PartialEq, Eq)]
enum Format { Epub, Txt, Fb2, Fbz, Mobi, Azw3, Pdf, Cbz, Html, Docx, Rtf }

impl Format {
    fn for_path(path: &Path) -> Option<Self> {
        let extension = path.extension()?.to_str()?;
        if extension.eq_ignore_ascii_case("zip") && Path::new(path.file_stem()?).extension()
            .is_some_and(|ext| ext.eq_ignore_ascii_case("fb2")) {
            return Some(Self::Fbz);
        }
        Self::for_extension(extension)
    }

    fn for_extension(extension: &str) -> Option<Self> {
        if extension.eq_ignore_ascii_case("htm") { return Some(Self::Html); }
        [Self::Epub, Self::Txt, Self::Fb2, Self::Fbz, Self::Mobi, Self::Azw3, Self::Pdf, Self::Cbz,
            Self::Html, Self::Docx, Self::Rtf].into_iter()
            .find(|format| extension.eq_ignore_ascii_case(format.extension()))
    }

    fn extension(self) -> &'static str {
        match self {
            Self::Epub => "epub", Self::Txt => "txt", Self::Fb2 => "fb2", Self::Fbz => "fbz",
            Self::Mobi => "mobi", Self::Azw3 => "azw3", Self::Pdf => "pdf", Self::Cbz => "cbz",
            Self::Html => "html", Self::Docx => "docx", Self::Rtf => "rtf",
        }
    }

    fn limit(self) -> u64 {
        match self {
            Self::Epub | Self::Pdf | Self::Cbz => epub::MAX_EPUB,
            Self::Txt => MAX_TXT, Self::Fb2 | Self::Fbz => fb2::MAX_FILE,
            Self::Mobi | Self::Azw3 => mobi::MAX_FILE,
            Self::Html | Self::Docx | Self::Rtf => document_import::MAX_FILE,
        }
    }

    fn original_name(self) -> &'static str {
        match self {
            Self::Epub => "book.epub", Self::Txt => "original.txt",
            Self::Fb2 => "original.fb2", Self::Fbz => "original.fbz",
            Self::Mobi => "original.mobi", Self::Azw3 => "original.azw3",
            Self::Pdf => "original.pdf", Self::Cbz => "original.cbz",
            Self::Html => "original.html", Self::Docx => "original.docx", Self::Rtf => "original.rtf",
        }
    }
}

pub(super) const SYNC_EXTENSIONS: [&str; 11] = ["epub", "txt", "fb2", "fbz", "mobi", "azw3", "pdf", "cbz", "html", "docx", "rtf"];

#[derive(Deserialize, Serialize)]
struct Chapter {
    name: String,
    start: usize,
    end: usize,
}

pub(super) fn library(state: &Path) -> PathBuf {
    std::env::var_os("KL_LOCAL_BOOKS").map_or_else(|| state.join("books"), PathBuf::from)
}

// How many more bytes can be staged while retaining room for the
// installed original, any converted copy and the reader's own state?
pub(super) fn transfer_budget(path: &Path, filename: &Path, staged: u64) -> io::Result<u64> {
    use std::{ffi::CString, mem::MaybeUninit, os::unix::ffi::OsStrExt};
    const STORAGE_RESERVE: u64 = 16 * 1024 * 1024;
    let copies = match Format::for_path(filename) {
        Some(Format::Epub | Format::Pdf | Format::Cbz) => 2,
        _ => 3,
    };
    let path = CString::new(path.as_os_str().as_bytes())?;
    let mut stat = MaybeUninit::<libc::statvfs>::uninit();
    // statvfs initializes the buffer on success. Both paths are on the book volume.
    if unsafe { libc::statvfs(path.as_ptr(), stat.as_mut_ptr()) } != 0 {
        return Err(io::Error::last_os_error());
    }
    let stat = unsafe { stat.assume_init() };
    let available = (stat.f_bavail as u64).saturating_mul(stat.f_frsize as u64);
    // The staged bytes already occupy disk space. Reserve only their future copies.
    Ok(available.saturating_sub(STORAGE_RESERVE)
        .saturating_sub(staged.saturating_mul(copies - 1)) / copies)
}

pub(super) fn file_limit(name: &Path) -> Option<u64> {
    Format::for_path(name).map(Format::limit)
}

pub(super) fn book_hash(url: &str) -> Result<&str, Box<dyn Error>> {
    url.strip_prefix(URL_PREFIX)
        .filter(|hash| hash.len() == 64 && hash.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)))
        .ok_or_else(|| "invalid local book address".into())
}

pub(super) fn delete_copy(state: &Path, url: &str) -> Result<(), Box<dyn Error>> {
    let hash = book_hash(url)?;
    let root = library(state);
    if !root.try_exists()? { return Ok(()); }
    // Keep an interrupted deletion out of the live book directory and let the next attempt finish it.
    let pending = root.join(format!(".deleting-{hash}"));
    if pending.try_exists()? { fs::remove_dir_all(&pending)?; }
    match fs::rename(root.join(hash), &pending) {
        Ok(()) => fs::remove_dir_all(&pending)?,
        Err(error) if error.kind() == io::ErrorKind::NotFound => (),
        Err(error) => return Err(error.into()),
    }
    File::open(&root)?.sync_all()?;
    sync_kindle_fat(&root)?;
    Ok(())
}

#[derive(Debug)]
pub(super) struct TxtContentError(pub &'static str);

impl std::fmt::Display for TxtContentError {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        formatter.write_str(self.0)
    }
}

impl Error for TxtContentError {}

pub(super) fn chapter_heading(line: &str) -> Option<&str> {
    let title = line.trim();
    // Even a catalog full of escaped titles must fit the worker reply.
    if title.len() > 180 { return None; }
    if matches!(title, "序" | "序言" | "楔子" | "前言" | "后记" | "後記") {
        return Some(title);
    }
    let numbered = title.strip_prefix('第')?.trim_start();
    let kind = numbered.trim_start_matches(|c: char| c.is_ascii_digit() ||
        "０１２３４５６７８９〇○零一二两兩三四五六七八九十百千万萬亿億壹贰貳叁參肆伍陆陸柒捌玖拾佰仟".contains(c));
    (kind.len() < numbered.len() && kind.trim_start().starts_with(|c| "章节節回卷集部篇话話".contains(c)))
        .then_some(title)
}

fn load_index(directory: &Path) -> Result<Vec<Chapter>, Box<dyn Error>> {
    let mut bytes = Vec::new();
    File::open(directory.join("index.json"))?.take(super::MAX_RESPONSE as u64 + 1).read_to_end(&mut bytes)?;
    if bytes.len() > super::MAX_RESPONSE { return Err("local book index is too large".into()); }
    let chapters: Vec<Chapter> = serde_json::from_slice(&bytes)?;
    if chapters.is_empty() || chapters.len() > MAX_CHAPTERS || chapters.iter().any(|chapter|
        chapter.name.is_empty() || chapter.name.len() >= 256 || chapter.name.contains('\0') ||
        chapter.start >= chapter.end || chapter.end - chapter.start > MAX_CHAPTER) {
        return Err("invalid local book index".into());
    }
    Ok(chapters)
}

pub(super) fn available(state: &Path, url: &str) -> Result<bool, Box<dyn Error>> {
    let directory = library(state).join(book_hash(url)?);
    let body = if directory.join(fixed_pages::INDEX).is_file() {
        Format::for_extension(&fixed_pages::load(&directory)?.extension)
            .ok_or("invalid fixed-page format")?.original_name()
    } else if directory.join("epub.json").is_file() {
        "book.epub"
    } else {
        load_index(&directory)?;
        "body.txt"
    };
    Ok(directory.join(body).metadata().is_ok_and(|file| file.is_file() && file.len() > 0))
}

// Read only the saved index. Building a full TOC here would refresh EPUB
// navigation and allocate a JSON entry for every page just to label a few of them.
pub(super) fn position_labels<const N: usize>(state: &Path, url: &str, indices: [usize; N])
    -> Result<([Option<String>; N], [bool; N]), Box<dyn Error>>
{
    let dir = library(state).join(book_hash(url)?);
    if dir.join(fixed_pages::INDEX).is_file() {
        let book = fixed_pages::load(&dir)?;
        let catalog = if indices.iter().any(|&i| book.flow_chapter(i)) {
            Some(book.epub_catalog(&dir)?)
        } else { None };
        return Ok((indices.map(|i| if book.fixed_page(i) {
            Some(format!("第 {} 页", i + 1))
        } else {
            catalog.as_ref()?.chapters.get(i).map(|c| c.title.clone())
        }), indices.map(|i| book.fixed_page(i))));
    }
    if dir.join("epub.json").is_file() {
        let book = epub::load(&dir)?;
        return Ok((indices.map(|i| book.chapters.get(i).map(|c| c.title.clone())), [false; N]));
    }
    let chapters = load_index(&dir)?;
    Ok((indices.map(|i| chapters.get(i).map(|c| c.name.clone())), [false; N]))
}

fn text_toc_entry(url: &str, i: usize, chapter: &Chapter) -> Value {
    json!({"name": chapter.name, "url": format!("{url}/{i}"), "readingBytes": chapter.end - chapter.start})
}

pub(super) fn toc(state: &Path, url: &str) -> Result<Value, Box<dyn Error>> {
    let directory = library(state).join(book_hash(url)?);
    if directory.join(fixed_pages::INDEX).is_file() {
        return fixed_pages::toc(fixed_pages::load(&directory)?, &directory, url);
    }
    if directory.join("epub.json").is_file() { return epub::load_toc(&directory, url); }
    let index = load_index(&directory)?;
    Ok(Value::Array(index.iter().enumerate().map(|(i, chapter)| text_toc_entry(url, i, chapter)).collect()))
}

pub(super) fn content(state: &Path, url: &str) -> Result<Value, Box<dyn Error>> {
    let (book, index) = url.rsplit_once('/').ok_or("invalid local chapter address")?;
    let index: usize = index.parse()?;
    let directory = library(state).join(book_hash(book)?);
    if directory.join(fixed_pages::INDEX).is_file() {
        let publication = fixed_pages::load(&directory)?;
        let mut catalog = publication.epub_catalog(&directory)?;
        if index < catalog.chapters.len() && !publication.flow_chapter(index) {
            return Err("this chapter uses fixed-page rendering".into());
        }
        epub::refresh_navigation(&mut catalog, &directory, book, true)?;
        return epub::content(&directory, catalog, index);
    }
    if directory.join("epub.json").is_file() {
        let mut catalog = epub::load(&directory)?;
        epub::refresh_navigation(&mut catalog, &directory, book, false)?;
        return epub::content(&directory, catalog, index);
    }
    let chapters = load_index(&directory)?;
    text_chapter(&mut File::open(directory.join("body.txt"))?, &chapters, index)
}

fn text_chapter(file: &mut File, chapters: &[Chapter], index: usize) -> Result<Value, Box<dyn Error>> {
    let chapter = chapters.get(index).ok_or("local chapter is missing")?;
    file.seek(SeekFrom::Start(chapter.start as u64))?;
    let mut bytes = vec![0; chapter.end - chapter.start];
    file.read_exact(&mut bytes)?;
    Ok(json!({"body": String::from_utf8(bytes)?}))
}

// Reuse one index and one open file across a batch, including long TXT novels.
pub(super) fn scan(state: &Path, urls: &[String],
                   mut emit: impl FnMut(Result<Value, Box<dyn Error>>) -> io::Result<()>)
    -> Result<(), Box<dyn Error>>
{
    let (book, _) = urls[0].rsplit_once('/').ok_or("invalid local chapter address")?;
    let directory = library(state).join(book_hash(book)?);
    let index = |url: &str| -> Result<usize, Box<dyn Error>> {
        let (prefix, n) = url.rsplit_once('/').ok_or("invalid chapter")?;
        if prefix != book { return Err("different book".into()); }
        Ok(n.parse()?)
    };
    let fixed = directory.join(fixed_pages::INDEX).is_file();
    if fixed || directory.join("epub.json").is_file() {
        let mut catalog = if fixed { fixed_pages::load(&directory)?.epub_catalog(&directory)? }
                          else { epub::load(&directory)? };
        epub::refresh_navigation(&mut catalog, &directory, book, fixed)?;
        let mut zip = epub::archive(io::BufReader::new(File::open(directory.join("book.epub"))?))?;
        for url in urls {
            emit(index(url).and_then(|i| epub::read_chapter(&mut zip, &mut catalog, i, None)))?;
        }
    } else {
        let chapters = load_index(&directory)?;
        let mut file = File::open(directory.join("body.txt"))?;
        for url in urls { emit(index(url).and_then(|i| text_chapter(&mut file, &chapters, i)))?; }
    }
    Ok(())
}

fn publish_book(root: &Path, hash: &str, write: impl FnOnce(&Path) -> Result<(), Box<dyn Error>>)
    -> Result<(), Box<dyn Error>>
{
    let staged = root.join(".importing");
    match fs::remove_dir_all(&staged) {
        Ok(()) => (),
        Err(error) if error.kind() == io::ErrorKind::NotFound => (),
        Err(error) => return Err(error.into()),
    }
    fs::create_dir(&staged)?;
    let result = (|| -> Result<(), Box<dyn Error>> {
        write(&staged)?;
        File::open(&staged)?.sync_all()?;
        fs::rename(&staged, root.join(hash))?;
        File::open(root)?.sync_all()?;
        sync_kindle_fat(root)?;
        Ok(())
    })();
    if result.is_err() { let _ = fs::remove_dir_all(&staged); }
    result
}

fn hash_file(file: &mut File, limit: u64) -> Result<String, Box<dyn Error>> {
    let mut hasher = Sha256::new();
    let length = io::copy(&mut file.take(limit + 1), &mut hasher)?;
    file.seek(SeekFrom::Start(0))?;
    if length > limit { return Err("local book exceeds the format size limit".into()); }
    Ok(hex::encode(hasher.finalize()))
}

pub(super) fn original(state: &Path, hash: &str)
    -> Result<Option<(File, &'static str, u64)>, Box<dyn Error>>
{
    let directory = library(state).join(hash);
    let (name, format) = original_entry(&directory)?;
    let mut file = match File::open(directory.join(name)) {
        Ok(file) => file,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(error.into()),
    };
    let length = file.metadata()?.len();
    if length == 0 || length > format.limit() || hash_file(&mut file, format.limit())? != hash { return Ok(None); }
    Ok(Some((file, format.extension(), length)))
}

fn original_entry(directory: &Path) -> Result<(&'static str, Format), Box<dyn Error>> {
    Ok(if directory.join("original.epub").is_file() {
        ("original.epub", Format::Epub)
    } else if directory.join(fixed_pages::INDEX).is_file() {
        let publication = fixed_pages::load(directory)?;
        let format = Format::for_extension(&publication.extension).ok_or("invalid fixed-page format")?;
        (format.original_name(), format)
    } else if directory.join("epub.json").is_file() {
        let format = [Format::Fb2, Format::Fbz, Format::Mobi, Format::Azw3, Format::Html, Format::Docx, Format::Rtf].into_iter()
            .find(|format| directory.join(format.original_name()).is_file()).unwrap_or(Format::Epub);
        (format.original_name(), format)
    } else if directory.join(Format::Txt.original_name()).is_file() {
        (Format::Txt.original_name(), Format::Txt)
    } else {
        ("body.txt", Format::Txt)
    })
}

pub(super) fn android_epub_author(state: &Path, url: &str) -> Result<Option<String>, Box<dyn Error>> {
    let directory = library(state).join(book_hash(url)?);
    let (name, format) = original_entry(&directory)?;
    if format != Format::Epub || !directory.join(name).try_exists()? { return Ok(None); }
    epub::android_author(&directory)
}

fn import_file(state: &Path, root: &Path, file: &Path, name: &Path, cancelled: &dyn Fn() -> bool) -> Result<bool, Box<dyn Error>> {
    let format = Format::for_path(name).ok_or("unsupported local book format")?;
    let limit = format.limit();
    let source = File::open(file)?;
    if source.metadata()?.len() > limit { return Err("local book exceeds the format size limit".into()); }
    let stem = name.file_stem().ok_or("missing book name")?;
    let name = if format == Format::Fbz && name.extension().is_some_and(|ext| ext.eq_ignore_ascii_case("zip")) {
        Path::new(stem).file_stem().unwrap_or(stem)
    } else { stem }.to_string_lossy();
    let name = name.trim();
    let name = &name[..name.floor_char_boundary(255)];
    install(state, root, source, None, format, if name.is_empty() { "本地书籍" } else { name }, false, cancelled)
}

pub(super) fn import_download(state: &Path, file: File, hash: &str, extension: &str, title: &str, temporary: bool)
    -> Result<bool, Box<dyn Error>>
{
    let _lock = state_lock(state, "local-books.lock")?;
    let format = Format::for_extension(extension).ok_or("unsupported local book format")?;
    let added = install(state, &library(state), file, Some(hash), format, title, temporary, &|| false)?;
    if temporary {
        let reading = open_state_lock(state, "kindle-reading.lock")?;
        if reading.try_lock().is_ok() {
            for book in read_shelf(state)?.into_iter().filter(|book| book.cloud_only) {
                if book_hash(&book.binding.book_url)? != hash {
                    if let Err(error) = delete_copy(state, &book.binding.book_url) {
                        eprintln!("cloud reading cache cleanup: {error}");
                    }
                }
            }
        }
    }
    Ok(added)
}

pub(super) fn keep_download(state: &Path, id: String, binding: String) -> Result<Value, Box<dyn Error>> {
    let _lock = state_lock(state, "local-books.lock")?;
    update_shelf(state, ShelfUpdate::KeepLocal { id, binding })
}

fn read_original(file: File, hash: &str, limit: u64) -> Result<Vec<u8>, Box<dyn Error>> {
    let mut bytes = Vec::new();
    file.take(limit + 1).read_to_end(&mut bytes)?;
    if bytes.len() as u64 > limit || hex::encode(Sha256::digest(&bytes)) != hash {
        return Err("local book changed during import".into());
    }
    Ok(bytes)
}

fn copy_original(source: File, path: &Path, limit: u64, hash: &str) -> Result<File, Box<dyn Error>> {
    let mut copy = OpenOptions::new().read(true).write(true).create_new(true).open(path)?;
    let copied = io::copy(&mut source.take(limit + 1), &mut copy)?;
    copy.seek(SeekFrom::Start(0))?;
    if copied > limit || hash_file(&mut copy, limit)? != hash {
        return Err("local book changed during import".into());
    }
    Ok(copy)
}

fn install(state: &Path, root: &Path, mut source: File, expected_hash: Option<&str>, format: Format,
           fallback_name: &str, temporary: bool, cancelled: &dyn Fn() -> bool)
    -> Result<bool, Box<dyn Error>>
{
    // Inspect TXT during the identity pass. A WebDAV download must match the
    // advertised hash, and the second pass checks the exact bytes we publish.
    let text = if format == Format::Txt { Some(txt_import::inspect(&mut source, cancelled)?) } else { None };
    let local_hash;
    let hash = if let Some(info) = &text {
        if expected_hash.is_some_and(|expected| expected != info.hash) {
            return Err("local book changed during import".into());
        }
        info.hash.as_str()
    } else if let Some(hash) = expected_hash {
        hash
    } else {
        local_hash = hash_file(&mut source, format.limit())?;
        &local_hash
    };
    let url = format!("{URL_PREFIX}{hash}");
    let shelf = read_shelf(state)?;
    let existing = shelf.iter().find(|book| book.binding.source == SOURCE && book.binding.book_url == url);
    let directory = root.join(hash);
    if !directory.try_exists()? {
        fs::create_dir_all(root)?;
        if let Some(info) = text.as_ref() {
            publish_book(root, hash, |stage| txt_import::write_book(source, stage, info, cancelled))?;
        } else if matches!(format, Format::Pdf | Format::Cbz) {
            publish_book(root, hash, |stage| {
                let original = stage.join(format.original_name());
                copy_original(source, &original, format.limit(), hash)?.sync_all()?;
                fixed_pages::install(stage, &original, format.extension(), fallback_name)
            })?;
        } else {
            publish_book(root, hash, |stage| {
                let original = stage.join(format.original_name());
                let mut book = match format {
                    Format::Epub => copy_original(source, &original, format.limit(), hash)?,
                    Format::Mobi | Format::Azw3 => {
                        copy_original(source, &original, format.limit(), hash)?.sync_all()?;
                        mobi::convert(&original, stage)?
                    }
                    Format::Fb2 | Format::Fbz => {
                        let bytes = read_original(source, hash, format.limit())?;
                        let mut book = OpenOptions::new().read(true).write(true).create_new(true)
                            .open(stage.join("book.epub"))?;
                        fb2::convert(&bytes, format == Format::Fbz, &mut book, fallback_name)?;
                        let mut original = File::create(&original)?;
                        original.write_all(&bytes)?;
                        original.sync_all()?;
                        book.seek(SeekFrom::Start(0))?;
                        book
                    }
                    Format::Html | Format::Docx | Format::Rtf => {
                        copy_original(source, &original, format.limit(), hash)?.sync_all()?;
                        let path = stage.join("book.epub");
                        let converted = OpenOptions::new().read(true).write(true).create_new(true).open(&path)?;
                        let kind = match format {
                            Format::Html => document_import::Kind::Html,
                            Format::Docx => document_import::Kind::Docx,
                            _ => document_import::Kind::Rtf,
                        };
                        document_import::convert(&original, converted, kind, fallback_name, hash)?;
                        OpenOptions::new().read(true).write(true).open(path)?
                    }
                    Format::Txt | Format::Pdf | Format::Cbz => unreachable!("handled in separate import branches"),
                };
                let inspected = if format == Format::Epub { epub::inspect_import(&mut book, stage, fallback_name)? }
                    else { epub::inspect(&mut book, fallback_name)? };
                let (mut publication, index_name) = match inspected {
                    epub::Inspected::Flow(publication) => (publication, "epub.json"),
                    epub::Inspected::Fixed(publication, index, cover)
                        if matches!(format, Format::Epub | Format::Mobi | Format::Azw3) =>
                    {
                        fixed_pages::install_epub(stage, format.extension(), &publication, index, cover)?;
                        (publication, epub::FIXED_INDEX)
                    }
                    epub::Inspected::Fixed(..) => return Err("converted document requires reflowable layout".into()),
                };
                let metadata = publication.index_bytes()?;
                if metadata.len() > super::MAX_RESPONSE || !super::fits_response(&epub::toc(&publication, &url))? {
                    return Err("EPUB index is too large".into());
                }
                book.sync_all()?;
                let mut index = File::create(stage.join(index_name))?;
                index.write_all(&metadata)?;
                index.sync_all()?;
                if stage.join(fixed_pages::INDEX).is_file() {
                    fixed_pages::toc(fixed_pages::load(stage)?, stage, &url)?;
                }
                Ok(())
            })?;
        }
    } else if format == Format::Txt && original(state, hash)?.is_none() {
        // Reimporting the original of a legacy TXT restores its transferable bytes.
        source.rewind()?;
        let mut staged = tempfile::NamedTempFile::new_in(&directory)?;
        io::copy(&mut source.take(MAX_TXT + 1), staged.as_file_mut())?;
        staged.as_file_mut().rewind()?;
        if hash_file(staged.as_file_mut(), MAX_TXT)? != hash {
            return Err("local book changed during import".into());
        }
        staged.as_file().sync_all()?;
        let path = directory.join(format.original_name());
        staged.persist(&path)?;
        super::sync_published_shelf_file(&path)?;
    }
    if existing.is_none_or(|book| book.cloud_only) {
        let (name, author, cover_file) = if directory.join(fixed_pages::INDEX).is_file() {
            let publication = fixed_pages::load(&directory)?;
            let cover = fixed_pages::cover_file(&directory, state, hash);
            (publication.title, publication.author, cover)
        } else if directory.join("epub.json").is_file() {
            let publication = epub::load(&directory)?;
            let cover = epub::cover_file(&directory, state, &publication, hash);
            (publication.title, publication.author, cover)
        } else {
            (fallback_name.to_owned(), String::new(), None)
        };
        update_shelf(state, ShelfUpdate::Add(ShelfBook {
            id: String::new(), name, author, last_opened: 0, previous_bindings: Vec::new(), cover_file,
            skip_shelf_refresh: false, cloud_only: temporary,
            binding: BookBinding { source: SOURCE.to_owned(), book_url: url.clone(), toc_url: url },
        }))?;
    }
    Ok(existing.is_none() || (!temporary && existing.is_some_and(|book| book.cloud_only)))
}

pub(super) fn import_upload(state: &Path, file: &Path, name: &Path, cancelled: impl Fn() -> bool)
    -> Result<Option<bool>, Box<dyn Error>>
{
    let lock = open_state_lock(state, "local-books.lock")?;
    loop {
        if cancelled() { return Ok(None); }
        match lock.try_lock() {
            Ok(()) => break,
            Err(fs::TryLockError::WouldBlock) => std::thread::sleep(std::time::Duration::from_millis(25)),
            Err(fs::TryLockError::Error(error)) => return Err(error.into()),
        }
    }
    if cancelled() { return Ok(None); }
    match import_file(state, &library(state), file, name, &cancelled) {
        Err(_) if cancelled() => Ok(None),
        result => result.map(Some),
    }
}

pub(super) fn import_inbox(state: &Path, inbox: &Path) -> Result<Value, Box<dyn Error>> {
    if !inbox.is_absolute() { return Err("expected an absolute inbox path".into()); }
    let _lock = state_lock(state, "local-books.lock")?;
    let inbox = inbox.join("books");
    fs::create_dir_all(&inbox)?;
    let mut files = Vec::new();
    for entry in fs::read_dir(inbox)? {
        let entry = entry?;
        let path = entry.path();
        if entry.file_type()?.is_file() && file_limit(&path).is_some() {
            files.push(path);
        }
    }
    files.sort_unstable();
    let root = library(state);
    if !files.is_empty() { fs::create_dir_all(&root)?; }
    let (mut added, mut unchanged, mut failed) = (0, 0, 0);
    for file in files {
        match import_file(state, &root, &file, &file, &|| false) {
            Ok(true) => added += 1,
            Ok(false) => unchanged += 1,
            Err(error) => {
                eprintln!("local book import failed for {}: {error}", file.display());
                failed += 1;
            }
        }
    }
    Ok(json!({"added": added, "unchanged": unchanged, "failed": failed}))
}
