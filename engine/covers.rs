use super::{json_source_name, title_key, SEARCH_CONCURRENCY};
use futures::{stream, StreamExt};
use reader_core::ReaderCore;
use reqwest::{Client, Url};
use serde_json::Value;
use std::ffi::{c_int, c_void};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::os::unix::fs::OpenOptionsExt;
use std::path::Path;
use tokio::time::{timeout, Duration};

const IMAGE_LIMIT: usize = 2 * 1024 * 1024;
const CUSTOM_IMAGE_LIMIT: usize = 8 * 1024 * 1024;
const METADATA_LIMIT: usize = 512 * 1024;
const SHARED_COVER_WIDTH: usize = 360;
const SHARED_COVER_HEIGHT: usize = 540;
pub(super) const SHARED_COVER_LIMIT: usize = 208 * 1024;
const PNG_SIGNATURE: &[u8] = b"\x89PNG\r\n\x1a\n";

unsafe extern "C" {
    fn kl_check_illustration(bytes: *const u8, len: c_int) -> c_int;
    fn stbi_info_from_memory(bytes: *const u8, len: c_int, w: *mut c_int, h: *mut c_int, n: *mut c_int) -> c_int;
    fn stbi_load_from_memory(bytes: *const u8, len: c_int, w: *mut c_int, h: *mut c_int, n: *mut c_int, channels: c_int) -> *mut u8;
    fn stbi_image_free(pixels: *mut c_void);
}

pub fn is_cover_file(name: &str) -> bool {
    name.split_once('.').is_some_and(|(hash, extension)| {
        hash.len() == 32 && hash.bytes().all(|b| b.is_ascii_hexdigit() && !b.is_ascii_uppercase())
            && matches!(extension, "jpg" | "png")
    })
}

pub(super) fn image_dimensions(bytes: &[u8]) -> Option<(usize, usize)> {
    let len = c_int::try_from(bytes.len()).ok()?;
    let (mut w, mut h, mut n) = (0, 0, 0);
    // stb inspects the encoded buffer without retaining it.
    let ok = unsafe { stbi_info_from_memory(bytes.as_ptr(), len, &mut w, &mut h, &mut n) };
    (ok != 0 && w > 0 && h > 0).then_some((w as usize, h as usize))
}

pub(super) fn decodes_at_limit(bytes: &[u8], pixel_limit: usize) -> bool {
    let Some((width, height)) = image_dimensions(bytes) else { return false; };
    if width < 2 || height < 2 || width > pixel_limit / height { return false; }
    let (mut w, mut h, mut n) = (0, 0, 0);
    // The bounded buffer remains alive throughout decoding, and stb owns the returned pixels.
    unsafe {
        let pixels = stbi_load_from_memory(bytes.as_ptr(), bytes.len() as c_int, &mut w, &mut h, &mut n, 1);
        if pixels.is_null() { return false; }
        stbi_image_free(pixels.cast());
        true
    }
}

pub(super) fn valid_thumbnail(bytes: &[u8]) -> bool {
    bytes.len() <= SHARED_COVER_LIMIT && bytes.starts_with(PNG_SIGNATURE) &&
        image_dimensions(bytes).is_some_and(|(w, h)| w <= SHARED_COVER_WIDTH && h <= SHARED_COVER_HEIGHT) &&
        decodes_at_limit(bytes, SHARED_COVER_WIDTH * SHARED_COVER_HEIGHT)
}

fn png_chunk(output: &mut Vec<u8>, kind: &[u8; 4], data: &[u8]) {
    output.extend((data.len() as u32).to_be_bytes());
    output.extend(kind);
    output.extend(data);
    let mut crc = flate2::Crc::new();
    crc.update(kind);
    crc.update(data);
    output.extend(crc.sum().to_be_bytes());
}

fn png_image(w: usize, h: usize, color: u8, data: &[u8]) -> Vec<u8> {
    let mut header = Vec::with_capacity(13);
    header.extend((w as u32).to_be_bytes());
    header.extend((h as u32).to_be_bytes());
    header.extend([8, color, 0, 0, 0]);
    let mut png = PNG_SIGNATURE.to_vec();
    png_chunk(&mut png, b"IHDR", &header);
    png_chunk(&mut png, b"IDAT", data);
    png_chunk(&mut png, b"IEND", &[]);
    png
}

