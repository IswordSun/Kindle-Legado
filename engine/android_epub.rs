use super::{android_sync, epub, fixed_pages, local_books, Bookmark, Path, PathBuf};
use super::android_chinese::Conversion;
use super::android_annotations::{PhoneAnchor, SavedMark};
use super::android_replacements::{BookRules, Presentation};
use android_sync::{phone_heading, phone_title, utf16_len, Options, Progress, Result, Target};
use scraper::{node::Node, ElementRef, Html, Selector};
use std::collections::{HashMap, HashSet};
use std::ffi::{c_char, c_void, CStr};
use std::io::{Read, Seek};
use std::ops::Range;
use zip::ZipArchive;

const IMAGE_CHARACTER: char = '\u{fffc}';
const PASSAGE_CHARS: usize = 32;
const MIN_PASSAGE_CHARS: usize = 12;

#[derive(PartialEq, Eq)]
struct ImageKey {
    spine: usize,
    member: String,
    occurrence: usize,
}

struct InlineImage {
    at: usize,
    key: ImageKey,
}

#[derive(Default)]
struct PhoneText {
    body: String,
    images: Vec<InlineImage>,
    spans: Vec<(Range<usize>, usize)>,
    replacement: Option<(String, Presentation)>,
}

impl PhoneText {
    fn text(&mut self, text: &str, source: usize, mapped: bool) {
        let start = self.body.len();
        self.body.push_str(text);
        if mapped && !text.is_empty() { self.spans.push((start..self.body.len(), source)); }
    }

    fn image(&mut self, key: ImageKey, source: usize, mapped: bool) {
        self.images.push(InlineImage { at: self.body.len(), key });
        self.text("\u{fffc}", source, mapped);
    }

    fn append(&mut self, mut paragraph: Self) {
        let offset = self.body.len();
        self.body.push_str(&paragraph.body);
        self.images.extend(paragraph.images.drain(..).map(|mut image| {
            image.at += offset;
            image
        }));
        self.spans.extend(paragraph.spans.into_iter().map(|(range, source)|
            (range.start + offset..range.end + offset, source)));
    }

    fn passage(&self, offset: usize) -> Result<String> {
        let Some((raw, projection)) = &self.replacement else {
            return Comparable::new(&self.body, &[], true).passage(offset);
        };
        let index = self.spans.partition_point(|(range, _)| range.end <= offset);
        let (range, start) = self.spans.get(index).filter(|(range, _)| range.contains(&offset))
            .ok_or("Android position has no backing EPUB text")?;
        let original = projection.to_original(start + offset - range.start);
        Comparable::new(raw, &[], true).passage(original)
    }

    fn locate(&self, phrase: &str) -> Result<Option<usize>> {
        let Some((raw, projection)) = &self.replacement else {
            return Comparable::new(&self.body, &[], true).locate(phrase);
        };
        let Some(original) = Comparable::new(raw, &[], true).locate(phrase)? else { return Ok(None); };
        let display = projection.to_display(original);
        let index = self.spans.partition_point(|(range, start)| start + range.len() <= display);
        let location = self.spans.get(index).map(|(range, start)| range.start + display.saturating_sub(*start));
        Ok(location)
    }

    fn byte_at(&self, utf16: usize) -> Result<usize> {
        let mut units = 0;
        for (offset, character) in self.body.char_indices() {
            if units >= utf16 {
                if units == utf16 { return Ok(offset); }
                return Err("Android offset splits a UTF-16 surrogate pair".into());
            }
            units += character.len_utf16();
        }
        Err("Android position falls past the shared EPUB chapter".into())
    }
}

struct NativeImage {
    range: Range<usize>,
    target: String,
}

struct NativeText {
    body: String,
    pictures: Vec<NativeImage>,
}

impl NativeText {
    fn images<'a>(&'a self, path: &'a str, spine: usize) -> impl Iterator<Item = (ImageKey, &'a Range<usize>)> {
        let mut counts = HashMap::new();
        self.pictures.iter().filter_map(move |image| {
            let (member, _) = epub::reference(path, &image.target)?;
            let occurrence = counts.entry(member.clone()).or_insert(0);
            *occurrence += 1;
            Some((ImageKey { spine, member, occurrence: *occurrence }, &image.range))
        })
    }
}

