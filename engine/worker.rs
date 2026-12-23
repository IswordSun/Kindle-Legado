use futures::{stream, StreamExt};
use reader_core::error::AppError;
use reader_core::kindle_android_chinese as android_chinese;
use reader_core::parser::js::{set_js_engine_timeout_secs, with_reading_context, ReadingInfo};
use reader_core::crawler::fetcher::{SourceHttpBodyTooLarge, SourceHttpIncomplete, SourceHttpRateLimited};
use base64::{engine::general_purpose::STANDARD as BASE64, Engine as _};
use reader_core::service::book_service::{
    BookLoginCheckFailed, BookPageHttpStatus, BookPageWebView, BookRuleJsTimeout, BookScriptNetworkError,
    BookVerificationRequired,
};
use reader_core::{ChapterItem, KindleCacheScope, KindleChapter, ReaderCore, ReaderCoreError, ReaderCoreOptions};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::HashSet;
use std::error::Error;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::net::Ipv4Addr;
use std::os::unix::fs::OpenOptionsExt;
use std::path::{Path, PathBuf};
use tokio::time::{timeout, timeout_at, Duration, Instant};

#[path = "kindle_covers.rs"]
mod covers;
#[path = "kindle_reviews.rs"]
mod reviews;
#[path = "kindle_source_reviews.rs"]
mod source_reviews;
#[path = "kindle_local_books.rs"]
mod local_books;
#[path = "kindle_epub.rs"]
mod epub;
#[path = "kindle_document_import.rs"]
mod document_import;
#[path = "kindle_fb2.rs"]
mod fb2;
#[path = "kindle_mobi.rs"]
mod mobi;
#[path = "kindle_fixed_pages.rs"]
mod fixed_pages;
#[path = "kindle_fixed_epub.rs"]
mod fixed_epub;
#[path = "kindle_source_tools.rs"]
mod source_tools;
#[path = "kindle_maintenance.rs"]
mod maintenance;
#[path = "kindle_app_update.rs"]
mod app_update;
#[path = "kindle_dictionaries.rs"]
mod dictionaries;
#[path = "kindle_upload.rs"]
mod upload;
#[path = "kindle_sync.rs"]
mod sync;
#[path = "kindle_sync_edits.rs"]
mod sync_edits;
#[path = "kindle_sync_annotations.rs"]
mod sync_annotations;
#[path = "kindle_reading_stats.rs"]
mod reading_stats;
#[path = "kindle_shelf_groups.rs"]
mod shelf_groups;
#[path = "kindle_shelf_exchange.rs"]
mod shelf_exchange;
#[path = "kindle_android_annotations.rs"]
mod android_annotations;
#[path = "kindle_shelf_catalog.rs"]
mod shelf_catalog;
#[path = "kindle_book_export.rs"]
mod book_export;
#[path = "kindle_book_link.rs"]
mod book_link;
#[path = "kindle_android_sync.rs"]
mod android_sync;
#[path = "kindle_android_books.rs"]
mod android_books;
#[path = "kindle_android_epub.rs"]
mod android_epub;
#[path = "kindle_android_history.rs"]
mod android_history;
#[path = "kindle_android_typography.rs"]
mod android_typography;
#[path = "kindle_android_replacements.rs"]
mod android_replacements;
use covers::is_cover_file;

const MAX_REQUEST: usize = 1024 * 1024;
const MAX_SOURCE_IMPORT_BYTES: usize = 16 * 1024 * 1024;
const MAX_RESPONSE: usize = 4 * 1024 * 1024;
const MAX_RESULT: usize = MAX_RESPONSE - b"{\"ok\":true,\"result\":}".len();
const SEARCH_CONCURRENCY: usize = 4;
const MAX_SEARCH_HITS: usize = 1024;
const JS_TIMEOUT_SECONDS: u64 = 3;
const MAX_BOOKMARK_CONTEXT: usize = 96; // Matches KL_POSITION_CONTEXT in native/book.h.
const MAX_SHELF_INTRO: usize = 2048;

#[derive(Debug, thiserror::Error)]
#[error("response exceeds 4 MiB")]
struct ChapterEncodingRequired;

#[derive(Default)]
struct ResponseSize(usize);

