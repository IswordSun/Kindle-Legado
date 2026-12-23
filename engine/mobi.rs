use super::{epub::{self, child, children, xml_root, MAX_CHAPTERS, MAX_MARKUP}, local_books::chapter_heading};
use regex::{Captures, Regex};
use scraper::{ElementRef, Html, Selector};
use std::collections::HashMap;
use std::error::Error;
use std::fs::{self, File, OpenOptions};
use std::io::{self, BufReader, BufWriter, Read, Seek, SeekFrom, Write};
use std::os::unix::process::CommandExt;
use std::path::Path;
use std::process::{Command, Stdio};
use std::thread;
use std::time::{Duration, Instant};
use sxd_document::{parser, writer};
use zip::{CompressionMethod, ZipWriter, write::SimpleFileOptions};

pub(super) const MAX_FILE: u64 = 512 * 1024 * 1024;
const COMPACT_THRESHOLD: u64 = 32 * 1024 * 1024;
// Only Palm text records are consumed incrementally. Keep the original
// allowance for headers, indexes, non-image resources and image tokens.
const MAX_AUX_RECORDS: u64 = 64 * 1024 * 1024;
const MAX_TEXT: u64 = 0x0fff_ffff; // libmobi RAWTEXT_SIZEMAX
const MAX_CONVERTED: u64 = MAX_TEXT + MAX_AUX_RECORDS + 32 * 1024 * 1024;
const MAX_DOM_MARKUP: usize = 8 * 1024 * 1024;
const CHUNK_TARGET: usize = MAX_MARKUP / 2;
const OPF: &str = "OEBPS/content.opf";

// For image-heavy books give libmobi
// the same record numbers and image signatures, but only a small token in
// place of the payload. Restore the bytes directly into the reading archive.
const TOKEN: usize = 32;
struct Pictures {
    original: File,
    records: HashMap<[u8; TOKEN], (u64, u64)>,
}

fn copy_range(file: &mut File, offset: u64, length: u64, output: &mut impl Write) -> io::Result<()> {
    file.seek(SeekFrom::Start(offset))?;
    if io::copy(&mut file.take(length), output)? != length {
        return Err(io::ErrorKind::UnexpectedEof.into());
    }
    Ok(())
}

