use super::{
    android_chinese::Conversion, android_replacements, binding_content, binding_toc, bookmark_path, json, local_books, read_bookmark,
    read_shelf, replacement_origin, state_lock,
    sync, Bookmark, ChapterItem, Deserialize, Error, Path, ReaderCore,
    Serialize, ShelfBook, Value, MAX_BOOKMARK_CONTEXT,
};
use android_replacements::BookRules;
use std::borrow::Cow;
use std::collections::BTreeMap;
use sha2::{Digest, Sha256};
use std::fs::OpenOptions;
use std::time::{SystemTime, UNIX_EPOCH};

pub(super) type Result<T> = std::result::Result<T, Box<dyn Error>>;

#[derive(Clone, Deserialize, Serialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub(super) struct Options {
    pub(super) directory: String,
    #[serde(default = "default_indent")]
    paragraph_indent: String,
    #[serde(default = "default_show_title")]
    show_chapter_title: bool,
    #[serde(default)]
    pub(super) inline_images: bool,
    #[serde(default)]
    replacement_rules: bool,
    #[serde(default)]
    pub(super) chinese_conversion: Conversion,
    #[serde(default)]
    auto_sync: bool,
}

impl Default for Options {
    fn default() -> Self {
        Self { directory: "legado".into(), paragraph_indent: default_indent(),
               show_chapter_title: default_show_title(), inline_images: false, replacement_rules: false,
               chinese_conversion: Conversion::Off, auto_sync: false }
    }
}

impl Options {
    pub(super) fn with_title_for_volume(&self, volume: bool) -> Self {
        Self { show_chapter_title: self.show_chapter_title || volume, ..self.clone() }
    }

    pub(super) fn display_title_units(&self, title: &str) -> usize {
        if self.show_chapter_title { utf16_len(title) + 1 } else { 0 }
    }

    pub(super) fn indent(&self) -> Result<&str> {
        if self.paragraph_indent.len() > 48 ||
            self.paragraph_indent.chars().any(|c| !matches!(c, ' ' | '　')) {
            return Err("Android bridge requires a space-only paragraph indent".into());
        }
        Ok(&self.paragraph_indent)
    }
}

pub(super) struct Target {
    pub chapter: String,
    pub title: String,
    pub body: String,
    pub index: usize,
    pub android_pos: usize,
    pub offset: usize,
}

fn default_indent() -> String { "　　".into() }
fn default_show_title() -> bool { true }

#[derive(Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub(super) struct Progress {
    pub(super) name: String,
    author: String,
    pub dur_chapter_index: usize,
    pub dur_chapter_pos: usize,
    pub dur_chapter_title: Option<String>,
    dur_chapter_time: u64,
}

#[derive(Deserialize, Serialize)]
#[serde(tag = "action", rename_all = "snake_case", deny_unknown_fields)]
pub(super) enum Pairing {
    Select { key: String },
    Clear,
}

#[derive(Clone, Deserialize, Serialize)]
struct PhoneBook {
    name: String,
    author: String,
}

impl PhoneBook {
    fn key(&self) -> String { filename(&self.name, &self.author) }
}

type Pairings = BTreeMap<String, PhoneBook>;
const PAIRINGS_LIMIT: usize = 1024 * 1024;

pub(super) fn progress_filename(name: &str) -> bool {
    !name.is_empty() && name.len() <= 255 && name.ends_with(".json") &&
        !name.contains(['/', '\\']) && !name.chars().any(char::is_control)
}

fn escape_filename(value: &str) -> String {
    value.chars().map(|c| if "\\/:*?\"<>|".contains(c) { '_' } else { c }).collect()
}

fn filename(name: &str, author: &str) -> String {
    escape_filename(&format!("{name}_{author}.json"))
}

fn phone_author(state: &Path, book: &ShelfBook) -> Result<Option<String>> {
    if book.binding.source == local_books::SOURCE {
        return local_books::android_epub_author(state, &book.binding.book_url);
    }
    Ok(None)
}