impl Write for ResponseSize {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        self.0 += bytes.len();
        Ok(bytes.len())
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

fn fits_response(result: &Value) -> Result<bool, serde_json::Error> {
    let mut size = ResponseSize::default();
    serde_json::to_writer(&mut size, result)?;
    Ok(size.0 <= MAX_RESULT)
}

// Older readers expect inline data at each placement. Never let those
// copies crowd out a distinct picture or exceed the previous reply budget.
fn inline_chapter_images(images: &mut Vec<Value>) {
    let used = images.iter().filter_map(|im| im["base64"].as_str()).map(str::len).sum::<usize>();
    let mut remaining = (512usize * 1024).saturating_sub(used);
    for i in 0..images.len() {
        let Some(index) = images[i]["reuse"].as_u64() else { continue; };
        let (prior, tail) = images.split_at_mut(i);
        if let Some(data) = prior.get(index as usize).and_then(|im| im["base64"].as_str())
            .filter(|data| data.len() <= remaining) {
            remaining -= data.len();
            tail[0].as_object_mut().unwrap().remove("reuse");
            tail[0]["base64"] = data.into();
        }
    }
    images.retain(|im| im["base64"].is_string());
}

#[derive(Deserialize)]
#[serde(rename_all = "snake_case")]
enum CacheKind {
    Toc,
    Content,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct OfflineWindow {
    anchor: String,
    count: usize,
}

#[derive(Deserialize)]
#[serde(tag = "op", rename_all = "snake_case", deny_unknown_fields)]
enum Request {
    Import { sources: Value },
    ImportSourcesFile { inbox: PathBuf },
    ImportSourcesUrl { url: String, #[serde(default)] subscribe: bool },
    SourceView { filter: Option<String> },
    SetSourceGroup { sources: Vec<String>, group: String },
    SourceEdit { source: String, revision: Option<String>, field: Option<String>, value: Option<Value> },
    UpdateSettings { hours: Option<u64>, remove: Option<String> },
    UpdateTick { subscription: Option<String> },
    Storage { action: String },
    AppUpdate { #[serde(default)] install: Option<String> },
    Dictionary { action: String, id: Option<String> },
    ImportLocalBooks { inbox: PathBuf },
    UploadBooks { address: Ipv4Addr, netmask: Option<Ipv4Addr> },
    FixedPage { url: String, index: usize, view: fixed_pages::Viewport, #[serde(default)] raw: bool },
    Sources,
    SetSource { source: String, enabled: bool },
    DeleteSources { sources: Vec<String> },
    Search { source: String, key: String, page: i32 },
    TestSource { source: String, key: String },
    SearchSources {
        source: Option<String>, key: String, page: i32,
        #[serde(default, rename = "sourceOffset")]
        source_offset: usize,
        #[serde(default, rename = "sourceResume")]
        source_resume: Option<String>,
        #[serde(default)]
        preview: bool,
    },
    Detail {
        source: String, url: String,
        #[serde(default)] fetch_cover: bool,
        #[serde(default)] from_search: bool,
    },
    PreviewBookLink { text: String },
    Toc {
        source: String,
        url: String,
        book_url: Option<String>,
        book_name: Option<String>,
        book_author: Option<String>,
        offline_window: Option<OfflineWindow>,
        #[serde(default)]
        refresh: bool,
        #[serde(default)]
        include_updates: bool,
        #[serde(default)]
        offline_updates: bool,
    },
    ScanCached { source: String, book_url: Option<String>, toc_url: Option<String>, urls: Vec<String> },
    CheckCached { source: String, book_url: String, toc_url: String, urls: Vec<String> },
    ListCached { source: String, book_url: String, toc_url: String, urls: Vec<String>, limit: usize },
    Content {
        source: String,
        url: String,
        next: Option<String>,
        book_url: Option<String>,
        book_name: Option<String>,
        book_author: Option<String>,
        chapter_name: Option<String>,
        chapter_index: Option<usize>,
        chapter_vip: Option<bool>,
        toc_url: Option<String>,
        shelf_id: Option<String>,
        #[serde(default)]
        cache_only: bool,
        #[serde(default)]
        cached_read: bool,
        #[serde(default)]
        offline_open: bool,
        #[serde(default)]
        refresh: bool,
        #[serde(default)]
        accept_body_base64: bool,
        #[serde(default)]
        accept_image_refs: bool,
        #[serde(default)]
        mark_read: bool,
    },
    ChapterTitlePhoto {
        source: String, url: String, book_url: Option<String>, toc_url: Option<String>,
        book_name: Option<String>, book_author: Option<String>,
        chapter_name: String, chapter_index: Option<i32>, chapter_vip: Option<bool>, next: Option<String>, action: String,
    },
    CacheInfo { source: String, url: String, kind: CacheKind, book_url: Option<String>, toc_url: Option<String> },
    ReviewMarks {
        source: String, url: String, book_url: Option<String>, toc_url: Option<String>,
        book_name: Option<String>, book_author: Option<String>, chapter_name: Option<String>,
        chapter_index: Option<usize>, chapter_vip: Option<bool>, next: Option<String>,
    },
    Reviews { url: String, paragraph: u32, page: u32, source: Option<String>, book_url: Option<String>,
        reply_to: Option<source_reviews::ReplyTarget> },
    ReviewReplies { url: String, comment: u32, page: u32 },
    ClearBookCache { id: String, binding: String, progress: PathBuf },
    Shelf,
    ShelfView,
    ReadingStatistics,
    AndroidTypography { inbox: PathBuf, exchange: android_typography::Exchange },
    RefreshShelfCatalog { id: String, binding: String, #[serde(default)] batch: bool },
    SetShelfRefresh { id: String, binding: String, skip: bool },
    ExportCachedBook { id: String, binding: String, inbox: PathBuf, format: book_export::Format },
    ListAndroidBooks { config: PathBuf, folder: Vec<String>, offset: usize, page_size: Option<usize> },
    ListAndroidProgress { config: PathBuf, offset: usize },
    ImportAndroidBook { config: PathBuf, path: Vec<String>, #[serde(default)] report_progress: bool },
    DownloadAllCloudBooks { config: PathBuf, folder: Vec<String>, #[serde(default)] report_progress: bool },
    UploadAndroidBook { config: PathBuf, id: String, binding: String },
    ShelfEdit { edit: shelf_groups::Edit },
    ShelfExchange { inbox: PathBuf, progress: Option<PathBuf>, exchange: shelf_exchange::Exchange },
    CheckWebdav { config: PathBuf },
    ResumeWebdavBook { config: PathBuf, progress: PathBuf, id: String, binding: String },
    SyncWebdav { config: PathBuf, progress: PathBuf, #[serde(default)] background: bool,
        #[serde(default)] shelf_data: bool, #[serde(default)] checkpoint: bool },
    TransferWebdavBook { config: PathBuf, progress: PathBuf, id: String, binding: String, upload: bool,
        #[serde(default)] temporary: bool },
    KeepWebdavBook { id: String, binding: String },
    PublishWebdavBooks { config: PathBuf },
    AndroidProgress { config: PathBuf, progress: PathBuf, id: String, binding: String, push: bool, confirm: Option<String>,
        pairing: Option<android_sync::Pairing>, #[serde(default)] auto_sync: bool, auto_profile: Option<String> },
    SyncPositions { id: String, binding: String, progress: PathBuf },
    ChooseSyncPosition { id: String, binding: String, progress: PathBuf, revision: String },
    RestoreReadingPosition { id: String, binding: String, progress: PathBuf, token: String },
    ShelfCover { id: String, binding: String },
    SetShelfCover { id: String, binding: String, inbox: PathBuf, edit: ShelfCoverEdit },
    ShelfIntro { id: String, binding: String, #[serde(default)] full: bool },
    ShelfDetails { id: String, binding: String, progress: Option<PathBuf>, #[serde(default)] full_art: bool },
    RepairIllustrations { id: String, binding: String, index: usize, token: String },
    AddBook { book: ShelfBook },
    MarkBookOpened { id: String, binding: String },
    RemoveBook { id: String, binding: String, #[serde(default)] delete_local: bool },
    SwitchBook { id: String, current: BookBinding, target: BookBinding },
    SwitchSources {
        id: String,
        #[serde(default, rename = "sourceOffset")]
        source_offset: usize,
        #[serde(default, rename = "sourceResume")]
        source_resume: Option<String>,
    },
    PrepareSwitch { id: String, source: String, url: String, progress: PathBuf },
    BatchSwitchBook { id: String, binding: String, source: String, progress: PathBuf },
    ReadSwitch {
        id: String,
        binding: String,
        target: BookBinding,
        chapter: String,
        progress: PathBuf,
        manual: bool,
    },
}

#[derive(Deserialize)]
#[serde(tag = "action", rename_all = "snake_case", deny_unknown_fields)]
enum ShelfCoverEdit { Choose { name: String }, Reset }

#[derive(Clone, Deserialize, PartialEq, Serialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
struct BookBinding {
    source: String,
    book_url: String,
    toc_url: String,
}

impl BookBinding {
    fn validate(&self) -> Result<(), Box<dyn Error>> {
        if self.source == local_books::SOURCE {
            local_books::book_hash(&self.book_url)?;
            if self.book_url != self.toc_url { return Err("invalid local book catalog".into()); }
            return Ok(());
        }
        json_source_name(&self.source)?;
        if self.source.len() >= 256 || self.book_url.is_empty() || self.book_url.len() >= 4096 ||
            self.toc_url.is_empty() || self.toc_url.len() >= 4096 ||
            self.book_url.contains('\0') || self.toc_url.contains('\0') {
            return Err("invalid shelf binding".into());
        }
        Ok(())
    }

    fn same_book(&self, other: &Self) -> bool {
        self.source == other.source && self.book_url == other.book_url
    }

    fn id(&self) -> Result<String, serde_json::Error> {
        let identity = serde_json::to_string(&(&self.source, &self.book_url))?;
        Ok(reader_core::util::hash::md5_hex(&identity))
    }
}

#[derive(Clone, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
struct ShelfBook {
    #[serde(default)]
    id: String,
    #[serde(flatten)]
    binding: BookBinding,
    name: String,
    author: String,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    previous_bindings: Vec<BookBinding>,
    #[serde(default, skip_serializing_if = "is_unopened")]
    last_opened: u64,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    cover_file: Option<String>,
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    skip_shelf_refresh: bool,
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    cloud_only: bool,
}

fn is_unopened(sequence: &u64) -> bool {
    *sequence == 0
}

impl ShelfBook {
    fn owns(&self, binding: &BookBinding) -> bool {
        self.binding.same_book(binding) || self.previous_bindings.iter().any(|previous| previous.same_book(binding))
    }

    fn response(&self, cover_directory: Option<&Path>) -> Result<Value, serde_json::Error> {
        let mut value = serde_json::to_value(self)?;
        value["bindingId"] = Value::String(self.binding.id()?);
        if self.cloud_only { value["remoteFile"] = Value::Bool(true); }
        if let Some(file) = cover_directory.and_then(|directory| covers::custom_cover(directory, &self.id)) {
            value["coverFile"] = Value::String(file);
        }
        Ok(value)
    }
}

enum ShelfUpdate {
    Read,
    Add(ShelfBook),
    Open { id: String, binding: Option<String> },
    KeepLocal { id: String, binding: String },
    Switch {
        id: String,
        current: BookBinding,
        target: BookBinding,
        bookmark: Option<(PathBuf, Bookmark)>,
    },
}

#[derive(Deserialize, PartialEq, Serialize)]
struct Bookmark {
    version: u8,
    source: String,
    toc: String,
    chapter: String,
    document: String,
    offset: usize,
    px: u8,
    #[serde(default, skip_serializing_if = "Value::is_null")]
    context: Value,
    // Local reader hint. A missing or malformed hint must not invalidate the bookmark.
    #[serde(default, skip_serializing_if = "Value::is_null")]
    relocated: Value,
    #[serde(default, rename = "finishedChapter", skip_serializing_if = "Option::is_none")]
    finished_chapter: Option<String>,
}

impl Bookmark {
    fn relocated_from(&self, document: &str, offset: usize) -> bool {
        let hint = &self.relocated;
        self.document != document &&
            hint["atDocument"].as_str() == Some(&self.document) &&
            hint["atOffset"].as_u64() == Some(self.offset as u64) &&
            hint["document"].as_str() == Some(document) &&
            hint["offset"].as_u64() == Some(offset as u64)
    }

    fn same_passage(&self, other: &Self) -> bool {
        (self.document == other.document && self.offset == other.offset) ||
            self.relocated_from(&other.document, other.offset) ||
            other.relocated_from(&self.document, self.offset)
    }
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
struct SearchHit {
    name: String,
    author: String,
    source: String,
    source_name: String,
    book_url: String,
}

fn read_shelf(state: &Path) -> Result<Vec<ShelfBook>, Box<dyn Error>> {
    read_shelf_file(&state.join("kindle-shelf.json"))
}

fn read_shelf_file(path: &Path) -> Result<Vec<ShelfBook>, Box<dyn Error>> {
    match File::open(path) {
        Ok(file) => {
            let mut data = Vec::new();
            file.take((MAX_RESPONSE + 1) as u64).read_to_end(&mut data)?;
            if data.len() > MAX_RESPONSE {
                return Err("shelf is too large".into());
            }
            Ok(serde_json::from_slice(&data)?)
        }
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(Vec::new()),
        Err(error) => Err(error.into()),
    }
}

fn shelf_response(state: &Path, books: &mut [ShelfBook]) -> Result<Value, Box<dyn Error>> {
    books.sort_by_key(|book| std::cmp::Reverse(book.last_opened));
    let directory = state.join("covers");
    let directory = directory.is_dir().then_some(directory.as_path());
    let mut rows = books.iter().map(|book| book.response(directory)).collect::<Result<Vec<_>, _>>()?;
    shelf_catalog::decorate(state, &mut rows);
    let mut result = Value::Array(rows);
    sync::decorate(state, &mut result);
    Ok(result)
}

fn open_state_lock(state: &Path, name: &str) -> io::Result<File> {
    OpenOptions::new().read(true).write(true).create(true).truncate(false).open(state.join(name))
}

fn state_lock(state: &Path, name: &str) -> io::Result<File> {
    let lock = open_state_lock(state, name)?;
    lock.lock()?;
    Ok(lock)
}

fn update_shelf(state: &Path, update: ShelfUpdate) -> Result<Value, Box<dyn Error>> {
    let _lock = state_lock(state, "kindle-shelf.lock")?;
    update_shelf_locked(state, update)
}

fn update_shelf_locked(state: &Path, update: ShelfUpdate) -> Result<Value, Box<dyn Error>> {
    let mut books = read_shelf(state)?;
    let mut bookmark = None;
    // Older readers send the shelf ID with the chapter request and sync it when saving the bookmark.
    let persist = !matches!(&update, ShelfUpdate::Open { binding: None, .. });
    let adding = matches!(&update, ShelfUpdate::Add(book) if !book.cloud_only);
    let updated = match update {
        ShelfUpdate::Read => return shelf_response(state, &mut books),
        ShelfUpdate::Add(mut book) => {
            book.binding.validate()?;
            book.cover_file = book.cover_file.filter(|name| is_cover_file(name));
            if book.name.trim().is_empty() || book.name.len() >= 256 || book.author.len() >= 256 ||
                book.name.contains('\0') || book.author.contains('\0') {
                return Err("invalid shelf book".into());
            }
            let existing = if let Some(index) = books.iter().position(|row| row.owns(&book.binding)) {
                Some(books.remove(index))
            } else {
                restore_removed_book(state, &books, &book.binding)?
            };
            if let Some(mut existing) = existing {
                if existing.binding.same_book(&book.binding) {
                    existing.name = book.name;
                    existing.author = book.author;
                    if book.cover_file.is_some() { existing.cover_file = book.cover_file; }
                    existing.cloud_only &= book.cloud_only;
                }
                existing
            } else {
                book.id = book.binding.id()?;
                book.previous_bindings.clear();
                book.last_opened = 0;
                book
            }
        }
        ShelfUpdate::KeepLocal { id, binding } => {
            let book = books.iter_mut().find(|book| book.id == id).ok_or("shelf book is missing")?;
            if book.binding.source != local_books::SOURCE || book.binding.id()? != binding {
                return Err("book source changed before saving offline".into());
            }
            let hash = local_books::book_hash(&book.binding.book_url)?;
            if !local_books::library(state).join(hash).is_dir() {
                return Err("cloud reading cache is missing".into());
            }
            book.cloud_only = false;
            save_shelf_file(&state.join("kindle-shelf.json"), &books, None, true)?;
            return Ok(json!({"status": "downloaded"}));
        }
        ShelfUpdate::Open { id, binding } => {
            let index = books.iter().position(|book| book.id == id).ok_or("shelf book is missing")?;
            if let Some(binding) = binding {
                if books[index].binding.id()? != binding {
                    return Err("book source changed before opening".into());
                }
            }
            let latest = books.iter().map(|book| book.last_opened).max().unwrap_or(0);
            let opened_at = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH)
                .ok().and_then(|elapsed| u64::try_from(elapsed.as_millis()).ok()).unwrap_or(0);
            let mut book = books.remove(index);
            book.last_opened = opened_at.max(latest.checked_add(1).ok_or("shelf order overflow")?);
            book
        }
        ShelfUpdate::Switch { id, current, target, bookmark: new_bookmark } => {
            if current.source == local_books::SOURCE || target.source == local_books::SOURCE {
                return Err("local books have no alternate source".into());
            }
            target.validate()?;
            let index = books.iter().position(|row| row.id == id && row.binding == current)
                .ok_or("book source changed before the switch")?;
            if current.same_book(&target) {
                return Err("choose a different book source".into());
            }
            if books.iter().any(|row| row.id != id && row.owns(&target)) {
                return Err("the target already belongs to a different shelf book".into());
            }
            let mut book = books.remove(index);
            book.previous_bindings.retain(|binding| !binding.same_book(&target));
            book.previous_bindings.push(std::mem::replace(&mut book.binding, target));
            bookmark = new_bookmark;
            book
        }
    };
    let result = updated.response(Some(&state.join("covers")))?;
    books.insert(0, updated);
    save_shelf_file(&state.join("kindle-shelf.json"), &books, bookmark, persist)?;
    if adding {
        sync_edits::membership(state, sync_edits::BOOKS, vec![books[0].binding.id()?], false)?;
    }
    Ok(result)
}

async fn shelf_cover(core: &ReaderCore, state: &Path, id: &str, binding: &str)
    -> Result<Value, Box<dyn Error>>
{
    let books = read_shelf(state)?;
    let book = books.iter().find(|book| book.id == id).ok_or("shelf book is missing")?;
    book.binding.validate()?;
    if book.binding.id()? != binding { return Err("book source changed before loading cover".into()); }
    let directory = state.join("covers");
    if let Some(file) = covers::custom_cover(&directory, id) { return Ok(json!({"coverFile": file})); }
    if book.binding.source == local_books::SOURCE { return Ok(json!({})); }
    if let Some(file) = covers::saved_cover(state, book.cover_file.as_deref()) {
        return Ok(json!({"coverFile": file}));
    }
    let source = &book.binding.source;
    let url = &book.binding.book_url;
    let detail = timeout(Duration::from_secs(4), core.book_info(source, url, None)).await.ok().and_then(Result::ok);
    let cover = covers::find(core, source, url, &book.name, &book.author,
        detail.as_ref().and_then(|info| info.cover_url.as_deref())).await;
    let Some(cover) = cover else { return Ok(json!({})); };

    // The book can be removed or switched while its cover is downloading.
    let _lock = state_lock(state, "kindle-shelf.lock")?;
    let mut books = read_shelf(state)?;
    let Some(latest) = books.iter_mut().find(|book| book.id == id) else { return Ok(json!({})); };
    if latest.binding.id()? != binding || latest.name != book.name || latest.author != book.author {
        return Ok(json!({}));
    }
    if let Some(file) = covers::custom_cover(&directory, id) { return Ok(json!({"coverFile": file})); }
    if latest.cover_file != book.cover_file {
        if let Some(file) = covers::saved_cover(state, latest.cover_file.as_deref()) {
            return Ok(json!({"coverFile": file}));
        }
    }
    latest.cover_file = Some(cover.clone());
    save_shelf_file(&state.join("kindle-shelf.json"), &books, None, true)?;
    Ok(json!({"coverFile": cover}))
}

fn set_shelf_cover(state: &Path, inbox: &Path, id: &str, binding: &str, edit: ShelfCoverEdit)
    -> Result<Value, Box<dyn Error>>
{
    let file = covers::custom_name(id).ok_or("invalid shelf book identifier")?;
    let bytes = match edit {
        ShelfCoverEdit::Choose { name } => match covers::read_custom_cover(inbox, &name) {
            Some(bytes) => Some(bytes),
            None => return Ok(json!({"status":"invalid_image"})),
        },
        ShelfCoverEdit::Reset => None,
    };
    let _lock = state_lock(state, "kindle-shelf.lock")?;
    let books = read_shelf(state)?;
    let Some(book) = books.iter().find(|row| row.id == id) else { return Ok(json!({"status":"changed"})); };
    if book.binding.id()? != binding { return Ok(json!({"status":"changed"})); }
    let directory = state.join("covers");
    let path = directory.join(&file);
    if let Some(bytes) = bytes {
        sync::save_bytes(&path, &bytes)?;
        sync_edits::cover_changed(state, binding, Some(&bytes))?;
        return Ok(json!({"status":"saved", "coverFile":file}));
    }
    match fs::remove_file(path) {
        Ok(()) => { File::open(&directory)?.sync_all()?; sync_kindle_fat(&directory)?; }
        Err(error) if error.kind() == io::ErrorKind::NotFound => (),
        Err(error) => return Err(error.into()),
    }
    sync_edits::cover_changed(state, binding, None)?;
    Ok(json!({"status":"reset", "coverFile":book.cover_file}))
}

fn plain_intro(raw: &str) -> Option<String> {
    let fragment = scraper::Html::parse_fragment(&raw[..raw.floor_char_boundary(32 * 1024)]);
    let mut text = String::new();
    for node in fragment.root_element().descendants() {
        if let Some(element) = node.value().as_element() {
            if matches!(element.name(), "br" | "p" | "div" | "li") { text.push(' '); }
        } else if let Some(part) = node.value().as_text() {
            if !node.ancestors().any(|parent| parent.value().as_element()
                .is_some_and(|element| matches!(element.name(), "script" | "style"))) {
                text.push_str(part);
            }
        }
    }
    text.retain(|ch| !ch.is_control() || ch.is_whitespace());
    let text = text.split_whitespace().collect::<Vec<_>>().join(" ");
    let text = text.strip_prefix("简介：").or_else(|| text.strip_prefix("简介:")).unwrap_or(&text).trim();
    (!text.is_empty()).then(|| text[..text.floor_char_boundary(MAX_SHELF_INTRO)].to_owned())
}

async fn alternate_intro(core: &ReaderCore, book: &ShelfBook) -> Option<String> {
    let title = title_key(&book.name);
    let author = title_key(&book.author);
    if title.is_empty() || author.is_empty() { return None; }
    let sources = core.list_sources().await.ok()?.into_iter().filter(|source| source.enabled &&
        source.file_name != book.binding.source && json_source_name(&source.file_name).is_ok());
    let mut jobs = stream::iter(sources).map(|source| {
        let (title, author) = (&title, &author);
        async move {
            let hits = core.search(&source.file_name, &book.name, 1, None).await.ok()?;
            let matches = hits.iter().filter(|hit| title_key(&hit.name) == *title &&
                (hit.author.trim().is_empty() || title_key(&hit.author) == *author));
            for hit in matches.take(2) {
                let Ok(detail) = core.book_info(&source.file_name, &hit.book_url, None).await else { continue; };
                if title_key(&detail.name) == *title && title_key(&detail.author) == *author {
                    if let Some(intro) = detail.intro.as_deref().and_then(plain_intro) { return Some(intro); }
                }
            }
            None
        }
    }).buffer_unordered(SEARCH_CONCURRENCY);
    while let Some(intro) = jobs.next().await {
        if intro.is_some() { return intro; }
    }
    None
}

async fn shelf_intro(core: &ReaderCore, state: &Path, id: &str, binding: &str, full: bool)
    -> Result<Value, Box<dyn Error>>
{
    let books = read_shelf(state)?;
    let book = books.iter().find(|book| book.id == id).ok_or("shelf book is missing")?;
    book.binding.validate()?;
    if book.binding.id()? != binding { return Err("book source changed before loading introduction".into()); }
    if !full && book.last_opened == 0 { return Ok(json!({})); }
    let reply = |text: &str| json!({"intro": if full { text } else { &text[..text.floor_char_boundary(512)] }});
    let identity = serde_json::to_string(&(binding, &book.name, &book.author))?;
    let key = reader_core::util::hash::md5_hex(&identity);
    let path = state.join("reader/cache/intros").join(format!("{key}.json"));
    if let Ok(Some(text)) = sync::load::<String>(&path, MAX_SHELF_INTRO * 2 + 2) {
        if !text.is_empty() && text.len() <= MAX_SHELF_INTRO && !text.contains('\0') {
            return Ok(reply(&text));
        }
    }
    let intro = if book.binding.source == local_books::SOURCE {
        let hash = local_books::book_hash(&book.binding.book_url)?;
        let path = local_books::library(state).join(hash).join("book.epub");
        epub::description(&path).ok().flatten().as_deref().and_then(plain_intro)
    } else {
        let detail = timeout(Duration::from_secs(4), core.book_info(
            &book.binding.source, &book.binding.book_url, None)).await.ok().and_then(Result::ok);
        match detail.and_then(|detail| detail.intro.as_deref().and_then(plain_intro)) {
            Some(intro) => Some(intro),
            None => timeout(Duration::from_secs(4), alternate_intro(core, book)).await.ok().flatten(),
        }
    };
    let Some(intro) = intro else { return Ok(json!({})); };
    if let Err(error) = sync::save(&path, &intro) {
        eprintln!("could not save shelf introduction: {error}");
    }
    Ok(reply(&intro))
}

fn sync_published_shelf_file(path: &Path) -> io::Result<()> {
    let parent = path.parent().ok_or_else(|| io::Error::other("shelf file has no parent directory"))?;
    File::open(path)?.sync_all()?;
    File::open(parent)?.sync_all()?;
    sync_kindle_fat(path)
}

fn save_shelf_file(path: &Path, books: &[ShelfBook], bookmark: Option<(PathBuf, Bookmark)>, persist: bool)
    -> Result<(), Box<dyn Error>>
{
    let bytes = serde_json::to_vec(books)?;
    // Reserve space for the binding IDs and conflict flags added to the shelf response.
    if bytes.len() + books.len() * 67 + 32 > MAX_RESPONSE {
        return Err("shelf is too large".into());
    }
    let staging = path.with_extension("new");
    let saved = (|| -> Result<(), Box<dyn Error>> {
        let mut file = File::create(&staging)?;
        file.write_all(&bytes)?;
        file.sync_all()?;
        if let Some((path, position)) = bookmark {
            let temp = path.with_extension("switch.tmp");
            let saved = (|| -> Result<(), Box<dyn Error>> {
                let mut file = OpenOptions::new().write(true).create(true).truncate(true).mode(0o600).open(&temp)?;
                serde_json::to_writer(&mut file, &position)?;
                file.sync_all()?;
                fs::rename(&temp, &path)?;
                sync_published_shelf_file(&path)?;
                Ok(())
            })();
            if saved.is_err() {
                let _ = fs::remove_file(&temp);
            }
            saved?;
        }
        fs::rename(&staging, path)?;
        // The staged file is already durable. Commit its new name even on
        // book open, keeping the more expensive volume flush off that path.
        let parent = path.parent().ok_or_else(|| io::Error::other("shelf file has no parent directory"))?;
        File::open(parent)?.sync_all()?;
        if persist { sync_kindle_fat(path)?; }
        Ok(())
    })();
    if saved.is_err() {
        let _ = fs::remove_file(&staging);
    }
    saved
}

fn restore_removed_book(state: &Path, books: &[ShelfBook], binding: &BookBinding)
    -> Result<Option<ShelfBook>, Box<dyn Error>>
{
    let removed = read_shelf_file(&state.join("kindle-shelf-removed.json"))?;
    let Some(mut book) = removed.into_iter().find(|book| book.owns(binding)) else { return Ok(None) };
    if books.iter().any(|row| row.id == book.id) { return Ok(None); }
    if books.iter().any(|row| row.owns(&book.binding)) {
        book.binding = binding.clone();
    }
    book.previous_bindings.retain(|old| !old.same_book(&book.binding) &&
        !books.iter().any(|row| row.owns(old)));
    book.last_opened = 0;
    Ok(Some(book))
}

fn remove_shelf_books(state: &Path, targets: &[shelf_groups::BookRef], delete_local: bool)
    -> Result<Value, Box<dyn Error>>
{
    let _webdav = if delete_local { Some(state_lock(state, "kindle-webdav.lock")?) } else { None };
    let _local_books = if delete_local { Some(state_lock(state, "local-books.lock")?) } else { None };
    let _lock = state_lock(state, "kindle-shelf.lock")?;
    let shelf = state.join("kindle-shelf.json");
    let mut books = read_shelf(state)?;
    let targets = shelf_groups::matching_books(&books, targets, true)?;
    if targets.is_empty() {
        if shelf.try_exists()? { sync_published_shelf_file(&shelf)?; }
        if delete_local { return Ok(json!({"deletedLocal":true})); }
        return shelf_response(state, &mut books);
    }
    if delete_local {
        let book = books.iter().find(|book| targets.contains(&book.id)).expect("matched shelf book");
        if targets.len() != 1 || book.binding.source != local_books::SOURCE {
            return Err("only one local book can be deleted".into());
        }
        let reading = open_state_lock(state, "kindle-reading.lock")?;
        reading.try_lock()?;
        local_books::delete_copy(state, &book.binding.book_url)?;
    }
    let path = state.join("kindle-shelf-removed.json");
    let mut removed = read_shelf_file(&path)?;
    removed.retain(|row| !targets.contains(&row.id));
    let (remaining, archived): (Vec<_>, Vec<_>) = books.into_iter().partition(|book| !targets.contains(&book.id));
    books = remaining;
    let bindings = archived.iter().flat_map(|book| std::iter::once(&book.binding).chain(&book.previous_bindings))
        .map(BookBinding::id).collect::<Result<Vec<_>, _>>()?;
    removed.splice(0..0, archived);
    // Publish the retained identity first. A failed shelf write leaves the live entry in place.
    save_shelf_file(&path, &removed, None, true)?;
    save_shelf_file(&shelf, &books, None, true)?;
    if delete_local { return Ok(json!({"deletedLocal":true})); }
    sync_edits::membership(state, sync_edits::BOOKS, bindings, true)?;
    shelf_response(state, &mut books)
}

fn json_source_name(name: &str) -> Result<&str, Box<dyn Error>> {
    if !name.ends_with(".legado.json") || name.contains(['/', '\\', '\0']) {
        return Err("expected an imported Legado JSON source name".into());
    }
    Ok(name)
}

fn reading_info(name: &str, author: &str) -> ReadingInfo {
    ReadingInfo { name: name.to_owned(), author: author.to_owned(), ..Default::default() }
}

fn catalog_info(name: &str, author: &str, chapters: &[ChapterItem], index: usize) -> ReadingInfo {
    let chapter = &chapters[index];
    ReadingInfo {
        chapter_title: chapter.name.clone(), chapter_index: index,
        is_vip: chapter.is_vip.or(chapter.vip).unwrap_or(false),
        next_chapter: Some(chapters.get(index + 1).unwrap_or(&chapters[0]).url.clone()),
        ..reading_info(name, author)
    }
}

fn validate_toc(chapters: &[ChapterItem]) -> Result<(), ReaderCoreError> {
    if chapters.is_empty() || chapters.len() > 16384 || chapters.iter().any(|chapter| {
        chapter.url.is_empty() || chapter.url.len() >= 4096 || chapter.url.contains('\0')
    }) || serde_json::to_vec(chapters)?.len() > MAX_RESPONSE - 32 {
        return Err(AppError::BadRequest("directory does not fit on Kindle".into()).into());
    }
    Ok(())
}

async fn source_test_step<T>(
    deadline: Instant,
    step: impl std::future::Future<Output = Result<T, ReaderCoreError>>,
) -> Result<T, &'static str> {
    match timeout_at(deadline, step).await {
        Ok(result) => result.map_err(|error| error_code(&error)),
        Err(_) => Err("SOURCE_TEST_TIMEOUT"),
    }
}

async fn test_source(core: &ReaderCore, source: &str, key: &str) -> Result<Value, Box<dyn Error>> {
    let source = json_source_name(source)?;
    let key = key.trim();
    if key.is_empty() {
        return Err("source test requires a keyword".into());
    }
    let deadline = Instant::now() + Duration::from_secs(24);
    if !core.list_sources().await?.iter().any(|item| item.file_name == source && item.enabled) {
        return Ok(json!({"passed": 0, "failure": "SOURCE_NOT_FOUND"}));
    }

    let mut passed = 0;
    let mut book_title = String::new();
    let mut chapter_title = String::new();
    let mut chapter_count = 0;
    let usable_url = |url: &str| !url.trim().is_empty() && url.len() < 4096 && !url.contains('\0');
    let sample_title = |title: &str| -> String {
        title.chars().filter(|c| !c.is_control()).take(60).collect()
    };
    let tested = async {
        let books = source_test_step(deadline, core.search(source, key, 1, None)).await?;
        let wanted = title_key(key);
        let sample = books.iter().filter(|book| !book.name.trim().is_empty() && usable_url(&book.book_url))
            .min_by_key(|book| title_key(&book.name) != wanted)
            .ok_or("SOURCE_TEST_NO_BOOK")?;
        book_title = sample_title(&sample.name);
        passed += 1;

        let detail = source_test_step(deadline, core.kindle_book_info_from_search(source, &sample.book_url)).await?;
        let book_url = detail.book_url.as_deref().unwrap_or(&sample.book_url);
        let toc_url = detail.toc_url.as_deref().filter(|url| !url.trim().is_empty()).unwrap_or(book_url);
        if detail.name.trim().is_empty() || !usable_url(book_url) || !usable_url(toc_url) {
            return Err("SOURCE_TEST_NO_DETAIL");
        }
        book_title = sample_title(&detail.name);
        passed += 1;

        let chapters = source_test_step(deadline, with_reading_context(Some(book_url), Some(toc_url), None,
            reading_info(&detail.name, &detail.author), core.kindle_live_toc(source, toc_url))).await?;
        validate_toc(&chapters).map_err(|_| "SOURCE_TEST_NO_TOC")?;
        chapter_count = chapters.len();
        passed += 1;

        let index = chapters.iter().position(|chapter| chapter.is_vip != Some(true)).ok_or("SOURCE_TEST_PAID")?;
        let chapter = &chapters[index];
        chapter_title = sample_title(&chapter.name);
        let info = catalog_info(&detail.name, &detail.author, &chapters, index);
        let next = info.next_chapter.clone();
        let body = source_test_step(deadline, with_reading_context(Some(book_url), Some(toc_url), Some(&chapter.url),
            info, core.kindle_live_chapter(source, &chapter.url, next.as_deref(), &chapters))).await?;
        if body.trim().is_empty() {
            return Err("SOURCE_TEST_NO_CONTENT");
        }
        passed += 1;
        Ok(())
    }.await;
    Ok(json!({
        "passed": passed, "failure": tested.err(), "book": book_title,
        "chapter": chapter_title, "chapters": chapter_count,
    }))
}

#[derive(Default)]
struct SearchBatch<'a> {
    offset: usize,
    preview: bool,
    resume: Option<&'a str>,
}

// One byte per source in the sorted, enabled list. Keep this in the current
// screen only. A changed query, page, binding or source list invalidates it.
const MAX_RESUME_SOURCES: usize = 16384;
const SEARCH_PENDING: u8 = b'p';
const SEARCH_DELIVERED: u8 = b's';
const SEARCH_ERRORS: [(&str, &str); 8] = [
    ("WEBVIEW_REQUIRED", "webViewRequired"),
    ("SCRIPT_TIMEOUT", "jsTimedOut"),
    ("SOURCE_LOGIN_REQUIRED", "loginRequired"),
    ("SOURCE_VERIFICATION_REQUIRED", "verificationRequired"),
    ("SOURCE_LOGIN_CHECK_FAILED", "loginCheckFailed"),
    ("SOURCE_PAGE_TOO_LARGE", "oversizedResponses"),
    ("SOURCE_PAGE_INCOMPLETE", "incompleteResponses"),
    ("RATE_LIMITED", "rateLimited"),
];

fn search_cursor(context: &sha2::Sha256, states: &[u8]) -> String {
    use sha2::Digest;
    let id = context.clone().chain_update(states).finalize();
    format!("{id:x}{}", std::str::from_utf8(states).expect("ASCII search states"))
}

fn resume_states(context: &sha2::Sha256, token: &str, states: &mut [u8]) {
    let Some(saved) = token.as_bytes().get(64..) else { return };
    if saved.len() != states.len() || !saved.is_ascii() || search_cursor(context, saved) != token {
        return;
    }
    // Complete outstanding work before retrying failures, even if a slow
    // source preceded a fast one. Never spend each deadline on the same errors.
    if saved.contains(&SEARCH_PENDING) {
        states.copy_from_slice(saved);
    } else {
        for (state, &old) in states.iter_mut().zip(saved) {
            if old == SEARCH_DELIVERED { *state = old; }
        }
    }
}

async fn search_hits(
    core: &ReaderCore, source: Option<&str>, key: &str, page: i32, alternate: Option<&ShelfBook>,
    batch: SearchBatch<'_>,
)
    -> Result<Value, Box<dyn Error>>
{
    if key.trim().is_empty() || page < 1 {
        return Err("search requires a keyword and a positive page".into());
    }
    let source = source.map(json_source_name).transpose()?;
    let mut sources: Vec<_> = core.list_sources().await?.into_iter().filter(|item| {
        item.enabled && json_source_name(&item.file_name).is_ok() &&
            alternate.is_none_or(|book| book.binding.source != item.file_name) &&
            source.is_none_or(|selected| selected == item.file_name)
    }).collect();
    if source.is_some() && sources.is_empty() {
        return Err("source is disabled or missing".into());
    }
    sources.sort_by(|a, b| a.name.cmp(&b.name).then_with(|| a.file_name.cmp(&b.file_name)));
    let start = if batch.resume.is_none() && batch.offset < sources.len() { batch.offset } else { 0 };
    let total = sources.len() - start;
    let mut states = vec![SEARCH_PENDING; total];
    let resumable = start == 0 && source.is_none() && (2..=MAX_RESUME_SOURCES).contains(&total) &&
        (batch.preview || batch.resume.is_some() || alternate.is_some());
    let mut context = sha2::Sha256::default();
    if resumable {
        use sha2::Digest;
        let binding = alternate.map(|b| (&b.id, &b.author, &b.binding.source));
        context.update(serde_json::to_vec(&(key, page, binding))?);
        for item in &sources {
            context.update(serde_json::to_vec(&(&item.file_name, &item.name, item.file_size, item.modified_at))?);
        }
        if let Some(token) = batch.resume {
            resume_states(&context, token, &mut states);
        }
    }
    let reserve = if resumable { total + 1024 } else { 1024 };
    let per_source = Duration::from_secs(if source.is_some() { 15 } else { 8 });
    let deadline = Instant::now() + Duration::from_secs(24);
    let pending = sources.into_iter().skip(start).enumerate().zip(states.clone())
        .filter_map(|(job, state)| (state == SEARCH_PENDING).then_some(job));
    let mut jobs = stream::iter(pending).map(|(index, item)| async move {
        let result = timeout(per_source, core.search(&item.file_name, key, page, None)).await;
        (index, item, result)
    }).buffer_unordered(SEARCH_CONCURRENCY);

    let mut hits: Vec<(usize, SearchHit)> = Vec::new();
    let mut encoded_bytes = 0;
    let mut truncated = false;
    // Allow fast sources to finish together. A slow batch can cause at most one
    // intermediate e-ink refresh. Keep its requests alive and its deadline fixed.
    let mut preview_at = deadline;
    'sources: loop {
        let (index, item, result) = match timeout_at(preview_at, jobs.next()).await {
            Ok(Some(job)) => job,
            Err(_) if preview_at < deadline && Instant::now() < deadline => {
                hits.sort_by_key(|(index, _)| *index);
                let books: Vec<_> = hits.iter().take(32).map(|(_, hit)| hit).collect();
                let mut frame = json!({"preview": true, "books": books});
                if resumable {
                    let mut shown = states.clone();
                    // A source with even one undisplayed hit must be replayed
                    // if the reader stops before the final response.
                    for (index, _) in &hits[books.len()..] { shown[*index] = SEARCH_PENDING; }
                    frame["sourceResume"] = json!(search_cursor(&context, &shown));
                }
                write_frame(Ok(frame))?;
                preview_at = deadline;
                continue;
            }
            _ => break,
        };
        let books = match result {
            Ok(Ok(books)) => books,
            failure => {
                let code = match failure {
                    Ok(Err(error)) => error_code(&error),
                    _ => "",
                };
                states[index] = SEARCH_ERRORS.iter().position(|&(name, _)| name == code)
                    .map_or(b'x', |n| b'0' + n as u8);
                continue;
            }
        };
        let before = hits.len();
        let mut seen = HashSet::new();
        for mut book in books {
            if book.name.trim().is_empty() || book.book_url.is_empty() || book.book_url.len() >= 4096 ||
                alternate.is_some_and(|old| title_key(&old.name) != title_key(&book.name) ||
                    (!old.author.trim().is_empty() && !book.author.trim().is_empty() &&
                        title_key(&old.author) != title_key(&book.author))) ||
                !seen.insert(book.book_url.clone()) {
                continue;
            }
            book.name.truncate(book.name.floor_char_boundary(255));
            book.author.truncate(book.author.floor_char_boundary(255));
            let hit = SearchHit {
                name: book.name, author: book.author, book_url: book.book_url,
                source: item.file_name.clone(),
                source_name: item.name[..item.name.floor_char_boundary(255)].to_owned(),
            };
            let size = serde_json::to_vec(&hit)?.len() + 1;
            if hits.len() >= MAX_SEARCH_HITS || encoded_bytes + size > MAX_RESPONSE - reserve {
                if resumable && before > 0 {
                    // Preserve the source boundary for a continuation. The first
                    // source alone can still exceed the per-response safety cap.
                    hits.truncate(before);
                    break 'sources;
                }
                truncated = true;
                break;
            }
            if batch.preview && total > 1 && hits.is_empty() {
                preview_at = deadline.min(Instant::now() + Duration::from_millis(350));
            }
            hits.push((index, hit));
            encoded_bytes += size;
        }
        states[index] = SEARCH_DELIVERED;
        if resumable && hits.len() >= MAX_SEARCH_HITS { break; }
    }
    hits.sort_by_key(|(index, _)| *index);
    let count = |status| states.iter().filter(|&&s| s == status).count();
    let successful = count(SEARCH_DELIVERED);
    let unfinished = count(SEARCH_PENDING);
    let failed = total - successful - unfinished;
    let mut summary = json!({
        "books": hits.into_iter().map(|(_, hit)| hit).collect::<Vec<_>>(),
        "total": total, "successful": successful, "failed": failed,
        "unfinished": unfinished, "truncated": truncated,
    });
    if resumable && (failed > 0 || unfinished > 0) {
        summary["sourceResume"] = json!(search_cursor(&context, &states));
    }
    // Older callers only understand a contiguous prefix of finished sources.
    if let Some(next) = states.iter().position(|&s| s == SEARCH_PENDING).filter(|&next| next > 0) {
        summary["nextSourceOffset"] = json!(start + next);
    }
    for (n, &(_, field)) in SEARCH_ERRORS.iter().enumerate() {
        let errors = count(b'0' + n as u8);
        if errors > 0 { summary[field] = json!(errors); }
    }
    Ok(summary)
}

fn title_key(name: &str) -> String {
    name.chars().filter(|ch| !ch.is_whitespace()).flat_map(char::to_lowercase).collect()
}

fn matching_chapter(old: &[String], new: &[String], from: usize) -> Option<usize> {
    let title = &old[from];
    if title.is_empty() { return None; }
    let candidates: Vec<_> = new.iter().enumerate().filter_map(|(i, name)| (name == title).then_some(i)).collect();
    if candidates.len() == 1 && old.iter().filter(|name| *name == title).count() == 1 {
        return candidates.first().copied();
    }
    let mut best = None;
    let mut high = 0;
    for i in candidates {
        let previous = from > 0 && i > 0 && !old[from - 1].is_empty() && old[from - 1] == new[i - 1];
        let next = from + 1 < old.len() && i + 1 < new.len() && !old[from + 1].is_empty() && old[from + 1] == new[i + 1];
        let score = u8::from(previous) + u8::from(next);
        if score > high {
            high = score;
            best = Some(i);
        } else if score == high {
            best = None;
        }
    }
    best
}

fn owns_legacy_toc(books: &[ShelfBook], source: &str, url: &str) -> bool {
    // A pre-upgrade catalog has only a URL key. Ignore it when a second source claims that URL.
    books.iter().flat_map(|book| std::iter::once(&book.binding).chain(&book.previous_bindings))
        .all(|binding| binding.toc_url != url || binding.source == source)
}

fn indexed_shelf(state: &Path) -> Result<(Vec<ShelfBook>, usize), Box<dyn Error>> {
    let mut books = read_shelf(state)?;
    let active = books.len();
    books.extend(read_shelf_file(&state.join("kindle-shelf-removed.json"))?);
    Ok((books, active))
}

fn cache_book_index(state: &Path) -> Result<Vec<ShelfBook>, Box<dyn Error>> {
    indexed_shelf(state).map(|(books, _)| books)
}

fn registered_bindings(books: &[ShelfBook]) -> impl Iterator<Item = &BookBinding> {
    books.iter().flat_map(|book| std::iter::once(&book.binding).chain(&book.previous_bindings))
}

fn catalog_cache_scope<'a>(
    books: &[ShelfBook], source: &str, toc: &str, book_url: Option<&'a str>,
) -> KindleCacheScope<'a> {
    let mut scope = KindleCacheScope { book_url, legacy_source: false, legacy_url: owns_legacy_toc(books, source, toc) };
    if let Some(url) = book_url {
        let mut owners = registered_bindings(books).filter(|book| book.source == source && book.toc_url == toc).peekable();
        scope.legacy_source = owners.peek().is_some() && owners.all(|owner| owner.book_url == url);
        scope.legacy_url &= scope.legacy_source;
    }
    scope
}

fn requested_catalog_scope<'a>(state: &Path, source: &str, toc: &str, book_url: Option<&'a str>) -> KindleCacheScope<'a> {
    catalog_context(state, source, toc, book_url, false).0
}

fn catalog_context<'a>(state: &Path, source: &str, toc: &str, book_url: Option<&'a str>,
                       track: bool) -> (KindleCacheScope<'a>, Option<BookBinding>) {
    let book_url = book_url.filter(|url| !url.is_empty());
    let Ok((books, active)) = indexed_shelf(state) else {
        return (KindleCacheScope { book_url, ..Default::default() }, None);
    };
    // Previous sources and removed books count for cache isolation only.
    let scope = catalog_cache_scope(&books, source, toc, book_url);
    let target = book_url.filter(|_| track).and_then(|url| {
        books.into_iter().take(active).map(|book| book.binding)
            .find(|b| b.source == source && b.book_url == url && b.toc_url == toc)
    });
    (scope, target)
}

fn legacy_chapter_marker(state: &Path, binding: &BookBinding) -> Result<PathBuf, serde_json::Error> {
    Ok(state.join("reader/cache/cleared-books").join(binding.id()?))
}

fn unopened_without_checkpoint(book: &ShelfBook, binding: &BookBinding, progress: &Path) -> bool {
    if book.binding != *binding || book.last_opened != 0 || !book.previous_bindings.is_empty() {
        return false;
    }
    let Ok(binding_id) = binding.id() else { return false };
    let Ok(position) = bookmark_path(progress, &book.id, &binding_id) else { return false };
    [position.with_extension("json.download"), position].iter()
        .all(|path| path.symlink_metadata().is_err_and(|error| error.kind() == io::ErrorKind::NotFound))
}

// Check the old URL-only cache against all books once per batch. A shared
// URL or an unreadable catalogue must never make another book look available.
async fn owned_legacy_chapters<'a>(
    core: &ReaderCore, state: &Path, source: &str, book_url: &str, toc: Option<&str>,
    mut candidates: HashSet<&'a str>,
) -> HashSet<&'a str> {
    let Ok(books) = cache_book_index(state) else { return HashSet::new() };
    let progress = std::env::var_os("KL_PROGRESS").map(PathBuf::from);
    let mut owned = HashSet::new();
    let mut visited = HashSet::new();
    let bindings = books.iter().flat_map(|row| std::iter::once(&row.binding).chain(&row.previous_bindings)
        .map(move |binding| (row, binding)));
    for (row, book) in bindings.filter(|(_, book)| book.source == source) {
        let key = (&book.book_url, &book.toc_url);
        if visited.contains(&key) { continue; }
        if book.book_url == book_url && toc.is_some_and(|toc| toc != book.toc_url) { continue; }
        let scope = catalog_cache_scope(&books, source, &book.toc_url, Some(&book.book_url));
        let catalog = match core.kindle_cached_catalog(source, &book.toc_url, scope).await {
            Ok(Some(catalog)) => catalog,
            Ok(None) if book.book_url != book_url && progress.as_deref()
                .is_some_and(|progress| unopened_without_checkpoint(row, book, progress)) => continue,
            _ => return HashSet::new(),
        };
        visited.insert(key);
        if validate_toc(&catalog).is_err() { return HashSet::new(); }
        let owner = book.book_url == book_url && legacy_chapter_marker(state, book)
            .is_ok_and(|path| !path.try_exists().unwrap_or(true));
        for entry in &catalog {
            if owner {
                if let Some(url) = candidates.get(entry.url.as_str()) { owned.insert(*url); }
            } else {
                candidates.remove(entry.url.as_str());
                owned.remove(entry.url.as_str());
            }
        }
        if candidates.is_empty() { break; }
    }
    owned
}

async fn chapter_cache_scope<'a>(
    core: &ReaderCore, state: &Path, source: &str, book_url: Option<&'a str>, toc: Option<&str>, chapter: &str,
) -> KindleCacheScope<'a> {
    let book_url = book_url.filter(|url| !url.is_empty());
    let mut scope = KindleCacheScope { book_url, ..Default::default() };
    if let Some(book) = book_url {
        if !core.kindle_has_chapter(source, chapter, book_url).await && core.kindle_has_chapter(source, chapter, None).await {
            scope.legacy_source = !owned_legacy_chapters(core, state, source, book, toc,
                HashSet::from([chapter])).await.is_empty();
        }
    }
    scope
}

fn bookmark_path(progress: &Path, id: &str, binding: &str) -> Result<PathBuf, Box<dyn Error>> {
    let safe = |id: &str| id.len() == 32 && id.bytes().all(|b| b.is_ascii_hexdigit() && !b.is_ascii_uppercase());
    if !progress.is_absolute() || !safe(id) || !safe(binding) {
        return Err("invalid bookmark location".into());
    }
    Ok(progress.join(if id == binding { format!("{id}.json") } else { format!("{id}.{binding}.json") }))
}

fn sync_kindle_fat(path: &Path) -> io::Result<()> {
    if !path.starts_with("/mnt/us") { return Ok(()); }
    let mounts = fs::read_to_string("/proc/mounts")?;
    let fat_backing = mounts.lines().any(|line| {
        let mut fields = line.split_ascii_whitespace().skip(1);
        fields.next() == Some("/mnt/base-us") && matches!(fields.next(), Some("vfat" | "msdos"))
    });
    // The FSP directory sync alone does not persist deletions on its loop-backed FAT volume.
    if fat_backing && !std::process::Command::new("/bin/sync").status()?.success() {
        return Err(io::Error::other("could not sync Kindle user storage"));
    }
    Ok(())
}

async fn clear_book_cache(core: &ReaderCore, state: &Path, id: &str, binding: &str, progress: &Path)
    -> Result<Value, Box<dyn Error>>
{
    let _lock = state_lock(state, "kindle-shelf.lock")?;
    let mut books = read_shelf(state)?;
    let active = books.len();
    books.extend(read_shelf_file(&state.join("kindle-shelf-removed.json"))?);
    let book = books[..active].iter().find(|book| book.id == id).ok_or("shelf book is missing")?;
    let target = &book.binding;
    target.validate()?;
    if target.id()? != binding { return Err("book source changed before clearing cache".into()); }
    let scope = catalog_cache_scope(&books, &target.source, &target.toc_url, Some(&target.book_url));
    let has_work_cache = core.kindle_has_work_cache(&target.source, &target.book_url).await;
    let scoped = core.kindle_cached_catalog(&target.source, &target.toc_url,
        KindleCacheScope { book_url: scope.book_url, ..Default::default() }).await;
    let scoped = match scoped {
        Ok(Some(catalog)) if validate_toc(&catalog).is_ok() => Some(catalog),
        Ok(None) => None,
        _ if has_work_cache => None,
        _ => return Ok(json!({"status": "catalog_missing"})),
    };
    let can_clear_work = has_work_cache || scoped.is_some();
    let legacy = if scope.legacy_source {
        core.kindle_cached_catalog(&target.source, &target.toc_url,
            KindleCacheScope { legacy_url: scope.legacy_url, ..Default::default() }).await.ok().flatten()
            .filter(|catalog| validate_toc(catalog).is_ok())
    } else { None };
    if !can_clear_work && legacy.is_none() {
        return Ok(json!({"status": "catalog_missing"}));
    }
    // The catalog is used only to attribute address-only legacy entries. The
    // work-specific directory also contains chapters removed by later updates.
    let chapters: HashSet<_> = scoped.as_ref().or(legacy.as_ref()).into_iter().flatten()
        .map(|chapter| &chapter.url).collect();
    let mut legacy_chapters: HashSet<_> = legacy.iter().flatten().map(|chapter| &chapter.url)
        .filter(|url| chapters.contains(*url)).cloned().collect();
    let count = legacy_chapters.len();
    for row in &books {
        let bindings = std::iter::once(&row.binding).chain(&row.previous_bindings);
        for other in bindings.filter(|other| other.source == target.source && (row.id != id || *other != target)) {
            if legacy_chapters.is_empty() { break; }
            let scope = catalog_cache_scope(&books, &other.source, &other.toc_url, Some(&other.book_url));
            let cached = core.kindle_cached_catalog(&other.source, &other.toc_url, scope).await;
            match cached {
                Ok(Some(local)) if validate_toc(&local).is_ok() => {
                    for chapter in local { legacy_chapters.remove(&chapter.url); }
                }
                Ok(None) => {
                    let position = bookmark_path(progress, &row.id, &other.id()?)?;
                    if (row.binding == *other && row.last_opened > 0) || position.try_exists()? ||
                        position.with_extension("json.download").try_exists()? {
                        if !can_clear_work { return Ok(json!({"status": "other_catalog_missing"})); }
                        legacy_chapters.clear();
                    }
                }
                _ => {
                    if !can_clear_work { return Ok(json!({"status": "other_catalog_missing"})); }
                    legacy_chapters.clear();
                }
            }
        }
    }
    let shared = count - legacy_chapters.len();
    if !can_clear_work && legacy_chapters.is_empty() {
        return Ok(json!({"status": "cleared", "removed": 0, "shared": shared}));
    }
    let checkpoint = bookmark_path(progress, id, binding)?.with_extension("json.download");
    // Clear the old completion marker first. An interrupted deletion can be checked from chapter one.
    match fs::remove_file(&checkpoint) {
        Ok(()) => File::open(progress)?.sync_all()?,
        Err(err) if err.kind() == io::ErrorKind::NotFound => (),
        Err(err) => return Err(err.into()),
    }
    sync::save(&legacy_chapter_marker(state, target)?, &true)?;
    sync_kindle_fat(progress)?;
    let cleared = core.kindle_clear_cached_chapters(&target.source, &target.book_url,
        legacy_chapters.into_iter().collect()).await;
    let synced = sync_kindle_fat(state);
    let removed = cleared?;
    synced?;
    Ok(json!({"status": "cleared", "removed": removed, "shared": shared}))
}

enum OfflineBody { Missing, Unreadable, Ready { missing_images: usize } }

const OFFLINE_BATCH: usize = 100;
const DIRECTORY_BATCH: usize = 2048;

struct OfflineCheck<'a, I> {
    source: &'a str,
    book: Option<&'a str>,
    toc: &'a str,
    candidates: I,
    legacy: Option<HashSet<&'a str>>,
}

impl<'a, I: Iterator<Item = &'a str>> OfflineCheck<'a, I> {
    async fn check(&mut self, core: &ReaderCore, state: &Path, url: &str, inspect_art: bool) -> OfflineBody {
        let mut group = self.book;
        if !core.kindle_has_chapter(self.source, url, self.book).await {
            let Some(book) = self.book else { return OfflineBody::Missing };
            if !core.kindle_has_chapter(self.source, url, None).await { return OfflineBody::Missing; }
            if self.legacy.is_none() {
                let candidates = self.candidates.by_ref().collect();
                self.legacy = Some(owned_legacy_chapters(core, state, self.source, book,
                    Some(self.toc), candidates).await);
            }
            if !self.legacy.as_ref().is_some_and(|owned| owned.contains(url)) {
                return OfflineBody::Missing;
            }
            group = None;
        }
        // File existence is only a fast negative. Use the offline reader's
        // byte limit, text validation and revision check, without a fetch.
        match core.kindle_offline_body(self.source, url, group, inspect_art).await {
            Some(missing_images) => OfflineBody::Ready { missing_images },
            None => OfflineBody::Unreadable,
        }
    }
}