unsafe extern "C" fn collect_image(context: *mut c_void, start: usize, end: usize, target: *const c_char) {
    // The callback runs during projection, while both the Rust vector and C target are live.
    let pictures = unsafe { &mut *context.cast::<Vec<NativeImage>>() };
    if let Ok(target) = unsafe { CStr::from_ptr(target) }.to_str() {
        pictures.push(NativeImage { range: start..end, target: target.to_owned() });
    }
}

unsafe extern "C" {
    fn kl_epub_readable_text(html: *const c_char, length: usize, css: *const c_char,
                            css_length: usize, text_length: *mut usize,
                            image: unsafe extern "C" fn(*mut c_void, usize, usize, *const c_char),
                            context: *mut c_void) -> *mut c_char;
    fn kl_epub_release_text(text: *mut c_char);
}

fn readable(html: &str, css: &str) -> Result<NativeText> {
    let mut length = 0;
    let mut pictures = Vec::<NativeImage>::new();
    // Uses the same XHTML projection as native/epub.c. The C allocator owns the result.
    let text = unsafe {
        kl_epub_readable_text(html.as_ptr().cast(), html.len(), css.as_ptr().cast(), css.len(), &mut length,
                              collect_image, (&mut pictures as *mut Vec<NativeImage>).cast())
    };
    if text.is_null() { return Err("could not project Kindle EPUB chapter text".into()); }
    let result = unsafe { std::str::from_utf8(std::slice::from_raw_parts(text.cast::<u8>(), length)) }
        .map(str::to_owned);
    unsafe { kl_epub_release_text(text); }
    pictures.sort_by_key(|image| image.range.start);
    Ok(NativeText { body: result?, pictures })
}

struct Section {
    spine: usize,
    fragment: String,
    title: String,
    volume: bool,
}

pub(super) struct Book {
    directory: PathBuf,
    publication: epub::Publication,
    sections: Vec<Section>,
}

impl Book {
    pub(super) fn open(state: &Path, url: &str) -> Result<Option<Self>> {
        let directory = local_books::library(state).join(local_books::book_hash(url)?);
        let publication = if directory.join(fixed_pages::INDEX).is_file() {
            let book = fixed_pages::load(&directory)?;
            if book.extension != "epub" { return Ok(None); }
            book.epub_catalog(&directory)?
        } else {
            if !directory.join("epub.json").is_file() { return Ok(None); }
            epub::load(&directory)?
        };
        let navigation: Vec<_> = publication.navigation.iter()
            .filter(|point| point.index < publication.chapters.len()).collect();
        let before_navigation = navigation.first().map_or(publication.chapters.len(), |point| point.index);
        let mut sections = Vec::new();
        for spine in 0..before_navigation {
            let html = epub::markup(&directory, &publication, spine)?;
            let doc = Html::parse_document(&html);
            let title = Selector::parse("title").expect("constant selector");
            let title = doc.select(&title).next().map(|node| node.text().collect::<String>()).unwrap_or_default();
            let title = if title.trim().is_empty() {
                if navigation.is_empty() && spine == 0 { "封面".into() }
                else if navigation.is_empty() { title }
                else { "--卷首--".into() }
            } else { title };
            sections.push(Section { spine, fragment: String::new(), title, volume: false });
        }
        let mut seen = HashSet::new();
        for (index, point) in navigation.iter().enumerate() {
            if !seen.insert((point.index, point.fragment.as_str())) { continue; }
            let volume = navigation.get(index + 1).is_some_and(|next| next.depth > point.depth);
            sections.push(Section { spine: point.index, fragment: point.fragment.clone(), title: point.title.clone(), volume });
        }
        Ok(Some(Self { directory, publication, sections }))
    }

    fn markup(&self, spine: usize) -> Result<String> {
        epub::markup(&self.directory, &self.publication, spine)
    }

    fn native_text(&self, spine: usize) -> Result<NativeText> {
        readable(&self.markup(spine)?, &self.publication.stylesheet)
    }

