// Build a reading copy only when an EPUB spine item is too large for the
// normal worker reply. Keep the original byte-for-byte for WebDAV.
use super::{children, reference, text_member, write_member, MAX_CHAPTERS, MAX_EPUB, MAX_MARKUP};
use quick_xml::{events::Event, Reader};
use regex::{Captures, Regex};
use std::collections::{HashMap, HashSet};
use std::error::Error;
use std::fs::{self, File};
use std::io::{self, Cursor, Read, Seek};
use std::path::Path;
use sxd_document::{dom::Element, writer};
use zip::{CompressionMethod, ZipArchive, ZipWriter};

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const MAX_SECTION: usize = 256 * MAX_MARKUP;
const TARGET: usize = 192 * 1024;

pub(crate) struct Part {
    start: usize,
    end: usize,
    open: String,
    close: String,
}

impl Part {
    // The ZIP member is read sequentially on the second pass. Keep just one
    // rewritten page in memory instead of a second copy of the entire book.
    pub(crate) fn read(&self, input: &mut impl Read) -> Result<String> {
        let mut data = Vec::with_capacity(self.open.len() + self.end - self.start + self.close.len());
        data.extend_from_slice(self.open.as_bytes());
        data.resize(data.len() + self.end - self.start, 0);
        input.read_exact(&mut data[self.open.len()..])?;
        data.extend_from_slice(self.close.as_bytes());
        Ok(String::from_utf8(data)?)
    }
}

// The two passes must see identical UTF-8 offsets, even for a UTF-16 member.
// Keep the decoder across block boundaries and never replace broken input.
struct Markup<R> {
    input: R,
    remaining: usize,
    decoder: encoding_rs::Decoder,
    buffer: Vec<u8>,
    text: Cursor<String>,
}

impl<R: Read> Read for Markup<R> {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        if out.is_empty() { return Ok(0); }
        loop {
            let n = self.text.read(out)?;
            if n != 0 { return Ok(n); }
            if self.remaining == 0 {
                // Force the ZIP CRC check and reject falsely short size fields.
                if self.input.read(&mut [0])? != 0 {
                    return Err(io::Error::new(io::ErrorKind::InvalidData, "inconsistent EPUB length"));
                }
                return Ok(0);
            }
            let n = self.remaining.min(self.buffer.len());
            self.input.read_exact(&mut self.buffer[..n])?;
            self.remaining -= n;
            self.text.set_position(0);
            let text = self.text.get_mut();
            text.clear();
            let (status, _) = self.decoder.decode_to_string_without_replacement(
                &self.buffer[..n], text, self.remaining == 0);
            if status != encoding_rs::DecoderResult::InputEmpty || text.contains('\0') {
                return Err(io::Error::new(io::ErrorKind::InvalidData, "invalid EPUB text"));
            }
        }
    }
}

fn markup<'a, R: Read + Seek>(zip: &'a mut ZipArchive<R>, path: &str) -> Result<impl Read + 'a> {
    let mut file = zip.by_name(path)?;
    if !file.is_file() || file.encrypted() || file.size() > MAX_SECTION as u64 ||
        !matches!(file.compression(), CompressionMethod::Stored | CompressionMethod::Deflated) {
        return Err("unsupported or oversized EPUB member".into());
    }
    let size = file.size() as usize;
    let mut prefix = [0; 3];
    file.read_exact(&mut prefix)?;
    let (codec, bom) = encoding_rs::Encoding::for_bom(&prefix).unwrap_or((encoding_rs::UTF_8, 0));
    let mut first = Cursor::new(prefix);
    first.set_position(bom as u64);
    const BLOCK: usize = 32 * 1024;
    Ok(Markup {
        input: first.chain(file), remaining: size - bom,
        decoder: codec.new_decoder_without_bom_handling(),
        buffer: vec![0; BLOCK], text: Cursor::new(String::with_capacity(2 * BLOCK + 8)),
    })
}

pub(crate) fn mobi_sections(input: &mut impl Read, length: usize, budget: &mut usize)
    -> Result<(Vec<Part>, HashMap<String, usize>)>
{
    let (parts, anchors) = scan(input, length, budget, true)?;
    if parts.last().map(|part| part.end) != Some(length) { return Err("invalid MOBI text length".into()); }
    Ok((parts, anchors))
}