// A download needs a flag for every chapter. A directory needs only enough
// matches for the current page and one more to enable the next page. Allow
// longer runs of absent files without increasing the body-read budget.
async fn cached_flags(
    core: &ReaderCore, state: &Path, source: &str, book: &str, toc: &str,
    urls: &[String], limit: Option<usize>,
) -> Result<Value, Box<dyn Error>> {
    let source = json_source_name(source)?;
    let maximum = if limit.is_some() { DIRECTORY_BATCH } else { OFFLINE_BATCH };
    if book.is_empty() || toc.is_empty() || !(1..=maximum).contains(&urls.len()) ||
        limit.is_some_and(|n| !(1..=OFFLINE_BATCH).contains(&n)) ||
        urls.iter().any(|s| s.is_empty() || s.len() >= 4096 || s.contains('\0')) {
        return Err("invalid offline chapter batch".into());
    }
    let mut check = OfflineCheck { source, book: Some(book), toc,
        candidates: urls.iter().map(String::as_str), legacy: None };
    let mut ready = String::with_capacity(urls.len());
    let (mut hits, mut inspected) = (0, 0);
    for url in urls {
        let body = check.check(core, state, url, false).await;
        if !matches!(body, OfflineBody::Missing) { inspected += 1; }
        let available = matches!(body, OfflineBody::Ready { .. });
        if available { hits += 1; }
        ready.push(if available { '1' } else { '0' });
        if limit == Some(hits) || inspected == OFFLINE_BATCH { break; }
    }
    Ok(json!({"ready":ready}))
}