    fn bounds(&self, index: usize) -> Result<(usize, usize)> {
        let first = self.sections[index].spine;
        let end = self.sections.get(index + 1).map_or(self.publication.chapters.len(), |next| {
            next.spine + usize::from(!next.fragment.is_empty())
        });
        if end <= first || end - first > 48 || end > self.publication.chapters.len() {
            return Err("unsupported EPUB reading boundaries".into());
        }
        Ok((first, end))
    }

    fn phone_text(&self, index: usize, phone_name: &str, options: &Options,
                  rules: Option<&BookRules<'_>>) -> Result<PhoneText> {
        let section = &self.sections[index];
        let (first, end) = self.bounds(index)?;
        let next = self.sections.get(index + 1);
        let mut body = RawText::default();
        let mut zip = epub::open_archive(&self.directory)?;
        let mut sizes = HashMap::new();
        for spine in first..end {
            let start = if spine == first { section.fragment.as_str() } else { "" };
            let end_fragment = next.filter(|next| next.spine == spine).map_or("", |next| next.fragment.as_str());
            let path = &self.publication.chapters[spine].path;
            let html = epub::markup_member(&mut zip, path)?;
            let mut is_inline = |member: &str| raster_inline(&mut zip, &self.publication, &mut sizes, member, options);
            let section = android_body(&html, path, spine, start, end_fragment, &mut is_inline)?;
            body.append(section);
            if body.body.len() > 2 * 1024 * 1024 { return Err("EPUB chapter text exceeds the reader limit".into()); }
        }
        render_phone(body, section.title.trim(), phone_name, options, rules)
    }

    fn matching(&self, phone: &Progress, options: &Options, rules: Option<&BookRules<'_>>) -> Result<usize> {
        let index = phone.dur_chapter_index;
        let section = self.sections.get(index).ok_or("Android EPUB chapter index is missing")?;
        if Some(phone_title(section.title.trim(), rules, options.chinese_conversion)?.trim()) !=
            phone.dur_chapter_title.as_deref().map(str::trim) {
            return Err("Android EPUB chapter title and index do not match".into());
        }
        Ok(index)
    }

    pub(super) fn annotation(&self, url: &str, index: usize, title: &str, needle: &str)
        -> Result<Option<(String, String, Range<usize>)>>
    {
        if !self.sections.get(index).is_some_and(|section| section.title.trim() == title.trim()) {
            return Ok(None);
        }
        let options = Options::default();
        let body = self.phone_text(index, &self.publication.title, &options, None)?;
        if !Comparable::new(&body.body, &[], true).text.contains(needle) {
            return Ok(None);
        }
        let (first, end) = self.bounds(index)?;
        let mut found = None;
        for spine in first..end {
            let text = self.native_text(spine)?;
            if let Some(range) = Comparable::new(&text.body, &text.pictures, false).range(&text.body, needle)? {
                if found.is_some() { return Ok(None); }
                if self.directory.join(fixed_pages::INDEX).is_file() &&
                    fixed_pages::load(&self.directory)?.fixed_page(spine) {
                    return Ok(None);
                }
                found = Some((format!("{url}/{spine}"), text.body, range));
            }
        }
        Ok(found)
    }