fn compact(original: &Path, dest: &Path) -> Result<Option<Pictures>, Box<dyn Error>> {
    let mut file = File::open(original)?;
    let length = file.metadata()?.len();
    let mut header = [0u8; 78];
    file.read_exact(&mut header)?;
    let count = u16::from_be_bytes([header[76], header[77]]) as usize;
    if length > MAX_FILE || count < 2 || &header[60..68] != b"BOOKMOBI" || header[72..76] != [0; 4] {
        return Err("invalid MOBI record directory".into());
    }
    let mut table = vec![0; count * 8];
    file.read_exact(&mut table)?;
    let uint = |b: &[u8]| u32::from_be_bytes([b[0], b[1], b[2], b[3]]) as u64;
    let mut offsets: Vec<_> = table.chunks_exact(8).map(uint).collect();
    offsets.push(length);
    if offsets[0] < (header.len() + table.len()) as u64 || offsets[0] > MAX_AUX_RECORDS ||
        offsets.windows(2).any(|p| p[0] > p[1]) || offsets[1] - offsets[0] < 112 {
        return Err("invalid MOBI record offsets".into());
    }
    let mut record0 = [0; 112];
    file.seek(SeekFrom::Start(offsets[0]))?;
    file.read_exact(&mut record0)?;
    let first = uint(&record0[108..]) as usize;
    if &record0[16..20] != b"MOBI" || record0[12..14] != [0; 2] {
        return Err("encrypted or invalid MOBI".into());
    }
    // Pure text books commonly declare no resource record (0xffffffff).
    // Never treat text bytes as image signatures, even for a broken index.
    let text_count = u16::from_be_bytes([record0[8], record0[9]]) as usize;
    if text_count >= count { return Err("invalid MOBI text record count".into()); }
    let text_bytes = offsets[text_count + 1] - offsets[1];
    let first = if first <= text_count { count } else { first };
    let mut tokens = Vec::new();
    let mut next = offsets[0];
    for (i, pair) in offsets.windows(2).enumerate() {
        let (offset, size) = (pair[0], pair[1] - pair[0]);
        table[i * 8..i * 8 + 4].copy_from_slice(&(next as u32).to_be_bytes());
        if i >= first && size > TOKEN as u64 {
            let mut token = [0; TOKEN];
            file.seek(SeekFrom::Start(offset))?;
            file.read_exact(&mut token[..8])?;
            if token.starts_with(b"\xff\xd8\xff") || token.starts_with(b"\x89PNG\r\n\x1a\n") ||
                token.starts_with(b"GIF87a") || token.starts_with(b"GIF89a") {
                if size > epub::MAX_RASTER as u64 { return Err("oversized MOBI image".into()); }
                token[8..16].copy_from_slice(b"KL-IMAGE");
                token[16..24].copy_from_slice(&offset.to_be_bytes());
                token[24..].copy_from_slice(&size.to_be_bytes());
                tokens.push((token, offset, size));
                next += TOKEN as u64;
                continue;
            }
        }
        next += size;
    }
    if next - text_bytes > MAX_AUX_RECORDS {
        return Err("MOBI indexes and supplementary records exceed 64 MiB".into());
    }
    // A cover or a few icons don't justify copying the entire PalmDB again.
    if length - next <= 1024 * 1024 { return Ok(None); }
    let mut out = BufWriter::new(File::create_new(dest)?);
    out.write_all(&header)?;
    out.write_all(&table)?;
    let mut cursor = (header.len() + table.len()) as u64;
    let mut records = HashMap::new();
    for (token, offset, size) in tokens {
        copy_range(&mut file, cursor, offset - cursor, &mut out)?;
        out.write_all(&token)?;
        cursor = offset + size;
        records.insert(token, (offset, size));
    }
    copy_range(&mut file, cursor, length - cursor, &mut out)?;
    out.flush()?;
    Ok(Some(Pictures { original: file, records }))
}

fn convert_archive(original: &Path, staging: &Path) -> Result<(), Box<dyn Error>> {
    let helper = std::env::current_exe()?.with_file_name("kindle-mobi");
    let input_size = original.metadata()?.len();
    let large = input_size > COMPACT_THRESHOLD;
    let mut command = Command::new(helper);
    command.args(["-e", "-o"]).arg(staging).arg(original)
        .stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null());
    // Bounds apply only to the decoder process. Keeping it separate also contains parser crashes.
    unsafe {
        command.pre_exec(move || {
            #[cfg(target_os = "linux")]
            {
                // Increase virtual space only by the extra file mapping.
                // The converter must not fall back to a heap copy of it.
                let extra = input_size.saturating_sub(MAX_AUX_RECORDS + 1024 * 1024);
                let bytes = (if large { 208 } else { 96 } * 1024 * 1024 + extra) as libc::rlim_t;
                let memory = libc::rlimit { rlim_cur: bytes, rlim_max: bytes };
                if libc::setrlimit(libc::RLIMIT_AS, &memory) != 0 ||
                    libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL, 0, 0, 0) != 0 {
                    return Err(io::Error::last_os_error());
                }
            }
            let output = libc::rlimit { rlim_cur: MAX_CONVERTED as _, rlim_max: MAX_CONVERTED as _ };
            if libc::setrlimit(libc::RLIMIT_FSIZE, &output) != 0 {
                return Err(io::Error::last_os_error());
            }
            Ok(())
        });
    }
    let mut child = command.spawn()?;
    let deadline = Instant::now() + Duration::from_secs(if large { 180 } else { 30 });
    loop {
        if let Some(status) = child.try_wait()? {
            if status.success() { return Ok(()); }
            // kindle-mobi returns libmobi's MOBI_RET. Keep signals distinct
            // from a rejected book without logging the helper's metadata.
            let cause = match status.code() {
                Some(3 | 9) => "invalid record data",
                Some(5 | 6) => "encrypted or unsupported book",
                Some(7) => "allocation failed",
                Some(14) => "cannot write EPUB",
                None => "converter terminated by signal",
                _ => "converter error",
            };
            let message = format!("MOBI/AZW3 conversion failed: {cause} ({status})");
            if large && status.code() == Some(3) {
                return Err(ConversionIntegrity(message).into());
            }
            return Err(message.into());
        }
        if Instant::now() >= deadline {
            let _ = child.kill();
            let _ = child.wait();
            return Err("MOBI/AZW3 conversion timed out".into());
        }
        thread::sleep(Duration::from_millis(20));
    }
}

