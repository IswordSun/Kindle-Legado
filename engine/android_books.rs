use super::{android_sync, epub::children, local_books, read_shelf, sync, Error, File, Path, Serialize, Value, json};
use reader_core::service::sync_webdav::WebDavClient;
use reqwest::{StatusCode, Url};
use std::collections::BTreeMap;
use std::os::{fd::FromRawFd, unix::fs::FileExt};
use sxd_document::{dom::Element, parser};

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const PAGE_SIZE: usize = 6;
const MAX_PAGE_SIZE: usize = 32;
const MAX_DEPTH: usize = 12;
const MAX_LIST_BYTES: usize = 1024 * 1024;

pub(super) struct DownloadProgress {
    channel: Option<File>,
    last: Option<u8>,
}

impl DownloadProgress {
    pub(super) fn new(enabled: bool) -> Self {
        let channel = if enabled {
            let fd = unsafe { libc::fcntl(3, libc::F_DUPFD_CLOEXEC, 4) };
            (fd >= 0).then(|| unsafe { File::from_raw_fd(fd) })
        } else { None };
        Self { channel, last: None }
    }

    pub(super) fn report(&mut self, percent: u8) {
        if self.last == Some(percent) { return; }
        self.last = Some(percent);
        if let Some(channel) = &self.channel { let _ = channel.write_at(&[percent], 0); }
    }
}

fn transfer_percent(bytes: u64, size: u64) -> u8 {
    (bytes.saturating_mul(100) / size).min(99) as u8
}

pub(super) fn format(name: &str) -> Option<&'static str> {
    let extension = Path::new(name).extension()?.to_str()?;
    local_books::SYNC_EXTENSIONS.into_iter()
        .find(|candidate| extension.eq_ignore_ascii_case(candidate))
}

fn is_dav(element: Element<'_>, local: &str) -> bool {
    let name = element.name();
    name.namespace_uri() == Some("DAV:") && name.local_part() == local
}

fn property<'a>(element: Element<'a>, local: &str) -> Option<Element<'a>> {
    children(element).find(|child| is_dav(*child, local))
}

fn text(element: Element<'_>) -> String {
    element.children().into_iter().filter_map(|child| child.text()).map(|node| node.text()).collect()
}