    pub(super) fn export_annotation(&self, url: &str, mark: &SavedMark, options: &Options) -> Result<PhoneAnchor> {
        let spine: usize = mark.chapter.strip_prefix(url).and_then(|tail| tail.strip_prefix('/'))
            .ok_or("annotation belongs to another EPUB")?.parse()?;
        if self.directory.join(fixed_pages::INDEX).is_file() &&
            fixed_pages::load(&self.directory)?.fixed_page(spine) {
            return Err("fixed-page EPUB annotation has no Android text position".into());
        }
        let native = self.native_text(spine)?;
        let range = mark.resolve(&native.body).ok_or("Kindle annotation no longer matches its source text")?;
        let comparable = Comparable::new(&native.body, &native.pictures, false);
        let first = comparable.indices.partition_point(|&at| at < range.start);
        let last = comparable.indices.partition_point(|&at| at < range.end);
        let quote: String = comparable.text.chars().skip(first).take(last - first).collect();
        if quote.is_empty() || native.pictures.iter().any(|image| image.range.start < range.end && image.range.end > range.start) {
            return Err("EPUB annotation requires a text range".into());
        }
        let left: String = comparable.text.chars().skip(first.saturating_sub(16)).take(first.min(16)).collect();
        let right: String = comparable.text.chars().skip(last).take(16).collect();
        let native_unique = comparable.range(&native.body, &quote).is_ok();
        let mut best = None;
        let mut score = None;
        let mut tied = false;
        for (index, section) in self.sections.iter().enumerate().take_while(|(_, section)| section.spine <= spine) {
            let Ok((_, end)) = self.bounds(index) else { continue; };
            if spine >= end { continue; }
            let Ok(body) = self.phone_text(index, &self.publication.title, options, None) else { continue; };
            let projection = Comparable::new(&body.body, &[], true);
            let mut from = 0;
            while let Some(at) = projection.text[from..].find(&quote).map(|at| from + at) {
                from = at + quote.chars().next().expect("nonempty quote").len_utf8();
                let end = at + quote.len();
                let context = usize::from(left.chars().count() >= 8 && projection.text[..at].ends_with(&left)) +
                              usize::from(right.chars().count() >= 8 && projection.text[end..].starts_with(&right));
                if context == 0 && !native_unique { continue; }
                if score == Some(context) { tied = true; continue; }
                if score.is_some_and(|score| score > context) { continue; }
                let span = projection.phone_span(&body.body, at, &quote);
                let title_units = options.with_title_for_volume(section.volume).display_title_units(section.title.trim());
                best = Some(PhoneAnchor { title: section.title.trim().into(), index, chapter: String::new(),
                    start: title_units + utf16_len(&body.body[..span.start]),
                    end: title_units + utf16_len(&body.body[..span.end]), title_units,
                    quote: body.body[span].to_owned() });
                score = Some(context);
                tied = false;
            }
        }
        best.filter(|_| !tied).ok_or_else(|| "could not locate one matching Android EPUB passage".into())
    }

    pub(super) fn receive(&self, url: &str, phone: &Progress, options: &Options, rules: Option<&BookRules<'_>>) -> Result<Target> {
        let index = self.matching(phone, options, rules)?;
        let section = &self.sections[index];
        let title = phone_title(section.title.trim(), rules, options.chinese_conversion)?;
        let body = self.phone_text(index, &phone.name, options, rules)?;
        let title_units = options.with_title_for_volume(section.volume).display_title_units(&title);
        let position = body.byte_at(phone.dur_chapter_pos.saturating_sub(title_units))?;
        let offset = body.body[position..].find(|ch: char| !ch.is_whitespace()).map(|at| position + at)
            .ok_or("Android position has no nearby EPUB text")?;
        if let Some(image) = body.images.iter().find(|image| image.at == offset) {
            let spine = image.key.spine;
            let text = self.native_text(spine)?;
            let offset = text.images(&self.publication.chapters[spine].path, spine)
                .find(|(key, _)| *key == image.key).map(|(_, span)| span.start)
                .ok_or("could not locate the Android illustration in the Kindle chapter")?;
            return Ok(Target { chapter: format!("{url}/{spine}"), title: title.into_owned(), body: text.body,
                               index, android_pos: phone.dur_chapter_pos, offset });
        }
        let phrase = body.passage(offset)?;
        let mut found = None;
        let (first, end) = self.bounds(index)?;
        let mut following = String::new();
        for spine in (first..end).rev() {
            let text = self.native_text(spine)?;
            let comparable = Comparable::new(&text.body, &text.pictures, false);
            let position = comparable.locate_with_following(&phrase, &following)?;
            // Android can join several XHTML files into one chapter. Keep only
            // the leading context an anchor at the preceding file's end needs.
            following = comparable.text.chars().chain(following.chars()).take(PASSAGE_CHARS - 1).collect();
            if let Some(offset) = position {
                if found.is_some() { return Err("EPUB passage matches multiple reading sections".into()); }
                found = Some(Target { chapter: format!("{url}/{spine}"), title: title.to_string(), body: text.body,
                    index, android_pos: phone.dur_chapter_pos, offset });
            }
        }
        found.ok_or_else(|| "could not locate Android passage in Kindle EPUB text".into())
    }