// Resolve the target from the same scoped, cached catalogue as details.
// A delayed tap after a source change or a reorder must not fetch a new URL.
async fn repair_illustrations(
    core: &ReaderCore, state: &Path, id: &str, binding: &str, index: usize, token: &str,
) -> Result<Value, Box<dyn Error>> {
    let changed = json!({"status":"changed"});
    let mut books = read_shelf(state)?;
    let Some(active) = books.iter().position(|row| row.id == id) else { return Ok(changed); };
    // Removed bindings still matter for legacy ownership but can no longer initiate a repair.
    books.extend(read_shelf_file(&state.join("kindle-shelf-removed.json"))?);
    let book = &books[active];
    let target = &book.binding;
    if target.source == local_books::SOURCE || target.id()? != binding { return Ok(changed); }
    let source = &target.source;
    let scope = catalog_cache_scope(&books, source, &target.toc_url, Some(&target.book_url));
    let Some(chapters) = core.kindle_cached_catalog(source, &target.toc_url, scope).await?
        else { return Ok(changed); };
    validate_toc(&chapters)?;
    let Some(chapter) = chapters.get(index) else { return Ok(changed); };
    if sync::digest(chapter.url.as_bytes()) != token { return Ok(changed); }
    let scope = chapter_cache_scope(core, state, source, scope.book_url, Some(&target.toc_url), &chapter.url).await;
    let info = catalog_info(&book.name, &book.author, &chapters, index);
    let next = info.next_chapter.clone();
    let status = with_reading_context(scope.book_url, Some(&target.toc_url), Some(&chapter.url), info,
        core.kindle_repair_illustrations(source, &chapter.url, scope, next.as_deref(), &chapters)).await?;
    Ok(json!({"status":status}))
}