// Scan from one safe cut to the next. Replay only the open tags, so a single
// paragraph can exceed the input window. Offsets refer to decoded UTF-8.
fn scan(input: &mut impl Read, limit: usize, budget: &mut usize, mobi: bool)
    -> Result<(Vec<Part>, HashMap<String, usize>)>
{
    let mut parts = Vec::new();
    let mut anchors = HashMap::new();
    let mut window = Vec::with_capacity(MAX_MARKUP + 128 * 1024 + 4);
    let mut prefix = 0;
    let mut consumed = 0;
    loop {
        let old = window.len();
        let target = prefix + (limit - consumed + 1).min(MAX_MARKUP + 4);
        input.take((target - old) as u64).read_to_end(&mut window)?;
        let count = window.len() - prefix;
        if count > limit - consumed { return Err("oversized reading section".into()); }
        let more = count > MAX_MARKUP;
        // Include the overlap so a zero-filled block spanning two sections
        // or two reads cannot slip through the integrity check.
        let fresh = &window[old.saturating_sub(31).max(prefix)..];
        if mobi && fresh.contains(&0) && fresh.windows(32).any(|w| w == [0; 32]) {
            return Err(std::io::Error::new(std::io::ErrorKind::InvalidData, "zero-filled MOBI text").into());
        }
        let text = match std::str::from_utf8(&window) {
            Ok(text) => text,
            Err(err) if more && err.error_len().is_none() =>
                std::str::from_utf8(&window[..err.valid_up_to()])?,
            Err(err) => return Err(err.into()),
        };
        let plan = split(text, budget, mobi, more, prefix)?;
        for (id, index) in plan.anchors {
            anchors.entry(id).or_insert(parts.len() + index);
        }
        let mut end = 0;
        for mut part in plan.parts {
            if parts.len() >= MAX_CHAPTERS { return Err("too many reading sections".into()); }
            if part.end <= part.start { return Err("invalid reading section boundary".into()); }
            end = part.end;
            let len = part.end - part.start;
            part.start = consumed;
            consumed += len;
            part.end = consumed;
            parts.push(part);
        }
        let Some(open) = plan.resume else { break; };
        let keep = window.len() - end;
        window.resize(window.len().max(open.len() + keep), 0);
        window.copy_within(end..end + keep, open.len());
        window.truncate(open.len() + keep);
        window[..open.len()].copy_from_slice(open.as_bytes());
        prefix = open.len();
    }
    Ok((parts, anchors))
}

struct Sections {
    parts: Vec<Part>,
    names: Vec<String>,
    anchors: HashMap<String, usize>,
}

struct Window {
    parts: Vec<Part>,
    anchors: HashMap<String, usize>,
    resume: Option<String>,
}