fn progress_key_conflict(state: &Path, shelf: &[ShelfBook], pairs: &Pairings, id: &str, keys: &[&str])
    -> Result<bool>
{
    for other in shelf.iter().filter(|other| other.id != id) {
        if !pairs.is_empty() {
            if let Some(pair) = pairs.get(&format!("{}.{}", other.id, other.binding.id()?)) {
                if keys.contains(&pair.key().as_str()) { return Ok(true); }
                continue;
            }
        }
        let prefix = escape_filename(&format!("{}_", other.name));
        if !keys.iter().any(|key| key.starts_with(&prefix)) { continue; }
        if keys.contains(&filename(&other.name, &other.author).as_str()) {
            return Ok(true);
        }
        if let Some(author) = phone_author(state, other)? {
            if keys.contains(&filename(&other.name, &author).as_str()) {
                return Ok(true);
            }
        }
    }
    Ok(false)
}

pub(super) fn document(body: &str) -> String {
    // Same fingerprint as kl_core_reader_text_hash, used by the native reader to restore byte offsets.
    let hash = body.bytes().fold(0xcbf29ce484222325u64, |hash, byte| {
        (hash ^ u64::from(byte)).wrapping_mul(0x100000001b3)
    });
    format!("{hash:016x}")
}

pub(super) fn utf16_len(s: &str) -> usize { s.encode_utf16().count() }

pub(super) struct Paragraph<'a> {
    text: &'a str,
    byte: usize,
    utf16: usize,
}

pub(super) fn heading_end(body: &str, title: &str, name: &str) -> Result<usize> {
    // Android drops a matching heading before adding the display title and paragraph indents.
    // Whitespace in the catalog title can match a line break in the publisher's XHTML.
    let title_pattern = title.split_ascii_whitespace().map(regex::escape).collect::<Vec<_>>()
        .join(r"[ \t\n\x0B\x0C]*");
    let name_pattern = regex::escape(name);
    Ok(if title_pattern.is_empty() { 0 } else {
        let pattern = format!(r"\A(?:[ \t\n\x0B\x0C　]|\p{{P}}|{name_pattern})*{title_pattern}[\t\x0B\x0C\p{{Zs}}]*(?:\n|\z)");
        regex::Regex::new(&pattern)?.find(body).map_or(0, |span| span.end())
    })
}

pub(super) fn layout<'a>(body: &'a str, title: &str, name: &str, options: &Options)
    -> Result<Vec<Paragraph<'a>>>
{
    let heading = heading_end(body, title, name)?;
    paragraphs(&body[heading..], heading, title, options)
}

fn paragraphs<'a>(body: &'a str, mut start: usize, title: &str, options: &Options) -> Result<Vec<Paragraph<'a>>> {
    if body.contains(['\0', '\r', '\u{fffc}']) || body.contains("<img") ||
        body.contains("<usehtml>") || body.contains("[newpage]") {
        return Err("Android bridge requires plain text".into());
    }
    let mut paragraphs = Vec::new();
    let mut position = options.display_title_units(title);
    let indent = utf16_len(options.indent()?);
    for line in body.split_inclusive('\n') {
        let trim = |c: char| c <= ' ' || c == '　';
        let head = line.trim_start_matches(trim);
        let visible = head.trim_end_matches(trim);
        if !visible.is_empty() {
            paragraphs.push(Paragraph { text: visible, byte: start + line.len() - head.len(), utf16: position + indent });
            position += indent + utf16_len(visible) + 1;
        }
        start += line.len();
    }
    if paragraphs.is_empty() { return Err("chapter has no mappable body text".into()); }
    Ok(paragraphs)
}

pub(super) fn phone_title<'a>(title: &'a str, rules: Option<&BookRules<'_>>, conversion: Conversion) -> Result<Cow<'a, str>> {
    let title = conversion.text(title);
    if let Some(rules) = rules {
        if let Some(display) = rules.phone_title(&title)? { return Ok(Cow::Owned(display)); }
    }
    Ok(title)
}

pub(super) fn phone_heading(body: &str, raw: &str, shown: &str, name: &str) -> Result<usize> {
    let first = heading_end(body, raw, name)?;
    if first > 0 || raw == shown { Ok(first) } else { heading_end(body, shown, name) }
}