async fn shelf_details(core: &ReaderCore, state: &Path, id: &str, binding: &str, progress: Option<&Path>, full_art: bool)
    -> Result<Value, Box<dyn Error>>
{
    let books = cache_book_index(state)?;
    let book = books.iter().find(|row| row.id == id).ok_or("shelf book is missing")?;
    let target = &book.binding;
    if target.id()? != binding { return Err("book source changed before loading details".into()); }
    if target.source == local_books::SOURCE {
        let present = local_books::available(state, &target.book_url).unwrap_or(false);
        let mut result = json!({"sourceName":"本地导入", "download":if present { "local" } else { "missing" }});
        if present {
            if let Some(resume) = sync::resume_details(state, progress, book, None) { result["resume"] = resume; }
        }
        return Ok(result);
    }
    let name = core.list_sources().await?.into_iter().find(|source| source.file_name == target.source)
        .map(|source| source.name);
    let scope = catalog_cache_scope(&books, &target.source, &target.toc_url, Some(&target.book_url));
    let mut result = json!({"sourceName":name, "download":"unknown"});
    let Some(chapters) = core.kindle_cached_catalog(&target.source, &target.toc_url, scope).await? else {
        if let Some(resume) = sync::resume_details(state, progress, book, None) { result["resume"] = resume; }
        if !core.kindle_has_work_cache(&target.source, &target.book_url).await { result["download"] = json!("none"); }
        return Ok(result);
    };
    validate_toc(&chapters)?;
    if let Some(resume) = sync::resume_details(state, progress, book, Some(&chapters)) { result["resume"] = resume; }
    // Resolve against the current catalogue by URL. Refreshing a serial can
    // insert earlier chapters. A stale or invalid bookmark has no known start.
    let start = progress.and_then(|dir| {
        let path = bookmark_path(dir, id, binding).ok()?;
        if let Some(position) = read_bookmark(&path, target) {
            chapters.iter().position(|c| c.url == position.chapter)
        } else if matches!(path.try_exists(), Ok(false)) {
            Some(0)
        } else {
            None
        }
    });
    let mut check = OfflineCheck { source: &target.source, book: scope.book_url,
        toc: &target.toc_url, candidates: chapters.iter().map(|c| c.url.as_str()), legacy: None };
    let (mut cached, mut continuous, mut unreadable, mut checked) = (0usize, 0usize, 0usize, 0usize);
    let mut missing = 0;
    let mut art_targets = Vec::new();
    let total = chapters.len();
    // Start at the bookmark. On a slow volume keep the verified prefix, but
    // never report unchecked files as missing or a partial scan as complete.
    // The full pass only runs on an explicit, cancellable repair. Keep a
    // separate upper bound for it so a stuck volume cannot stall the UI.
    let deadline = Instant::now() + Duration::from_secs(if full_art { 290 } else { 4 });
    let scan = async {
        let first = start.unwrap_or(0);
        for index in (first..total).chain(0..first) {
            // A local read can finish without yielding to Tokio's timer.
            if Instant::now() >= deadline { break; }
            let url = &chapters[index].url;
            match check.check(core, state, url, true).await {
                OfflineBody::Ready { missing_images } => {
                    cached += 1;
                    if index == first + continuous { continuous += 1; }
                    if missing_images > 0 {
                        missing += missing_images;
                        art_targets.push(json!({"index":index, "token":sync::digest(url.as_bytes())}));
                    }
                }
                OfflineBody::Unreadable => unreadable += 1,
                OfflineBody::Missing => (),
            }
            checked += 1;
        }
    };
    let _ = timeout_at(deadline, scan).await;
    if checked == total {
        result["download"] = json!(if cached == 0 { "none" } else if cached == total { "complete" } else { "partial" });
    } else {
        result["checked"] = json!(checked);
    }
    result["cached"] = json!(cached);
    result["total"] = json!(total);
    if missing > 0 {
        result["missingImages"] = json!(missing);
        result["artChapters"] = json!(art_targets.len());
        result["artTargets"] = Value::Array(art_targets);
    }
    if unreadable > 0 { result["unreadable"] = json!(unreadable); }
    if let Some(first) = start {
        result["startChapter"] = json!(first + 1);
        result["continuous"] = json!(continuous);
    }
    Ok(result)
}

fn read_bookmark(path: &Path, binding: &BookBinding) -> Option<Bookmark> {
    let mut bytes = Vec::new();
    File::open(path).ok()?.take(65537).read_to_end(&mut bytes).ok()?;
    if bytes.len() > 65536 { return None; }
    let saved: Bookmark = serde_json::from_slice(&bytes).ok()?;
    (saved.version == 1 && saved.source == binding.source && saved.toc == binding.toc_url &&
        !saved.chapter.is_empty() && saved.chapter.len() < 4096 && !saved.chapter.contains('\0') &&
        // Keep the accepted range aligned with the native reader style.
        saved.offset <= 2 * 1024 * 1024 && (26..=96).contains(&saved.px)).then_some(saved)
}