// Only BMP needs conversion for an EPUB. Keep the original color and resolution,
// and stream scanlines into zlib instead of allocating another RGBA bitmap.
pub(super) fn epub_illustration(bytes: &[u8]) -> io::Result<Option<std::borrow::Cow<'_, [u8]>>> {
    // The native check bounds the decode to one megapixel and rejects truncated files.
    if bytes.len() > 256 * 1024 || unsafe { kl_check_illustration(bytes.as_ptr(), bytes.len() as c_int) } == 0 {
        return Ok(None);
    }
    if !bytes.starts_with(b"BM") { return Ok(Some(bytes.into())); }
    let (mut w, mut h, mut channels) = (0, 0, 0);
    let pixels = unsafe { stbi_load_from_memory(bytes.as_ptr(), bytes.len() as c_int, &mut w, &mut h, &mut channels, 4) };
    if pixels.is_null() { return Ok(None); }
    let (w, h) = (w as usize, h as usize);
    let mut encoder = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::fast());
    // stb owns w*h RGBA pixels until the free below, including on a write error.
    let rows = unsafe { std::slice::from_raw_parts(pixels, w * h * 4) };
    let result = rows.chunks_exact(w * 4).try_for_each(|row| {
        encoder.write_all(&[0])?;
        encoder.write_all(row)
    });
    unsafe { stbi_image_free(pixels.cast()); }
    result?;
    Ok(Some(png_image(w, h, 6, &encoder.finish()?).into()))
}

pub(super) fn shared_thumbnail(state: &Path, name: &str) -> io::Result<Option<Vec<u8>>> {
    if !is_cover_file(name) { return Ok(None); }
    let path = state.join("reader/cache/covers").join(name);
    let mut bytes = Vec::new();
    let file = match OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK).open(path) {
        Ok(file) => file,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(error),
    };
    if !file.metadata()?.is_file() { return Ok(None); }
    file.take((CUSTOM_IMAGE_LIMIT + 1) as u64).read_to_end(&mut bytes)?;
    thumbnail(&bytes)
}

pub(super) fn thumbnail(bytes: &[u8]) -> io::Result<Option<Vec<u8>>> {
    let Some((w, h)) = image_dimensions(bytes) else { return Ok(None); };
    if bytes.len() > CUSTOM_IMAGE_LIMIT || w < 2 || h < 2 || w > CUSTOM_IMAGE_LIMIT / h { return Ok(None); }
    let (mut width, mut height, mut channels) = (0, 0, 0);
    let source = unsafe { stbi_load_from_memory(bytes.as_ptr(), bytes.len() as c_int, &mut width, &mut height, &mut channels, 2) };
    if source.is_null() { return Ok(None); }
    if width as usize != w || height as usize != h {
        unsafe { stbi_image_free(source.cast()); }
        return Ok(None);
    }
    let (out_w, out_h) = if w * SHARED_COVER_HEIGHT >= h * SHARED_COVER_WIDTH {
        let width = w.min(SHARED_COVER_WIDTH);
        (width, (h * width / w).max(2))
    } else {
        let height = h.min(SHARED_COVER_HEIGHT);
        ((w * height / h).max(2), height)
    };
    let mut scanlines = Vec::with_capacity((out_w + 1) * out_h);
    // Decode to gray and alpha, then composite onto white for the e-ink shelf.
    let pixels = unsafe { std::slice::from_raw_parts(source, w * h * 2) };
    for y in 0..out_h {
        scanlines.push(0);
        for x in 0..out_w {
            let offset = ((y * h / out_h) * w + x * w / out_w) * 2;
            let gray = u16::from(pixels[offset]);
            let alpha = u16::from(pixels[offset + 1]);
            scanlines.push(((gray * alpha + 255 * (255 - alpha) + 127) / 255) as u8);
        }
    }
    unsafe { stbi_image_free(source.cast()); }
    let mut encoder = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::fast());
    encoder.write_all(&scanlines)?;
    let png = png_image(out_w, out_h, 0, &encoder.finish()?);
    Ok((png.len() <= SHARED_COVER_LIMIT).then_some(png))
}

