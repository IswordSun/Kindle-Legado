//! Source data shared only by workers in one Kindle-Legado session.
use crate::model::{book::Book, book_source::BookSource};
use cookie_store::CookieStore;
use reqwest::{cookie::CookieStore as HttpCookies, header::HeaderValue, Url};
use sha2::{Digest, Sha256};
use std::collections::HashMap;
use std::fs::{self, DirBuilder, File, OpenOptions};
use std::io::{self, Read, Write};
use std::os::unix::fs::{DirBuilderExt, OpenOptionsExt, PermissionsExt};
use std::path::PathBuf;
use std::sync::{Arc, LazyLock, Mutex};
use std::time::{SystemTime, UNIX_EPOCH};

const JAR_LIMIT: usize = 64 * 1024;
const COOKIE_LIMIT: usize = 4096;
const COOKIE_COUNT_LIMIT: usize = 128;
const REQUEST_COOKIE_LIMIT: usize = 16 * 1024;
const SEARCH_DETAIL_LIMIT: usize = 64 * 1024;
const SEARCH_DETAIL_TTL: u64 = 300;

#[path = "kindle_script_cookies.rs"]
pub(crate) mod script_cookies;

#[path = "kindle_login_headers.rs"]
pub(crate) mod login_headers;

pub(crate) enum SessionJar {
    Session(SourceFile),
    Worker(Mutex<CookieStore>),
}

pub(crate) struct SourceFile {
    file: PathBuf,
    lock: PathBuf,
}

// The HTTP clients and script API must still agree within a worker when the
// source opts out of session persistence or no private directory is available.
pub(crate) fn jar(transport: &'static str, source: &str, reuse: bool) -> Option<Arc<SessionJar>> {
    if source.is_empty() { return None; }
    if reuse {
        if let Some(storage) = SourceFile::open("KL_SOURCE_SESSION", transport, source) {
            return Some(Arc::new(SessionJar::Session(storage)));
        }
    }
    type Jars = HashMap<(&'static str, String, bool), Arc<SessionJar>>;
    static LOCAL: LazyLock<Mutex<Jars>> = LazyLock::new(Mutex::default);
    let mut jars = LOCAL.lock().ok()?;
    Some(jars.entry((transport, source.to_owned(), reuse))
        .or_insert_with(|| Arc::new(SessionJar::Worker(Mutex::default()))).clone())
}

#[derive(serde::Serialize, serde::Deserialize)]
struct SearchDetail {
    revision: String,
    saved: u64,
    book: Book,
}

fn detail_file(user: &str, source: &BookSource) -> Option<(SourceFile, String, u64)> {
    let key = format!("{user}\0{}", source.book_source_url);
    let file = SourceFile::open("KL_SOURCE_SESSION", "search-detail", &key)?;
    let revision = format!("{:x}", Sha256::digest(serde_json::to_vec(source).ok()?));
    Some((file, revision, SystemTime::now().duration_since(UNIX_EPOCH).ok()?.as_secs()))
}

pub(crate) fn remember_search_detail(user: &str, source: &BookSource, book: Book) -> Option<()> {
    let (file, revision, saved) = detail_file(user, source)?;
    let data = serde_json::to_vec(&SearchDetail { revision, saved, book }).ok()?;
    if data.len() > SEARCH_DETAIL_LIMIT { return None; }
    let _lock = file.lock().ok()?;
    file.publish(&data).ok()
}

pub(crate) fn recent_search_detail(user: &str, source: &BookSource, url: &str) -> Option<Book> {
    let (file, revision, now) = detail_file(user, source)?;
    let data: SearchDetail = serde_json::from_slice(&file.read(SEARCH_DETAIL_LIMIT).ok()?).ok()?;
    (data.revision == revision && data.book.book_url == url && now.checked_sub(data.saved)? < SEARCH_DETAIL_TTL)
        .then_some(data.book)
}

impl SourceFile {
    pub(crate) fn open(variable: &str, namespace: &str, source: &str) -> Option<Self> {
        if source.is_empty() { return None; }
        let directory = PathBuf::from(std::env::var_os(variable)?);
        if !directory.is_absolute() { return None; }
        match DirBuilder::new().mode(0o700).create(&directory) {
            Ok(()) => (),
            Err(error) if error.kind() == io::ErrorKind::AlreadyExists => (),
            Err(_) => return None,
        }
        let metadata = fs::symlink_metadata(&directory).ok()?;
        if !metadata.is_dir() || metadata.permissions().mode() & 0o077 != 0 { return None; }
        let key = format!("{namespace}-{:x}", Sha256::digest(source.as_bytes()));
        Some(Self {
            file: directory.join(format!("{key}.json")),
            lock: directory.join(format!("{key}.lock")),
        })
    }

    pub(crate) fn open_read(&self) -> io::Result<Option<File>> {
        match OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW).open(&self.file) {
            Ok(file) => Ok(Some(file)),
            Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(None),
            Err(error) => Err(error),
        }
    }

    pub(crate) fn read(&self, limit: usize) -> io::Result<Vec<u8>> {
        let Some(file) = self.open_read()? else { return Ok(Vec::new()) };
        let mut data = Vec::new();
        file.take((limit + 1) as u64).read_to_end(&mut data)?;
        if data.len() > limit { data.clear(); }
        Ok(data)
    }

    pub(crate) fn lock(&self) -> io::Result<File> {
        let lock = OpenOptions::new().read(true).write(true).create(true).truncate(false)
            .mode(0o600).custom_flags(libc::O_NOFOLLOW).open(&self.lock)?;
        lock.lock()?;
        Ok(lock)
    }

    // The caller holds a lock during replacement. Readers only open the published file.
    pub(crate) fn publish(&self, data: &[u8]) -> io::Result<()> {
        let staged = self.file.with_extension("new");
        let result = (|| {
            let mut file = OpenOptions::new().write(true).create(true).truncate(true)
                .mode(0o600).custom_flags(libc::O_NOFOLLOW).open(&staged)?;
            file.write_all(data)?;
            // A rename is only a directory-entry update. Without syncing the
            // staged data and the parent directory a power cut can publish a
            // truncated or empty jar over a good one.
            file.sync_all()?;
            fs::rename(&staged, &self.file)?;
            let parent = self.file.parent()
                .ok_or_else(|| io::Error::other("session file has no parent directory"))?;
            File::open(parent)?.sync_all()
        })();
        if result.is_err() { let _ = fs::remove_file(&staged); }
        result
    }
}