fn split(html: &str, budget: &mut usize, mobi: bool, more: bool, prefix: usize) -> Result<Window> {
    let source = html.strip_prefix('\u{feff}').unwrap_or(html);
    let offset = html.len() - source.len();
    let mut reader = Reader::from_str(source);
    // Legacy MOBI may contain HTML void elements without a closing slash.
    // Keep strict XML matching for the EPUB path.
    if mobi {
        reader.config_mut().check_end_names = false;
        reader.config_mut().allow_unmatched_ends = true;
    }
    let mut parts = Vec::new();
    let mut anchors = HashMap::new();
    let mut stack: Vec<(&str, &str)> = Vec::new();
    let mut body = None;
    let mut found = false;
    let mut start = prefix;
    let mut open = html[..prefix].to_owned();
    static STRIP_ID: std::sync::LazyLock<Regex> = std::sync::LazyLock::new(|| Regex::new(r#"(?i)\s+(?:id|name|xml:id)\s*=\s*(?:"[^"]*"|'[^']*')"#).unwrap());
    let cut = |budget: &mut usize, end: usize, head: &str, stack: &[(&str, &str)], parts: &mut Vec<Part>, start: &mut usize, open: &mut String| -> Result<()> {
        let mut close = String::new();
        for (_, name) in stack.iter().rev() {
            close.push_str(&format!("</{name}>"));
        }
        let mut next = head.to_owned();
        for (tag, _) in &stack[2..] {
            next.push_str(&STRIP_ID.replace_all(tag, ""));
        }
        if end - *start + open.len() + close.len() > MAX_MARKUP || parts.len() >= MAX_CHAPTERS ||
            next.len() > 128 * 1024 {
            return Err("EPUB section has excessive markup".into());
        }
        *budget = budget.checked_sub(next.len() + close.len()).ok_or("excessive EPUB wrapper markup")?;
        parts.push(Part { start: *start, end, open: std::mem::replace(open, next), close });
        *start = end;
        Ok(())
    };
    'scan: loop {
        let at = offset + reader.buffer_position() as usize;
        let event = reader.read_event()?;
        let end = offset + reader.buffer_position() as usize;
        match event {
            Event::Eof => break,
            Event::Start(ref tag) | Event::Empty(ref tag) => {
                let name = tag.local_name();
                if let Some(head) = body {
                    let block = matches!(name.as_ref(), b"p"|b"div"|b"section"|b"article"|b"aside"|b"li"|
                        b"h1"|b"h2"|b"h3"|b"h4"|b"h5"|b"h6"|b"blockquote"|b"figure"|b"table"|b"br"|b"img");
                    if at >= start && at - start >= TARGET && (block || at - start >= 2 * TARGET) {
                        cut(budget, at, head, &stack, &mut parts, &mut start, &mut open)?;
                        if more { break 'scan; }
                    }
                    if at >= prefix {
                        let attrs = if mobi { tag.html_attributes() } else { tag.attributes() };
                        for attr in attrs {
                            let attr = attr?;
                            if matches!(attr.key.as_ref(), b"id"|b"xml:id") ||
                                (name.as_ref() == b"a" && attr.key.as_ref() == b"name") {
                                let id = attr.unescape_value()?;
                                *budget = budget.checked_sub(id.len()+64).ok_or("excessive EPUB anchors")?;
                                anchors.entry(id.into_owned()).or_insert(parts.len());
                            }
                        }
                    }
                }
                if matches!(event, Event::Start(_)) {
                    if mobi {
                        if matches!(name.as_ref().to_ascii_lowercase().as_slice(),
                            b"area"|b"base"|b"br"|b"col"|b"embed"|b"hr"|b"img"|b"input"|b"link"|
                            b"meta"|b"param"|b"source"|b"track"|b"wbr"|b"pagebreak") { continue; }
                        if name.as_ref().eq_ignore_ascii_case(b"p") &&
                            stack.last().is_some_and(|(_, n)| n.eq_ignore_ascii_case("p")) {
                            stack.pop();
                        }
                    }
                    if stack.len() >= 128 { return Err("deeply nested EPUB section".into()); }
                    let raw = &html[at..end];
                    stack.push((raw, &raw[1..1 + tag.name().as_ref().len()]));
                    if name.as_ref().eq_ignore_ascii_case(b"body") && stack.len() == 2 {
                        body = Some(&html[..end]);
                        found = true;
                    }
                }
            }
            Event::End(tag) => {
                if mobi {
                    let Some(index) = stack.iter().rposition(|(_, n)|
                        n.as_bytes().eq_ignore_ascii_case(tag.name().as_ref())) else { continue; };
                    stack.truncate(index + 1);
                }
                // In HTML, closing the root can implicitly close the body.
                if stack.len() <= 2 { body = None; }
                stack.pop().ok_or("unmatched EPUB closing tag")?;
            }
            Event::Text(_) | Event::GeneralRef(_) if body.is_some() && at >= prefix => {
                // A single paragraph may occupy the entire member. Quick-XML
                // emits entity references separately, so a UTF-8 cut is safe.
                if at >= start && at - start >= 2 * TARGET {
                    cut(budget, at, body.unwrap(), &stack, &mut parts, &mut start, &mut open)?;
                    if more { break 'scan; }
                }
                if !matches!(event, Event::Text(_)) { continue; }
                let mut pos = at;
                while end - start > TARGET * 2 && pos < end {
                    let edge = html.floor_char_boundary((pos + TARGET).min(end));
                    if edge == end && end - start <= MAX_MARKUP / 2 { break; }
                    let mut split_at = edge;
                    if let Some((i, c)) = html[pos..edge].char_indices().rev().find(|(i,c)| {
                        *i > TARGET / 2 && (c.is_whitespace() || "。！？；".contains(*c))
                    }) { split_at = pos + i + c.len_utf8(); }
                    if split_at <= pos || split_at == end { break; }
                    cut(budget, split_at, body.unwrap(), &stack, &mut parts, &mut start, &mut open)?;
                    if more { break 'scan; }
                    pos = split_at;
                }
            }
            _ => (),
        }
    }
    if more {
        if parts.is_empty() { return Err("indivisible large reading section".into()); }
        return Ok(Window { parts, anchors, resume: Some(open) });
    }
    if !found || !stack.is_empty() || html.len() - start + open.len() > MAX_MARKUP {
        return Err("invalid or indivisible large EPUB chapter".into());
    }
    parts.push(Part { start, end: html.len(), open, close: String::new() });
    Ok(Window { parts, anchors, resume: None })
}

// Change only actual link attributes. An internal #fragment may now point to
// another spine item, including a footnote or its return link.
fn links(html: &str, base: &str, part: usize, sections: &HashMap<String, Sections>, attr: &Regex) -> Result<String> {
    let mut reader = Reader::from_str(html);
    reader.config_mut().check_end_names = false;
    let mut output = String::new();
    let mut last = 0;
    loop {
        let at = reader.buffer_position() as usize;
        match reader.read_event()? {
            Event::Eof => break,
            Event::Start(tag) | Event::Empty(tag) if matches!(tag.local_name().as_ref(), b"a"|b"area"|b"content") => {
                let end = reader.buffer_position() as usize;
                output.push_str(&html[last..at]);
                let text = attr.replace_all(&html[at..end], |caps: &Captures<'_>| {
                    let original = || caps[0].to_owned();
                    let raw = &caps[2];
                    let Ok(decoded) = quick_xml::escape::unescape(raw) else { return original(); };
                    let Some((path, fragment)) = reference(base, &decoded) else { return original(); };
                    let Some(target) = sections.get(&path) else { return original(); };
                    let index = *target.anchors.get(&fragment).unwrap_or(&0);
                    if raw.starts_with('#') && path == base && index == part { return original(); }
                    let file = target.names[index].rsplit('/').next().unwrap();
                    let prefix = raw.split('#').next().unwrap();
                    let dir = &prefix[..prefix.rfind('/').map_or(0, |n| n + 1)];
                    let suffix = &raw[prefix.len()..];
                    format!("{}{}{}{}", &caps[1], dir, urlencoding::encode(file), suffix)
                });
                output.push_str(&text);
                last = end;
            }
            _ => (),
        }
    }
    output.push_str(&html[last..]);
    if output.len() > MAX_MARKUP { return Err("oversized EPUB reading section".into()); }
    Ok(output)
}

pub(super) fn prepare<R: Read + Seek>(
    zip: &mut ZipArchive<R>, stage: &Path, opf: &str, manifest: Element<'_>, spine: Element<'_>,
    global_fixed: bool, by_id: &HashMap<&str, &super::ManifestItem>,
) -> Result<bool> {
    // Use only central directory metadata on ordinary books. Seeking to
    // every spine file here would double the I/O of the normal inspection.
    let oversized: HashSet<_> = by_id.values().filter_map(|item| {
        if item.media_type != "application/xhtml+xml" { return None; }
        let index = zip.index_for_name_raw(item.path.as_bytes())?;
        (zip.by_index_data(index).ok()?.size() > MAX_MARKUP as u64).then_some(&item.path)
    }).collect();
    if oversized.is_empty() { return Ok(false); }
    let mut items = HashMap::new();
    for item in children(manifest) {
        let (Some(id), Some(href)) = (item.attribute_value("id"), item.attribute_value("href")) else { continue };
        if let Some(entry) = by_id.get(id).filter(|entry| oversized.contains(&entry.path)) {
            items.insert(id, (item, &entry.path, href));
        }
    }
    let mut sections = HashMap::new();
    let mut extra = HashMap::new();
    let mut budget = 8 * MAX_MARKUP;
    let doc = manifest.document();
    let order: Vec<_> = children(spine).collect();
    let mut count = order.len();
    for node in &order {
        let Some(id) = node.attribute_value("idref") else { continue };
        let Some(&(item, path, href)) = items.get(id) else { continue };
        if sections.contains_key(path) { continue; }
        let fixed = node.attribute_value("properties").unwrap_or("").split_ascii_whitespace()
            .find_map(|p| match p {
                "rendition:layout-pre-paginated" => Some(true), "rendition:layout-reflowable" => Some(false), _ => None,
            }).unwrap_or(global_fixed);
        if fixed { continue; }
        let (parts, anchors) = scan(&mut markup(zip, path)?, MAX_SECTION, &mut budget, false)?;
        let dir = &path[..path.rfind('/').map_or(0, |n| n + 1)];
        let mut names = vec![path.clone()];
        let ordinal = sections.len();
        names.extend((1..parts.len()).map(|n| format!("{dir}kl-part-{ordinal}-{n}.xhtml")));
        let split = Sections { parts, names, anchors };
        count += split.names.len() - 1;
        if count > MAX_CHAPTERS { return Err("too many EPUB sections".into()); }
        let mut ids = Vec::new();
        for (n, name) in split.names.iter().enumerate().skip(1) {
            let new_id = format!("kl-part-{}-{n}", sections.len());
            if zip.index_for_name(name).is_some() { return Err("duplicate EPUB section name".into()); }
            let new = doc.create_element(item.name());
            let dir = &href[..href.rfind('/').map_or(0, |i| i+1)];
            new.set_attribute_value("id", &new_id);
            new.set_attribute_value("href", &format!("{dir}{}",name.rsplit('/').next().unwrap()));
            new.set_attribute_value("media-type","application/xhtml+xml");
            manifest.append_child(new);
            ids.push(new_id);
        }
        extra.insert(id, ids);
        sections.insert(path.clone(), split);
    }
    if sections.is_empty() { return Ok(false); }
    let markup_paths: HashSet<_> = by_id.values().filter(|item| matches!(item.media_type.as_str(),
        "application/xhtml+xml" | "application/x-dtbncx+xml")).map(|item| &item.path).collect();
    spine.clear_children();
    for node in order {
        spine.append_child(node);
        if let Some(ids) = node.attribute_value("idref").and_then(|id| extra.get(id)) {
            for id in ids {
                let new = doc.create_element(node.name());
                new.set_attribute_value("idref", id);
                for attr in ["properties", "linear"] {
                    if let Some(value) = node.attribute_value(attr) { new.set_attribute_value(attr,value); }
                }
                spine.append_child(new);
            }
        }
    }
    let attr = Regex::new(r#"(?i)(\s(?:href|src)\s*=\s*["'])([^"']*)"#)?;
    let temp = stage.join("sections.epub");
    let mut output = ZipWriter::new(File::create_new(&temp)?);
    for i in 0..zip.len() {
        let member = zip.by_index(i)?;
        let name = member.name()?.into_owned();
        if name == opf {
            let mut package = Vec::new();
            writer::format_document(&doc, &mut package)?;
            write_member(&mut output, &name, &package)?;
        } else if let Some(split) = sections.get(&name) {
            drop(member);
            let mut input = markup(zip, &name)?;
            for (i, part) in split.parts.iter().enumerate() {
                let page = part.read(&mut input)?;
                let text = links(&page, &name, i, &sections, &attr)?;
                write_member(&mut output, &split.names[i], text.as_bytes())?;
            }
            if input.read(&mut [0])? != 0 { return Err("inconsistent EPUB section length".into()); }
        } else if markup_paths.contains(&name) && member.size() <= MAX_MARKUP as u64 {
            drop(member);
            let html = text_member(zip, &name, MAX_MARKUP)?;
            let text = links(&html, &name, 0, &sections, &attr)?;
            write_member(&mut output, &name, text.as_bytes())?;
        } else {
            output.raw_copy_file(member)?;
        }
    }
    let file = output.finish()?;
    if file.metadata()?.len() > MAX_EPUB { return Err("oversized EPUB reading copy".into()); }
    file.sync_all()?;
    let path = stage.join("book.epub");
    fs::rename(&path, stage.join("original.epub"))?;
    fs::rename(&temp, &path)?;
    Ok(true)
}