struct SplitDocument {
    paths: Vec<String>,
    pages: Pages,
    anchors: HashMap<String, usize>,
}

enum Pages {
    Formatted(Vec<String>),
    Ranges(Vec<epub::MobiPart>),
}

fn escape_text(text: &str) -> String {
    text.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;")
}

// None means a single node could not fit even on an empty page. Let the
// streaming splitter reopen its wrapping tags at safe text boundaries.
fn split_document(path: &str, markup: &str) -> Result<Option<SplitDocument>, Box<dyn Error>> {
    if markup.matches('<').take(160_001).count() > 160_000 {
        return Err("too many nodes in MOBI chapter".into());
    }
    // Avoid allocating a DOM and a serialized copy for a long, unbroken
    // text run. Nested blocks can still exceed the limit after parsing.
    if markup.split('<').any(|run| run.len() > MAX_MARKUP) { return Ok(None); }
    // Old MOBI encodes page breaks as self-closing, non-HTML elements. A normal HTML
    // parser may treat everything after such a break as the element's children.
    let breaks = Regex::new(r"(?i)</?mbp:pagebreak\b[^>]*>")?;
    let markup = breaks.replace_all(markup, "");
    let doc = Html::parse_document(&markup);
    let root = doc.root_element();
    let head = root.select(&Selector::parse("head").expect("constant selector")).next()
        .map(|node| node.html()).unwrap_or_else(|| "<head><title>正文</title></head>".into());
    let body = root.select(&Selector::parse("body").expect("constant selector")).next().ok_or("missing MOBI body")?;
    let ids = Selector::parse("[id]").expect("constant selector");
    let start = format!("<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\">{head}<body>");
    let mut pages = vec![start.clone()];
    let mut anchors = HashMap::new();
    let mut heading = 0;
    for node in body.children() {
        let element = ElementRef::wrap(node);
        let mut chapter = false;
        let mut preceding = String::new();
        let fragment = if let Some(element) = element {
            // These are common in older Kindle files with no usable chapter index.
            let title = if matches!(element.value().name(), "p" | "h1" | "h2" | "h3") {
                element.text().collect::<String>()
            } else { String::new() };
            let title = title.trim();
            let plain_paragraph = element.value().name() == "p" && element.attr("id").is_none() &&
                element.children().all(|child| child.value().is_text());
            let mut visible_title = None;
            chapter = chapter_heading(title).is_some() && title.contains(['：', ':']);
            if !chapter && plain_paragraph {
                // Some legacy exporters collapse the heading and the preceding paragraph into one line.
                if let Some((text, ending)) = title.rsplit_once('。') {
                    if ending.starts_with(char::is_whitespace) && ending.contains(['：', ':']) &&
                        chapter_heading(ending).is_some() {
                        preceding = format!("<p>{}。</p>", escape_text(text));
                        visible_title = Some(escape_text(ending.trim()));
                        chapter = true;
                    }
                }
            }
            if chapter && element.attr("id").is_none() {
                heading += 1;
                let id = format!("kl-mobi-heading-{heading}");
                let visible_title = visible_title.unwrap_or_else(|| element.inner_html());
                format!("<h2 id=\"{id}\">{visible_title}</h2>")
            } else { element.html() }
        } else if let Some(text) = node.value().as_text() {
            escape_text(text)
        } else { continue; };
        let page = pages.last_mut().expect("first page was allocated");
        if page.len() + preceding.len() + 14 > MAX_MARKUP {
            return Ok(None);
        }
        page.push_str(&preceding);
        if page.len() > start.len() && (chapter || page.len() + fragment.len() > CHUNK_TARGET) {
            if pages.len() >= MAX_CHAPTERS { return Err("too many MOBI chapters".into()); }
            pages.push(start.clone());
        }
        if let Some(element) = element {
            for id in element.attr("id").into_iter().chain(element.select(&ids).filter_map(|child| child.attr("id"))) {
                anchors.entry(id.to_owned()).or_insert(pages.len() - 1);
            }
        }
        let page = pages.last_mut().expect("first page was allocated");
        if page.len() + fragment.len() + 14 > MAX_MARKUP {
            return Ok(None);
        }
        page.push_str(&fragment);
    }
    for page in &mut pages { page.push_str("</body></html>"); }
    let stem = path.strip_suffix(".html").ok_or("unexpected MOBI chapter name")?;
    let paths = (0..pages.len()).map(|index| format!("{stem}-kl-{index}.html")).collect();
    Ok(Some(SplitDocument { paths, pages: Pages::Formatted(pages), anchors }))
}

