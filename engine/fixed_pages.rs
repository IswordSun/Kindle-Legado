use super::{covers, epub, fixed_epub, local_books, sync, BASE64};
use base64::Engine as _;
use flate2::{write::ZlibEncoder, Compression};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::error::Error;
use std::fs::{self, File};
use std::io::{self, Read, Seek, Write};
use std::os::fd::FromRawFd;
use std::path::Path;
use std::process::{Command, Stdio};

const MAX_PAGES: usize = 16384;
// Match native/fixed_page_limits.h. The binary raster uses the inherited file on fd 3.
const MAX_JSON_PIXELS: usize = 2_700_000;
const MAX_NATIVE_PIXELS: usize = 1986 * 2648;
const RASTER_FD: i32 = 3;
const RASTER_HEADER: usize = 128;
const EPUB_LINK_HEADER: usize = 64 * 1024;
const EPUB_LINKS: usize = 256;
const EPUB_AREA_COORDS: usize = 128;
const EPUB_AREA_LIMIT: i32 = 1 << 28;
const MAX_OUTLINE_ITEMS: usize = 4096;
const MAX_OUTLINE_BYTES: usize = 2 * 1024 * 1024;
pub(super) const INDEX: &str = "fixed.json";

fn missing_index(error: &(dyn Error + 'static)) -> bool {
    error.downcast_ref::<io::Error>().is_some_and(|error| error.kind() == io::ErrorKind::NotFound)
}

#[derive(Serialize, Deserialize)]
struct OutlineEntry {
    name: String,
    chapter: Option<usize>,
    depth: u8,
}

#[derive(Serialize, Deserialize)]
pub(super) struct Publication {
    pub title: String,
    pub author: String,
    pub extension: String,
    pages: usize,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    epub: Option<fixed_epub::Index>,
}

impl Publication {
    pub fn flow_chapter(&self, index: usize) -> bool {
        self.epub.as_ref().and_then(|epub| epub.pages.get(index)).is_some_and(Option::is_none)
    }

    pub fn fixed_page(&self, index: usize) -> bool {
        index < self.pages && !self.flow_chapter(index)
    }

    pub fn epub_catalog(&self, directory: &Path) -> Result<epub::Publication, Box<dyn Error>> {
        let path = directory.join(epub::FIXED_INDEX);
        let (catalog, migrate) = match epub::load_index(&path) {
            Ok(catalog) => (catalog, false),
            Err(error) if missing_index(error.as_ref()) => match epub::load(directory) {
                Ok(catalog) => (catalog, true),
                // Another worker may have moved the legacy catalog in the meantime.
                Err(error) if missing_index(error.as_ref()) => (epub::load_index(&path)?, false),
                Err(error) => return Err(error),
            },
            Err(error) => return Err(error),
        };
        if catalog.chapters.len() != self.pages { return Err("mismatched fixed EPUB index".into()); }
        if migrate {
            // Separate fixed catalogs from the reflowable EPUBs opened by older releases.
            match fs::rename(directory.join("epub.json"), &path) {
                Ok(()) => {
                    if let Err(error) = super::sync_published_shelf_file(&path) {
                        eprintln!("could not sync migrated fixed EPUB index: {error}");
                    }
                }
                Err(error) if error.kind() == io::ErrorKind::NotFound => (),
                Err(error) => eprintln!("could not migrate fixed EPUB index: {error}"),
            }
        }
        Ok(catalog)
    }
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Viewport {
    width: usize,
    height: usize,
    scale: u32,
    crop: bool,
    x: u32,
    y: u32,
}

fn decoder_command(op: &str, book: &Path, options: &[String]) -> io::Result<Command> {
    let program = std::env::current_exe()?.with_file_name("kindle-pages");
    let mut command = Command::new(program);
    command.arg(op).arg(book).args(options).stdin(Stdio::null()).stderr(Stdio::null());
    Ok(command)
}

fn decoder(op: &str, book: &Path, options: &[String], limit: usize) -> Result<Vec<u8>, Box<dyn Error>> {
    let mut child = decoder_command(op, book, options)?.stdout(Stdio::piped()).spawn()?;
    let mut data = Vec::new();
    let received = child.stdout.take().ok_or("missing fixed-page output")?
        .take((limit + 1) as u64).read_to_end(&mut data);
    if received.is_err() || data.len() > limit {
        let _ = child.kill();
        let _ = child.wait();
        return Err("invalid or oversized fixed-page output".into());
    }
    if !child.wait()?.success() { return Err("could not open or render fixed-page document".into()); }
    Ok(data)
}

fn decode_to_file(op: &str, book: &Path, options: &[String], pixels: usize, header_limit: usize)
    -> Result<Vec<u8>, Box<dyn Error>>
{
    // Keep a descriptor to read the header after the decoder has finished writing.
    let fd = unsafe { libc::fcntl(RASTER_FD, libc::F_DUPFD_CLOEXEC, RASTER_FD) };
    if fd < 0 { return Err(io::Error::last_os_error().into()); }
    let mut file = unsafe { File::from_raw_fd(fd) };
    let metadata = file.metadata()?;
    if !metadata.is_file() || metadata.len() != 0 { return Err("invalid raster output file".into()); }
    if !decoder_command(op, book, options)?.stdout(file.try_clone()?).status()?.success() {
        return Err("could not open or render fixed-page document".into());
    }
    let header = file.metadata()?.len().checked_sub(pixels as u64)
        .filter(|&len| (1..=header_limit as u64).contains(&len))
        .ok_or("invalid fixed-page dimensions")? as usize;
    let mut data = vec![0; header];
    file.rewind()?;
    file.read_exact(&mut data)?;
    Ok(data)
}

pub(super) fn load(directory: &Path) -> Result<Publication, Box<dyn Error>> {
    let mut bytes = Vec::new();
    File::open(directory.join(INDEX))?.take(super::MAX_RESPONSE as u64 + 1).read_to_end(&mut bytes)?;
    if bytes.len() > super::MAX_RESPONSE { return Err("fixed-page index is too large".into()); }
    let book: Publication = serde_json::from_slice(&bytes)?;
    let valid = match book.extension.as_str() {
        "epub" | "mobi" | "azw3" => book.epub.as_ref().is_some_and(|index|
            index.pages.len() == book.pages && index.pages.iter().any(Option::is_some)),
        "pdf" | "cbz" => book.epub.is_none(),
        _ => false,
    };
    if book.pages == 0 || book.pages > MAX_PAGES || !valid {
        return Err("invalid fixed-page index".into());
    }
    Ok(book)
}

fn title(text: &str) -> &str {
    let text = text.trim();
    &text[..text.floor_char_boundary(text.len().min(255))]
}

fn read_pdf_outline(original: &Path, pages: usize) -> Result<Vec<OutlineEntry>, Box<dyn Error>> {
    let rows = decoder("outline", original, &[], MAX_OUTLINE_BYTES)?;
    let mut outline = Vec::new();
    for row in std::str::from_utf8(&rows)?.lines() {
        let mut cells = row.splitn(3, '\t');
        let chapter = match cells.next().ok_or("missing PDF outline page")? {
            "-1" => None,
            value => Some(value.parse::<usize>()?),
        };
        let depth: u8 = cells.next().ok_or("missing PDF outline depth")?.parse()?;
        let name = cells.next().ok_or("missing PDF outline label")?.trim();
        if chapter.is_some_and(|page| page >= pages) || depth > 6 ||
            outline.len() == MAX_OUTLINE_ITEMS || name.len() > 180 {
            return Err("invalid PDF outline entry".into());
        }
        if !name.is_empty() {
            outline.push(OutlineEntry { name: name.to_owned(), chapter, depth });
        }
    }
    if !outline.iter().any(|entry| entry.chapter.is_some()) { outline.clear(); }
    Ok(outline)
}

fn pdf_outline(directory: &Path, original: &Path, pages: usize) -> Vec<OutlineEntry> {
    let path = directory.join("pdf-outline.json");
    if let Ok(Some(entries)) = sync::load::<Vec<OutlineEntry>>(&path, MAX_OUTLINE_BYTES) {
        if entries.len() <= MAX_OUTLINE_ITEMS && entries.iter().all(|entry|
            entry.chapter.is_none_or(|page| page < pages) && entry.depth <= 6 &&
            !entry.name.is_empty() && entry.name.len() <= 180)
        {
            return entries;
        }
    }
    let Ok(entries) = read_pdf_outline(original, pages) else { return Vec::new(); };
    if let Err(error) = sync::save(&path, &entries) {
        eprintln!("could not save PDF outline: {error}");
    }
    entries
}

pub(super) fn install(directory: &Path, original: &Path, extension: &str, fallback: &str)
    -> Result<(), Box<dyn Error>>
{
    let result = decoder("info", original, &[], 1024)?;
    let result = String::from_utf8_lossy(&result);
    let mut fields = result.lines();
    let pages: usize = fields.next().ok_or("empty fixed-page index")?.parse()?;
    if pages == 0 || pages > MAX_PAGES { return Err("invalid fixed-page count".into()); }
    let name = title(fields.next().unwrap_or_default());
    let author = title(fields.next().unwrap_or_default());
    let publication = Publication { title: if name.is_empty() { fallback.into() } else { name.into() },
        author: author.into(), extension: extension.into(), pages, epub: None };
    let png = decoder("cover", original, &[], 512 * 1024)?;
    write_book(directory, publication, Some(&png))?;
    if extension == "pdf" { pdf_outline(directory, original, pages); }
    Ok(())
}

// Use the same isolated, memory-limited rasterizer for large inline illustrations.
pub(super) fn epub_image(directory: &Path, path: &str, width: usize, height: usize)
    -> Result<Vec<u8>, Box<dyn Error>>
{
    let page = fixed_epub::Page::cover(path, fixed_epub::Media::Image);
    let args = fixed_epub::View::single(0, &page).arguments([width, height, 0, 0, 0, 0].map(|n| n.to_string()));
    decoder("epub-cover", &directory.join("book.epub"), &args, width * height + 128 * 1024)
}

pub(super) fn install_epub(directory: &Path, extension: &str, book: &epub::Publication,
                            index: fixed_epub::Index, cover: Option<fixed_epub::Page>) -> Result<(), Box<dyn Error>> {
    let cover_png = |page| {
        let args = fixed_epub::View::single(0, page).arguments(["224", "336", "0", "0", "0", "0"].map(str::to_owned));
        decoder("epub-cover", &directory.join("book.epub"), &args, 512 * 1024)
    };
    let mut png = cover.as_ref().and_then(|page| cover_png(page).ok());
    if png.is_none() {
        png = index.pages.first().and_then(Option::as_ref).map(cover_png).transpose()?;
    }
    let book = Publication { title: book.title.clone(), author: book.author.clone(), extension: extension.into(),
        pages: index.pages.len(), epub: Some(index) };
    write_book(directory, book, png.as_deref())
}

fn write_book(directory: &Path, publication: Publication, png: Option<&[u8]>) -> Result<(), Box<dyn Error>> {
    if let Some(png) = png {
        if !covers::decodes_at_limit(png, 224 * 336) { return Err("invalid fixed-page cover".into()); }
        let mut cover = File::create(directory.join("cover.png"))?;
        cover.write_all(png)?;
        cover.sync_all()?;
    }
    let metadata = serde_json::to_vec(&publication)?;
    if metadata.len() > super::MAX_RESPONSE { return Err("fixed-page index is too large".into()); }
    let mut index = File::create(directory.join(INDEX))?;
    index.write_all(&metadata)?;
    index.sync_all()?;
    Ok(())
}

pub(super) fn cover_file(directory: &Path, state: &Path, fingerprint: &str) -> Option<String> {
    let dir = state.join("reader/cache/covers");
    let name = format!("{}.png", reader_core::util::hash::md5_hex(fingerprint));
    let target = dir.join(&name);
    if !target.is_file() {
        fs::create_dir_all(&dir).ok()?;
        let mut staged = tempfile::NamedTempFile::new_in(&dir).ok()?;
        let mut cover = File::open(directory.join("cover.png")).ok()?;
        std::io::copy(&mut cover, &mut staged).ok()?;
        staged.as_file().sync_all().ok()?;
        staged.persist(&target).ok()?;
    }
    Some(name)
}

fn refresh_epub_layout(book: &mut Publication, catalog: &epub::Publication, directory: &Path)
    -> Result<(), Box<dyn Error>>
{
    let mut archive = File::open(directory.join("book.epub"))?;
    let epub::Inspected::Fixed(updated, layout, _) = epub::inspect(&mut archive, &book.title)? else {
        return Err("fixed EPUB no longer matches its index".into());
    };
    let current = book.epub.as_ref().ok_or("missing fixed EPUB layout")?;
    if !updated.chapters.iter().map(|chapter| &chapter.path).eq(catalog.chapters.iter().map(|chapter| &chapter.path)) ||
        !layout.pages.iter().map(Option::is_some).eq(current.pages.iter().map(Option::is_some)) {
        return Err("fixed EPUB reading order changed".into());
    }
    let original = book.epub.replace(layout);
    let result = (|| -> Result<(), Box<dyn Error>> {
        let data = serde_json::to_vec(book)?;
        if data.len() > super::MAX_RESPONSE { return Err("fixed-page index is too large".into()); }
        sync::save_bytes(&directory.join(INDEX), &data)?;
        Ok(())
    })();
    if result.is_err() { book.epub = original; }
    result
}

pub(super) fn toc(mut book: Publication, directory: &Path, url: &str) -> Result<Value, Box<dyn Error>> {
    if book.epub.is_some() {
        let mut epub = book.epub_catalog(directory)?;
        epub::refresh_navigation(&mut epub, directory, url, true)?;
        if book.epub.as_ref().is_some_and(|index| index.comic.is_none() ||
            (index.comic == Some(true) && !index.linked_wrappers))
        {
            if let Err(error) = refresh_epub_layout(&mut book, &epub, directory) {
                eprintln!("could not update fixed EPUB layout: {error}");
            }
        }
        let layout = book.epub.as_ref().ok_or("missing fixed EPUB layout")?;
        let mut result = epub::toc(&epub, url);
        for (chapter, page) in result["chapters"].as_array_mut().ok_or("missing EPUB chapters")?
            .iter_mut().zip(&layout.pages) {
            if let Some(page) = page {
                chapter["fixedPage"] = json!(true);
                chapter["fixedOrientation"] = json!(page.orientation.code());
            }
        }
        result["fixedLayout"] = json!(layout.pages.iter().all(Option::is_some));
        result["fixedEpub"] = json!(true);
        result["fixedRtl"] = json!(layout.rtl);
        if layout.image_book() { result["comicLayout"] = json!(true); }
        if !super::fits_response(&result)? { return Err("fixed EPUB directory is too large".into()); }
        return Ok(result);
    }
    let chapters: Vec<_> = (0..book.pages)
        .map(|page| json!({"name":format!("第 {} 页", page + 1), "url":format!("{url}/{page}")}))
        .collect();
    let navigation = if book.extension == "pdf" {
        pdf_outline(directory, &directory.join("original.pdf"), book.pages).into_iter().map(|entry|
            json!({"name": entry.name, "chapter": entry.chapter, "fragment": "", "depth": entry.depth}))
            .collect::<Vec<_>>()
    } else { Vec::new() };
    let mut result = json!({"chapters": chapters, "navigation": navigation, "fixedLayout": true});
    if book.extension == "cbz" { result["comicLayout"] = json!(true); }
    Ok(result)
}

fn current_epub_catalog(book: Option<&Publication>, directory: &Path, url: &str)
    -> Result<epub::Publication, Box<dyn Error>>
{
    let mut catalog = match book {
        Some(book) => book.epub_catalog(directory)?,
        None => epub::load(directory)?,
    };
    epub::refresh_navigation(&mut catalog, directory, url, book.is_some())?;
    Ok(catalog)
}

fn epub_links(rows: &[u8], catalog: &epub::Publication, members: &[Option<String>; 2], v: &Viewport)
    -> Vec<Value>
{
    let indices = catalog.chapter_paths();
    rows.split(|&byte| byte == b'\n').take(EPUB_LINKS).filter_map(|row| {
        let (geometry, href) = std::str::from_utf8(row).ok()?.split_once('\t')?;
        let mut fields = geometry.split_ascii_whitespace();
        let mut bounds = [0; 5];
        for value in &mut bounds { *value = fields.next()?.parse::<usize>().ok()?; }
        let [slot, x0, y0, x1, y1] = bounds;
        if x0 >= x1 || y0 >= y1 || x1 > v.width || y1 > v.height {
            return None;
        }
        let origin = members.get(slot)?.as_deref()?;
        let destination = epub::reference(origin, href)
            .and_then(|(path, fragment)| Some((*indices.get(path.as_str())?, fragment)));
        let mut link = json!({"x0": x0, "y0": y0, "x1": x1, "y1": y1});
        if let Some(shape) = fields.next() {
            let coords = fields.take(EPUB_AREA_COORDS + 1).map(str::parse::<i32>).collect::<Result<Vec<_>, _>>().ok()?;
            if !match shape {
                "r" => coords.is_empty(),
                "c" => coords.len() == 3 && coords[2] > 0,
                "p" => (6..=EPUB_AREA_COORDS).contains(&coords.len()) && coords.len() % 2 == 0,
                _ => false,
            } || coords.iter().any(|value| !(-EPUB_AREA_LIMIT..=EPUB_AREA_LIMIT).contains(value)) {
                return None;
            }
            link["shape"] = json!(shape);
            if !coords.is_empty() { link["coords"] = json!(coords); }
        } else if destination.is_none() {
            return None;
        }
        if let Some((spine, fragment)) = destination {
            link["spine"] = json!(spine);
            link["fragment"] = json!(catalog.link_fragment(spine, fragment));
        } else {
            // A hole or unresolved target still takes priority over later map areas.
            link["spine"] = Value::Null;
        }
        Some(link)
    }).collect()
}

pub(super) fn render(state: &Path, url: &str, index: usize, v: Viewport, raw: bool) -> Result<Value, Box<dyn Error>> {
    let directory = local_books::library(state).join(local_books::book_hash(url)?);
    let pixels = v.width.checked_mul(v.height).ok_or("invalid page size")?;
    let limit = if raw { MAX_NATIVE_PIXELS } else { MAX_JSON_PIXELS };
    if pixels == 0 || pixels > limit || v.width > 4096 || v.height > 4096 ||
        (v.scale != 0 && !(100..=300).contains(&v.scale)) || v.x > 100000 || v.y > 100000 {
        return Err("invalid fixed-page viewport".into());
    }
    let book = match load(&directory) {
        Ok(book) => Some(book),
        Err(error) if missing_index(error.as_ref()) => None,
        Err(error) => return Err(error),
    };
    let dimensions = [v.width.to_string(), v.height.to_string(), v.scale.to_string(),
                      u8::from(v.crop).to_string(), v.x.to_string(), v.y.to_string()];
    let mut catalog = None;
    let mut members = None;
    let (op, path, args, first, last) = if let Some(book) = book.as_ref().filter(|book| book.epub.is_none()) {
        if index >= book.pages { return Err("fixed page is missing".into()); }
        let mut args = vec![index.to_string()];
        args.extend(dimensions);
        ("render", directory.join(format!("original.{}", book.extension)), args, index, index)
    } else {
        let view = if let Some(book) = book.as_ref().filter(|book| index < book.pages) {
            book.epub.as_ref().and_then(|layout| layout.view(index, v.width > v.height))
        } else {
            catalog.insert(current_epub_catalog(book.as_ref(), &directory, url)?)
                .supplemental(index).and_then(|item| item.page.as_ref())
                .map(|page| fixed_epub::View::single(index, page))
        }.ok_or("fixed EPUB page is missing or uses reflowable layout")?;
        members = Some(view.members());
        ("epub-render-links", directory.join("book.epub"), view.arguments(dimensions), view.first, view.last)
    };
    let header_limit = if members.is_some() { EPUB_LINK_HEADER } else { RASTER_HEADER };
    let data = if raw { decode_to_file(op, &path, &args, pixels, header_limit)? }
        else { decoder(op, &path, &args, pixels + header_limit)? };
    let divider = data.iter().take(RASTER_HEADER).position(|&byte| byte == b'\n')
        .ok_or("invalid fixed-page response")?;
    let meta = std::str::from_utf8(&data[..divider])?.split_ascii_whitespace().map(str::parse::<u32>)
        .collect::<Result<Vec<_>, _>>()?;
    let [max_x, max_y, x, y]: [u32; 4] = meta.try_into().map_err(|_| "invalid fixed-page offsets")?;
    let mut offset = divider + 1;
    let mut reply = json!({"x": x, "y": y, "maxX": max_x, "maxY": max_y, "first": first, "last": last});
    if let Some(members) = members {
        let rest = &data[offset..data.len().min(header_limit)];
        if rest.first() == Some(&b'\n') {
            offset += 1;
        } else {
            let end = rest.windows(2).position(|pair| pair == b"\n\n")
                .ok_or("invalid fixed EPUB link geometry")?;
            offset += end + 2;
            let catalog = match catalog {
                Some(catalog) => Ok(catalog),
                None => current_epub_catalog(book.as_ref(), &directory, url),
            };
            if let Ok(catalog) = catalog {
                let links = epub_links(&rest[..end], &catalog, &members, &v);
                if !links.is_empty() { reply["links"] = json!(links); }
            }
        }
    }
    let pixels_out = &data[offset..];
    let expected = if raw { 0 } else { pixels };
    if pixels_out.len() != expected || x > max_x || y > max_y || max_x > 100000 || max_y > 100000 {
        return Err("invalid fixed-page dimensions".into());
    }
    if raw {
        reply["rasterOffset"] = json!(offset);
    } else {
        let mut raster = ZlibEncoder::new(Vec::new(), Compression::fast());
        raster.write_all(pixels_out)?;
        reply["raster"] = json!(BASE64.encode(raster.finish()?));
    }
    Ok(reply)
}