    pub(super) fn send(&self, url: &str, saved: &Bookmark, current: Option<&Progress>, phone_name: &str, options: &Options,
                       rules: Option<&BookRules<'_>>) -> Result<Target> {
        if let Some(phone) = current { self.matching(phone, options, rules)?; }
        let spine: usize = saved.chapter.strip_prefix(url).and_then(|tail| tail.strip_prefix('/'))
            .ok_or("Kindle EPUB bookmark does not match this book")?.parse()?;
        let text = self.native_text(spine)?;
        if android_sync::document(&text.body) != saved.document || !text.body.is_char_boundary(saved.offset) {
            return Err("EPUB text changed since the bookmark was saved".into());
        }
        let picture = text.images(&self.publication.chapters[spine].path, spine)
            .find(|(_, range)| range.contains(&saved.offset)).map(|(key, _)| key);
        let phrase = if picture.is_none() {
            Some(Comparable::new(&text.body, &text.pictures, false).passage_prefix(saved.offset))
        } else { None };
        let mut found = None;
        for (index, section) in self.sections.iter().enumerate() {
            if section.spine > spine { continue; }
            let Ok((_, end)) = self.bounds(index) else { continue; };
            if spine >= end { continue; }
            let body = match self.phone_text(index, phone_name, options, rules) {
                Ok(body) => body,
                Err(error) if rules.is_some() || options.chinese_conversion != Conversion::Off => return Err(error),
                Err(_) => continue,
            };
            let offset = match &picture {
                Some(key) => body.images.iter().find(|image| &image.key == key).map(|image| image.at),
                None => {
                    let phrase = phrase.as_deref().unwrap_or_default();
                    if phrase.is_empty() { continue; }
                    let mut joined = String::new();
                    let needle = if phrase.chars().count() < MIN_PASSAGE_CHARS {
                        joined.push_str(phrase);
                        for next in spine + 1..end {
                            let remaining = PASSAGE_CHARS - joined.chars().count();
                            if remaining == 0 { break; }
                            let text = self.native_text(next)?;
                            let tail = Comparable::new(&text.body, &text.pictures, false);
                            joined.extend(tail.text.chars().take(remaining));
                        }
                        if joined.chars().count() < MIN_PASSAGE_CHARS { continue; }
                        &joined
                    } else {
                        phrase
                    };
                    body.locate(needle)?
                }
            };
            if let Some(offset) = offset {
                if found.is_some() { return Err("EPUB passage matches multiple Android chapters".into()); }
                let title = phone_title(section.title.trim(), rules, options.chinese_conversion)?;
                let title_units = options.with_title_for_volume(section.volume).display_title_units(&title);
                let android_pos = title_units + utf16_len(&body.body[..offset]);
                found = Some((index, title.into_owned(), android_pos));
            }
        }
        let (index, title, android_pos) = found.ok_or("could not locate Kindle passage in Android EPUB text")?;
        Ok(Target { chapter: saved.chapter.clone(), title, body: text.body, index, android_pos, offset: saved.offset })
    }
}

fn block(name: &str) -> bool {
    matches!(name, "address" | "article" | "aside" | "blockquote" | "body" | "caption" | "dd" | "div" |
             "dl" | "dt" | "figcaption" | "figure" | "footer" | "h1" | "h2" | "h3" | "h4" | "h5" |
             "h6" | "header" | "li" | "main" | "p" | "pre" | "section" | "td" | "th")
}

struct SourceImage {
    at: usize,
    key: ImageKey,
    inline: bool,
}

#[derive(Default)]
struct RawText {
    body: String,
    images: Vec<SourceImage>,
}

impl RawText {
    fn append(&mut self, section: Self) {
        if !self.body.is_empty() && !section.body.is_empty() { self.body.push('\n'); }
        let offset = self.body.len();
        self.body.push_str(&section.body);
        self.images.extend(section.images.into_iter().map(|mut image| {
            image.at += offset;
            image
        }));
    }
}