fn valid_cover(path: &Path) -> Option<&str> {
    let name = path.file_name()?.to_str()?;
    if !is_cover_file(name) { return None; }
    let mut bytes = Vec::new();
    File::open(path).ok()?.take((IMAGE_LIMIT + 1) as u64).read_to_end(&mut bytes).ok()?;
    (bytes.len() <= IMAGE_LIMIT && decodes_at_limit(&bytes, IMAGE_LIMIT)).then_some(name)
}

pub fn saved_cover(state: &Path, name: Option<&str>) -> Option<String> {
    let name = name.filter(|name| is_cover_file(name))?;
    let path = state.join("reader/cache/covers").join(name);
    valid_cover(&path).map(str::to_owned)
}

pub(super) fn custom_name(id: &str) -> Option<String> {
    (id.len() == 32 && id.bytes().all(|b| b.is_ascii_hexdigit() && !b.is_ascii_uppercase()))
        .then(|| format!("{id}.img"))
}

pub(super) fn custom_cover(directory: &Path, id: &str) -> Option<String> {
    let name = custom_name(id)?;
    let size = fs::symlink_metadata(directory.join(&name)).ok()?;
    (size.is_file() && size.len() > 0 && size.len() <= CUSTOM_IMAGE_LIMIT as u64).then_some(name)
}

pub(super) fn read_custom_cover(inbox: &Path, name: &str) -> Option<Vec<u8>> {
    if !inbox.is_absolute() || name.is_empty() || name.len() >= 256 || name.starts_with('.') ||
        name.contains(['/', '\\']) || name.chars().any(char::is_control) {
        return None;
    }
    let extension = Path::new(name).extension()?.to_str()?.to_ascii_lowercase();
    let directory = inbox.join("covers");
    if !fs::symlink_metadata(&directory).ok()?.is_dir() { return None; }
    let file = OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(directory.join(name)).ok()?;
    let info = file.metadata().ok()?;
    if !info.is_file() || info.len() == 0 || info.len() > CUSTOM_IMAGE_LIMIT as u64 { return None; }
    let mut bytes = Vec::new();
    file.take((CUSTOM_IMAGE_LIMIT + 1) as u64).read_to_end(&mut bytes).ok()?;
    let signature = match extension.as_str() {
        "png" => PNG_SIGNATURE,
        "jpg" | "jpeg" => b"\xff\xd8\xff".as_slice(),
        _ => return None,
    };
    (bytes.len() <= CUSTOM_IMAGE_LIMIT && bytes.starts_with(signature) && decodes_at_limit(&bytes, CUSTOM_IMAGE_LIMIT))
        .then_some(bytes)
}

pub(super) async fn download(core: &ReaderCore, referer: &str, cover: &str) -> Option<String> {
    let path = core.resolve_cover_cache(cover, Some(referer), None).await.ok()?;
    valid_cover(Path::new(&path)).map(str::to_owned)
}

async fn metadata(client: &Client, url: Url) -> Option<Value> {
    let mut reply = client.get(url).send().await.ok()?.error_for_status().ok()?;
    let mut bytes = Vec::new();
    while let Some(chunk) = reply.chunk().await.ok()? {
        if chunk.len() > METADATA_LIMIT - bytes.len() { return None; }
        bytes.extend_from_slice(&chunk);
    }
    serde_json::from_slice(&bytes).ok()
}

async fn jinjiang_cover(client: &Client, book_url: &str) -> Option<String> {
    let novel = super::reviews::ChapterLink::parse(book_url).ok()?.book_id()?;
    let url = Url::parse(&format!("https://app-cdn.jjwxc.net/androidapi/novelbasicinfo?novelId={novel}")).ok()?;
    let data = metadata(client, url).await?;
    let id = data["novelId"].as_str().and_then(|id| id.parse().ok()).or_else(|| data["novelId"].as_u64());
    if id != Some(u64::from(novel)) { return None; }
    data["novelCover"].as_str().map(str::to_owned)
}