fn good_properties(response: Element<'_>) -> impl Iterator<Item = Element<'_>> {
    children(response).filter_map(|entry| {
        if !is_dav(entry, "propstat") { return None; }
        let status = text(property(entry, "status")?);
        let code: u16 = status.split_ascii_whitespace().nth(1)?.parse().ok()?;
        if (200..300).contains(&code) { property(entry, "prop") } else { None }
    })
}

fn components(url: &Url) -> Option<Vec<String>> {
    let path = url.path().strip_prefix('/')?;
    path.strip_suffix('/').unwrap_or(path).split('/')
        .map(|segment| urlencoding::decode(segment).ok().map(|part| part.into_owned())).collect()
}

pub(super) fn safe_segment(segment: &str) -> bool {
    !segment.is_empty() && segment.len() <= 255 && !matches!(segment, "." | "..") &&
        !segment.contains(['/', '\\']) && !segment.chars().any(char::is_control)
}

#[derive(Serialize)]
struct Entry {
    name: String,
    directory: bool,
}

fn listing(xml: &str, folder: &Url, progress: bool) -> Result<Vec<Entry>> {
    let xml = parser::parse(xml).map_err(|_| "invalid WebDAV directory XML")?;
    let root = xml.as_document().root().children().into_iter().filter_map(|child| child.element())
        .find(|element| is_dav(*element, "multistatus")).ok_or("invalid WebDAV directory listing")?;
    let parent = components(folder).ok_or("invalid WebDAV directory URL")?;
    let mut entries = BTreeMap::new();
    for response in children(root).filter(|element| is_dav(*element, "response")) {
        let Some(href) = property(response, "href").map(text) else { continue; };
        let Ok(url) = folder.join(href.trim()) else { continue; };
        if folder.origin() != url.origin() || url.query().is_some() || url.fragment().is_some() ||
            !url.username().is_empty() || url.password().is_some() { continue; }
        let Some(parts) = components(&url) else { continue; };
        let Some([name]) = parts.strip_prefix(parent.as_slice()) else { continue; };
        if !safe_segment(name) || (!progress && name.starts_with('.')) { continue; }
        let properties: Vec<_> = good_properties(response).collect();
        if properties.is_empty() { continue; }
        let directory = properties.iter().any(|prop| property(*prop, "resourcetype")
            .is_some_and(|kind| property(kind, "collection").is_some()));
        if progress {
            if directory || !android_sync::progress_filename(name) { continue; }
        } else if !directory && format(name).is_none() { continue; }
        entries.insert((!directory, name.clone()), Entry { name: name.clone(), directory });
    }
    Ok(entries.into_values().collect())
}

fn page(entries: Option<Vec<Entry>>, offset: usize, page_size: usize) -> Value {
    let Some(entries) = entries else { return json!({"status":"missing_folder"}); };
    let total = entries.len();
    let first = offset.min(total.saturating_sub(1)) / page_size * page_size;
    let rows: Vec<_> = entries.into_iter().skip(first).take(page_size).collect();
    json!({"status":"listed","rows":rows,"total":total,"offset":first})
}

async fn book_entries(dav: &WebDavClient, directory: &str, folder: &[String]) -> Result<Option<Vec<Entry>>> {
    let (url, response) = dav.list_android_books(directory, folder).await
        .map_err(|error| sync::dav_error(error, "WebDAV book list failed"))?;
    read_listing(url, response, false).await
}

pub(super) async fn list(config: &Path, folder: &[String], offset: usize, page_size: Option<usize>) -> Result<Value> {
    let page_size = page_size.unwrap_or(PAGE_SIZE);
    if !(1..=MAX_PAGE_SIZE).contains(&page_size) { return Err("invalid WebDAV book page size".into()); }
    let Some(config) = sync::Connection::load(config)? else { return Ok(json!({"status":"unconfigured"})); };
    let directory = config.android_directory().to_owned();
    let (dav, _) = config.open()?;
    Ok(page(book_entries(&dav, &directory, folder).await?, offset, page_size))
}

pub(super) async fn list_progress(config: &Path, offset: usize) -> Result<Value> {
    let Some(config) = sync::Connection::load(config)? else { return Ok(json!({"status":"unconfigured"})); };
    let Some(options) = &config.android_progress else { return Ok(json!({"status":"disabled"})); };
    let directory = options.directory.clone();
    let (dav, _) = config.open()?;
    let (url, response) = dav.list_android_progress(&directory).await
        .map_err(|error| sync::dav_error(error, "Android WebDAV progress list failed"))?;
    Ok(page(read_listing(url, response, true).await?, offset, PAGE_SIZE))
}

async fn read_listing(url: Url, mut response: reqwest::Response, progress: bool) -> Result<Option<Vec<Entry>>> {
    match response.status() {
        StatusCode::MULTI_STATUS => (),
        StatusCode::NOT_FOUND => return Ok(None),
        status => return Err(sync::WebDavAccessError(status, "PROPFIND").into()),
    }
    let mut body = Vec::new();
    while let Some(bytes) = response.chunk().await.map_err(reqwest::Error::without_url)? {
        if body.len() + bytes.len() > MAX_LIST_BYTES { return Err("WebDAV directory listing is too large".into()); }
        body.extend_from_slice(&bytes);
    }
    Ok(Some(listing(std::str::from_utf8(&body)?, &url, progress)?))
}

pub(super) async fn download(state: &Path, config: &Path, path: &[String], report_progress: bool) -> Result<Value> {
    let Some(config) = sync::Connection::load(config)? else { return Ok(json!({"status":"unconfigured"})); };
    let directory = config.android_directory().to_owned();
    let (dav, _) = config.open()?;
    let mut progress = DownloadProgress::new(report_progress);
    let Some((added, hash)) = download_original(state, &dav, &directory, path, |written, size| {
        progress.report(size.map_or(u8::MAX, |size| transfer_percent(written, size)));
    }).await? else {
        return Ok(json!({"status":"missing_file"}));
    };
    progress.report(100);
    Ok(json!({"status":if added { "downloaded" } else { "already_local" }, "sha256":hash}))
}

async fn download_original(state: &Path, dav: &WebDavClient, directory: &str, path: &[String],
                           progress: impl FnMut(u64, Option<u64>))
    -> Result<Option<(bool, String)>>
{
    let name = path.last().filter(|name| safe_segment(name)).ok_or("invalid remote book filename")?;
    let extension = format(name).ok_or("unsupported WebDAV book type")?;
    let Some(response) = dav.open_android_book(directory, path).await
        .map_err(|error| sync::dav_error(error, "WebDAV book download failed"))? else { return Ok(None); };
    let original = sync::receive_file_with_progress(state, response, name, progress).await?;
    let title = Path::new(name).file_stem().and_then(|title| title.to_str()).unwrap_or(name);
    let added = local_books::import_download(state, original.open()?, &original.hash, extension, title, false)?;
    Ok(Some((added, original.hash)))
}

pub(super) async fn download_all(state: &Path, config: &Path, folder: &[String], report_progress: bool) -> Result<Value> {
    if folder.len() > MAX_DEPTH { return Err("invalid WebDAV folder depth".into()); }
    let Some(config) = sync::Connection::load(config)? else { return Ok(json!({"status":"unconfigured"})); };
    let directory = config.android_directory().to_owned();
    let (dav, _) = config.open()?;
    let Some(entries) = book_entries(&dav, &directory, folder).await? else {
        return Ok(json!({"status":"missing_folder"}));
    };
    let mut stack = vec![(folder.to_vec(), entries.into_iter())];
    let mut files = Vec::new();
    let mut failed = 0;
    while let Some((parent, entries)) = stack.last_mut() {
        let Some(entry) = entries.next() else { stack.pop(); continue; };
        let mut path = parent.clone();
        path.push(entry.name);
        if entry.directory {
            if path.len() > MAX_DEPTH { failed += 1; continue; }
            match book_entries(&dav, &directory, &path).await {
                Ok(Some(children)) => stack.push((path, children.into_iter())),
                Ok(None) | Err(_) => failed += 1,
            }
        } else { files.push(path); }
    }
    let mut progress = DownloadProgress::new(report_progress);
    let total = files.len();
    let (mut downloaded, mut already_local) = (0, 0);
    for (index, file) in files.iter().enumerate() {
        progress.report((index * 100 / total) as u8);
        let result = download_original(state, &dav, &directory, file, |bytes, size| {
            let current = size.map_or(0, |size| usize::from(transfer_percent(bytes, size)));
            progress.report(((index * 100 + current) / total) as u8);
        }).await;
        match result {
            Ok(Some((true, _))) => downloaded += 1,
            Ok(Some((false, _))) => already_local += 1,
            Ok(None) | Err(_) => failed += 1,
        }
    }
    progress.report(100);
    Ok(json!({"status":"complete","downloaded":downloaded,"alreadyLocal":already_local,"failed":failed}))
}

fn upload_name(title: &str, extension: &str) -> String {
    let stem: String = title.chars().map(|ch|
        if ch.is_control() || "\\/:*?\"<>|".contains(ch) { '_' } else { ch }).collect();
    let stem = stem[..stem.floor_char_boundary(stem.len().min(225))].trim_matches(['.', ' ']);
    let stem = if stem.is_empty() { "本地书籍" } else { stem };
    format!("{stem}.{extension}")
}

pub(super) async fn upload(state: &Path, config: &Path, id: &str, binding: &str) -> Result<Value> {
    let Some(config) = sync::Connection::load(config)? else { return Ok(json!({"status":"unconfigured"})); };
    let directory = config.android_directory().to_owned();
    let (dav, _) = config.open()?;
    let shelf = read_shelf(state)?;
    let Some(book) = shelf.iter().find(|row| row.id == id && row.binding.source == local_books::SOURCE) else {
        return Ok(json!({"status":"changed"}));
    };
    if book.binding.id()? != binding { return Ok(json!({"status":"changed"})); }
    let hash = local_books::book_hash(&book.binding.book_url)?;
    upload_original(state, &dav, &directory, hash, &book.name).await
}

pub(super) async fn upload_original(
    state: &Path, dav: &WebDavClient, directory: &str, hash: &str, title: &str,
) -> Result<Value> {
    let Some((original, extension, length)) = local_books::original(state, hash)? else {
        return Ok(json!({"status":"original_missing"}));
    };
    let filename = upload_name(title, extension);
    if dav.put_android_book(directory, filename.clone(), sync::file_body(original, length), length).await
        .map_err(|error| sync::dav_error(error, "WebDAV cloud book upload failed"))? {
        return Ok(json!({"status":"uploaded","file":filename}));
    }
    let Some(response) = dav.open_android_book(directory, std::slice::from_ref(&filename)).await
        .map_err(|error| sync::dav_error(error, "WebDAV cloud book verification failed"))? else {
        return Ok(json!({"status":"missing_file"}));
    };
    let identical = sync::matches_original(response, hash, length).await?;
    Ok(json!({"status":if identical { "already_uploaded" } else { "name_conflict" }, "file":filename}))
}