fn raster_inline<R: Read + Seek>(zip: &mut ZipArchive<R>, book: &epub::Publication,
                                sizes: &mut HashMap<String, bool>, member: &str, options: &Options) -> Result<bool> {
    if let Some(inline) = sizes.get(member) { return Ok(*inline); }
    if sizes.len() >= 128 { return Err("too many distinct EPUB illustrations in the Android chapter".into()); }
    let (width, height) = epub::raster_dimensions(zip, book, member)?;
    let inline = options.inline_images || (width < 80 && height < 80);
    sizes.insert(member.to_owned(), inline);
    Ok(inline)
}

fn render_phone(mut raw: RawText, title: &str, name: &str, options: &Options, rules: Option<&BookRules<'_>>)
    -> Result<PhoneText>
{
    let shown = phone_title(title, rules, Conversion::Off)?;
    let heading = phone_heading(&raw.body, title, &shown, name)?;
    raw.body.drain(..heading);
    let projection = super::android_replacements::phone_body(&raw.body, options.chinese_conversion, rules)?;
    let display = projection.as_ref().map_or(raw.body.as_str(), Presentation::text);
    if projection.is_some() && (display.contains(['\0', '\r']) || display.contains("<img") ||
                               display.contains("<usehtml>") || display.contains("[newpage]")) {
        return Err("replacement inserts unsupported Android EPUB markup".into());
    }
    raw.images.retain(|image| image.at >= heading);
    for image in &mut raw.images {
        let source = image.at - heading;
        image.at = projection.as_ref().map_or(source, |map| map.to_display(source));
        if !display.get(image.at..).is_some_and(|tail| tail.starts_with(IMAGE_CHARACTER)) {
            return Err("replacement changes an EPUB illustration token".into());
        }
    }
    if projection.is_some() && display.matches(IMAGE_CHARACTER).count() != raw.images.len() {
        return Err("replacement changes the number of EPUB illustrations".into());
    }
    let mut byte = 0;
    let mapped = projection.is_some();
    let mut images = raw.images.into_iter().peekable();
    let mut phone = PhoneText::default();
    let indent = options.indent()?;
    let trim = |ch: char| ch <= ' ' || ch == '　';
    for line in display.split_inclusive('\n') {
        let head = line.trim_start_matches(trim);
        let visible = head.trim_end_matches(trim);
        let start = byte + line.len() - head.len();
        byte += line.len();
        if visible.is_empty() { continue; }
        let mut pending = PhoneText { body: indent.to_owned(), ..PhoneText::default() };
        let mut next = 0;
        while images.peek().is_some_and(|image| image.at < start + visible.len()) {
            let image = images.next().ok_or("missing Android EPUB illustration")?;
            let at = image.at - start;
            pending.text(&visible[next..at], start + next, mapped);
            if image.inline {
                pending.image(image.key, image.at, mapped);
            } else {
                if !pending.body.trim().is_empty() { phone.append(std::mem::take(&mut pending)); }
                phone.image(image.key, image.at, mapped);
            }
            next = at + IMAGE_CHARACTER.len_utf8();
        }
        pending.text(&visible[next..], start + next, mapped);
        if !pending.body.trim().is_empty() { phone.append(pending); }
        phone.body.push('\n');
    }
    if phone.body.trim().is_empty() { return Err("EPUB chapter has no mappable content".into()); }
    phone.replacement = projection.map(|projection| (raw.body, projection));
    Ok(phone)
}

fn image_href<'a>(node: ElementRef<'a>) -> Option<&'a str> {
    if node.value().name() == "img" {
        node.attr("src")
    } else {
        node.attr("xlink:href").or_else(|| node.value().attrs().find_map(|(name, value)| (name == "href").then_some(value)))
    }
}