fn same_book(title: &str, author: &str, candidate_title: &str, candidate_author: &str) -> bool {
    title == title_key(candidate_title) && author == title_key(candidate_author)
}

async fn imported_cover(core: &ReaderCore, source: &str, name: &str, title: &str, author: &str) -> Option<String> {
    let sources = core.list_sources().await.ok()?.into_iter().filter(|item| {
        item.enabled && item.file_name != source && json_source_name(&item.file_name).is_ok()
    });
    let mut jobs = stream::iter(sources).map(|item| async move {
        let books = core.search(&item.file_name, name, 1, None).await.ok()?;
        let matches = books.iter().filter(|book| title_key(&book.name) == title &&
            (book.author.trim().is_empty() || title_key(&book.author) == author));
        for book in matches.take(2) {
            let search_cover = book.cover_url.as_deref();
            if !book.author.trim().is_empty() {
                if let Some(cover) = search_cover {
                    if let Some(file) = download(core, &book.book_url, cover).await { return Some(file); }
                }
            }
            let Ok(detail) = core.book_info(&item.file_name, &book.book_url, None).await else { continue; };
            if !same_book(title, author, &detail.name, &detail.author) { continue; }
            let cover = detail.cover_url.as_deref().or(search_cover);
            if let Some(cover) = cover {
                if Some(cover) == search_cover && !book.author.trim().is_empty() { continue; }
                if let Some(file) = download(core, &book.book_url, cover).await { return Some(file); }
            }
        }
        None
    }).buffer_unordered(SEARCH_CONCURRENCY);
    while let Some(file) = jobs.next().await {
        if file.is_some() { return file; }
    }
    None
}

async fn douban_cover(core: &ReaderCore, client: &Client, name: &str, title: &str, author: &str) -> Option<String> {
    let mut url = Url::parse("https://book.douban.com/j/subject_suggest").ok()?;
    url.query_pairs_mut().append_pair("q", name);
    let results = metadata(client, url).await?;
    for book in results.as_array()? {
        let (Some(name), Some(by), Some(id), Some(pic)) = (book["title"].as_str(), book["author_name"].as_str(),
            book["id"].as_str(), book["pic"].as_str()) else { continue; };
        if !same_book(title, author, name, by) || id.is_empty() || !id.bytes().all(|byte| byte.is_ascii_digit()) {
            continue;
        }
        let Ok(mut cover) = Url::parse(pic) else { continue; };
        let host = cover.host_str().unwrap_or("");
        if cover.scheme() != "https" || !host.ends_with(".doubanio.com") { continue; }
        let Some(filename) = cover.path().strip_prefix("/view/subject/s/public/") else { continue; };
        cover.set_path(&format!("/view/subject/l/public/{filename}"));
        let referer = format!("https://book.douban.com/subject/{id}/");
        if let Some(file) = download(core, &referer, cover.as_str()).await { return Some(file); }
        if let Some(file) = download(core, &referer, pic).await { return Some(file); }
    }
    None
}

pub async fn find(core: &ReaderCore, source: &str, url: &str, name: &str, author: &str, cover_rule: Option<&str>) -> Option<String> {
    if let Some(cover) = cover_rule {
        if let Ok(Some(file)) = timeout(Duration::from_secs(3), download(core, url, cover)).await { return Some(file); }
    }
    let client = Client::builder().user_agent("Mozilla/5.0").build().ok()?;
    let original = async {
        let cover = jinjiang_cover(&client, url).await?;
        if Some(cover.as_str()) == cover_rule { return None; }
        download(core, url, &cover).await
    };
    if let Ok(Some(file)) = timeout(Duration::from_secs(4), original).await { return Some(file); }

    let (title, author) = (title_key(name), title_key(author));
    if title.is_empty() || author.is_empty() { return None; }
    if let Ok(Some(file)) = timeout(Duration::from_secs(5), imported_cover(core, source, name.trim(), &title, &author)).await {
        return Some(file);
    }
    timeout(Duration::from_secs(5), douban_cover(core, &client, name.trim(), &title, &author)).await.ok().flatten()
}
