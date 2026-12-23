use super::{
    android_books, bookmark_path, covers, epub, fixed_pages, fs, io, json, local_books, read_bookmark, read_shelf, read_shelf_file, reading_stats,
    save_shelf_file, shelf_exchange, shelf_groups::Organization, state_lock, sync_annotations, sync_edits, sync_published_shelf_file,
    BookBinding, Bookmark, Deserialize, Error, File, Path, PathBuf, Read, ReaderCore, Serialize,
    ShelfBook, Value, Write, MAX_BOOKMARK_CONTEXT, MAX_RESPONSE, MAX_SOURCE_IMPORT_BYTES,
};
use base64::{engine::general_purpose::STANDARD, Engine as _};
use futures::{stream, StreamExt};
use reader_core::{service::sync_webdav::{StrongEtagRequired, WebDavClient, WebDavConfig, WebDavStatusError}, ReaderCoreError};
use reqwest::{header::HeaderValue, StatusCode, Url};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet};
use tokio::io::{AsyncReadExt, AsyncSeekExt, AsyncWriteExt};
use tokio::time::{timeout, Duration};

const DOMAIN: &str = "library_v1";
const SHELF_DOMAIN: &str = "shelf_data_v1";
const ORDER_DOMAIN: &str = "shelf_order_v1";
const COVERS_DOMAIN: &str = "shelf_covers_v1";
const COVER_BATCH: usize = 16;
const COVER_CONCURRENCY: usize = 3;
const COVER_WIRE_LIMIT: usize = covers::SHARED_COVER_LIMIT.div_ceil(3) * 4 + 2;
// Older Kindle builds store a device-local counter, not a Unix timestamp.
const FIRST_OPEN_TIMESTAMP: u64 = 1_000_000_000_000;
const JOURNAL: &str = "kindle-webdav.json";
const MAX_CHOICES: usize = 8;
type Result<T> = std::result::Result<T, Box<dyn Error>>;

#[derive(Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub(super) struct Connection {
    #[serde(default)]
    url: String,
    #[serde(default)]
    username: String,
    #[serde(default)]
    password: String,
    #[serde(default)]
    allow_http: bool,
    #[serde(default = "auto_sync_default")]
    auto_sync: bool,
    pub(super) android_progress: Option<super::android_sync::Options>,
}

fn auto_sync_default() -> bool { true }

#[derive(Deserialize, PartialEq)]
#[serde(default, rename_all = "camelCase", deny_unknown_fields)]
struct SyncContent {
    library: bool,
    shelf_data: bool,
    annotations: bool,
}

impl Default for SyncContent {
    fn default() -> Self {
        Self { library: true, shelf_data: true, annotations: true }
    }
}

impl SyncContent {
    fn load(config: &Path) -> Result<Self> {
        Ok(load(&config.with_file_name("webdav-sync.json"), 1024)?.unwrap_or_default())
    }
}

#[derive(Debug)]
pub(super) struct WebDavAccessError(pub(super) StatusCode, pub(super) &'static str);

impl WebDavAccessError {
    pub(super) fn code(&self) -> &'static str {
        match self.0 {
            StatusCode::UNAUTHORIZED => "WEBDAV_AUTH_FAILED",
            StatusCode::FORBIDDEN => "WEBDAV_FORBIDDEN",
            StatusCode::NOT_FOUND => "WEBDAV_DIRECTORY_MISSING",
            StatusCode::TOO_MANY_REQUESTS => "WEBDAV_RATE_LIMITED",
            StatusCode::INSUFFICIENT_STORAGE => "WEBDAV_STORAGE_FULL",
            StatusCode::CONFLICT => "WEBDAV_DIRECTORY_CONFLICT",
            StatusCode::PRECONDITION_FAILED => "WEBDAV_CHANGED",
            StatusCode::METHOD_NOT_ALLOWED | StatusCode::NOT_IMPLEMENTED => "WEBDAV_ENDPOINT_INVALID",
            status if status.is_success() || status.is_redirection() => "WEBDAV_ENDPOINT_INVALID",
            status if status.is_server_error() => "WEBDAV_SERVER_ERROR",
            _ => "WEBDAV_HTTP_ERROR",
        }
    }
}

impl std::fmt::Display for WebDavAccessError {
    fn fmt(&self, out: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(out, "WebDAV {} failed: HTTP {}", self.1, self.0.as_u16())
    }
}

impl Error for WebDavAccessError {}

#[derive(Debug, thiserror::Error)]
#[error("WebDAV request timed out")]
pub(super) struct WebDavTimeout;

pub(super) fn dav_error(error: ReaderCoreError, fallback: &'static str) -> Box<dyn Error> {
    match error {
        ReaderCoreError::Anyhow(error) => {
            if let Some(failure) = error.downcast_ref::<WebDavStatusError>() {
                return WebDavAccessError(failure.status, failure.method).into();
            }
            if error.is::<StrongEtagRequired>() { return StrongEtagRequired.into(); }
        }
        ReaderCoreError::Http(error) if error.is_timeout() => return WebDavTimeout.into(),
        _ => (),
    }
    fallback.into()
}

#[derive(Clone, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
struct Anchor {
    chapter: String,
    document: String,
    offset: usize,
    context: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    finished_chapter: Option<String>,
}

impl Anchor {
    fn from_bookmark<'a>(saved: Bookmark, known: impl IntoIterator<Item = &'a Anchor>) -> Self {
        // A verified relocation updates the reader's physical byte offset, not
        // the passage we acknowledged. Never infer this from similar excerpts.
        // Both ends must match, including the current file after an offline edit.
        if let Some(prior) = known.into_iter().find(|old| {
            old.chapter == saved.chapter && saved.relocated_from(&old.document, old.offset)
        }) {
            return Self { finished_chapter: saved.finished_chapter, ..prior.clone() };
        }
        Self {
            chapter: saved.chapter,
            document: saved.document,
            offset: saved.offset,
            context: saved.context.as_str().unwrap_or("").into(),
            finished_chapter: saved.finished_chapter,
        }
    }

    fn valid(&self, binding: &BookBinding) -> bool {
        let valid_chapter = |chapter: &str| {
            if chapter.is_empty() || chapter.len() >= 4096 || chapter.contains('\0') { return false; }
            if binding.source != local_books::SOURCE { return true; }
            chapter.strip_prefix(&binding.book_url).and_then(|tail| tail.strip_prefix('/'))
                .is_some_and(|index| index.parse::<usize>().is_ok())
        };
        valid_chapter(&self.chapter) &&
            self.finished_chapter.as_deref().is_none_or(valid_chapter) &&
            hex_id(&self.document, 16) && self.offset <= 2 * 1024 * 1024 &&
            self.context.len() <= MAX_BOOKMARK_CONTEXT && !self.context.contains('\0')
    }

    fn revision(&self) -> Result<String> {
        Ok(digest(&serde_json::to_vec(self)?))
    }
}