fn android_body(html: &str, path: &str, spine: usize, start: &str, end: &str,
                inline: &mut impl FnMut(&str) -> Result<bool>) -> Result<RawText> {
    let doc = Html::parse_document(html);
    let body = Selector::parse("body").expect("constant selector");
    let root = doc.select(&body).next().ok_or("missing EPUB body")?;
    let mut visible = start.is_empty();
    let mut found_end = end.is_empty();
    let mut output = String::new();
    let mut images = Vec::new();
    let mut counts = HashMap::new();
    let mut prior_block = None;
    let mut space = false;
    for node in root.descendants() {
        if let Some(element) = ElementRef::wrap(node) {
            if !visible && element.attr("id") == Some(start) { visible = true; }
            if visible && !end.is_empty() && element.attr("id") == Some(end) {
                found_end = true;
                break;
            }
        }
        let hidden = node.ancestors().filter_map(ElementRef::wrap).any(|element| {
            matches!(element.value().name(), "script" | "style" | "title") ||
                element.attr("style").is_some_and(|style| style.contains("display:none"))
        });
        if hidden { continue; }
        let enclosing = node.ancestors().find(|parent| {
            ElementRef::wrap(*parent).is_some_and(|element| block(element.value().name()))
        }).map(|parent| parent.id());
        if let Some(element) = ElementRef::wrap(node).filter(|element| matches!(element.value().name(), "img" | "image")) {
            let link = image_href(element).and_then(|href| epub::reference(path, href));
            let Some((member, _)) = link else {
                if visible { return Err("Android EPUB illustration has no supported local address".into()); }
                continue;
            };
            let occurrence = counts.entry(member.clone()).or_insert(0);
            *occurrence += 1;
            if visible {
                if images.len() == 256 { return Err("Android EPUB section contains too many illustrations".into()); }
                if enclosing != prior_block {
                    if !output.is_empty() && !output.ends_with('\n') { output.push('\n'); }
                    prior_block = enclosing;
                    space = false;
                }
                if space && !output.is_empty() && !output.ends_with('\n') { output.push(' '); }
                space = false;
                images.push(SourceImage { at: output.len(), inline: inline(&member)?,
                                          key: ImageKey { spine, member, occurrence: *occurrence } });
                output.push(IMAGE_CHARACTER);
            }
            continue;
        }
        if !visible { continue; }
        match node.value() {
            Node::Element(element) if element.name() == "svg" => {
                let svg = ElementRef::wrap(node).expect("element node");
                let mut children = svg.descendants().filter_map(ElementRef::wrap);
                if !children.any(|child| child.value().name() == "image") ||
                    svg.descendants().filter_map(ElementRef::wrap).any(|child|
                        !matches!(child.value().name(), "svg" | "image" | "g" | "title")) {
                    return Err("Android EPUB page contains an unverified vector layout".into());
                }
            }
            Node::Element(element) if matches!(element.name(), "br" | "hr") => {
                if !output.ends_with('\n') { output.push('\n'); }
                space = false;
            }
            Node::Text(text) => {
                if enclosing != prior_block && !text.trim().is_empty() {
                    if !output.is_empty() && !output.ends_with('\n') { output.push('\n'); }
                    prior_block = enclosing;
                    space = false;
                }
                for character in text.chars() {
                    match character {
                        '\u{2009}' | '\u{200c}' | '\u{200d}' => (),
                        character if character.is_ascii_whitespace() ||
                            matches!(character, '\u{00a0}' | '\u{2002}' | '\u{2003}') => space = true,
                        character => {
                            if character == IMAGE_CHARACTER { return Err("EPUB contains a literal image marker".into()); }
                            if space && !output.is_empty() && !output.ends_with('\n') { output.push(' '); }
                            space = false;
                            match character {
                                '&' => output.push_str("&amp;"),
                                '<' => output.push_str("&lt;"),
                                '>' => output.push_str("&gt;"),
                                character => output.push(character),
                            }
                        }
                    }
                }
            }
            _ => (),
        }
    }
    if !visible || !found_end { return Err("EPUB navigation fragment no longer exists".into()); }
    Ok(RawText { body: output, images })
}

fn significant(character: char) -> bool {
    !character.is_whitespace() && !matches!(character, '\u{2009}' | '\u{200c}' | '\u{200d}' | '\u{fffc}')
}

pub(super) fn annotation_phrase(quote: &str, title: &str, bookmark: bool) -> String {
    let quote = Comparable::new(quote, &[], true).text;
    if !bookmark { return quote; }
    let title = Comparable::new(title, &[], true).text;
    let passage = quote.strip_prefix(&title).filter(|text| text.chars().take(12).count() >= 12).unwrap_or(&quote);
    passage.chars().take(32).collect()
}