async fn switch_sources(core: &ReaderCore, state: &Path, id: &str, batch: SearchBatch<'_>)
    -> Result<Value, Box<dyn Error>>
{
    let books = read_shelf(state)?;
    let current = books.iter().find(|book| book.id == id).ok_or("shelf book is missing")?;
    if current.binding.source == local_books::SOURCE { return Err("local books have no alternate source".into()); }
    let sources = core.list_sources().await?;
    let mut result = search_hits(core, None, &current.name, 1, Some(current), batch).await?;
    let mut matches = Vec::new();
    for binding in &current.previous_bindings {
        if let Some(source) = sources.iter().find(|source| source.file_name == binding.source) {
            matches.push(serde_json::to_value(SearchHit {
                name: current.name.clone(), author: current.author.clone(), source: binding.source.clone(),
                book_url: binding.book_url.clone(), source_name: source.name[..source.name.floor_char_boundary(255)].to_owned(),
            })?);
        }
    }
    let entries = result["books"].as_array_mut().ok_or("search response has no books")?;
    for entry in entries.drain(..) {
        let same = |row: &BookBinding| entry["source"] == row.source && entry["bookUrl"] == row.book_url;
        if !current.previous_bindings.iter().any(same) &&
            !books.iter().any(|row| row.id != id && (same(&row.binding) || row.previous_bindings.iter().any(same))) {
            matches.push(entry);
        }
    }
    let mut bytes = 0;
    let mut count = 0;
    bytes += result["sourceResume"].as_str().map_or(0, str::len);
    for entry in &matches {
        bytes += serde_json::to_vec(entry)?.len() + 1;
        if bytes > MAX_RESPONSE - 1024 || count >= MAX_SEARCH_HITS { break; }
        count += 1;
    }
    if count < matches.len() {
        matches.truncate(count);
        result["truncated"] = Value::Bool(true);
    }
    result["books"] = Value::Array(matches);
    Ok(result)
}

#[derive(PartialEq)]
struct SwitchPositions {
    active: Option<Bookmark>,
    prior: Option<Bookmark>,
}

impl SwitchPositions {
    fn read(progress: &Path, book: &ShelfBook, target: &BookBinding) -> Result<Self, Box<dyn Error>> {
        let load = |binding: &BookBinding| -> Result<_, Box<dyn Error>> {
            let path = bookmark_path(progress, &book.id, &binding.id()?)?;
            Ok(read_bookmark(&path, binding))
        };
        Ok(Self { active: load(&book.binding)?, prior: load(target)? })
    }
}

#[derive(Serialize)]
struct SwitchPlan {
    target: BookBinding,
    binding: String,
    chapters: Vec<ChapterItem>,
    suggested: Option<usize>,
    #[serde(skip)]
    positions: SwitchPositions,
    #[serde(skip)]
    carry_current: bool,
    #[serde(skip)]
    finished: bool,
}

async fn plan_for_target(core: &ReaderCore, state: &Path, book: &ShelfBook, target: BookBinding,
                         progress: &Path, manual: bool) -> Result<SwitchPlan, Box<dyn Error>> {
    let chapters = binding_toc(core, state, &target, reading_info(&book.name, &book.author)).await?;
    let positions = SwitchPositions::read(progress, book, &target)?;
    // A manual choice or an unread book has no passage yet. Only in that
    // case may we resume the target's bookmark without matching catalogues.
    let unstarted = positions.active.as_ref().is_none_or(|saved| {
        saved.document == "0000000000000000" && saved.offset == 0 && saved.context.is_null()
    });
    let suggested = positions.prior.as_ref().filter(|_| unstarted)
        .and_then(|saved| chapters.iter().position(|chapter| chapter.url == saved.chapter));
    let mut plan = SwitchPlan {
        target, binding: book.binding.id()?, chapters, suggested, positions, carry_current: false, finished: false,
    };
    if manual || suggested.is_some() { return Ok(plan); }
    let Some(active) = &plan.positions.active else { return Ok(plan); };
    let old = &book.binding;
    let scope = requested_catalog_scope(state, &old.source, &old.toc_url, Some(&old.book_url));
    // A removed source may still have a valid cached catalogue.
    let previous = match core.kindle_cached_catalog(&old.source, &old.toc_url, scope).await {
        Ok(Some(previous)) if validate_toc(&previous).is_ok() => previous,
        _ => match binding_toc(core, state, old, reading_info(&book.name, &book.author)).await {
            Ok(rows) => rows,
            Err(_) => return Ok(plan),
        },
    };
    let Some(from) = previous.iter().position(|row| row.url == active.chapter) else { return Ok(plan); };
    let names = |rows: &[ChapterItem]| rows.iter().map(|row| title_key(&row.name)).collect::<Vec<_>>();
    let before = names(&previous);
    let after = names(&plan.chapters);
    // Repeated names must identify the same chapter in both directions.
    // If the neighbours cannot disambiguate, leave selection to the reader.
    let mapped = |i| matching_chapter(&before, &after, i)
        .filter(|&j| matching_chapter(&after, &before, j) == Some(i));
    plan.suggested = mapped(from);
    plan.carry_current = plan.suggested.is_some();
    plan.finished = active.finished_chapter.as_ref() == previous.last().map(|row| &row.url) &&
        mapped(before.len() - 1) == Some(after.len() - 1);
    Ok(plan)
}

async fn prepare_switch(core: &ReaderCore, state: &Path, id: &str, source: String, url: String,
                        progress: &Path, strict_author: bool) -> Result<SwitchPlan, Box<dyn Error>>
{
    let books = read_shelf(state)?;
    let current = books.iter().find(|book| book.id == id).ok_or("shelf book is missing")?;
    let source_name = json_source_name(&source)?;
    if source == current.binding.source { return Err("choose a different book source".into()); }
    let target = if let Some(saved) = current.previous_bindings.iter().find(|row| row.source == source && row.book_url == url) {
        saved.clone()
    } else {
        if !core.list_sources().await?.iter().any(|item| item.file_name == source && item.enabled) {
            return Err("source is disabled or missing".into());
        }
        let detail = core.book_info(source_name, &url, None).await?;
        let author_matches = title_key(&detail.author) == title_key(&current.author);
        let authors_known = !detail.author.trim().is_empty() && !current.author.trim().is_empty();
        if title_key(&detail.name) != title_key(&current.name) ||
            (strict_author && !authors_known) || (authors_known && !author_matches) {
            return Err("book title or author did not match".into());
        }
        BookBinding { source, book_url: url.clone(), toc_url: detail.toc_url.filter(|url| !url.is_empty()).unwrap_or(url) }
    };
    target.validate()?;
    if books.iter().any(|book| book.id != id && book.owns(&target)) {
        return Err("the target already belongs to a different shelf book".into());
    }
    plan_for_target(core, state, current, target, progress, false).await
}

async fn batch_switch_book(core: &ReaderCore, state: &Path, id: String, binding: String, source: String,
                           progress: &Path) -> Result<Value, Box<dyn Error>> {
    let books = read_shelf(state)?;
    let Some(book) = books.iter().find(|book| book.id == id) else {
        return Ok(json!({"status":"changed"}));
    };
    let current = &book.binding;
    if current.id()? != binding { return Ok(json!({"status":"changed"})); }
    if current.source == local_books::SOURCE { return Ok(json!({"status":"local"})); }
    if current.source == source { return Ok(json!({"status":"same"})); }

    let available = core.list_sources().await?;
    if !available.iter().any(|item| item.enabled && item.file_name == source) {
        return Ok(json!({"status":"failed"}));
    }
    let mut previous = book.previous_bindings.iter().filter(|old| old.source == source);
    let url = if let Some(old) = previous.next() {
        if previous.next().is_some() { return Ok(json!({"status":"multiple"})); }
        old.book_url.clone()
    } else {
        if book.author.trim().is_empty() { return Ok(json!({"status":"unmatched"})); }
        let hits = search_hits(core, Some(&source), &book.name, 1, Some(book), SearchBatch::default()).await?;
        let candidates = hits["books"].as_array().ok_or("invalid search results")?;
        match candidates.as_slice() {
            [candidate] if hits["truncated"] != true => candidate["bookUrl"].as_str().ok_or("missing book URL")?.to_owned(),
            [] if hits["successful"] == 0 => return Ok(json!({"status":"failed"})),
            [] => return Ok(json!({"status":"unmatched"})),
            _ => return Ok(json!({"status":"multiple"})),
        }
    };
    let plan = prepare_switch(core, state, &id, source, url, progress, true).await?;
    if plan.binding != binding { return Ok(json!({"status":"changed"})); }
    let target_id = plan.target.id()?;
    let (index, status) = match plan.suggested {
        Some(index) => (index, "switched"),
        None if book.last_opened == 0 &&
            !bookmark_path(progress, &id, &binding)?.try_exists()? &&
            !bookmark_path(progress, &id, &target_id)?.try_exists()? => (0, "unread"),
        None => return Ok(json!({"status":"position"})),
    };
    apply_switch(core, state, book, plan, index, progress).await?;
    Ok(json!({"status":status}))
}

async fn read_switch(core: &ReaderCore, state: &Path, id: String, binding: String, target: BookBinding,
                     chapter: String, progress: &Path, manual: bool) -> Result<Value, Box<dyn Error>> {
    target.validate()?;
    let books = read_shelf(state)?;
    let book = books.iter().find(|book| book.id == id).ok_or("shelf book is missing")?;
    if book.binding.id()? != binding || book.binding.source == target.source {
        return Err("book source changed before the switch".into());
    }
    let plan = plan_for_target(core, state, book, target, progress, manual).await?;
    let index = plan.chapters.iter().position(|row| row.url == chapter)
        .ok_or("chapter is absent from the target catalog")?;
    if !manual && plan.suggested != Some(index) {
        return Err("reading position changed before the switch".into());
    }
    apply_switch(core, state, book, plan, index, progress).await
}

async fn apply_switch(core: &ReaderCore, state: &Path, book: &ShelfBook, plan: SwitchPlan,
                      index: usize, progress: &Path) -> Result<Value, Box<dyn Error>> {
    let SwitchPlan { target, positions, chapters, carry_current, finished, .. } = plan;
    let body = binding_content(core, state, &target, book, &chapters, index).await?;
    if body.trim().is_empty() || body.len() > 2 * 1024 * 1024 || body.contains('\0') {
        return Err("target chapter is empty or invalid".into());
    }
    let chapter = &chapters[index].url;
    let path = bookmark_path(progress, &book.id, &target.id()?)?;
    let prior = positions.prior.as_ref();
    let source = positions.active.as_ref();
    let from = source.filter(|_| carry_current);
    let finished_chapter = chapters.last().filter(|_| finished).map(|row| row.url.clone());
    let keep_prior = prior.is_some_and(|saved| saved.chapter == *chapter && from.is_none_or(|current| {
        saved.same_passage(current) && saved.finished_chapter == finished_chapter
    }));
    let context = from.and_then(|old| old.context.as_str())
        .filter(|text| !text.is_empty() && text.len() <= MAX_BOOKMARK_CONTEXT && !text.contains('\0'));
    let bookmark = (!keep_prior).then(|| (path, Bookmark {
        version: 1, source: target.source.clone(), toc: target.toc_url.clone(), chapter: chapter.clone(),
        document: from.map_or_else(|| "0000000000000000".into(), |old| old.document.clone()),
        offset: from.map_or(0, |old| old.offset), px: source.or(prior).map_or(42, |old| old.px),
        context: context.map_or(Value::Null, Value::from), relocated: Value::Null, finished_chapter,
    }));
    // No lock during network I/O. Recheck both bookmarks and the binding
    // under the same lock used by shelf and WebDAV updates.
    let _lock = state_lock(state, "kindle-shelf.lock")?;
    if SwitchPositions::read(progress, book, &target)? != positions {
        return Err("reading position changed during the switch".into());
    }
    update_shelf_locked(state, ShelfUpdate::Switch {
        id: book.id.clone(), current: book.binding.clone(), target, bookmark,
    })
}

async fn binding_toc(core: &ReaderCore, state: &Path, binding: &BookBinding, info: ReadingInfo) -> Result<Vec<ChapterItem>, ReaderCoreError> {
    let scope = requested_catalog_scope(state, &binding.source, &binding.toc_url, Some(&binding.book_url));
    with_reading_context(Some(&binding.book_url), Some(&binding.toc_url), None, info,
        core.kindle_legado_toc(&binding.source, &binding.toc_url, false, scope, validate_toc)).await
}

async fn binding_content(
    core: &ReaderCore, state: &Path, binding: &BookBinding, book: &ShelfBook,
    chapters: &[ChapterItem], index: usize,
) -> Result<String, ReaderCoreError> {
    let info = catalog_info(&book.name, &book.author, chapters, index);
    read_book_chapter(core, state, &binding.source, Some(&binding.book_url), Some(&binding.toc_url),
                      &chapters[index].url, info, false).await.map(|chapter| chapter.body)
}

async fn read_book_chapter(
    core: &ReaderCore, state: &Path, source: &str, book: Option<&str>, toc: Option<&str>,
    url: &str, info: ReadingInfo, refresh: bool,
) -> Result<KindleChapter, ReaderCoreError> {
    let scope = if refresh {
        KindleCacheScope { book_url: book.filter(|url| !url.is_empty()), ..Default::default() }
    } else {
        chapter_cache_scope(core, state, source, book, toc, url).await
    };
    let next = info.next_chapter.clone();
    with_reading_context(scope.book_url, toc, Some(url), info,
        core.kindle_chapter_content(source, url, next.as_deref(), refresh, scope, toc)).await
}

// A range download already needs the catalogue. Check just that window in
// the same process, so a cached run does not launch one worker per chapter.
// Keep hints out of the stored catalogue and ordinary foreground requests.
async fn offline_catalog(
    core: &ReaderCore, state: &Path, source: &str, book: Option<&str>, toc: &str,
    chapters: &[ChapterItem], window: OfflineWindow,
) -> Result<Value, Box<dyn Error>> {
    if !(1..=OFFLINE_BATCH).contains(&window.count) || window.anchor.len() >= 4096 {
        return Err("invalid offline window".into());
    }
    let first = if window.anchor.is_empty() { Some(0) }
                else { chapters.iter().position(|item| item.url == window.anchor) };
    let mut result = serde_json::to_value(chapters)?;
    if let Some(first) = first {
        let selected = &chapters[first..chapters.len().min(first + window.count)];
        let mut check = OfflineCheck { source, book, toc,
            candidates: selected.iter().map(|c| c.url.as_str()), legacy: None };
        let mut hinted = false;
        for (i, item) in selected.iter().enumerate() {
            if matches!(check.check(core, state, &item.url, false).await, OfflineBody::Ready { .. }) {
                if !hinted { shelf_catalog::preserve_catalog_hash(&mut result)?; }
                hinted = true;
                result[first + i]["offlineReady"] = json!(true);
            }
        }
        // Near the protocol size limit the ordinary per-chapter cache check
        // still works. Never make a previously valid catalogue unreadable.
        if hinted && !fits_response(&result)? {
            drop(result);
            return Ok(serde_json::to_value(chapters)?);
        }
    }
    Ok(result)
}

#[derive(Debug, thiserror::Error)]
enum SourceImportError {
    #[error("inbox/sources.json was not found")]
    Missing,
    #[error("failed to read inbox/sources.json")]
    Read,
    #[error("source file exceeds 16 MiB")]
    TooLarge,
    #[error("source file has invalid UTF-8 or UTF-16 encoding")]
    Encoding,
    #[error("invalid source JSON at line {0}, column {1}")]
    Json(usize, usize),
    #[error("expected a book source object or an array of book sources")]
    Format,
    #[error("no valid book source entries")]
    Empty,
}

impl SourceImportError {
    fn code(&self) -> &'static str {
        match self {
            Self::Missing => "SOURCE_IMPORT_MISSING",
            Self::Read => "SOURCE_IMPORT_READ",
            Self::TooLarge => "SOURCE_IMPORT_TOO_LARGE",
            Self::Encoding => "SOURCE_IMPORT_ENCODING",
            Self::Json(..) => "SOURCE_IMPORT_JSON",
            Self::Format => "SOURCE_IMPORT_FORMAT",
            Self::Empty => "SOURCE_IMPORT_EMPTY",
        }
    }
}

fn read_source_import(inbox: &Path) -> Result<Value, SourceImportError> {
    if !inbox.is_absolute() {
        return Err(SourceImportError::Read);
    }
    let file = File::open(inbox.join("sources.json")).map_err(|error| match error.kind() {
        io::ErrorKind::NotFound => SourceImportError::Missing,
        _ => SourceImportError::Read,
    })?;
    let size = file.metadata().map_err(|_| SourceImportError::Read)?.len();
    if size > MAX_SOURCE_IMPORT_BYTES as u64 {
        return Err(SourceImportError::TooLarge);
    }
    let mut data = Vec::with_capacity(size as usize + 1);
    file.take((MAX_SOURCE_IMPORT_BYTES + 1) as u64).read_to_end(&mut data)
        .map_err(|_| SourceImportError::Read)?;
    parse_source_import(&data)
}