pub(super) fn from_phone(paragraphs: &[Paragraph<'_>], offset: usize) -> Result<usize> {
    for paragraph in paragraphs {
        if offset <= paragraph.utf16 { return Ok(paragraph.byte); }
        let target = offset - paragraph.utf16;
        let mut units = 0;
        for (byte, character) in paragraph.text.char_indices() {
            if units == target { return Ok(paragraph.byte + byte); }
            units += character.len_utf16();
            if units > target { return Err("Android offset splits a UTF-16 surrogate pair".into()); }
        }
    }
    Err("Android position falls past the shared chapter text".into())
}

pub(super) fn to_phone(paragraphs: &[Paragraph<'_>], offset: usize) -> Result<usize> {
    for paragraph in paragraphs {
        if offset <= paragraph.byte { return Ok(paragraph.utf16); }
        if let Some(prefix) = paragraph.text.get(..offset - paragraph.byte) {
            return Ok(paragraph.utf16 + utf16_len(prefix));
        }
    }
    Err("Kindle position falls past the shared chapter text".into())
}

async fn catalog(core: &ReaderCore, state: &Path, book: &ShelfBook)
    -> Result<Vec<ChapterItem>>
{
    let binding = &book.binding;
    let chapters = if binding.source == local_books::SOURCE {
        let value = local_books::toc(state, &binding.toc_url)?;
        if !value.is_array() { return Err("Android bridge does not map EPUB layouts".into()); }
        serde_json::from_value(value)?
    } else {
        binding_toc(core, state, binding, super::reading_info(&book.name, &book.author)).await?
    };
    Ok(chapters)
}

fn matching_chapter(chapters: &[ChapterItem], progress: &Progress, rules: Option<&BookRules<'_>>,
                    conversion: Conversion) -> Result<Option<usize>> {
    let Some(title) = progress.dur_chapter_title.as_deref() else { return Ok(None); };
    let mut found = None;
    for (index, chapter) in chapters.iter().enumerate() {
        if phone_title(chapter.name.trim(), rules, conversion)?.trim() != title.trim() { continue; }
        if found.replace(index).is_some() { return Ok(None); }
    }
    Ok(found)
}

#[allow(clippy::too_many_arguments)]
pub(super) async fn transfer(
    core: &ReaderCore, state: &Path, config: &Path, progress: &Path, id: &str, binding: &str,
    push: bool, confirm: Option<&str>, pairing: Option<Pairing>, auto_sync: bool, auto_profile: Option<&str>,
) -> Result<Value> {
    if auto_sync && (pairing.is_some() || confirm.is_some()) { return Err("invalid automatic Android progress request".into()); }
    let local_path = bookmark_path(progress, id, binding)?;
    let inbox = config.parent().ok_or("invalid WebDAV settings path")?;
    let config = if let Some(profile) = auto_profile {
        if !auto_sync || !push || !sync::hex_id(profile, 16) {
            return Err("invalid automatic Android progress profile".into());
        }
        let Some(config) = sync::Connection::load_for_profile(config, profile)? else {
            return Ok(json!({"status": "profile_changed"}));
        };
        config
    } else {
        let Some(config) = sync::Connection::load(config)? else {
            return Ok(json!({"status": "unconfigured"}));
        };
        config
    };
    let Some(options) = config.android_progress.clone() else {
        return Ok(json!({"status": "disabled"}));
    };
    if auto_sync && !options.auto_sync { return Ok(json!({"status": "disabled"})); }
    let (dav, account) = config.open()?;
    let _sync = if auto_sync {
        let lock = super::open_state_lock(state, "kindle-webdav.lock")?;
        if lock.try_lock().is_err() { return Ok(json!({"status": "busy"})); }
        lock
    } else {
        state_lock(state, "kindle-webdav.lock")?
    };
    let shelf = read_shelf(state)?;
    let Some(book) = shelf.iter().find(|book| book.id == id) else {
        if auto_sync { return Ok(json!({"status": "missing_book"})); }
        return Err("book was removed".into());
    };
    if book.binding.id()? != binding { return Ok(json!({"status": "changed"})); }
    book.binding.validate()?;
    let directory: Vec<_> = options.directory.split(['/', '\\']).map(str::trim)
        .filter(|part| !part.is_empty()).collect();
    let scope = format!("{:x}", Sha256::digest(serde_json::to_vec(&(&account, directory))?));
    let path = state.join(format!("android-progress-pairs-{scope}.json"));
    let mut pairs = sync::load::<Pairings>(&path, PAIRINGS_LIMIT)?.unwrap_or_default();
    let slot = format!("{id}.{binding}");
    if matches!(pairing, Some(Pairing::Clear)) {
        if pairs.remove(&slot).is_some() { sync::save(&path, &pairs)?; }
        return Ok(json!({"status": "pair_cleared"}));
    }
    let (selected, editing) = match &pairing {
        Some(Pairing::Select { key }) if !push && progress_filename(key) => (Some(key.clone()), true),
        Some(_) => return Err("invalid Android progress pairing request".into()),
        None => (pairs.get(&slot).map(PhoneBook::key), false),
    };
    let automatic = if selected.is_none() {
        let author = phone_author(state, book)?.unwrap_or_else(|| book.author.clone());
        Some(PhoneBook { name: book.name.clone(), author })
    } else { None };
    let preferred_key = selected.or_else(|| automatic.as_ref().map(PhoneBook::key))
        .ok_or("Android book key missing")?;
    let fallback = automatic.as_ref().and_then(|_| {
        let legacy = PhoneBook { name: book.name.clone(), author: book.author.clone() };
        let key = legacy.key();
        (key != preferred_key).then_some((key, legacy))
    });
    let keys = [preferred_key.as_str(), fallback.as_ref()
        .map_or(preferred_key.as_str(), |(key, _)| key.as_str())];
    if progress_key_conflict(state, &shelf, &pairs, id, &keys)? {
        return Ok(json!({"status": "ambiguous_book"}));
    }
    let mut remote = dav.get_android_progress(&options.directory, &preferred_key).await
        .map_err(|_| "Android WebDAV read failed")?;
    let mut key = preferred_key.as_str();
    let mut expected = automatic.as_ref().or_else(|| pairs.get(&slot));
    if remote.is_none() {
        if let Some((fallback_key, fallback_book)) = &fallback {
            remote = dav.get_android_progress(&options.directory, fallback_key).await
                .map_err(|_| "Android WebDAV read failed")?;
            if remote.is_some() { (key, expected) = (fallback_key, Some(fallback_book)); }
        }
    }
    let phone: Option<Progress> = remote.as_ref().map(|(value, _)| serde_json::from_value(value.clone())).transpose()?;
    if auto_sync && phone.is_none() { return Ok(json!({"status": "missing"})); }
    let identity = if let Some(phone) = &phone {
        let identity = PhoneBook { name: phone.name.clone(), author: phone.author.clone() };
        if identity.name.trim().is_empty() || identity.name.chars().chain(identity.author.chars()).any(char::is_control) ||
            identity.key() != key || (!editing && expected.is_some_and(|book|
                book.name != identity.name || book.author != identity.author)) {
            return Ok(json!({"status": "different_book"}));
        }
        identity
    } else if automatic.is_some() && push {
        expected.ok_or("Android book identity missing")?.clone()
    } else {
        return Ok(json!({"status": if automatic.is_none() { "pair_missing" } else { "missing" }}));
    };
    let phone_rules = if options.replacement_rules {
        match android_replacements::phone_rules(inbox) {
            Ok(rules) => Some(rules),
            Err(_) => return Ok(json!({"status": "phone_rules_missing"})),
        }
    } else { None };
    let rules = if let Some(profile) = &phone_rules {
        let origin = replacement_origin(core, &book.binding.source).await.ok_or("source for Android rule scope missing")?;
        match profile.for_phone(&identity.name, &origin) {
            Ok(rules) => Some(rules),
            Err(_) => return Ok(json!({"status": "phone_rules_unsupported"})),
        }
    } else { None };
    let local = read_bookmark(&local_path, &book.binding);
    let epub = if book.binding.source == local_books::SOURCE {
        super::android_epub::Book::open(state, &book.binding.book_url)?
    } else { None };
    let locate = async |send: bool| -> Result<std::result::Result<Target, &'static str>> {
        if let Some(epub) = &epub {
            let target = if send {
                let Some(local) = &local else { return Ok(Err("no_position")); };
                epub.send(&book.binding.book_url, local, phone.as_ref(), &identity.name, &options, rules.as_ref())?
            } else {
                epub.receive(&book.binding.book_url, phone.as_ref().ok_or("Android position missing")?, &options, rules.as_ref())?
            };
            Ok(Ok(target))
        } else {
            plain_target(core, state, book, &identity.name, &options, local.as_ref(), phone.as_ref(), send, rules.as_ref()).await
        }
    };
    let target = match locate(push).await {
        Ok(Ok(target)) => target,
        Ok(Err(status)) => return Ok(json!({"status": status})),
        Err(error) if auto_sync && !error.is::<super::ReaderCoreError>() => return Ok(json!({"status": "unmappable"})),
        Err(error) => return Err(error),
    };
    let Target { chapter, title, body, index, android_pos, offset } = target;
    if auto_sync {
        let phone = phone.as_ref().ok_or("Android position missing")?;
        let phone_position = (phone.dur_chapter_index, phone.dur_chapter_pos);
        if push {
            if (index, android_pos) <= phone_position { return Ok(json!({"status": "unchanged"})); }
        } else {
            if index != phone.dur_chapter_index { return Ok(json!({"status": "chapter_mismatch"})); }
            if local.is_some() {
                let current = match locate(true).await {
                    Ok(Ok(current)) => current,
                    Ok(Err(status)) => return Ok(json!({"status": status})),
                    Err(error) if !error.is::<super::ReaderCoreError>() => return Ok(json!({"status": "unmappable"})),
                    Err(error) => return Err(error),
                };
                if phone_position <= (current.index, current.android_pos) {
                    return Ok(json!({"status": "unchanged"}));
                }
            }
            let current = dav.get_android_progress(&options.directory, key).await
                .map_err(|_| "Android WebDAV read failed")?;
            if current != remote { return Ok(json!({"status": "changed"})); }
        }
    }
    let fingerprint = document(&body);
    let context = &body[offset..body.floor_char_boundary((offset + MAX_BOOKMARK_CONTEXT).min(body.len()))];
    let token = format!("{:x}", Sha256::digest(serde_json::to_vec(&(
        account, &options, id, binding, push, &local, &phone, index, &chapter, &fingerprint, &title, android_pos, offset,
        key, (&identity, &pairing, pairs.get(&slot)), remote.as_ref().map(|(_, etag)| etag.as_bytes()),
    ))?));
    if !auto_sync && confirm.is_none() {
        return Ok(json!({"status": "preview", "token": token, "chapter": title, "excerpt": context,
                         "phoneName": identity.name, "phoneAuthor": identity.author}));
    }
    let _shelf = state_lock(state, "kindle-shelf.lock")?;
    let _reading = if push || editing { None } else {
        let guard = OpenOptions::new().read(true).write(true).create(true).truncate(false)
            .open(state.join("kindle-reading.lock"))?;
        if guard.try_lock().is_err() { return Ok(json!({"status": "reading"})); }
        Some(guard)
    };
    let shelf_now = read_shelf(state)?;
    let live = shelf_now.iter().any(|row| row.id == id && row.binding == book.binding &&
                                   row.name == book.name && row.author == book.author);
    if !live || confirm.is_some_and(|confirm| token != confirm) {
        return Ok(json!({"status": "changed"}));
    }
    if serde_json::to_value(read_bookmark(&local_path, &book.binding))? != serde_json::to_value(&local)? {
        return Ok(json!({"status": if auto_sync && push { "retry" } else { "changed" }}));
    }
    if progress_key_conflict(state, &shelf_now, &pairs, id, &keys)? {
        return Ok(json!({"status": "ambiguous_book"}));
    }
    if editing {
        pairs.insert(slot, identity);
        let data = serde_json::to_vec(&pairs)?;
        if data.len() > PAIRINGS_LIMIT { return Err("too many Android progress pairings".into()); }
        sync::save_bytes(&path, &data)?;
        return Ok(json!({"status": "paired"}));
    }
    if push {
        drop(_shelf);
        let outgoing = Progress {
            name: identity.name, author: identity.author, dur_chapter_index: index,
            dur_chapter_pos: android_pos, dur_chapter_title: Some(title.into()),
            dur_chapter_time: SystemTime::now().duration_since(UNIX_EPOCH)?.as_millis().try_into()?,
        };
        let expected = remote.as_ref().map(|(_, etag)| etag);
        let sent = dav.put_android_progress(&options.directory, key, serde_json::to_vec(&outgoing)?, expected)
            .await.map_err(|_| "Android WebDAV write failed")?;
        return Ok(json!({"status": if sent { "sent" } else if auto_sync { "retry" } else { "changed" }}));
    }
    let saved = Bookmark {
        version: 1, source: book.binding.source.clone(), toc: book.binding.toc_url.clone(),
        chapter, document: fingerprint, offset, context: Value::String(context.into()),
        relocated: Value::Null,
        px: local.as_ref().map_or(42, |saved| saved.px),
        finished_chapter: local.and_then(|saved| saved.finished_chapter),
    };
    sync::save(&local_path, &saved)?;
    Ok(json!({"status": "received"}))
}


async fn plain_target(
    core: &ReaderCore, state: &Path, book: &ShelfBook, phone_name: &str, options: &Options,
    local: Option<&Bookmark>, phone: Option<&Progress>, push: bool, rules: Option<&BookRules<'_>>,
) -> Result<std::result::Result<Target, &'static str>> {
    let chapters = catalog(core, state, book).await?;
    let index = if push {
        let Some(local) = local else { return Ok(Err("no_position")); };
        let Some(index) = chapters.iter().position(|chapter| chapter.url == local.chapter) else {
            return Ok(Err("chapter_mismatch"));
        };
        // Sending a chapter index requires compatible catalog order.
        if let Some(phone) = phone {
            if matching_chapter(&chapters, phone, rules, options.chinese_conversion)? != Some(phone.dur_chapter_index) {
                return Ok(Err("chapter_mismatch"));
            }
        }
        index
    } else {
        match matching_chapter(&chapters, phone.ok_or("Android position missing")?, rules, options.chinese_conversion)? {
            Some(index) => index,
            None => return Ok(Err("chapter_mismatch")),
        }
    };
    let chapter = &chapters[index];
    let title = phone_title(chapter.name.trim(), rules, options.chinese_conversion)?;
    let body = if book.binding.source == local_books::SOURCE {
        let value = local_books::content(state, &chapter.url)?;
        value["body"].as_str().ok_or("Android bridge requires plain text")?.to_owned()
    } else {
        binding_content(core, state, &book.binding, book, &chapters, index).await?
    };
    let fingerprint = document(&body);
    let (heading, projection, original_paragraphs) = if rules.is_some() || options.chinese_conversion != Conversion::Off {
        let before_conversion = phone_title(chapter.name.trim(), rules, Conversion::Off)?;
        let heading = phone_heading(&body, chapter.name.trim(), &before_conversion, phone_name)?;
        let projection = android_replacements::phone_body(&body[heading..], options.chinese_conversion, rules)?;
        (heading, projection, None)
    } else {
        (0, None, Some(layout(&body, &title, phone_name, options)?))
    };
    let paragraphs = match original_paragraphs {
        Some(paragraphs) => paragraphs,
        None => paragraphs(projection.as_ref().map_or(&body[heading..], |view| view.text()), 0, &title, options)?,
    };
    let (offset, android_pos) = if push {
        let saved = local.ok_or("Kindle position missing")?;
        if fingerprint != saved.document || !body.is_char_boundary(saved.offset) {
            return Ok(Err("body_changed"));
        }
        let source = saved.offset.saturating_sub(heading);
        let display = projection.as_ref().map_or(source, |view| view.to_display(source));
        (saved.offset, to_phone(&paragraphs, display)?)
    } else {
        let android_pos = phone.ok_or("Android position missing")?.dur_chapter_pos;
        let display = from_phone(&paragraphs, android_pos)?;
        (heading + projection.as_ref().map_or(display, |view| view.to_original(display)), android_pos)
    };
    Ok(Ok(Target { chapter: chapter.url.clone(), title: title.into_owned(), body, index, android_pos, offset }))
}