fn redirected(base: &str, href: &str, split: &HashMap<String, SplitDocument>) -> Option<String> {
    let (path, fragment) = epub::reference(base, href)?;
    let doc = split.get(&path)?;
    let index = if fragment.is_empty() { 0 } else { *doc.anchors.get(&fragment)? };
    let filename = doc.paths[index].rsplit('/').next()?;
    // Reuse the already-escaped fragment so the publication's IDs are round-trippable.
    Some(href.split_once('#').map_or_else(|| filename.to_owned(), |(_, id)| format!("{filename}#{id}")))
}

fn rewrite_package(opf: &str, split: &HashMap<String, SplitDocument>) -> Result<Vec<u8>, Box<dyn Error>> {
    let package = parser::parse(opf)?;
    let root = xml_root(&package, "package")?;
    let manifest = child(root, "manifest").ok_or("missing MOBI manifest")?;
    let spine = child(root, "spine").ok_or("missing MOBI spine")?;
    let doc = package.as_document();
    let mut ids = HashMap::new();
    for item in children(manifest) {
        let (Some(id), Some((path, _))) = (item.attribute_value("id"),
            item.attribute_value("href").and_then(|href| epub::reference(OPF, href))) else { continue; };
        let Some(chapters) = split.get(&path) else { continue; };
        let mut new_ids = Vec::new();
        for (index, path) in chapters.paths.iter().enumerate() {
            let filename = path.rsplit('/').next().ok_or("invalid MOBI part path")?;
            if index == 0 {
                item.set_attribute_value("href", filename);
                continue;
            }
            let new_id = format!("{id}-kl-{index}");
            let new_item = doc.create_element(item.name());
            new_item.set_attribute_value("id", &new_id);
            new_item.set_attribute_value("href", filename);
            new_item.set_attribute_value("media-type", "application/xhtml+xml");
            manifest.append_child(new_item);
            new_ids.push(new_id);
        }
        ids.insert(id, new_ids);
    }
    let order: Vec<_> = children(spine).collect();
    spine.clear_children();
    for item in order {
        spine.append_child(item);
        if let Some(new_ids) = item.attribute_value("idref").and_then(|id| ids.get(id)) {
            for id in new_ids {
                let node = doc.create_element(item.name());
                node.set_attribute_value("idref", id);
                if let Some(linear) = item.attribute_value("linear") { node.set_attribute_value("linear", linear); }
                spine.append_child(node);
            }
        }
    }
    let mut bytes = Vec::new();
    writer::format_document(&doc, &mut bytes)?;
    Ok(bytes)
}