fn parse_source_import(data: &[u8]) -> Result<Value, SourceImportError> {
    if data.len() > MAX_SOURCE_IMPORT_BYTES {
        return Err(SourceImportError::TooLarge);
    }
    let text;
    let input = match data {
        [0xff, 0xfe, rest @ ..] | [0xfe, 0xff, rest @ ..] => {
            if rest.len() % 2 != 0 { return Err(SourceImportError::Encoding); }
            let little_endian = data[0] == 0xff;
            let words = rest.chunks_exact(2).map(|pair| {
                let bytes = [pair[0], pair[1]];
                if little_endian { u16::from_le_bytes(bytes) } else { u16::from_be_bytes(bytes) }
            });
            text = char::decode_utf16(words).collect::<Result<String, _>>()
                .map_err(|_| SourceImportError::Encoding)?;
            text.as_str()
        }
        bytes => std::str::from_utf8(bytes.strip_prefix(b"\xef\xbb\xbf").unwrap_or(bytes))
            .map_err(|_| SourceImportError::Encoding)?,
    };
    if input.trim().is_empty() { return Err(SourceImportError::Empty); }
    serde_json::from_str(input).map_err(|error| SourceImportError::Json(error.line(), error.column()))
}

fn source_import_items(sources: Value) -> Result<Vec<Value>, SourceImportError> {
    match sources {
        value @ Value::Object(_) => Ok(vec![value]),
        Value::Array(items) => Ok(items),
        _ => Err(SourceImportError::Format),
    }
}

async fn import_sources(core: &ReaderCore, state: &Path, sources: Value) -> Result<Value, Box<dyn Error>> {
    let items = source_import_items(sources)?;
    let _lock = state_lock(state, "kindle-sources.lock")?;
    let result = sync_edits::import_sources(core, state, items).await?;
    if result["imported"].as_u64() == Some(0) {
        return Err(SourceImportError::Empty.into());
    }
    Ok(result)
}

async fn replacement_origin(core: &ReaderCore, source: &str) -> Option<String> {
    if source == local_books::SOURCE { return Some("loc_book".into()); }
    let text = core.read_source(source, None).await.ok()?;
    serde_json::from_str::<Value>(&text).ok()?["bookSourceUrl"].as_str().map(str::to_owned)
}

// Cached chapters and opt-in search previews precede the normal final reply.
fn write_frame(result: Result<Value, Box<dyn Error>>) -> io::Result<()> {
    let mut out = io::stdout().lock();
    if let Ok(result) = result {
        let data = serde_json::to_vec(&json!({"ok":true,"result":result}))?;
        if data.len() <= MAX_RESPONSE {
            out.write_all(&data)?;
            return out.write_all(b"\n");
        }
    }
    out.write_all(b"{\"ok\":false}\n")
}

async fn dispatch(core: &ReaderCore, state: &Path, request: Request) -> Result<Value, Box<dyn Error>> {
    match request {
        Request::ReadingStatistics => android_history::statistics(state),
        Request::AndroidTypography { inbox, exchange } => android_typography::run(&inbox, exchange),
        Request::ImportLocalBooks { inbox } => local_books::import_inbox(state, &inbox),
        Request::FixedPage { url, index, view, raw } => fixed_pages::render(state, &url, index, view, raw),
        Request::UploadBooks { address, netmask } => upload::serve(state, address, netmask).await,
        Request::Import { sources } => import_sources(core, state, sources).await,
        Request::ImportSourcesFile { inbox } => import_sources(core, state, read_source_import(&inbox)?).await,
        Request::ImportSourcesUrl { url, subscribe } => source_tools::import_link(core, state, &url, subscribe).await,
        Request::SourceView { filter } => source_tools::view(core, filter).await,
        Request::SetSourceGroup { sources, group } => source_tools::assign(core, state, sources, group).await,
        Request::SourceEdit { source, revision, field, value } =>
            source_tools::edit(core, state, &source, revision, field, value).await,
        Request::UpdateSettings { hours, remove } => source_tools::settings(state, hours, remove),
        Request::UpdateTick { subscription } => source_tools::tick(core, state, subscription).await,
        Request::AppUpdate { .. } | Request::Storage { .. } | Request::Dictionary { .. } | Request::ResumeWebdavBook { .. } => unreachable!(),
        Request::Sources => {
            let list = core.list_sources().await?;
            let sources: Vec<_> = list.into_iter().filter(|item| json_source_name(&item.file_name).is_ok())
                .map(|item| json!({"source": item.file_name, "name": item.name, "enabled": item.enabled,
                    "version": item.version, "capabilities": item.capabilities}))
                .collect();
            Ok(json!(sources))
        }
        Request::SetSource { source, enabled } => {
            let _lock = state_lock(state, "kindle-sources.lock")?;
            core.toggle_source(json_source_name(&source)?, enabled, None).await?;
            sync_edits::SourceChanges::load(state)?.record(state)?;
            Ok(json!({ "enabled": enabled }))
        }
        Request::DeleteSources { sources } => {
            let names = sources.iter().map(|name| json_source_name(name)).collect::<Result<HashSet<_>, _>>()?;
            let _lock = state_lock(state, "kindle-sources.lock")?;
            let mut changes = sync_edits::SourceChanges::load(state)?;
            let mut deleted = Vec::new();
            let mut failed = 0;
            for item in core.list_sources().await? {
                if !names.contains(item.file_name.as_str()) { continue; }
                match core.delete_source(&item.file_name, None).await {
                    Ok(()) => {
                        let key = sync::digest(item.url.as_bytes());
                        changes.retired.insert(key.clone(), item.file_name);
                        deleted.push(key);
                    }
                    Err(error) => {
                        eprintln!("could not delete source {}: {error}", item.file_name);
                        failed += 1;
                    }
                }
            }
            let removed = deleted.len();
            if removed > 0 { changes.record(state)?; }
            sync_edits::membership(state, sync_edits::SOURCES, deleted, true)?;
            Ok(json!({ "removed": removed, "failed": failed }))
        }
        Request::Search { source, key, page } => {
            if key.trim().is_empty() || page < 1 {
                return Err("search requires a keyword and a positive page".into());
            }
            let source = json_source_name(&source)?;
            if !core.list_sources().await?.iter().any(|item| item.file_name == source && item.enabled) {
                return Err("source is disabled or missing".into());
            }
            Ok(serde_json::to_value(core.search(source, &key, page, None).await?)?)
        }
        Request::SearchSources { source, key, page, source_offset, source_resume, preview } => {
            let batch = SearchBatch { offset: source_offset, preview, resume: source_resume.as_deref() };
            search_hits(core, source.as_deref(), &key, page, None, batch).await
        }
        Request::TestSource { source, key } => test_source(core, &source, &key).await,
        Request::Detail { source, url, fetch_cover, from_search } => {
            // Give the detail reply time to reach the UI before its 30-second deadline.
            let cover_deadline = Instant::now() + Duration::from_secs(24);
            let source = json_source_name(&source)?;
            let detail = if from_search {
                core.kindle_book_info_from_search(source, &url).await?
            } else {
                core.book_info(source, &url, None).await?
            };
            let mut result = serde_json::to_value(&detail)?;
            if fetch_cover {
                let cover = covers::find(core, source, &url, &detail.name, &detail.author, detail.cover_url.as_deref());
                if let Ok(Some(name)) = timeout_at(cover_deadline, cover).await {
                    result["coverFile"] = json!(name);
                }
            }
            Ok(result)
        }
        Request::Toc { source, url, book_url, offline_updates: true, refresh: false, offline_window: None, .. } => {
            let source = json_source_name(&source)?;
            let (scope, target) = catalog_context(state, source, &url, book_url.as_deref(), true);
            shelf_catalog::download_rows(core, state, &target.ok_or("book binding changed")?, scope).await
        }
        Request::Toc { offline_updates: true, .. } => Err("incompatible update download options".into()),
        Request::Toc { source, url, book_url, book_name, book_author, refresh, offline_window, include_updates, .. } => {
            let result = if source == local_books::SOURCE {
                local_books::toc(state, &url)?
            } else {
                let source = json_source_name(&source)?;
                let (scope, target) = catalog_context(state, source, &url, book_url.as_deref(), refresh || include_updates);
                let info = ReadingInfo { name: book_name.unwrap_or_default(), author: book_author.unwrap_or_default(),
                                         ..Default::default() };
                let chapters = if let Some(book) = target.as_ref().filter(|_| refresh) {
                    shelf_catalog::refresh_chapters(core, state, book, scope, info).await?.0
                } else {
                    with_reading_context(scope.book_url, Some(&url), None, info,
                        core.kindle_legado_toc(source, &url, refresh, scope, validate_toc)).await?
                };
                if let Some(window) = offline_window {
                    offline_catalog(core, state, source, scope.book_url, &url, &chapters, window).await?
                } else if let Some(book) = target.filter(|_| include_updates) {
                    shelf_catalog::reader_rows(state, &book, chapters)?
                } else {
                    serde_json::to_value(chapters)?
                }
            };
            Ok(result)
        }
        Request::PreviewBookLink { text } => book_link::preview(core, state, &text).await,
        Request::CheckCached { source, book_url, toc_url, urls } => {
            cached_flags(core, state, &source, &book_url, &toc_url, &urls, None).await
        }
        Request::ListCached { source, book_url, toc_url, urls, limit } => {
            cached_flags(core, state, &source, &book_url, &toc_url, &urls, Some(limit)).await
        }
        Request::ScanCached { source, book_url, toc_url, urls } => {
            if urls.is_empty() || urls.len() > 512 { return Err("invalid chapter batch".into()); }
            if source == local_books::SOURCE {
                local_books::scan(state, &urls, write_frame)?;
            } else {
                let name = json_source_name(&source)?;
                for url in &urls {
                    let scope = chapter_cache_scope(core, state, name, book_url.as_deref(), toc_url.as_deref(), url).await;
                    let result = match core.kindle_cached_chapter(name, url, scope).await {
                        Some(chapter) => json!({"bodyBase64":BASE64.encode(chapter.body),"footnotes":chapter.footnotes}),
                        None => json!({"missing":true}),
                    };
                    write_frame(Ok(result))?;
                }
            }
            Ok(json!({"scanned":urls.len()}))
        }
        Request::Content { source, url, next, book_url, toc_url, shelf_id, cache_only, cached_read, offline_open, refresh,
                           accept_body_base64, accept_image_refs, mark_read, book_name, book_author, chapter_name, chapter_index, chapter_vip } => {
            if offline_open && (cache_only || cached_read || refresh) {
                return Err("conflicting offline chapter modes".into());
            }
            let (mut result, title_image, mut images, image_edits) = if source == local_books::SOURCE {
                (local_books::content(state, &url)?, None, Vec::new(), Vec::new())
            } else {
                let name = json_source_name(&source)?;
                let chapter = if cached_read || offline_open {
                    let scope = chapter_cache_scope(core, state, name, book_url.as_deref(),
                        toc_url.as_deref(), &url).await;
                    let Some(content) = core.kindle_cached_chapter(name, &url, scope).await else {
                        return Ok(json!({ "missing": true }));
                    };
                    content
                } else {
                    let info = ReadingInfo {
                        name: book_name.unwrap_or_default(), author: book_author.unwrap_or_default(),
                        chapter_title: chapter_name.unwrap_or_default(), chapter_index: chapter_index.unwrap_or(0),
                        is_vip: chapter_vip.unwrap_or(false), next_chapter: next,
                    };
                    read_book_chapter(core, state, name, book_url.as_deref(),
                        toc_url.as_deref(), &url, info, refresh).await?
                };
                if chapter.body.trim().is_empty() { return Err("empty chapter content".into()); }
                let mut result = json!({"body": chapter.body});
                if !cache_only && reviews::ChapterLink::parse(&url).is_err() {
                    if let Some(source) = source_reviews::load(core, name).await {
                        let flags = source.flags();
                        if flags != 0 { result["reviewFlags"] = json!(flags); }
                    }
                }
                if let Some(notes) = chapter.footnotes { result["footnotes"] = notes; }
                if let Some(title) = chapter.title { result["chapterPageTitle"] = title.into(); }
                (result, chapter.title_image_base64.map(|image| {
                    (image, chapter.title_image_options, chapter.title_image_action)
                }), chapter.images, chapter.image_edits)
            };
            // A cached chapter must fit the same reply as an interactive read.
            if !fits_response(&result)? {
                if !accept_body_base64 {
                    return Err(ChapterEncodingRequired.into());
                }
                let body = result.as_object_mut().expect("chapter result").remove("body");
                let body = body.as_ref().and_then(Value::as_str).ok_or("response exceeds 4 MiB")?;
                result["bodyBase64"] = BASE64.encode(body).into();
                if !fits_response(&result)? {
                    return Err("response exceeds 4 MiB".into());
                }
            }
            if cache_only {
                return Ok(json!({ "cached": true }));
            }
            // Preserve positions even if optional bitmap bytes are missing or
            // too large for the reply. The text always has first priority.
            if !image_edits.is_empty() {
                result["imageEdits"] = Value::Array(image_edits);
                if !fits_response(&result)? {
                    result.as_object_mut().expect("chapter reply is an object").remove("imageEdits");
                }
            }
            if let Some((image, options, action)) = title_image {
                result["chapterTitleImageBase64"] = image.into();
                if let Some(options) = options { result["chapterTitleImageOptions"] = options; }
                if let Some(action) = action { result["chapterTitleImageAction"] = action.into(); }
                if !fits_response(&result)? {
                    let result = result.as_object_mut().expect("chapter reply is an object");
                    result.remove("chapterTitleImageBase64");
                    result.remove("chapterTitleImageOptions");
                    result.remove("chapterTitleImageAction");
                }
            }
            if !images.is_empty() {
                if !accept_image_refs { inline_chapter_images(&mut images); }
                result["chapterImages"] = Value::Array(images);
                if !fits_response(&result)? {
                    result.as_object_mut().expect("chapter reply is an object").remove("chapterImages");
                }
            }
            // Pagination and search are passive even if a caller sets mark_read.
            if cached_read {
                return Ok(result);
            }
            if (mark_read || offline_open) && source != local_books::SOURCE {
                if let Some(book_url) = book_url.as_deref().filter(|url| !url.is_empty()) {
                    if let Err(error) = shelf_catalog::mark_read(state, &source, book_url, &url) {
                        eprintln!("could not record chapter read: {error}");
                    }
                }
            }
            if let Some(id) = shelf_id {
                if let Err(error) = update_shelf(state, ShelfUpdate::Open { id, binding: None }) {
                    eprintln!("could not record shelf recency: {error}");
                }
            }
            Ok(result)
        }
        Request::ChapterTitlePhoto { source, url, book_url, toc_url, book_name, book_author,
                                     chapter_name, chapter_index, chapter_vip, next, action } => {
            let source = json_source_name(&source)?;
            let scope = chapter_cache_scope(core, state, source, book_url.as_deref(), toc_url.as_deref(), &url).await;
            let info = ReadingInfo { name: book_name.unwrap_or_default(), author: book_author.unwrap_or_default(),
                                     is_vip: chapter_vip.unwrap_or(false), next_chapter: next, ..Default::default() };
            match with_reading_context(scope.book_url, toc_url.as_deref(), Some(&url), info,
                core.kindle_chapter_title_photo(source, &url, scope, toc_url.as_deref(),
                                                &chapter_name, chapter_index, &action)).await? {
                Some(image) => Ok(json!({ "chapterTitleImageBase64": image })),
                None => Ok(json!({})),
            }
        }
        Request::CacheInfo { source, url, kind, book_url, toc_url } => {
            let source = json_source_name(&source)?;
            let is_chapter = matches!(kind, CacheKind::Content);
            let scope = if is_chapter {
                chapter_cache_scope(core, state, source, book_url.as_deref(), toc_url.as_deref(), &url).await
            } else {
                requested_catalog_scope(state, source, &url, book_url.as_deref())
            };
            Ok(core.kindle_cache_info(source, &url, is_chapter, scope).await?)
        }
        Request::ReviewMarks { source, url, book_url, toc_url, book_name, book_author,
                               chapter_name, chapter_index, chapter_vip, next } => {
            let info = ReadingInfo {
                name: book_name.unwrap_or_default(), author: book_author.unwrap_or_default(),
                chapter_title: chapter_name.unwrap_or_default(), chapter_index: chapter_index.unwrap_or(0),
                is_vip: chapter_vip.unwrap_or(false), next_chapter: next,
            };
            let chapter = read_book_chapter(core, state, json_source_name(&source)?, book_url.as_deref(),
                toc_url.as_deref(), &url, info, false).await?;
            if let Ok(link) = reviews::ChapterLink::parse(&url) {
                reviews::marks(link, &chapter.body).await
            } else {
                source_reviews::load(core, &source).await.ok_or("missing review rule")?
                    .marks(&url, book_url.as_deref().unwrap_or_default(), &chapter.body).await
            }
        }
        Request::Reviews { url, paragraph, page, source, book_url, reply_to } => {
            if let Ok(link) = reviews::ChapterLink::parse(&url) {
                if reply_to.is_some() { return Err("unexpected reply target".into()); }
                reviews::comments(state, link, paragraph, page).await
            } else {
                source_reviews::load(core, source.as_deref().ok_or("missing review source")?).await
                    .ok_or("missing review rule")?
                    .list(&url, book_url.as_deref().unwrap_or_default(), paragraph, page, reply_to).await
            }
        }
        Request::ReviewReplies { url, comment, page } => {
            reviews::replies(state, reviews::ChapterLink::parse(&url)?, comment, page).await
        }
        Request::ClearBookCache { id, binding, progress } => clear_book_cache(core, state, &id, &binding, &progress).await,
        Request::Shelf => update_shelf(state, ShelfUpdate::Read),
        Request::ShelfView => shelf_groups::view(state),
        Request::RefreshShelfCatalog { id, binding, batch } => shelf_catalog::refresh(core, state, &id, &binding, batch).await,
        Request::SetShelfRefresh { id, binding, skip } => shelf_catalog::set_refresh(state, &id, &binding, skip),
        Request::ExportCachedBook { id, binding, inbox, format } =>
            book_export::export(core, state, &inbox, &id, &binding, format).await,
        Request::ListAndroidBooks { config, folder, offset, page_size } =>
            android_books::list(&config, &folder, offset, page_size).await,
        Request::ListAndroidProgress { config, offset } => android_books::list_progress(&config, offset).await,
        Request::ImportAndroidBook { config, path, report_progress } =>
            android_books::download(state, &config, &path, report_progress).await,
        Request::DownloadAllCloudBooks { config, folder, report_progress } =>
            android_books::download_all(state, &config, &folder, report_progress).await,
        Request::UploadAndroidBook { config, id, binding } => android_books::upload(state, &config, &id, &binding).await,
        Request::ShelfEdit { edit } => shelf_groups::edit(state, edit),
        Request::ShelfExchange { inbox, progress, exchange } =>
            shelf_exchange::run(core, state, &inbox, progress.as_deref(), exchange).await,
        Request::CheckWebdav { config } => sync::check(&config).await,
        Request::SyncWebdav { config, progress, background, shelf_data, checkpoint } =>
            sync::sync(core, state, &config, &progress, background, shelf_data, checkpoint).await,
        Request::TransferWebdavBook { config, progress, id, binding, upload, temporary } =>
            sync::transfer_book(state, &config, &progress, &id, &binding, upload, temporary).await,
        Request::KeepWebdavBook { id, binding } => local_books::keep_download(state, id, binding),
        Request::PublishWebdavBooks { config } => sync::publish_originals(state, &config).await,
        Request::AndroidProgress { config, progress, id, binding, push, confirm, pairing, auto_sync, auto_profile } =>
            match android_sync::transfer(core, state, &config, &progress, &id, &binding, push, confirm.as_deref(),
                                         pairing, auto_sync, auto_profile.as_deref()).await {
                Err(error) if error.is::<android_replacements::RuleLimit>() => Ok(json!({"status":"phone_rules_limit"})),
                result => result,
            },
        Request::SyncPositions { id, binding, progress } =>
            sync::select(core, state, &progress, &id, &binding, None).await,
        Request::ChooseSyncPosition { id, binding, progress, revision } =>
            sync::select(core, state, &progress, &id, &binding, Some(&revision)).await,
        Request::RestoreReadingPosition { id, binding, progress, token } =>
            sync::restore_position(core, state, &progress, &id, &binding, &token).await,
        Request::ShelfCover { id, binding } => shelf_cover(core, state, &id, &binding).await,
        Request::SetShelfCover { id, binding, inbox, edit } => set_shelf_cover(state, &inbox, &id, &binding, edit),
        Request::ShelfIntro { id, binding, full } => shelf_intro(core, state, &id, &binding, full).await,
        Request::ShelfDetails { id, binding, progress, full_art } =>
            shelf_details(core, state, &id, &binding, progress.as_deref(), full_art).await,
        Request::RepairIllustrations { id, binding, index, token } =>
            repair_illustrations(core, state, &id, &binding, index, &token).await,
        Request::AddBook { book } => {
            json_source_name(&book.binding.source)?;
            update_shelf(state, ShelfUpdate::Add(book))
        }
        Request::MarkBookOpened { id, binding } => update_shelf(state, ShelfUpdate::Open { id, binding: Some(binding) }),
        Request::RemoveBook { id, binding, delete_local } =>
            remove_shelf_books(state, &[shelf_groups::BookRef { id, binding }], delete_local),
        Request::SwitchBook { id, current, target } => {
            update_shelf(state, ShelfUpdate::Switch { id, current, target, bookmark: None })
        }
        Request::SwitchSources { id, source_offset, source_resume } => {
            let batch = SearchBatch { offset: source_offset, preview: false, resume: source_resume.as_deref() };
            switch_sources(core, state, &id, batch).await
        }
        Request::PrepareSwitch { id, source, url, progress } =>
            Ok(serde_json::to_value(prepare_switch(core, state, &id, source, url, &progress, false).await?)?),
        Request::BatchSwitchBook { id, binding, source, progress } =>
            timeout(Duration::from_secs(26), batch_switch_book(core, state, id, binding, source, &progress)).await?,
        Request::ReadSwitch { id, binding, target, chapter, progress, manual } => {
            read_switch(core, state, id, binding, target, chapter, &progress, manual).await
        }
    }
}