pub(super) fn annotation_range(body: &str, phrase: &str) -> Result<Option<Range<usize>>> {
    Comparable::new(body, &[], false).range(body, phrase)
}

struct Comparable {
    text: String,
    indices: Vec<usize>,
}

impl Comparable {
    fn new(body: &str, pictures: &[NativeImage], phone: bool) -> Self {
        let mut indices = Vec::new();
        let mut text = String::with_capacity(body.len());
        let mut pictures = pictures.iter().peekable();
        let mut chars = body.char_indices().peekable();
        while let Some((offset, mut character)) = chars.next() {
            while pictures.peek().is_some_and(|image| image.range.end <= offset) { pictures.next(); }
            if pictures.peek().is_some_and(|image| image.range.contains(&offset)) || !significant(character) { continue; }
            if phone && character == '&' {
                if let Some((entity, decoded)) = [("&amp;", '&'), ("&lt;", '<'), ("&gt;", '>')]
                    .into_iter().find(|(entity, _)| body[offset..].starts_with(entity)) {
                    character = decoded;
                    while chars.peek().is_some_and(|(at, _)| *at < offset + entity.len()) { chars.next(); }
                }
            }
            indices.push(offset);
            text.push(if character == '袮' { '祢' } else { character });
        }
        Self { text, indices }
    }

    fn passage(&self, offset: usize) -> Result<String> {
        let phrase = self.passage_prefix(offset);
        if phrase.chars().count() < MIN_PASSAGE_CHARS {
            return Err("EPUB passage is too short to match reliably".into());
        }
        Ok(phrase)
    }

    fn passage_prefix(&self, offset: usize) -> String {
        let start = self.indices.partition_point(|&at| at < offset);
        self.text.chars().skip(start).take(PASSAGE_CHARS).collect()
    }

    fn locate(&self, phrase: &str) -> Result<Option<usize>> {
        let mut matches = self.text.match_indices(phrase);
        let Some((offset, _)) = matches.next() else { return Ok(None); };
        if matches.next().is_some() { return Err("EPUB passage occurs more than once".into()); }
        Ok(self.indices.get(self.text[..offset].chars().count()).copied())
    }

    fn locate_with_following(&self, phrase: &str, following: &str) -> Result<Option<usize>> {
        let mut matched = self.locate(phrase)?;
        if following.is_empty() { return Ok(matched); }
        let tail = self.text.char_indices().rev().take(phrase.chars().count().saturating_sub(1));
        for (from_end, (at, _)) in tail.enumerate() {
            let Some(tail) = phrase.strip_prefix(&self.text[at..]) else { continue; };
            if following.starts_with(tail) {
                let original = self.indices[self.indices.len() - from_end - 1];
                if matched.replace(original).is_some() {
                    return Err("EPUB passage occurs more than once".into());
                }
            }
        }
        Ok(matched)
    }

    fn range(&self, body: &str, phrase: &str) -> Result<Option<Range<usize>>> {
        let Some(byte) = self.text.find(phrase) else { return Ok(None); };
        let Some(first_char) = phrase.chars().next() else { return Ok(None); };
        if self.text[byte + first_char.len_utf8()..].contains(phrase) { return Err("annotation quote is ambiguous".into()); }
        let first = self.text[..byte].chars().count();
        let last = self.indices[first + phrase.chars().count() - 1];
        Ok(Some(self.indices[first]..last + body[last..].chars().next().unwrap().len_utf8()))
    }

    fn phone_span(&self, body: &str, byte: usize, phrase: &str) -> Range<usize> {
        let first = self.text[..byte].chars().count();
        let last = self.indices[first + phrase.chars().count() - 1];
        let tail = &body[last..];
        let length = ["&amp;", "&lt;", "&gt;"].into_iter().find(|entity| tail.starts_with(entity))
            .map_or_else(|| tail.chars().next().unwrap().len_utf8(), str::len);
        self.indices[first]..last + length
    }
}