type Positions = BTreeMap<String, Anchor>;
type Attempts = BTreeMap<String, BTreeSet<String>>;

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Record {
    binding: BookBinding,
    name: String,
    author: String,
    positions: Positions,
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Collection {
    version: u8,
    books: BTreeMap<String, Record>,
}

#[derive(Clone, Deserialize, Serialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
struct OrderEntry {
    book: String,
    last_opened: u64,
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct ShelfOrder {
    books: Vec<OrderEntry>,
}

impl ShelfOrder {
    fn from_shelf(shelf: &[ShelfBook]) -> Result<Self> {
        let mut books = shelf.iter().map(|book| Ok(OrderEntry {
            book: book.binding.id()?,
            last_opened: book.last_opened,
        })).collect::<Result<Vec<_>>>()?;
        books.sort_by_key(|entry| std::cmp::Reverse(entry.last_opened));
        Ok(Self { books })
    }

    fn validate(&self) -> Result<()> {
        let mut seen = BTreeSet::new();
        if !self.books.is_sorted_by_key(|entry| std::cmp::Reverse(entry.last_opened)) ||
            self.books.iter().any(|entry| !hex_id(&entry.book, 32) || entry.last_opened >= i64::MAX as u64 ||
                !seen.insert(&entry.book)) {
            return Err("invalid WebDAV shelf order".into());
        }
        Ok(())
    }

    fn merge(&mut self, local: &Self) -> bool {
        let ranks: BTreeMap<_, _> = self.books.iter().enumerate()
            .map(|(index, entry)| (entry.book.clone(), index)).collect();
        let mut appended = Vec::new();
        let mut changed = false;
        for entry in &local.books {
            // Only wall-clock readings from another device can supersede the
            // first device's legacy ordering. A local counter is not comparable.
            let opened = if entry.last_opened >= FIRST_OPEN_TIMESTAMP { entry.last_opened } else { 0 };
            if let Some(&index) = ranks.get(&entry.book) {
                let current = &mut self.books[index].last_opened;
                if opened > *current {
                    *current = opened;
                    changed = true;
                }
            } else {
                appended.push(OrderEntry { book: entry.book.clone(), last_opened: opened });
            }
        }
        if !changed && appended.is_empty() { return false; }
        self.books.splice(..0, appended);
        self.books.sort_by_key(|entry| std::cmp::Reverse(entry.last_opened));
        true
    }

    fn apply(&self, shelf: &mut [ShelfBook]) -> Result<bool> {
        let cloud: BTreeMap<_, _> = self.books.iter().enumerate()
            .map(|(rank, entry)| (entry.book.as_str(), (rank, entry.last_opened))).collect();
        let mut ranks = BTreeMap::new();
        let mut changed = false;
        for book in shelf.iter_mut() {
            let binding = book.binding.id()?;
            let Some(&(rank, opened)) = cloud.get(binding.as_str()).or_else(|| cloud.get(book.id.as_str())) else {
                continue;
            };
            ranks.insert(book.id.clone(), rank);
            let opened = if book.last_opened < FIRST_OPEN_TIMESTAMP { opened } else { opened.max(book.last_opened) };
            changed |= book.last_opened != opened;
            book.last_opened = opened;
        }
        let rank = |book: &ShelfBook| ranks.get(&book.id).copied().unwrap_or(usize::MAX);
        if !shelf.is_sorted_by_key(rank) {
            shelf.sort_by_key(rank);
            changed = true;
        }
        Ok(changed)
    }
}

async fn sync_shelf_order(dav: &WebDavClient, shelf: &[ShelfBook]) -> Result<Option<ShelfOrder>> {
    let local = ShelfOrder::from_shelf(shelf)?;
    local.validate()?;
    timeout(Duration::from_secs(10), async {
        for _ in 0..4 {
            let (order, validator) = match dav.get_versioned_domain(ORDER_DOMAIN, MAX_RESPONSE).await
                .map_err(|error| dav_error(error, "WebDAV shelf order read failed"))? {
                Some((value, validator)) => {
                    let mut remote: ShelfOrder = serde_json::from_value(value)?;
                    remote.validate()?;
                    if !remote.merge(&local) { return Ok(Some(remote)); }
                    (remote, Some(validator))
                }
                None if local.books.is_empty() => return Ok(None),
                None => {
                    check_base(dav).await?;
                    (ShelfOrder { books: local.books.clone() }, None)
                }
            };
            let bytes = serde_json::to_vec(&order)?;
            if bytes.len() > MAX_RESPONSE { return Err("WebDAV shelf order exceeds size limit".into()); }
            if dav.put_versioned_domain(ORDER_DOMAIN, bytes, validator.as_ref()).await
                .map_err(|error| dav_error(error, "WebDAV shelf order write failed"))? {
                return Ok(Some(order));
            }
        }
        Err("WebDAV shelf order changed repeatedly".into())
    }).await?
}

impl Collection {
    fn empty() -> Self {
        Self { version: 1, books: BTreeMap::new() }
    }

    fn validate(&self) -> Result<()> {
        if self.version != 1 { return Err("unsupported WebDAV library version".into()); }
        for (id, book) in &self.books {
            book.binding.validate()?;
            if &book.binding.id()? != id || book.name.trim().is_empty() ||
                book.name.len() >= 256 || book.author.len() >= 256 ||
                book.name.contains('\0') || book.author.contains('\0') || book.positions.len() > MAX_CHOICES {
                return Err("invalid WebDAV book record".into());
            }
            for (revision, anchor) in &book.positions {
                if !anchor.valid(&book.binding) || &anchor.revision()? != revision {
                    return Err("invalid WebDAV reading position".into());
                }
            }
        }
        Ok(())
    }
}

#[derive(Default, Deserialize, PartialEq, Serialize)]
#[serde(default, rename_all = "camelCase")]
struct Observed {
    local: Option<Anchor>,
    positions: Positions,
    resolved: bool,
}

#[derive(Clone, Deserialize, PartialEq, Serialize)]
struct PendingBook {
    binding: BookBinding,
    name: String,
    author: String,
}

#[derive(Default, Deserialize, Serialize)]
struct Journal {
    account: String,
    books: BTreeMap<String, Observed>,
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    pending: BTreeMap<String, PendingBook>,
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    attempted: Attempts,
}

pub(super) fn digest(bytes: &[u8]) -> String {
    format!("{:x}", Sha256::digest(bytes))
}

pub(super) fn hex_id(id: &str, length: usize) -> bool {
    id.len() == length && id.bytes().all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
}

pub(super) fn load_bytes(path: &Path, limit: usize) -> Result<Option<Vec<u8>>> {
    let file = match File::open(path) {
        Ok(file) => file,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(error.into()),
    };
    let mut data = Vec::new();
    file.take((limit + 1) as u64).read_to_end(&mut data)?;
    if data.len() > limit { return Err("WebDAV file exceeds size limit".into()); }
    Ok(Some(data))
}

pub(super) fn load<T: serde::de::DeserializeOwned>(path: &Path, limit: usize) -> Result<Option<T>> {
    load_bytes(path, limit)?.map(|data| serde_json::from_slice(&data).map_err(Into::into)).transpose()
}

pub(super) fn save(path: &Path, data: &impl Serialize) -> Result<()> {
    save_bytes(path, &serde_json::to_vec(data)?)
}

pub(super) fn save_bytes(path: &Path, data: &[u8]) -> Result<()> {
    let parent = path.parent().ok_or("missing parent directory")?;
    fs::create_dir_all(parent)?;
    let mut staged = tempfile::NamedTempFile::new_in(parent)?;
    staged.as_file_mut().write_all(data)?;
    staged.as_file().sync_all()?;
    staged.persist(path)?;
    sync_published_shelf_file(path)?;
    Ok(())
}

fn journal(state: &Path) -> Result<Journal> {
    Ok(load(&state.join(JOURNAL), MAX_RESPONSE * 2)?.unwrap_or_default())
}

pub(super) fn try_lease(state: &Path, name: &str) -> Result<Option<File>> {
    let lease = super::open_state_lock(state, name)?;
    match lease.try_lock() {
        Ok(()) => Ok(Some(lease)),
        Err(fs::TryLockError::WouldBlock) => Ok(None),
        Err(fs::TryLockError::Error(error)) => Err(error.into()),
    }
}

fn position(progress: &Path, book: &ShelfBook, seen: Option<&Observed>) -> Result<(PathBuf, Option<Anchor>, u8)> {
    let path = bookmark_path(progress, &book.id, &book.binding.id()?)?;
    let saved = read_bookmark(&path, &book.binding);
    let px = saved.as_ref().map_or(42, |bookmark| bookmark.px);
    let anchor = saved.map(|s| Anchor::from_bookmark(s, seen.and_then(|o| o.local.as_ref())))
        .filter(|anchor| anchor.valid(&book.binding));
    Ok((path, anchor, px))
}

fn save_anchor(path: &Path, binding: &BookBinding, anchor: &Anchor, px: u8) -> Result<()> {
    save(path, &Bookmark {
        version: 1,
        source: binding.source.clone(),
        toc: binding.toc_url.clone(),
        chapter: anchor.chapter.clone(),
        document: anchor.document.clone(),
        offset: anchor.offset,
        px,
        context: Value::String(anchor.context.clone()),
        relocated: Value::Null,
        finished_chapter: anchor.finished_chapter.clone(),
    })
}

// Kept beside this binding's bookmark, never in library_v1. A device may
// receive several updates between two actual reading sessions.
#[derive(Deserialize, Serialize)]
struct ResumePair {
    account: String,
    binding: String,
    received: Anchor,
    previous: Option<Anchor>,
    #[serde(default)]
    on_previous: bool,
    #[serde(default)]
    continued: bool,
}

impl Anchor {
    fn same_place(&self, other: &Self) -> bool {
        self.chapter == other.chapter && self.offset == other.offset &&
            (self.offset == 0 || self.document == other.document)
    }
}

impl ResumePair {
    fn current(&self, saved: Bookmark) -> Anchor {
        Anchor::from_bookmark(saved, std::iter::once(&self.received).chain(self.previous.as_ref()))
    }

    // Each end can move as the user continues reading. If power was lost
    // between saving the pair and the bookmark, trust the actual bookmark.
    fn on_previous(&self, here: &Anchor) -> bool {
        self.previous.as_ref().is_some_and(|old| old.same_place(here) ||
            (self.on_previous && !self.received.same_place(here)))
    }

    fn places<'a>(&'a self, here: &'a Anchor) -> [&'a Anchor; 2] {
        let next = if self.on_previous(here) { &self.received } else { self.previous.as_ref().unwrap_or(here) };
        [here, next]
    }
}

fn read_pair(path: &Path, binding: &BookBinding) -> Option<ResumePair> {
    let pair = load::<ResumePair>(&path.with_extension("json.resume"), 128 * 1024).ok()??;
    (pair.binding == binding.id().ok()? && hex_id(&pair.account, 64) &&
        pair.received.valid(binding) && pair.previous.as_ref().is_none_or(|a| a.valid(binding))).then_some(pair)
}

fn receive_position(path: &Path, binding: &BookBinding, account: &str,
                    local: Option<&Anchor>, incoming: &Anchor, px: u8) -> Result<()> {
    if local.is_none_or(|here| !here.same_place(incoming)) {
        let previous = match local {
            Some(here) => match read_pair(path, binding) {
                Some(last) if last.account == account && !last.continued && last.received.same_place(here) => last.previous,
                _ => Some(here.clone()),
            },
            None => None,
        };
        let pair = ResumePair {
            account: account.into(), binding: binding.id()?, received: incoming.clone(),
            previous: previous.filter(|old| !old.same_place(incoming)),
            on_previous: false, continued: false,
        };
        // A failed write must leave the only copy of the local position intact.
        save(&path.with_extension("json.resume"), &pair)?;
    }
    save_anchor(path, binding, incoming, px)
}

fn resume_line(text: &str, limit: usize) -> String {
    let clean = text.split_whitespace().collect::<Vec<_>>().join(" ");
    if clean.len() <= limit { clean } else { format!("{}…", &clean[..clean.floor_char_boundary(limit)]) }
}

fn resume_token(pair: &ResumePair, current: &Anchor) -> Result<String> {
    Ok(digest(&serde_json::to_vec(&(pair, current))?))
}

// Details and restore use the same chapter identities. Never infer a chapter
// from the old page number or silently substitute a new chapter at that index.
fn resume_labels(state: &Path, book: &BookBinding, anchors: [&Anchor; 2], catalog: Option<&[super::ChapterItem]>)
    -> [Option<String>; 2]
{
    if book.source == local_books::SOURCE {
        let indices = anchors.map(|a| a.chapter.rsplit('/').next().and_then(|i| i.parse().ok()).unwrap_or(usize::MAX));
        return local_books::position_labels(state, &book.book_url, indices).unwrap_or_default().0;
    }
    anchors.map(|a| catalog?.iter().find(|c| c.url == a.chapter).map(|c| c.name.clone()))
}

pub(super) fn resume_details(state: &Path, progress: Option<&Path>, book: &ShelfBook,
                             catalog: Option<&[super::ChapterItem]>) -> Option<Value> {
    let binding = &book.binding;
    let path = bookmark_path(progress?, &book.id, &binding.id().ok()?).ok()?;
    let pair = read_pair(&path, binding)?;
    let saved = read_bookmark(&path, binding)?;
    let local = (saved.document.clone(), saved.offset);
    let current = pair.current(saved);
    if !current.valid(binding) { return None; }
    let places = pair.places(&current);
    let labels = resume_labels(state, binding, places, catalog);
    let at_previous = pair.on_previous(&current);
    let describe = |title: &str, label: &Option<String>, at: &Anchor| {
        let label = label.as_deref().filter(|s| !s.trim().is_empty()).unwrap_or("章节未定位");
        let mut line = format!("{title} · {}", resume_line(label, 180));
        let excerpt = resume_line(&at.context, MAX_BOOKMARK_CONTEXT);
        if !excerpt.is_empty() {
            line.push('\n');
            line.push_str(&excerpt);
            if !excerpt.ends_with(['。', '！', '？', '…', '”', '」']) { line.push('…'); }
        }
        line
    };
    let heading = if at_previous { "已回到本机" }
        else if !pair.continued && pair.received.same_place(&current) { "上次同步" }
        else { "当前进度" };
    let mut text = describe(heading, &labels[0], &current);
    // New marks use the local text, synced ones may still use the original.
    let locations = [(local.0.as_str(), local.1), (current.document.as_str(), current.offset)];
    if let Some(quote) = sync_annotations::nearby_quote(&path, binding, &current.chapter, &locations) {
        text.push_str(&format!("\n\n附近划线\n「{}」", resume_line(&quote, 360)));
    }
    let mut result = json!({"atPrevious": at_previous, "continued":pair.continued});
    if !places[1].same_place(&current) {
        text.push_str("\n\n");
        let other = if !at_previous { "同步前的本机位置" } else if pair.continued { "刚才读到" } else { "上次同步" };
        text.push_str(&describe(other, &labels[1], places[1]));
        if labels[1].is_some() {
            result["token"] = json!(resume_token(&pair, &current).ok()?);
        }
    }
    result["text"] = json!(text);
    Some(result)
}

pub(super) async fn restore_position(core: &ReaderCore, state: &Path, progress: &Path, id: &str,
                                    binding: &str, token: &str) -> Result<Value> {
    // Do not hold shelf or reader locks while loading a potentially large catalog.
    let books = super::cache_book_index(state)?;
    let row = books.iter().find(|book| book.id == id).ok_or("book was removed")?;
    let target = &row.binding;
    if target.id()? != binding { return Err("book source changed".into()); }
    let catalog = if target.source == local_books::SOURCE { None } else {
        let scope = super::catalog_cache_scope(&books, &target.source, &target.toc_url, Some(&target.book_url));
        core.kindle_cached_catalog(&target.source, &target.toc_url, scope).await?
    };
    let busy = json!({"status":"busy"});
    let Some(_sync) = try_lease(state, "kindle-webdav.lock")? else { return Ok(busy); };
    let Some(_shelf) = try_lease(state, "kindle-shelf.lock")? else { return Ok(busy); };
    let Some(_reader) = try_lease(state, "kindle-reading.lock")? else { return Ok(busy); };
    let changed = json!({"status":"changed"});
    if !read_shelf(state)?.iter().any(|r| r.id == id && &r.binding == target) { return Ok(changed); }
    let path = bookmark_path(progress, id, binding)?;
    let Some(mut pair) = read_pair(&path, target) else { return Ok(changed); };
    let Some(saved) = read_bookmark(&path, target) else { return Ok(changed); };
    let px = saved.px;
    let current = pair.current(saved);
    if !current.valid(target) { return Ok(changed); }
    let log = journal(state)?;
    if pair.account != log.account || resume_token(&pair, &current)? != token ||
        log.books.get(binding).is_none_or(conflict) || log.attempted.contains_key(binding) {
        return Ok(changed);
    }
    let at_previous = pair.on_previous(&current);
    let places = pair.places(&current);
    if places[1].same_place(&current) ||
        resume_labels(state, target, places, catalog.as_deref())[1].is_none() { return Ok(changed); }
    let mut next = places[1].clone();
    // Returning to a passage is a local page turn. Preserve the reader's font
    // and completion, and let normal sync reconcile this edit after reading.
    next.finished_chapter = current.finished_chapter.clone();
    if at_previous {
        pair.previous = Some(current);
    } else {
        pair.continued |= !pair.received.same_place(&current);
        pair.received = current;
    }
    pair.on_previous = !at_previous;
    save(&path.with_extension("json.resume"), &pair)?;
    save_anchor(&path, target, &next, px)?;
    Ok(json!({"status":"restored"}))
}

fn merge(
    remote: &mut Collection, shelf: &[ShelfBook], local: &BTreeMap<String, Option<Anchor>>, journal: &Journal,
    attempted: &mut Attempts,
) -> Result<bool> {
    let mut changed = false;
    for book in shelf {
        let id = book.binding.id()?;
        if book.cloud_only && !remote.books.contains_key(&id) { continue; }
        let record = remote.books.entry(id.clone()).or_insert_with(|| {
            changed = true;
            Record {
                binding: book.binding.clone(), name: book.name.clone(), author: book.author.clone(),
                positions: BTreeMap::new(),
            }
        });
        if !record.binding.same_book(&book.binding) { return Err("WebDAV book identity collision".into()); }
        let Some(anchor) = &local[&id] else { continue; };
        let revision = anchor.revision()?;
        let attempts = attempted.entry(id.clone()).or_default();
        // Keep prior attempts only if the server still has them. Another failed write may leave them there.
        attempts.retain(|prior| record.positions.contains_key(prior));
        let mut superseded = false;
        for prior in attempts.iter().filter(|&prior| prior != &revision) {
            superseded |= record.positions.remove(prior).is_some();
        }
        changed |= superseded;
        let seen = journal.books.get(&id);
        if !superseded && !record.positions.is_empty() &&
            seen.is_some_and(|seen| !seen.resolved && seen.local.as_ref() == Some(anchor)) { continue; }

        if let Some(seen) = seen {
            if seen.resolved || seen.positions.len() <= 1 {
                for revision in seen.positions.keys() { changed |= record.positions.remove(revision).is_some(); }
            } else if let Some(previous) = &seen.local {
                changed |= record.positions.remove(&previous.revision()?).is_some();
            }
        }
        if record.positions.insert(revision.clone(), anchor.clone()).is_none() {
            attempts.insert(revision);
            changed = true;
        }
    }
    attempted.retain(|_, attempts| !attempts.is_empty());
    Ok(changed)
}

pub(super) fn installed(state: &Path, binding: &BookBinding) -> Result<bool> {
    if binding.source != local_books::SOURCE { return Ok(true); }
    let book = local_books::library(state).join(local_books::book_hash(&binding.book_url)?);
    let fixed = book.join(fixed_pages::INDEX).is_file();
    let epub = book.join("epub.json").is_file() || (fixed && book.join(epub::FIXED_INDEX).is_file());
    Ok((epub && book.join("book.epub").is_file()) ||
       (fixed &&
        (book.join("original.pdf").is_file() || book.join("original.cbz").is_file())) ||
       (book.join("index.json").is_file() && book.join("body.txt").is_file()))
}

fn apply(
    state: &Path, progress: &Path, remote: Collection, before: BTreeMap<String, Option<Anchor>>,
    mut journal: Journal, mut journal_changed: bool, background: bool, checkpoint: bool, order: Option<ShelfOrder>,
    edits: BTreeMap<String, sync_edits::Edit<bool>>,
) -> Result<Value> {
    let _lock = state_lock(state, "kindle-shelf.lock")?;
    let shelf = read_shelf(state)?;
    let archive = state.join("kindle-shelf-removed.json");
    let mut removed = read_shelf_file(&archive)?;
    // Re-read under the shelf lock: the user may have edited the shelf during HTTP.
    let mut membership = sync_edits::Membership::load(state, sync_edits::BOOKS, Some(&journal.account))?;
    let restored = edits.keys().filter(|id| membership.removed(id)).collect::<BTreeSet<_>>();
    membership.merge(&edits);
    let mut hidden = 0;
    let mut visible = Vec::with_capacity(shelf.len());
    for row in shelf {
        if membership.removed(&row.binding.id()?) {
            removed.retain(|old| old.id != row.id);
            removed.push(row);
            hidden += 1;
        } else {
            visible.push(row);
        }
    }
    let mut shelf = visible;
    if hidden > 0 { save_shelf_file(&archive, &removed, None, true)?; }
    let (mut added, mut updated, mut conflicts) = (0, 0, 0);
    let mut pending = BTreeMap::new();
    for (id, book) in &remote.books {
        if membership.removed(id) { continue; }
        let archived = removed.iter().find(|row| row.owns(&book.binding));
        let existing = shelf.iter().find(|row| row.owns(&book.binding) || row.id == *id);
        // Legacy local removals and explicit "delete local copy" stay device-only.
        if archived.is_some() && existing.is_none() &&
            !(restored.contains(id) && membership.restored(id)) { continue; }
        if existing.is_some_and(|row| !row.cloud_only) { continue; }
        let cloud = !installed(state, &book.binding)?;
        if cloud && existing.is_none_or(|row| row.cloud_only) {
            pending.insert(id.clone(), PendingBook {
                binding: book.binding.clone(), name: book.name.clone(), author: book.author.clone(),
            });
        }
        if existing.is_some() { continue; }
        let mut row = archived.filter(|row| row.binding.same_book(&book.binding) &&
                !shelf.iter().any(|current| current.id == row.id)).cloned().unwrap_or_else(|| ShelfBook {
            id: id.clone(), binding: book.binding.clone(), name: book.name.clone(), author: book.author.clone(),
            previous_bindings: Vec::new(), last_opened: 0, cover_file: None, skip_shelf_refresh: false,
            cloud_only: cloud,
        });
        row.cloud_only = cloud;
        shelf.push(row);
        added += 1;
    }
    let order_changed = match order {
        Some(order) => order.apply(&mut shelf)?,
        None => false,
    };
    if added > 0 || hidden > 0 || order_changed {
        save_shelf_file(&state.join("kindle-shelf.json"), &shelf, None, true)?;
    }
    membership.save(state, sync_edits::BOOKS)?;
    let pending_changed = pending != journal.pending;
    journal_changed |= pending_changed;
    journal.pending = pending;
    let missing = journal.pending.len();
    let journal_count = journal.books.len();
    journal.books.retain(|id, _| remote.books.contains_key(id));
    journal_changed |= journal_count != journal.books.len();
    let reader = try_lease(state, "kindle-reading.lock")?;
    let reading = reader.is_none();
    let mut conflict_changed = journal_changed;
    for book in &shelf {
        let id = book.binding.id()?;
        let Some(record) = remote.books.get(&id) else { continue; };
        if book.cloud_only && journal.pending.contains_key(&id) { continue; }
        let (path, mut local, px) = position(progress, book, journal.books.get(&id))?;
        let snapshot = before.get(&id).and_then(Option::as_ref);
        if reading || checkpoint || local.as_ref() != snapshot {
            // Acknowledge only the snapshot we sent. The reader may already have saved another page.
            let Some(anchor) = snapshot else { continue; };
            if !record.positions.contains_key(&anchor.revision()?) { continue; }
            local = Some(anchor.clone());
        } else if let Some(anchor) = record.positions.values().next() {
            if record.positions.len() == 1 && local.as_ref() != Some(anchor) {
                receive_position(&path, &book.binding, &journal.account, local.as_ref(), anchor, px)?;
                local = Some(anchor.clone());
                updated += 1;
            }
        }
        let observed = Observed { local, positions: record.positions.clone(), resolved: false };
        let old = journal.books.get(&id);
        if conflict(&observed) { conflicts += 1; }
        conflict_changed |= old.is_some_and(conflict) != conflict(&observed);
        if old != Some(&observed) {
            journal.books.insert(id, observed);
            journal_changed = true;
        }
    }
    drop(reader);
    if journal_changed || !journal.attempted.is_empty() {
        journal.attempted.clear();
        save(&state.join(JOURNAL), &journal)?;
    }
    let mut result = json!({"status": "synced", "added": added, "positions": updated,
                            "missingLocal": missing, "conflicts": conflicts});
    if hidden > 0 { result["removed"] = json!(hidden); }
    if background {
        result["changed"] = Value::Bool(hidden > 0 || added > 0 || updated > 0 || conflict_changed || pending_changed || order_changed);
    }
    Ok(result)
}

impl Connection {
    pub(super) fn load(path: &Path) -> Result<Option<Self>> {
        Ok(load::<Self>(path, 16 * 1024)?.filter(|config| !config.url.trim().is_empty()))
    }

    pub(super) fn load_for_profile(path: &Path, profile: &str) -> Result<Option<Self>> {
        let Some(data) = load_bytes(path, 16 * 1024)? else { return Ok(None); };
        if super::android_sync::document(std::str::from_utf8(&data)?) != profile {
            return Ok(None);
        }
        let config: Self = serde_json::from_slice(&data)?;
        Ok((!config.url.trim().is_empty()).then_some(config))
    }

    pub(super) fn android_directory(&self) -> &str {
        self.android_progress.as_ref().map_or("legado", |options| options.directory.as_str())
    }

    pub(super) fn open(self) -> Result<(WebDavClient, String)> {
        let config = self;
        let url = Url::parse(&config.url).map_err(|_| "invalid WebDAV URL")?;
        if url.host().is_none() || !url.username().is_empty() || url.password().is_some() ||
            url.query().is_some() || url.fragment().is_some() { return Err("invalid WebDAV URL".into()); }
        let account = digest(&serde_json::to_vec(&(url.as_str().trim_end_matches('/'), &config.username))?);
        let client = reqwest::Client::builder().redirect(reqwest::redirect::Policy::none())
            .timeout(Duration::from_secs(8)).build()?;
        let dav = WebDavClient::new(client, WebDavConfig {
            enabled: true, provider: "custom".into(), base_url: url.into(), username: config.username,
            root_dir: "kindle-legado".into(), allow_http: config.allow_http,
            enabled_domains: vec![DOMAIN.into(), SHELF_DOMAIN.into(), ORDER_DOMAIN.into(), COVERS_DOMAIN.into(),
                                  sync_annotations::DOMAIN.into(), reading_stats::DOMAIN.into(), sync_edits::BOOKS.into(),
                                  sync_edits::SOURCES.into(), sync_edits::COVERS.into()],
            deferred_domains: Vec::new(),
        }, config.password)?;
        Ok((dav, account))
    }
}

pub(super) async fn sync(core: &ReaderCore, state: &Path, config: &Path, progress: &Path,
                         background: bool, shelf_data: bool, checkpoint: bool) -> Result<Value> {
    let content = SyncContent::load(config)?;
    let Some(config) = Connection::load(config)? else {
        return Ok(json!({"status": "unconfigured"}));
    };
    if background && !config.auto_sync { return Ok(json!({"status": "disabled"})); }
    let shelf_pass = shelf_data;
    let shelf_data = content.shelf_data && shelf_data && !checkpoint;
    if !content.library && !content.annotations && !shelf_data {
        return Ok(json!({"status": "no_content"}));
    }
    if !progress.is_absolute() { return Err("invalid bookmark directory".into()); }
    let (dav, account) = config.open()?;
    let library = async {
        if content.library {
            sync_connected(state, progress, &dav, account.clone(), background, checkpoint).await
        } else {
            check_base(&dav).await?;
            Ok(json!({"status":"synced"}))
        }
    };
    let annotations = async {
        if content.annotations { annotation_status(state, progress, &dav, &account, checkpoint).await }
        else { None }
    };
    let (mut result, annotations) = if shelf_pass {
        (library.await?, annotations.await)
    } else {
        let (result, annotations) = futures::join!(library, annotations);
        (result?, annotations)
    };
    if let Some(annotations) = annotations { result["annotations"] = annotations; }
    let (groups, covers, stats, custom) = futures::join!(
        async { if shelf_data { Some(sync_shelf_data(core, state, &dav, &account).await) } else { None } },
        async { if shelf_pass && content.library && !checkpoint {
            Some(sync_shelf_covers(state, &dav).await)
        } else { None } },
        async { if (shelf_pass || checkpoint) && content.library {
            Some(reading_stats::exchange(state, &dav).await)
        } else { None } },
        async { if content.library && !checkpoint {
            Some(sync_edits::sync_custom_covers(state, &dav, &account).await)
        } else { None } },
    );
    if let Some(custom) = custom {
        match custom {
            Ok((n, failed)) => {
                if failed { result["coversFailed"] = json!(true); }
                if n > 0 {
                    result["customCovers"] = json!(n);
                    if background { result["changed"] = true.into(); }
                }
            }
            Err(error) => {
                eprintln!("WebDAV custom covers: {error}");
                result["coversFailed"] = json!(true);
            }
        }
    }
    if let Some(groups) = groups {
        result["shelfData"] = groups.unwrap_or_else(|error| {
            eprintln!("WebDAV shelf data: {error}");
            json!({"status":"failed"})
        });
        if background && result["shelfData"]["changed"].as_bool() == Some(true) { result["changed"] = true.into(); }
    }
    if let Some(covers) = covers {
        match covers {
            Ok((published, received, failed)) => {
                if failed { result["coversFailed"] = json!(true); }
                result["covers"] = json!({"published": published, "received": received});
                if background && received > 0 { result["changed"] = true.into(); }
            }
            Err(error) => {
                eprintln!("WebDAV shelf covers: {error}");
                result["coversFailed"] = json!(true);
            }
        }
    }
    if let Some(stats) = stats {
        result["readingStats"] = stats.unwrap_or_else(|error| {
            eprintln!("WebDAV reading statistics: {error}");
            json!({"status":"failed"})
        });
    }
    Ok(result)
}

type CoverIndex = BTreeMap<String, String>;

async fn read_cover_index(dav: &WebDavClient) -> Result<(CoverIndex, Option<HeaderValue>)> {
    let Some((value, etag)) = dav.get_versioned_domain(COVERS_DOMAIN, MAX_RESPONSE).await
        .map_err(|error| dav_error(error, "WebDAV shelf cover index read failed"))? else {
        return Ok((CoverIndex::new(), None));
    };
    let index: CoverIndex = serde_json::from_value(value)?;
    if index.iter().any(|(book, image)| !hex_id(book, 64) || !hex_id(image, 64)) {
        return Err("invalid WebDAV shelf cover index".into());
    }
    Ok((index, Some(etag)))
}

pub(super) async fn publish_cover(dav: &WebDavClient, bytes: &[u8]) -> Result<String> {
    let image = digest(bytes);
    let domain = format!("cover_thumbnail_{image}");
    let wire = serde_json::to_vec(&STANDARD.encode(bytes))?;
    dav.put_versioned_domain(&domain, wire, None).await
        .map_err(|error| dav_error(error, "WebDAV cover thumbnail upload failed"))?;
    Ok(image)
}

async fn save_cover_index(dav: &WebDavClient, mut index: CoverIndex, mut tag: Option<HeaderValue>,
                          uploaded: &CoverIndex) -> Result<(CoverIndex, usize)> {
    for _ in 0..4 {
        let before = index.len();
        for (book, image) in uploaded {
            index.entry(book.clone()).or_insert_with(|| image.clone());
        }
        let added = index.len() - before;
        if added == 0 { return Ok((index, 0)); }
        let bytes = serde_json::to_vec(&index)?;
        if bytes.len() > MAX_RESPONSE { return Err("WebDAV shelf cover index exceeds size limit".into()); }
        if dav.put_versioned_domain(COVERS_DOMAIN, bytes, tag.as_ref()).await
            .map_err(|error| dav_error(error, "WebDAV shelf cover index write failed"))? {
            return Ok((index, added));
        }
        (index, tag) = read_cover_index(dav).await?;
    }
    Err("WebDAV shelf cover index changed repeatedly".into())
}

pub(super) async fn cache_cloud_cover(dav: &WebDavClient, path: &Path, image: &str) -> Result<()> {
    let domain = format!("cover_thumbnail_{image}");
    let (value, _) = dav.get_versioned_domain(&domain, COVER_WIRE_LIMIT).await
        .map_err(|error| dav_error(error, "WebDAV cover thumbnail download failed"))?
        .ok_or("WebDAV cover thumbnail is missing")?;
    let bytes = STANDARD.decode(value.as_str().ok_or("invalid WebDAV cover thumbnail")?)?;
    if digest(&bytes) != image || !covers::valid_thumbnail(&bytes) {
        return Err("invalid WebDAV cover thumbnail".into());
    }
    save_bytes(path, &bytes)
}

async fn sync_shelf_covers(state: &Path, dav: &WebDavClient) -> Result<(usize, usize, bool)> {
    let _sync = state_lock(state, "kindle-webdav-covers.lock")?;
    let shelf = read_shelf(state)?;
    let books: Vec<_> = shelf.iter().filter_map(|book| {
        if book.binding.source != local_books::SOURCE || (!book.cloud_only && book.cover_file.is_none()) { return None; }
        Some((local_books::book_hash(&book.binding.book_url).ok()?, book))
    }).collect();
    if books.is_empty() { return Ok((0, 0, false)); }

    let (index, tag) = read_cover_index(dav).await?;
    let uploads = books.iter().filter_map(|&(key, book)| {
        if book.cloud_only || index.contains_key(key) { return None; }
        Some((key, book.cover_file.as_deref()?))
    }).take(COVER_BATCH);
    let mut uploads = stream::iter(uploads).map(|(key, input)| async move {
        let Some(bytes) = covers::shared_thumbnail(state, input)? else {
            return Ok::<_, Box<dyn Error>>(None);
        };
        let image = timeout(Duration::from_secs(6), publish_cover(dav, &bytes)).await??;
        Ok(Some((key.to_owned(), image)))
    }).buffer_unordered(COVER_CONCURRENCY);
    let mut uploaded = CoverIndex::new();
    let mut failed = false;
    while let Some(published) = uploads.next().await {
        match published {
            Ok(Some((key, image))) => { uploaded.insert(key, image); }
            Ok(None) => (),
            Err(error) => { failed = true; eprintln!("WebDAV cover thumbnail: {error}"); }
        }
    }
    drop(uploads);
    let (index, published) = save_cover_index(dav, index, tag, &uploaded).await?;

    let directory = state.join("reader/cache/covers");
    let downloads = books.iter().filter_map(|&(key, book)| {
        if !book.cloud_only { return None; }
        let image = index.get(key)?;
        let name = format!("{}.png", &image[..32]);
        let path = directory.join(&name);
        let cached = fs::symlink_metadata(&path).is_ok_and(|info|
            info.is_file() && (1..=covers::SHARED_COVER_LIMIT as u64).contains(&info.len()));
        if cached && book.cover_file.as_deref() == Some(name.as_str()) { return None; }
        Some((key, image, name, path, cached))
    }).take(COVER_BATCH);
    let mut downloads = stream::iter(downloads).map(|(key, image, name, path, cached)| async move {
        if !cached { timeout(Duration::from_secs(6), cache_cloud_cover(dav, &path, image)).await??; }
        Ok::<_, Box<dyn Error>>((key, name))
    }).buffer_unordered(COVER_CONCURRENCY);
    let mut ready = BTreeMap::new();
    while let Some(received) = downloads.next().await {
        match received {
            Ok((book, image)) => { ready.insert(book, image); }
            Err(error) => { failed = true; eprintln!("WebDAV cover thumbnail: {error}"); }
        }
    }
    if ready.is_empty() { return Ok((published, 0, failed)); }
    let _shelf = state_lock(state, "kindle-shelf.lock")?;
    let mut shelf = read_shelf(state)?;
    let mut received = 0;
    for book in shelf.iter_mut().filter(|book| book.cloud_only && book.binding.source == local_books::SOURCE) {
        let Some(image) = local_books::book_hash(&book.binding.book_url).ok().and_then(|key| ready.get(key)) else {
            continue;
        };
        book.cover_file = Some(image.clone());
        received += 1;
    }
    if received > 0 { save_shelf_file(&state.join("kindle-shelf.json"), &shelf, None, true)?; }
    Ok((published, received, failed))
}

async fn annotation_status(state: &Path, progress: &Path, dav: &WebDavClient, account: &str,
                           checkpoint: bool) -> Option<Value> {
    match sync_annotations::exchange(state, progress, dav, account, checkpoint).await {
        Ok(status) => status,
        Err(error) => {
            eprintln!("WebDAV annotations: {error}");
            Some(json!({"status":"failed"}))
        }
    }
}

#[derive(Default, Deserialize, Serialize, PartialEq)]
#[serde(deny_unknown_fields)]
struct ShelfData {
    organization: Organization,
    sources: shelf_exchange::Sources,
}

// Remember what this device last applied, not the clock on either Kindle.
// A change to "enabled" is independent of a simultaneous rule update.
#[derive(Default, Deserialize, Serialize, PartialEq)]
struct SourceBaseline {
    account: String,
    rules: BTreeMap<String, (String, bool)>,
}

fn source_version(rule: &Value) -> Result<(String, bool)> {
    let mut body = rule.clone();
    let object = body.as_object_mut().ok_or("invalid source")?;
    object.remove("kindleSourceFile");
    let enabled = object.remove("enabled").and_then(|v| v.as_bool()).unwrap_or(true);
    Ok((digest(&serde_json::to_vec(&body)?), enabled))
}

fn merge_rules(remote: &mut shelf_exchange::Sources, local: &shelf_exchange::Sources,
               baseline: &SourceBaseline, edits: &sync_edits::Membership) -> Result<usize> {
    let mut conflicts = 0;
    remote.retain(|url, _| !edits.removed(&digest(url.as_bytes())));
    for (url, rule) in local {
        let key = digest(url.as_bytes());
        if edits.removed(&key) { continue; }
        let Some(cloud) = remote.get_mut(url) else {
            remote.insert(url.clone(), rule.clone());
            continue;
        };
        let (ours, enabled) = source_version(rule)?;
        let (theirs, cloud_enabled) = source_version(cloud)?;
        if let Some((old, old_enabled)) = baseline.rules.get(&key) {
            if ours != theirs && &ours != old {
                if &theirs == old {
                    let binding = cloud.get("kindleSourceFile").cloned();
                    *cloud = rule.clone();
                    if let Some(file) = binding { cloud["kindleSourceFile"] = file; }
                    cloud["enabled"] = json!(cloud_enabled);
                } else {
                    // Both edited this rule offline. Keep the already committed version.
                    conflicts += 1;
                }
            }
            if enabled != *old_enabled { cloud["enabled"] = json!(enabled); }
        } else if ours != theirs {
            conflicts += 1;
        }
    }
    Ok(conflicts)
}

async fn sync_shelf_data(core: &ReaderCore, state: &Path, dav: &WebDavClient, account: &str) -> Result<Value> {
    let _sync = state_lock(state, "kindle-webdav-shelf-data.lock")?;
    let path = state.join("kindle-webdav-source-baseline.json");
    let baseline = load::<SourceBaseline>(&path, MAX_RESPONSE)?
        .filter(|old| old.account == account).unwrap_or_default();
    let (source_snapshot, mut membership, mut changes) = {
        let _lock = state_lock(state, "kindle-sources.lock")?;
        (shelf_exchange::collect_sources(core, true).await?,
         sync_edits::Membership::load(state, sync_edits::SOURCES, Some(account))?,
         sync_edits::SourceChanges::load(state)?)
    };
    let edits = membership.publish(dav, sync_edits::SOURCES).await?;
    membership.merge(&edits);
    let organization = {
        let _lock = state_lock(state, "kindle-shelf.lock")?;
        let mut data = Organization::load(state)?;
        data.reconcile_book_keys(&read_shelf(state)?)?;
        data
    };
    let (remote, conflicts) = timeout(Duration::from_secs(25), async {
        for _ in 0..4 {
            let (remote, validator) = match dav.get_versioned_domain(SHELF_DOMAIN, MAX_SOURCE_IMPORT_BYTES).await
                .map_err(|error| dav_error(error, "WebDAV shelf data read failed"))? {
                Some((value, tag)) => (serde_json::from_value::<ShelfData>(value)?, Some(tag)),
                None => (ShelfData::default(), None),
            };
            remote.organization.validate()?;
            let (valid, invalid) = shelf_exchange::source_rules(remote.sources.values().cloned().collect())?;
            if invalid > 0 || !valid.keys().eq(remote.sources.keys()) ||
                remote.sources.iter().any(|(url, rule)| rule["bookSourceUrl"].as_str() != Some(url.as_str())) { return Err("invalid WebDAV sources".into()); }
            let mut merged = ShelfData { organization: remote.organization.clone(), sources: remote.sources.clone() };
            merged.organization.merge(&organization);
            merged.organization.validate()?;
            let conflicts = merge_rules(&mut merged.sources, &source_snapshot, &baseline, &membership)?;
            if remote == merged { return Ok((merged, conflicts)); }
            let bytes = serde_json::to_vec(&merged)?;
            if bytes.len() > MAX_SOURCE_IMPORT_BYTES { return Err("WebDAV shelf data exceeds size limit".into()); }
            if dav.put_versioned_domain(SHELF_DOMAIN, bytes, validator.as_ref()).await
                .map_err(|error| dav_error(error, "WebDAV shelf data write failed"))? { return Ok((merged, conflicts)); }
        }
        Err::<(ShelfData, usize), Box<dyn Error>>("WebDAV shelf data changed repeatedly".into())
    }).await??;
    let (mut added, mut updated, mut removed) = (0, 0, 0);
    {
        let _lock = state_lock(state, "kindle-sources.lock")?;
        // Do not overwrite an import or delete that completed while HTTP was in flight.
        if changes.generation != sync_edits::SourceChanges::load(state)?.generation {
            return Err("local sources changed during sync".into());
        }
        let mut incoming = Vec::new();
        let mut next = SourceBaseline { account: account.to_owned(), ..SourceBaseline::default() };
        for (url, rule) in &remote.sources {
            let version = source_version(rule)?;
            let key = digest(url.as_bytes());
            let saved = source_snapshot.get(url);
            let changed = saved.map(source_version).transpose()?.as_ref() != Some(&version);
            next.rules.insert(key.clone(), version);
            if !changed { continue; }
            let mut copy = rule.clone();
            if saved.is_some() {
                updated += 1;
            } else {
                added += 1;
                if let Some(name) = changes.retired.remove(&key) { copy["kindleSourceFile"] = name.into(); }
            }
            incoming.push(copy);
        }
        if !incoming.is_empty() {
            let result = core.kindle_sync_sources(incoming, true).await?;
            if result["skipped"] != 0 { return Err("invalid synced source".into()); }
        }
        for (url, rule) in &source_snapshot {
            if membership.removed(&digest(url.as_bytes())) {
                let file = rule["kindleSourceFile"].as_str().ok_or("missing source file")?;
                core.delete_source(super::json_source_name(file)?, None).await?;
                changes.retired.insert(digest(url.as_bytes()), file.to_owned());
                removed += 1;
            }
        }
        if added + removed > 0 { changes.record(state)?; }
        membership.save(state, sync_edits::SOURCES)?;
        if next != baseline { save(&path, &next)?; }
    }
    let _lock = state_lock(state, "kindle-shelf.lock")?;
    let mut local = Organization::load(state)?;
    let before = local.clone();
    local.merge(&remote.organization);
    local.reconcile_book_keys(&read_shelf(state)?)?;
    let changed = local != before;
    if changed { local.save(state)?; }
    Ok(json!({"status":"synced", "groups":local.active().len(), "sources":added, "conflicts":conflicts,
              "updated":updated, "removed":removed, "changed":changed || added + updated + removed > 0}))
}

async fn check_base(dav: &WebDavClient) -> Result<()> {
    let status = dav.base_collection_status().await
        .map_err(|error| dav_error(error, "WebDAV directory check failed"))?;
    if status == StatusCode::MULTI_STATUS { return Ok(()); }
    Err(WebDavAccessError(status, "PROPFIND").into())
}

pub(super) async fn check(config: &Path) -> Result<Value> {
    let Some(config) = Connection::load(config)? else {
        return Ok(json!({"status": "unconfigured"}));
    };
    let (dav, _) = config.open()?;
    check_base(&dav).await?;
    Ok(json!({"status": "connected"}))
}

async fn sync_connected(
    state: &Path, progress: &Path, dav: &WebDavClient, account: String, background: bool, checkpoint: bool,
) -> Result<Value> {
    if !progress.is_absolute() { return Err("invalid bookmark directory".into()); }
    let _sync = state_lock(state, "kindle-webdav.lock")?;
    let mut journal = journal(state)?;
    let journal_changed = journal.account != account;
    if journal_changed { journal = Journal { account, ..Journal::default() }; }
    let journal_path = state.join(JOURNAL);
    let (shelf, local, membership) = {
        let _shelf = state_lock(state, "kindle-shelf.lock")?;
        let shelf = read_shelf(state)?;
        let mut local = BTreeMap::new();
        for book in &shelf {
            book.binding.validate()?;
            let id = book.binding.id()?;
            let here = position(progress, book, journal.books.get(&id))?.1;
            local.insert(id, here);
        }
        (shelf, local, sync_edits::Membership::load(state, sync_edits::BOOKS, Some(&journal.account))?)
    };
    let library = timeout(Duration::from_secs(25), async {
        for _ in 0..4 {
            let (mut remote, validator): (Collection, _) = match dav.get_versioned_domain(DOMAIN, MAX_RESPONSE).await {
                Ok(Some((value, validator))) => (serde_json::from_value(value)?, Some(validator)),
                Ok(None) => {
                    // A new account and a mistyped base path can both return 404 for the snapshot.
                    check_base(dav).await?;
                    (Collection::empty(), None)
                }
                Err(error) => return Err(dav_error(error, "WebDAV read failed")),
            };
            remote.validate()?;
            let mut attempted = journal.attempted.clone();
            if !merge(&mut remote, &shelf, &local, &journal, &mut attempted)? { return Ok(remote); }
            remote.validate()?;
            let bytes = serde_json::to_vec(&remote)?;
            if bytes.len() > MAX_RESPONSE { return Err("WebDAV library exceeds size limit".into()); }
            // The server can commit the PUT even if the client never receives its response.
            let attempts_changed = attempted != journal.attempted;
            let previous = std::mem::replace(&mut journal.attempted, attempted);
            if attempts_changed { save(&journal_path, &journal)?; }
            match dav.put_versioned_domain(DOMAIN, bytes, validator.as_ref()).await {
                Ok(true) => return Ok(remote),
                Ok(false) => {
                    journal.attempted = previous;
                    if attempts_changed { save(&journal_path, &journal)?; }
                }
                Err(error) => return Err(dav_error(error, "WebDAV write failed")),
            }
        }
        Err(WebDavAccessError(StatusCode::PRECONDITION_FAILED, "PUT").into())
    });
    let edits = async {
        if checkpoint { Ok(BTreeMap::new()) } else { membership.publish(dav, sync_edits::BOOKS).await }
    };
    let (remote, order, edits) = futures::join!(library, sync_shelf_order(dav, &shelf), edits);
    let order_failed = order.is_err();
    let order = order.unwrap_or_else(|error| {
        eprintln!("WebDAV shelf order: {error}");
        None
    });
    let remote = remote.map_err(|_| WebDavTimeout)??;
    let mut result = apply(state, progress, remote, local, journal, journal_changed, background, checkpoint, order, edits?)?;
    if order_failed { result["orderFailed"] = json!(true); }
    Ok(result)
}

pub(super) struct ReceivedBook {
    staged: tempfile::NamedTempFile,
    pub hash: String,
    _lock: File,
}

impl ReceivedBook {
    pub(super) fn open(&self) -> io::Result<File> { self.staged.as_file().try_clone() }
}

async fn get_file(state: &Path, dav: &WebDavClient, filename: &str) -> Result<Option<ReceivedBook>> {
    let Some(response) = dav.open_book_file(filename).await
        .map_err(|error| dav_error(error, "WebDAV book download failed"))? else {
        return Ok(None);
    };
    Ok(Some(receive_file(state, response, filename).await?))
}

// Verifying an already uploaded book only needs its digest. Do not
// occupy a second book's worth of free space on a nearly full device.
pub(super) async fn matches_original(mut response: reqwest::Response, hash: &str, length: u64) -> Result<bool> {
    if response.content_length().is_some_and(|size| size != length) { return Ok(false); }
    let mut remaining = length;
    let mut digest = Sha256::new();
    while let Some(chunk) = timeout(Duration::from_secs(15), response.chunk()).await?
        .map_err(|_| "WebDAV book verification interrupted")?
    {
        let Some(left) = remaining.checked_sub(chunk.len() as u64) else { return Ok(false); };
        remaining = left;
        digest.update(&chunk);
    }
    Ok(remaining == 0 && hex::encode(digest.finalize()) == hash)
}

async fn receive_file(state: &Path, response: reqwest::Response, filename: &str) -> Result<ReceivedBook> {
    receive_file_with_progress(state, response, filename, |_, _| {}).await
}

pub(super) async fn receive_file_with_progress(
    state: &Path, mut response: reqwest::Response, filename: &str, mut progress: impl FnMut(u64, Option<u64>),
) -> Result<ReceivedBook> {
    let limit = local_books::file_limit(Path::new(filename)).ok_or("unsupported format")?;
    let expected = response.content_length();
    if expected.is_some_and(|length| length == 0 || length > limit) {
        return Err("invalid WebDAV book size".into());
    }
    progress(0, expected);
    let library = local_books::library(state);
    fs::create_dir_all(&library)?;
    let lock = state_lock(&library, ".webdav-transfer.lock")?;
    let staging = library.join(".webdav-download");
    match fs::remove_dir_all(&staging) {
        Ok(()) => (),
        Err(error) if error.kind() == io::ErrorKind::NotFound => (),
        Err(error) => return Err(error.into()),
    }
    let budget = |written| local_books::transfer_budget(&library, Path::new(filename), written);
    const CHECK_INTERVAL: u64 = 1024 * 1024;
    let available = budget(0)?;
    let mut checked_until = available.min(CHECK_INTERVAL);
    if available == 0 || expected.is_some_and(|length| length > available) {
        return Err("insufficient space for WebDAV book".into());
    }
    fs::create_dir(&staging)?;
    // Kindle FSP loses access to the contents of a file opened before unlink().
    // Keep the temporary name until import has finished reading the original.
    let staged = tempfile::NamedTempFile::new_in(staging)?;
    let mut file = tokio::fs::File::from_std(staged.as_file().try_clone()?);
    let mut hash = Sha256::new();
    let mut written = 0;
    while let Some(chunk) = timeout(Duration::from_secs(15), response.chunk()).await?
        .map_err(|_| "WebDAV book download interrupted")?
    {
        if chunk.len() as u64 > limit - written { return Err("WebDAV book exceeds the format size limit".into()); }
        // Chunked responses have no upfront size. Recheck periodically,
        // including when another process has consumed the free space.
        let end = written + chunk.len() as u64;
        if end > checked_until {
            file.flush().await?;
            let available = budget(written)?;
            if available < expected.unwrap_or(end).max(end) - written {
                return Err("insufficient space for WebDAV book".into());
            }
            checked_until = written + available.min(CHECK_INTERVAL).max(chunk.len() as u64);
        }
        file.write_all(&chunk).await?;
        hash.update(&chunk);
        written += chunk.len() as u64;
        progress(written, expected);
    }
    if written == 0 || expected.is_some_and(|length| length != written) {
        return Err("invalid WebDAV book size".into());
    }
    file.flush().await?;
    file.seek(io::SeekFrom::Start(0)).await?;
    Ok(ReceivedBook { staged, hash: hex::encode(hash.finalize()), _lock: lock })
}

pub(super) fn file_body(file: File, length: u64) -> reqwest::Body {
    let stream = futures::stream::try_unfold((tokio::fs::File::from_std(file), length), |(mut file, remaining)| async move {
        if remaining == 0 { return Ok::<_, io::Error>(None); }
        let mut bytes = vec![0; remaining.min(32 * 1024) as usize];
        file.read_exact(&mut bytes).await?;
        let remaining = remaining - bytes.len() as u64;
        Ok(Some((bytes, (file, remaining))))
    });
    reqwest::Body::wrap_stream(stream)
}

async fn publish_book_filename(dav: &WebDavClient, hash: &str, filename: &str) -> Result<()> {
    let domain = format!("book_file_{hash}");
    for _ in 0..4 {
        let existing = dav.get_versioned_domain(&domain, 1024).await
            .map_err(|error| dav_error(error, "WebDAV cloud book location read failed"))?;
        if existing.as_ref().is_some_and(|(value, _)| value.as_str() == Some(filename)) { return Ok(()); }
        if dav.put_versioned_domain(&domain, serde_json::to_vec(filename)?, existing.as_ref().map(|(_, tag)| tag)).await
            .map_err(|error| dav_error(error, "WebDAV cloud book location write failed"))? { return Ok(()); }
    }
    Err("WebDAV cloud book location changed repeatedly".into())
}

pub(super) async fn publish_originals(state: &Path, config: &Path) -> Result<Value> {
    let content = SyncContent::load(config)?;
    let Some(config) = Connection::load(config)? else { return Ok(json!({"status":"unconfigured"})); };
    if !config.auto_sync || !content.library { return Ok(json!({"status":"disabled"})); }
    let directory = config.android_directory().to_owned();
    let (dav, account) = config.open()?;
    let _lock = state_lock(state, "kindle-webdav-originals.lock")?;
    let path = state.join("kindle-webdav-originals.json");
    let profile = digest(&serde_json::to_vec(&(account, &directory))?);
    let (stored, mut published): (String, BTreeSet<String>) = load(&path, MAX_RESPONSE)?.unwrap_or_default();
    if stored != profile { published.clear(); }
    let books = read_shelf(state)?;
    let mut uploaded = 0;
    for book in books.iter().filter(|book| book.binding.source == local_books::SOURCE && !book.cloud_only) {
        let hash = local_books::book_hash(&book.binding.book_url)?;
        if published.contains(hash) { continue; }
        let location = dav.get_versioned_domain(&format!("book_file_{hash}"), 1024).await
            .map_err(|error| dav_error(error, "WebDAV cloud book location read failed"))?;
        if !location.is_some_and(|(value, _)| value.as_str().is_some_and(|filename|
            android_books::safe_segment(filename) && android_books::format(filename).is_some()))
        {
            let mut result = android_books::upload_original(state, &dav, &directory, hash, &book.name).await?;
            if result["status"] == "name_conflict" {
                let limit = book.name.floor_char_boundary(200.min(book.name.len()));
                let title = format!("{}-{}", &book.name[..limit], &hash[..12]);
                result = android_books::upload_original(state, &dav, &directory, hash, &title).await?;
            }
            if !matches!(result["status"].as_str(), Some("uploaded" | "already_uploaded")) { continue; }
            let filename = result["file"].as_str().ok_or("missing cloud book filename")?;
            publish_book_filename(&dav, hash, filename).await?;
            uploaded += 1;
        }
        published.insert(hash.into());
        save(&path, &(&profile, &published))?;
    }
    Ok(json!({"status":"synced", "uploaded":uploaded}))
}

async fn shared_book(state: &Path, dav: &WebDavClient, directory: &str, filename: &str)
    -> Result<Option<ReceivedBook>>
{
    let Some(response) = dav.open_android_book(directory, &[filename.into()]).await
        .map_err(|error| dav_error(error, "WebDAV cloud book download failed"))? else { return Ok(None); };
    Ok(Some(receive_file(state, response, filename).await?))
}

async fn download_book(state: &Path, dav: &WebDavClient, directory: &str, book: &PendingBook, temporary: bool)
    -> Result<&'static str>
{
    let hash = local_books::book_hash(&book.binding.book_url)?;
    let domain = format!("book_file_{hash}");
    if let Some((location, _)) = dav.get_versioned_domain(&domain, 1024).await
        .map_err(|error| dav_error(error, "WebDAV cloud book location read failed"))? {
        let filename = location.as_str().filter(|filename| android_books::safe_segment(filename))
            .ok_or("invalid WebDAV cloud book location")?;
        let extension = android_books::format(filename).ok_or("unsupported WebDAV cloud book type")?;
        if let Some(incoming) = shared_book(state, dav, directory, filename).await? {
            if incoming.hash != hash { return Ok("invalid_file"); }
            local_books::import_download(state, incoming.open()?, hash, extension, &book.name, temporary)?;
            return Ok("downloaded");
        }
    }
    for extension in local_books::SYNC_EXTENSIONS {
        if let Some(incoming) = get_file(state, dav, &format!("{hash}.{extension}")).await? {
            if incoming.hash != hash { return Ok("invalid_file"); }
            local_books::import_download(state, incoming.open()?, hash, extension, &book.name, temporary)?;
            return Ok("downloaded");
        }
    }
    Ok("not_uploaded")
}

// Both snapshots are shared by the whole shelf. Keep the speculative read small on
// older devices and leave large snapshots to the normal background exchange.
pub(super) async fn opening_domain<T: serde::de::DeserializeOwned>(dav: &WebDavClient, domain: &str)
    -> Result<Option<T>>
{
    let response = timeout(Duration::from_millis(350),
        dav.get_versioned_domain_as::<T>(domain, 1024 * 1024)).await??;
    Ok(response.map(|(value, _)| value))
}

async fn opening_anchor(dav: &WebDavClient, binding: &str, book: &BookBinding) -> Result<Option<Anchor>> {
    let Some(mut remote) = opening_domain::<Collection>(dav, DOMAIN).await? else { return Ok(None); };
    remote.books.retain(|id, _| id == binding);
    remote.validate()?;
    Ok(remote.books.remove(binding).filter(|row| row.binding.same_book(book) && row.positions.len() == 1)
        .and_then(|row| row.positions.into_values().next()))
}

// Only accept an unambiguous successor of the last position acknowledged on
// this device. Unsent edits, uncertain PUTs and manual choices need a full merge.
fn receive_opening_anchor(state: &Path, progress: &Path, book: &ShelfBook, binding: &str,
                          account: &str, anchor: Anchor) -> Result<bool> {
    let mut log = journal(state)?;
    if (!log.account.is_empty() && log.account != account) || log.attempted.contains_key(binding) {
        return Ok(false);
    }
    let seen = log.books.get(binding);
    let (path, local, px) = position(progress, book, seen)?;
    if seen.is_some_and(|s| s.resolved || conflict(s)) ||
        seen.and_then(|s| s.local.as_ref()) != local.as_ref() ||
        (local.is_none() && path.try_exists()?) || local.as_ref() == Some(&anchor) {
        return Ok(false);
    }
    let positions = BTreeMap::from([(anchor.revision()?, anchor.clone())]);
    receive_position(&path, &book.binding, account, local.as_ref(), &anchor, px)?;
    log.account = account.into();
    log.books.insert(binding.into(), Observed { local: Some(anchor), positions, resolved: false });
    save(&state.join(JOURNAL), &log)?;
    Ok(true)
}

pub(super) async fn resume_book(state: &Path, config: &Path, progress: &Path, id: &str,
                                binding: &str) -> Result<Value> {
    if !progress.is_absolute() || !hex_id(id, 32) || !hex_id(binding, 32) {
        return Err("invalid WebDAV resume request".into());
    }
    let content = SyncContent::load(config)?;
    let Some(settings) = load_bytes(config, 16 * 1024)? else { return Ok(json!({"status":"unconfigured"})); };
    let connection: Connection = serde_json::from_slice(&settings)?;
    if !connection.auto_sync || connection.url.trim().is_empty() || !(content.library || content.annotations) {
        return Ok(json!({"status":"disabled"}));
    }
    let (dav, account) = connection.open()?;
    let deferred = json!({"status":"deferred"});
    let positions_lock = if content.library { try_lease(state, "kindle-webdav.lock")? } else { None };
    let marks_lock = if content.annotations { try_lease(state, "kindle-webdav-annotations.lock")? } else { None };
    if positions_lock.is_none() && marks_lock.is_none() { return Ok(deferred); }
    let selected = || -> Result<Option<ShelfBook>> {
        let Some(row) = read_shelf(state)?.into_iter().find(|row| row.id == id) else { return Ok(None); };
        row.binding.validate()?;
        Ok((row.binding.id()? == binding && (!row.cloud_only || installed(state, &row.binding)?)).then_some(row))
    };
    let book = {
        let Some(_shelf) = try_lease(state, "kindle-shelf.lock")? else { return Ok(deferred); };
        let Some(_reader) = try_lease(state, "kindle-reading.lock")? else { return Ok(deferred); };
        let Some(book) = selected()? else { return Ok(deferred); };
        book
    };
    let (position, marks) = futures::join!(
        async { if positions_lock.is_some() { opening_anchor(&dav, binding, &book.binding).await } else { Ok(None) } },
        async { if marks_lock.is_some() { sync_annotations::opening_marks(&dav, binding, &book.binding).await } else { Ok(None) } }
    );
    // Never hold either local lock across HTTP. Recheck account, switches and
    // binding before committing, and yield to an already active reader.
    let Some(_shelf) = try_lease(state, "kindle-shelf.lock")? else { return Ok(deferred); };
    let Some(_reader) = try_lease(state, "kindle-reading.lock")? else { return Ok(deferred); };
    if load_bytes(config, 16 * 1024)?.as_ref() != Some(&settings) || SyncContent::load(config)? != content ||
        selected()?.is_none_or(|row| row.binding != book.binding) { return Ok(deferred); }
    let updated = position.and_then(|anchor| match anchor {
        Some(anchor) => receive_opening_anchor(state, progress, &book, binding, &account, anchor),
        None => Ok(false),
    });
    let annotated = marks.and_then(|marks| match marks {
        Some(marks) => sync_annotations::receive_opening_marks(
            &bookmark_path(progress, id, binding)?.with_extension("json.annotations.json"), &book.binding, &account, marks),
        None => Ok(false),
    });
    Ok(json!({"status":if updated.is_err() || annotated.is_err() { "partial" } else { "checked" },
              "position":updated.unwrap_or(false), "annotations":annotated.unwrap_or(false)}))
}

pub(super) async fn transfer_book(
    state: &Path, config: &Path, progress: &Path, id: &str, binding: &str, upload: bool, temporary: bool,
) -> Result<Value> {
    if !progress.is_absolute() || !hex_id(id, 32) || !hex_id(binding, 32) {
        return Err("invalid WebDAV book request".into());
    }
    let shelf = read_shelf(state)?;
    let cached = if !upload {
        shelf.iter().find(|book| book.cloud_only && book.id == id && book.binding.id().is_ok_and(|key| key == binding))
    } else { None };
    let ready = cached.is_some_and(|book| installed(state, &book.binding).unwrap_or(false));
    if ready && temporary {
        // The reader checks this copy in parallel with its TOC, just like a local book.
        return Ok(json!({"status":"downloaded","synced":false,"cached":true}));
    }
    let content = SyncContent::load(config)?;
    let Some(config) = Connection::load(config)? else {
        return Ok(json!({"status": "unconfigured"}));
    };
    let auto_sync = config.auto_sync;
    let directory = config.android_directory().to_owned();
    let (dav, account) = config.open()?;
    let mut published = true;
    let status = {
        let _sync = state_lock(state, "kindle-webdav.lock")?;
        if upload {
            let shelf = read_shelf(state)?;
            let book = shelf.iter().find(|book| book.id == id && book.binding.source == local_books::SOURCE)
                .ok_or("local book no longer on the shelf")?;
            book.binding.validate()?;
            if book.binding.id()? != binding { return Err("book source changed".into()); }
            let hash = local_books::book_hash(&book.binding.book_url)?;
            let result = android_books::upload_original(state, &dav, &directory, hash, &book.name).await?;
            if !matches!(result["status"].as_str(), Some("uploaded" | "already_uploaded")) { return Ok(result); }
            if content.library {
                let filename = result["file"].as_str().ok_or("missing cloud book filename")?;
                if let Err(error) = publish_book_filename(&dav, hash, filename).await {
                    eprintln!("WebDAV cloud book location: {error}");
                    published = false;
                }
            }
            "uploaded"
        } else {
            let journal = journal(state)?;
            let known = cached.map(|book| PendingBook {
                binding: book.binding.clone(), name: book.name.clone(), author: book.author.clone(),
            });
            let book = journal.pending.get(binding).filter(|_| id == binding).or(known.as_ref());
            if ready && journal.account == account {
                local_books::keep_download(state, id.into(), binding.into())?;
                "downloaded"
            } else if let Some(book) = book.filter(|_| journal.account == account) {
                book.binding.validate()?;
                if book.binding.source != local_books::SOURCE || book.binding.id()? != binding {
                    return Err("invalid remote book identity".into());
                }
                download_book(state, &dav, &directory, book, temporary).await?
            } else {
                return Ok(json!({"status": "sync_required"}));
            }
        }
    };
    if !matches!(status, "uploaded" | "downloaded") { return Ok(json!({"status": status})); }
    if temporary && !auto_sync { return Ok(json!({"status":status,"synced":false})); }
    let fetch_state = async {
        let synced = content.library && sync_connected(state, progress, &dav, account.clone(), false, false).await.is_ok();
        let annotations = if content.annotations && (synced || !content.library) {
            annotation_status(state, progress, &dav, &account, false).await
        } else { None };
        (synced, annotations)
    };
    let (synced, annotations) = if temporary {
        timeout(Duration::from_secs(4), fetch_state).await.unwrap_or_default()
    } else { fetch_state.await };
    let mut result = json!({"status": status, "synced": synced});
    if temporary {
        let cover = covers::custom_cover(&state.join("covers"), id).or(
            read_shelf(state)?.into_iter().find(|book| book.id == id).and_then(|book| book.cover_file));
        if let Some(cover) = cover { result["coverFile"] = Value::String(cover); }
    }
    if !content.library { result["libraryDisabled"] = Value::Bool(true); }
    if !published { result["locationUnpublished"] = Value::Bool(true); }
    if let Some(annotations) = annotations { result["annotations"] = annotations; }
    Ok(result)
}

fn conflict(observed: &Observed) -> bool {
    !observed.resolved && observed.positions.len() > 1
}

pub(super) fn decorate(state: &Path, rows: &mut Value) {
    let Ok(journal) = journal(state) else { return; };
    if let Some(books) = rows.as_array_mut() {
        for row in books.iter_mut() {
            if row["bindingId"].as_str().and_then(|id| journal.books.get(id)).is_some_and(conflict) {
                row["syncConflict"] = Value::Bool(true);
            }
        }
        if journal.pending.is_empty() { return; }
        let seen: std::collections::HashSet<_> = books.iter().filter_map(|row| {
            row["bindingId"].as_str().map(str::to_owned)
        }).collect();
        let Ok(removed) = read_shelf_file(&state.join("kindle-shelf-removed.json")) else { return; };
        let Ok(encoded) = serde_json::to_vec(books) else { return; };
        let mut length = encoded.len();
        for (id, book) in &journal.pending {
            if seen.contains(id) || removed.iter().any(|row| row.owns(&book.binding)) { continue; }
            let row = json!({"id": id, "bindingId": id, "name": book.name, "author": book.author,
                             "source": book.binding.source, "bookUrl": book.binding.book_url,
                             "tocUrl": book.binding.toc_url, "remoteFile": true});
            let Ok(encoded) = serde_json::to_vec(&row) else { continue; };
            if length + encoded.len() + 1 > super::MAX_RESULT { break; }
            length += encoded.len() + 1;
            books.push(row);
        }
    }
}

// Distinguish repeated passages without exposing byte offsets or comparing
// page numbers across devices. Offsets only have meaning in the same text.
fn relative_place(anchor: &Anchor, positions: &Positions) -> String {
    let offsets: BTreeSet<_> = positions.values()
        .filter(|other| other.chapter == anchor.chapter && other.document == anchor.document)
        .map(|other| other.offset).collect();
    if offsets.len() < 2 { return String::new(); }
    let before = offsets.range(..anchor.offset).count();
    match (before, offsets.len()) {
        (0, 2) => "本章较前".into(),
        (_, 2) => "本章较后".into(),
        (_, total) => format!("章内 {}/{total}", before + 1),
    }
}

pub(super) async fn select(
    core: &ReaderCore, state: &Path, progress: &Path, id: &str, binding: &str, revision: Option<&str>,
) -> Result<Value> {
    let changed = json!({"status":"changed"});
    let busy = json!({"status":"busy"});
    // Read the scoped, cached catalog only. Never fetch a source or hold a
    // shelf lock across an await just to offer a choice on the bookshelf.
    let books = super::cache_book_index(state)?;
    let Some(row) = books.iter().find(|b| b.id == id) else { return Ok(changed); };
    let target = &row.binding;
    if target.id()? != binding { return Ok(changed); }
    let local_book = target.source == local_books::SOURCE;
    let catalog = if local_book { None } else {
        let scope = super::catalog_cache_scope(&books, &target.source, &target.toc_url, Some(&target.book_url));
        core.kindle_cached_catalog(&target.source, &target.toc_url, scope).await?
    };

    let Some(_sync) = try_lease(state, "kindle-webdav.lock")? else { return Ok(busy); };
    let Some(_shelf) = try_lease(state, "kindle-shelf.lock")? else { return Ok(busy); };
    let Some(_reader) = try_lease(state, "kindle-reading.lock")? else { return Ok(busy); };
    if !read_shelf(state)?.iter().any(|b| b.id == id && &b.binding == target) { return Ok(changed); }
    let mut journal = journal(state)?;
    let Some(seen) = journal.books.get_mut(binding).filter(|seen| conflict(seen)) else { return Ok(changed); };
    let (path, local, px) = position(progress, row, Some(seen))?;
    // The ID is opaque to the UI. Bind it to *all* options, including the
    // actual local bookmark, so a still-valid remote revision cannot clobber
    // a page turn, an account change or a newer merge behind the open panel.
    let snapshot = digest(&serde_json::to_vec(&(&journal.account, id, binding, &local, &*seen))?);
    let local_id = local.as_ref().map(Anchor::revision).transpose()?;
    let mut positions = seen.positions.clone();
    if let (Some(key), Some(anchor)) = (&local_id, &local) {
        positions.insert(key.clone(), anchor.clone());
    }
    positions.retain(|_, a| a.valid(target));
    if positions.len() > MAX_CHOICES + 1 { return Ok(changed); }
    let mut ordered: Vec<_> = positions.iter().collect();
    ordered.sort_by_key(|(key, _)| local_id.as_ref() != Some(*key));
    let labels = if local_book {
        let indices: [_; MAX_CHOICES + 1] = std::array::from_fn(|i| ordered.get(i)
            .and_then(|(_, a)| a.chapter.rsplit('/').next()?.parse().ok()).unwrap_or(usize::MAX));
        local_books::position_labels(state, &target.book_url, indices).ok()
    } else { None };

    let mut choices = Vec::new();
    for (i, (key, anchor)) in ordered.into_iter().enumerate() {
        let token = digest(format!("{snapshot}:{key}").as_bytes());
        let here = local_id.as_ref() == Some(key);
        let (title, fixed) = if let Some((names, pages)) = &labels {
            (names[i].as_deref(), pages[i])
        } else {
            (catalog.as_ref().and_then(|toc| toc.iter().find(|c| c.url == anchor.chapter))
                .map(|c| c.name.as_str()), false)
        };
        // An uncached catalog is not evidence of a removed chapter. Keep
        // the local option so the reader can still recover via the TOC.
        let missing = !here && (catalog.is_some() || labels.is_some()) && title.is_none();
        if let Some(selected) = revision {
            if token != selected { continue; }
            if missing { return Ok(json!({"status":"missing"})); }
            receive_position(&path, target, &journal.account, local.as_ref(), anchor, px)?;
            seen.local = Some(anchor.clone());
            seen.resolved = true;
            save(&state.join(JOURNAL), &journal)?;
            return Ok(json!({"status":"selected"}));
        }
        let chapter = title.map(|s| resume_line(s, 180)).unwrap_or_default();
        let preview = if fixed { chapter.clone() }
            else if !anchor.context.trim().is_empty() { anchor.context.replace(['\r', '\n', '\t'], " ") }
            else if anchor.offset == 0 { "章首".into() } else { "暂无原文片段".into() };
        choices.push(json!({
            "id":token, "local":here, "preview":preview, "missing":missing,
            "chapter":if fixed { "" } else { &chapter }, "place":relative_place(anchor, &positions),
        }));
    }
    if revision.is_some() { return Ok(changed); }
    Ok(json!({"choices":choices}))
}