impl SessionJar {
    fn read(&self) -> io::Result<CookieStore> {
        match self {
            Self::Session(file) => Self::load(file),
            Self::Worker(store) => Ok(store.lock().map_err(|_| io::Error::other("cookie lock"))?.clone()),
        }
    }

    fn load(file: &SourceFile) -> io::Result<CookieStore> {
        let data = file.read(JAR_LIMIT)?;
        // A corrupt volatile jar starts empty. Expired cookies are dropped during deserialization.
        Ok(cookie_store::serde::json::load(data.as_slice()).unwrap_or_default())
    }

    fn update(&self, edit: impl FnOnce(&mut CookieStore) -> io::Result<bool>) -> io::Result<()> {
        match self {
            Self::Session(file) => {
                let _lock = file.lock()?;
                let mut store = Self::load(file)?;
                if edit(&mut store)? { file.publish(&Self::encode(&store)?)?; }
            }
            Self::Worker(store) => {
                let mut store = store.lock().map_err(|_| io::Error::other("cookie lock"))?;
                let mut updated = store.clone();
                if edit(&mut updated)? {
                    Self::encode(&updated)?;
                    *store = updated;
                }
            }
        }
        Ok(())
    }

    fn encode(store: &CookieStore) -> io::Result<Vec<u8>> {
        let cookies: Vec<_> = store.iter_unexpired().take(COOKIE_COUNT_LIMIT + 1).collect();
        if cookies.len() > COOKIE_COUNT_LIMIT { return Err(io::Error::other("too many source cookies")); }
        let data = serde_json::to_vec(&cookies)?;
        if data.len() > JAR_LIMIT { return Err(io::Error::other("source cookies exceed the session limit")); }
        Ok(data)
    }
}

// cookie_store treats loopback as a secure origin, including plain HTTP.
// Use the same strict HTTPS rule for script lookups and outgoing requests.
fn request_cookies<'a>(
    store: &'a CookieStore, url: &Url,
) -> impl Iterator<Item = &'a cookie_store::Cookie<'static>> {
    let https = url.scheme() == "https";
    store.matches(url).into_iter().filter(move |c| https || c.secure() != Some(true))
}

impl HttpCookies for SessionJar {
    fn set_cookies(&self, headers: &mut dyn Iterator<Item = &HeaderValue>, url: &Url) {
        let mut incoming = headers.filter(|value| value.len() <= COOKIE_LIMIT)
            .filter_map(|value| std::str::from_utf8(value.as_bytes()).ok()).peekable();
        if incoming.peek().is_none() { return; }
        let _ = self.update(|store| {
            let mut changed = false;
            for value in incoming {
                changed |= store.parse(value, url).is_ok();
            }
            Ok(changed)
        });
    }

    fn cookies(&self, url: &Url) -> Option<HeaderValue> {
        let store = self.read().ok()?;
        let value = request_cookies(&store, url).map(|c| format!("{}={}", c.name(), c.value()))
            .collect::<Vec<_>>().join("; ");
        if value.is_empty() || value.len() > REQUEST_COOKIE_LIMIT { return None; }
        let mut value = HeaderValue::from_str(&value).ok()?;
        value.set_sensitive(true);
        Some(value)
    }
}