async fn run() -> Result<Value, Box<dyn Error>> {
    let mut args = std::env::args_os().skip(1);
    let state = PathBuf::from(args.next().ok_or("usage: kindle-worker STATE_DIR")?);
    if !state.is_absolute() || args.next().is_some() {
        return Err("expected one absolute state directory".into());
    }
    let mut input = Vec::new();
    io::stdin().take((MAX_REQUEST + 1) as u64).read_to_end(&mut input)?;
    if input.len() > MAX_REQUEST {
        return Err("request exceeds 1 MiB".into());
    }
    let request = serde_json::from_slice(&input)?;
    // Keep the lock outside the directory swapped during restore. A new worker
    // must not recreate data/source-state in the gap between the two renames.
    let lock_root = if state.ends_with("data/source-state") {
        state.parent().unwrap().parent().unwrap()
    } else { &state };
    fs::create_dir_all(lock_root)?;
    let guard = open_state_lock(lock_root, ".kindle-maintenance.lock")?;
    if let Request::Storage { action } = request {
        guard.try_lock()?;
        return maintenance::run(&state, &action);
    }
    guard.try_lock_shared()?;
    if let Request::AppUpdate { install } = request {
        return app_update::run(&state, install.as_deref()).await;
    }
    if let Request::Dictionary { action, id } = request {
        return dictionaries::run(&state, &action, id);
    }
    // Reading the two WebDAV snapshots needs no source database. Avoid
    // contending with the foreground TOC worker for reader-init.lock.
    if let Request::ResumeWebdavBook { config, progress, id, binding } = request {
        return sync::resume_book(&state, &config, &progress, &id, &binding).await;
    }
    let core = init_core(&state).await?;
    dispatch(&core, &state, request).await
}

async fn init_core(state: &Path) -> Result<ReaderCore, Box<dyn Error>> {
    let mut options = ReaderCoreOptions::new(state);
    options.request_timeout_secs = 15;
    fs::create_dir_all(&state)?;
    let core = {
        // Fresh workers can reach SQLite migration concurrently on an empty application directory.
        let _lock = state_lock(&state, "reader-init.lock")?;
        ReaderCore::new(options).await?
    };
    set_js_engine_timeout_secs(JS_TIMEOUT_SECONDS);
    Ok(core)
}

fn retry_seconds(error: &ReaderCoreError) -> Option<u64> {
    if let ReaderCoreError::App(AppError::Internal(source)) = error {
        return source.downcast_ref::<SourceHttpRateLimited>().map(|limit| limit.seconds_remaining());
    }
    None
}

fn error_code(error: &ReaderCoreError) -> &'static str {
    if let ReaderCoreError::App(AppError::Internal(source)) = error {
        // Legacy rules call the HTTP client through anyhow before reaching ReaderCore.
        if source.is::<reqwest::Error>() || source.is::<BookScriptNetworkError>() {
            return "NETWORK_FAILED";
        }
        if source.is::<SourceHttpRateLimited>() {
            return "RATE_LIMITED";
        }
        if source.is::<SourceHttpIncomplete>() {
            return "SOURCE_PAGE_INCOMPLETE";
        }
        let oversized = source.downcast_ref::<SourceHttpBodyTooLarge>();
        let http_status = source.downcast_ref::<BookPageHttpStatus>().map(|status| status.0)
            .or_else(|| oversized.map(|error| error.0));
        if let Some(status) = http_status {
            return match status {
                401 => "SOURCE_LOGIN_REQUIRED",
                429 => "RATE_LIMITED",
                200..=299 if oversized.is_some() => "SOURCE_PAGE_TOO_LARGE",
                _ => "SOURCE_HTTP_FAILED",
            };
        }
        if source.is::<BookPageWebView>() {
            return "WEBVIEW_REQUIRED";
        }
        if source.is::<BookVerificationRequired>() {
            return "SOURCE_VERIFICATION_REQUIRED";
        }
        if source.is::<BookLoginCheckFailed>() {
            return "SOURCE_LOGIN_CHECK_FAILED";
        }
        if source.is::<BookRuleJsTimeout>() {
            return "SCRIPT_TIMEOUT";
        }
        if source.downcast_ref::<io::Error>().is_some_and(|error| error.kind() == io::ErrorKind::StorageFull) {
            return "STORAGE_FULL";
        }
        if source.to_string().starts_with("JS Exception:") {
            return "SOURCE_SCRIPT_FAILED";
        }
    }
    error.code()
}

#[tokio::main(flavor = "current_thread")]
async fn main() -> io::Result<()> {
    let response = match run().await {
        Ok(result) => json!({ "ok": true, "result": result }),
        Err(error) => match error.downcast_ref::<ReaderCoreError>() {
            Some(core) => {
                let mut response = json!({ "ok": false, "error": core.to_string(), "errorCode": error_code(core) });
                if let Some(seconds) = retry_seconds(core) { response["retryAfterSeconds"] = json!(seconds); }
                response
            }
            None if error.is::<ChapterEncodingRequired>() =>
                json!({ "ok": false, "error": error.to_string(), "errorCode": "CHAPTER_ENCODING_REQUIRED" }),
            None if error.is::<reader_core::service::sync_webdav::StrongEtagRequired>() =>
                json!({ "ok": false, "error": error.to_string(), "errorCode": "WEBDAV_STRONG_ETAG_REQUIRED" }),
            None => {
                if let Some(import) = error.downcast_ref::<SourceImportError>() {
                    json!({ "ok": false, "error": import.to_string(), "errorCode": import.code() })
                } else if let Some(import) = error.downcast_ref::<dictionaries::ImportError>() {
                    json!({ "ok": false, "error": import.to_string(), "errorCode": import.code() })
                } else if let Some(access) = error.downcast_ref::<sync::WebDavAccessError>() {
                    json!({ "ok": false, "error": access.to_string(), "errorCode": access.code(),
                            "httpStatus": access.0.as_u16(), "httpMethod": access.1 })
                } else if error.is::<sync::WebDavTimeout>() {
                    json!({ "ok": false, "error": error.to_string(), "errorCode": "WEBDAV_TIMEOUT" })
                } else {
                    json!({ "ok": false, "error": error.to_string() })
                }
            }
        },
    };
    let data = serde_json::to_vec(&response)?;
    let mut stdout = io::stdout().lock();
    if data.len() > MAX_RESPONSE {
        stdout.write_all(b"{\"ok\":false,\"error\":\"response exceeds 4 MiB\"}\n")
    } else {
        stdout.write_all(&data)?;
        stdout.write_all(b"\n")
    }
}