#[derive(Debug)]
struct ConversionIntegrity(String);

impl std::fmt::Display for ConversionIntegrity {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.0)
    }
}
impl Error for ConversionIntegrity {}

fn invalid_member(err: &(dyn Error + 'static)) -> bool {
    err.downcast_ref::<io::Error>().is_some_and(|e| {
        matches!(e.kind(), io::ErrorKind::InvalidData | io::ErrorKind::UnexpectedEof)
    })
}

fn text_read_error(err: Box<dyn Error>) -> Box<dyn Error> {
    if invalid_member(&*err) || err.is::<std::str::Utf8Error>() || err.is::<std::string::FromUtf8Error>() {
        ConversionIntegrity(format!("invalid converted MOBI text: {err}")).into()
    } else { err }
}

fn rewrite_links<'a>(regex: &Regex, base: &str, markup: &'a str, split: &HashMap<String, SplitDocument>)
    -> std::borrow::Cow<'a, str>
{
    regex.replace_all(markup, |found: &Captures<'_>| match redirected(base, &found[2], split) {
        Some(href) => format!("{}{href}\"", &found[1]),
        None => found[0].to_owned(),
    })
}

fn normalize(source: &Path, target: &Path, mut pictures: Option<&mut Pictures>) -> Result<(), Box<dyn Error>> {
    let mut zip = epub::archive(BufReader::new(File::open(source)?))?;
    let mut split = HashMap::new();
    let mut budget = 8 * MAX_MARKUP;
    let mut dom_budget = MAX_DOM_MARKUP;
    let mut remaining = MAX_CHAPTERS;
    for index in 0..zip.len() {
        let member = zip.by_index(index)?;
        let name = member.name()?.into_owned();
        if !name.ends_with(".html") || member.size() <= MAX_MARKUP as u64 { continue; }
        if member.size() > MAX_TEXT || member.encrypted() || !member.is_file() ||
            !matches!(member.compression(), CompressionMethod::Stored | CompressionMethod::Deflated) {
            return Err("unsupported or oversized MOBI text".into());
        }
        let size = member.size() as usize;
        drop(member);
        // The first pass records offsets, wrappers and cross-section targets.
        // Only commit the metadata budget once a complete ZIP member verifies.
        let mut plan = || -> Result<_, Box<dyn Error>> {
            let mut left = budget;
            if size <= dom_budget {
                let bytes = epub::member(&mut zip, &name, dom_budget)?;
                if bytes.contains(&0) && bytes.windows(32).any(|w| w == [0; 32]) {
                    return Err(ConversionIntegrity("zero-filled block in converted MOBI text".into()).into());
                }
                if let Some(doc) = split_document(&name, std::str::from_utf8(&bytes)?)? {
                    return Ok((doc, left));
                }
            }
            let (parts, anchors) = epub::mobi_sections(&mut zip.by_index(index)?, size, &mut left)?;
            let stem = name.trim_end_matches(".html");
            let paths = (0..parts.len()).map(|i| format!("{stem}-kl-{i}.html")).collect();
            Ok((SplitDocument { paths, pages: Pages::Ranges(parts), anchors }, left))
        };
        let result = match plan() {
            Err(err) if invalid_member(&*err) => {
                eprintln!("MOBI text integrity check failed, rereading member once");
                plan()
            }
            result => result,
        };
        let (doc, left) = result.map_err(text_read_error)?;
        budget = left;
        if matches!(doc.pages, Pages::Formatted(_)) { dom_budget -= size; }
        remaining = remaining.checked_sub(doc.paths.len()).ok_or("too many MOBI chapters")?;
        split.insert(name, doc);
    }
    if split.is_empty() && pictures.is_none() {
        drop(zip);
        fs::rename(source, target)?;
        return Ok(());
    }
    let html_links = Regex::new(r#"(\bhref=")([^"]*)""#)?;
    let ncx_links = Regex::new(r#"(\bsrc=")([^"]*)""#)?;
    let mut output = ZipWriter::new(OpenOptions::new().read(true).write(true).create_new(true).open(target)?);
    let options = SimpleFileOptions::default().compression_method(CompressionMethod::Deflated);
    let mut restored = 0;
    for index in 0..zip.len() {
        let mut member = zip.by_index(index)?;
        let name = member.name()?.into_owned();
        if let Some(images) = pictures.as_mut().filter(|_| member.size() == TOKEN as u64 && name.starts_with("OEBPS/resource")) {
            let mut token = [0; TOKEN];
            member.read_exact(&mut token)?;
            output.start_file(&name, SimpleFileOptions::default().compression_method(CompressionMethod::Stored))?;
            if let Some((offset, size)) = images.records.remove(&token) {
                copy_range(&mut images.original, offset, size, &mut output)?;
                restored += size;
            } else {
                output.write_all(&token)?;
            }
            continue;
        }
        if let Some(doc) = split.get(&name) {
            for (i, path) in doc.paths.iter().enumerate() {
                let chunk;
                let text = match &doc.pages {
                    Pages::Formatted(pages) => pages[i].as_str(),
                    Pages::Ranges(parts) => {
                        chunk = parts[i].read(&mut member).map_err(text_read_error)?;
                        chunk.as_str()
                    }
                };
                let html = rewrite_links(&html_links, &name, text, &split);
                if html.len() > MAX_MARKUP { return Err("converted MOBI chapter too large".into()); }
                output.start_file(path, options)?;
                output.write_all(html.as_bytes())?;
            }
            // read_exact stops before the ZIP reader's EOF checksum check.
            if matches!(doc.pages, Pages::Ranges(_)) &&
                member.read(&mut [0]).map_err(|e| text_read_error(e.into()))? != 0 {
                return Err(ConversionIntegrity("unexpected data after MOBI text sections".into()).into());
            }
        } else if !split.is_empty() && (name == OPF || name.ends_with(".ncx") || name.ends_with(".html")) {
            drop(member);
            let markup = epub::text_member(&mut zip, &name, MAX_MARKUP)?;
            output.start_file(&name, options)?;
            if name == OPF {
                output.write_all(&rewrite_package(&markup, &split)?)?;
            } else {
                let regex = if name.ends_with(".ncx") { &ncx_links } else { &html_links };
                output.write_all(rewrite_links(regex, &name, &markup, &split).as_bytes())?;
            }
        } else { output.raw_copy_file(member)?; }
    }
    let size = output.finish()?.metadata()?.len();
    if size > MAX_CONVERTED + restored || (pictures.is_some() && restored == 0) {
        return Err("invalid converted MOBI size or missing pictures".into());
    }
    fs::remove_file(source)?;
    Ok(())
}

pub(super) fn convert(original: &Path, directory: &Path) -> Result<File, Box<dyn Error>> {
    let input = directory.join("compact.mobi");
    let destination = directory.join("book.epub");
    let large = original.metadata()?.len() > COMPACT_THRESHOLD;
    for attempt in 0..2 {
        let mut pictures = if large { compact(original, &input)? } else { None };
        let source = if pictures.is_some() { input.as_path() } else { original };
        let converted = source.with_extension("epub");
        let result = convert_archive(source, directory)
            .and_then(|()| normalize(&converted, &destination, pictures.as_mut()));
        // Either read pass can detect damaged text. Drop any partial reading
        // copy and rebuild from the hash-checked original. Never retry writes.
        if let Err(err) = result {
            if attempt != 0 || !err.is::<ConversionIntegrity>() { return Err(err); }
            eprintln!("{err}, rebuilding MOBI conversion once");
            if destination.try_exists()? { fs::remove_file(&destination)?; }
            if converted.try_exists()? { fs::remove_file(&converted)?; }
            if pictures.is_some() { fs::remove_file(&input)?; }
            continue;
        }
        if pictures.is_some() { fs::remove_file(&input)?; }
        break;
    }
    Ok(OpenOptions::new().read(true).write(true).open(destination)?)
}
