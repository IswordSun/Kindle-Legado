use super::{android_epub, android_sync, bookmark_path, chapter_cache_scope, json, local_books,
    requested_catalog_scope, sync, sync_annotations::{MarkFile, FILE_LIMIT, ITEM_LIMIT},
    ChapterItem, Deserialize, Error, Path, ReaderCore, Serialize, ShelfBook, Value, MAX_SOURCE_IMPORT_BYTES};
use std::collections::{BTreeMap, BTreeSet};
use std::ops::Range;
use std::time::{SystemTime, UNIX_EPOCH};

type Result<T> = std::result::Result<T, Box<dyn Error>>;

#[derive(Clone, Copy, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
pub(super) enum Kind { Bookmark, Highlight }

#[derive(Deserialize, Serialize)]
struct Pending { kind: Kind, record: Value }

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct PhoneMark {
    time: i64,
    book_name: String,
    #[serde(default)]
    book_author: String,
    #[serde(default)]
    book_url: String,
    #[serde(default)]
    chapter_url: String,
    chapter_index: usize,
    chapter_name: String,
    #[serde(default)]
    book_text: String,
    #[serde(default)]
    note: String,
    #[serde(default)]
    content: String,
}

#[derive(Default, Serialize)]
pub(super) struct Counts { pub(super) imported: usize, pub(super) matched: usize, pub(super) pending: usize }

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
pub(super) struct SavedMark {
    pub(super) chapter: String,
    document: String,
    start: usize,
    end: usize,
    quote: String,
    note: String,
    #[serde(default)]
    before: String,
    #[serde(default)]
    after: String,
    unique_quote: Option<bool>,
    android_key: Option<String>,
}

impl SavedMark {
    fn bookmark(&self) -> bool { self.start == self.end }

    pub(super) fn valid_for_sync(&self) -> bool {
        let fits = |text: &str, limit: usize| text.len() <= limit && !text.contains('\0');
        !self.chapter.is_empty() && fits(&self.chapter, 4095) && sync::hex_id(&self.document, 16) &&
            self.start <= self.end && self.end <= 2 * 1024 * 1024 && fits(&self.quote, 2048) &&
            (self.bookmark() || self.end - self.start == self.quote.len()) && fits(&self.note, 256) &&
            fits(&self.before, 48) && fits(&self.after, 48) &&
            self.android_key.as_deref().is_none_or(|key| fits(key, 23))
    }

    pub(super) fn resolve(&self, text: &str) -> Option<Range<usize>> {
        if self.quote.is_empty() || self.start > self.end ||
            (!self.bookmark() && self.end - self.start != self.quote.len()) { return None; }
        let range = |start: usize| start..start + self.quote.len();
        if self.document == android_sync::document(text) &&
            self.start.checked_add(self.quote.len()).is_some_and(|end| text.get(self.start..end) == Some(self.quote.as_str())) {
            return Some(range(self.start));
        }
        let locate = |needle: &str| {
            let at = text.find(needle)?;
            (!text[at + needle.chars().next()?.len_utf8()..].contains(needle)).then_some(at)
        };
        if !self.before.is_empty() || !self.after.is_empty() {
            if let Some(found) = locate(&format!("{}{}{}", self.before, self.quote, self.after)) {
                return Some(range(found + self.before.len()));
            }
            let left = (self.before.len() >= 8).then(|| locate(&format!("{}{}", self.before, self.quote)))
                .flatten().map(|at| at + self.before.len());
            let right = (self.after.len() >= 8).then(|| locate(&format!("{}{}", self.quote, self.after))).flatten();
            if left.is_some() && right.is_some() && left != right { return None; }
            if let Some(found) = left.or(right) { return Some(range(found)); }
        }
        if self.unique_quote != Some(false) { return locate(&self.quote).map(range); }
        None
    }
}

pub(super) struct PhoneAnchor {
    pub(super) title: String,
    pub(super) index: usize,
    pub(super) chapter: String,
    pub(super) start: usize,
    pub(super) end: usize,
    pub(super) title_units: usize,
    pub(super) quote: String,
}

fn unique<T>(mut items: impl Iterator<Item = T>) -> Option<T> {
    let first = items.next()?;
    items.next().is_none().then_some(first)
}

fn is_local(book: &ShelfBook) -> bool { book.binding.source == local_books::SOURCE }

fn owner<'a>(shelf: &'a [ShelfBook], origins: &BTreeMap<&str, &str>,
             books: &[super::shelf_exchange::Book], mark: &PhoneMark) -> Option<&'a ShelfBook> {
    let names = |book: &&ShelfBook| book.name == mark.book_name && book.author == mark.book_author;
    let same_name = || shelf.iter().filter(names);
    let mut backup = books.iter().filter(|book| book.name == mark.book_name && book.author == mark.book_author &&
        (mark.book_url.is_empty() || mark.book_url == book.book_url));
    if let Some(book) = backup.next() {
        if backup.next().is_some() { return None; }
        if book.origin == "loc_book" { return unique(same_name().filter(|book| is_local(book))); }
        if !book.origin.is_empty() && !book.book_url.is_empty() {
            return unique(same_name().filter(|row| !is_local(row) && row.binding.book_url == book.book_url &&
                origins.get(row.binding.source.as_str()).copied() == Some(book.origin.as_str())));
        }
    }
    if mark.book_url.is_empty() { return unique(same_name()); }
    if mark.book_url.starts_with(['/', '\\']) || mark.book_url.starts_with("file:") ||
        mark.book_url.starts_with("content:") {
        return unique(same_name().filter(|book| is_local(book)));
    }
    unique(same_name().filter(|book| !is_local(book) && book.binding.book_url == mark.book_url))
}

async fn catalog(core: &ReaderCore, state: &Path, book: &ShelfBook) -> Result<Vec<ChapterItem>> {
    let binding = &book.binding;
    if is_local(book) { return Ok(serde_json::from_value(local_books::toc(state, &binding.toc_url)?)?); }
    let scope = requested_catalog_scope(state, &binding.source, &binding.toc_url, Some(&binding.book_url));
    Ok(core.kindle_cached_catalog(&binding.source, &binding.toc_url, scope).await?.unwrap_or_default())
}

async fn chapter_body(core: &ReaderCore, state: &Path, book: &ShelfBook, chapter: &str) -> Result<Option<String>> {
    let binding = &book.binding;
    if is_local(book) {
        let value = local_books::content(state, chapter)?;
        return Ok(value["body"].as_str().map(str::to_owned));
    }
    let scope = chapter_cache_scope(core, state, &binding.source, Some(&binding.book_url),
                                    Some(&binding.toc_url), chapter).await;
    Ok(core.kindle_cached_chapter(&binding.source, chapter, scope).await.map(|chapter| chapter.body))
}

async fn plain_anchor(core: &ReaderCore, state: &Path, book: &ShelfBook,
                      chapters: &[ChapterItem], mark: &PhoneMark, phrase: &str) -> Result<Option<(String, String, Range<usize>)>> {
    let title = |chapter: &&ChapterItem| chapter.name.trim() == mark.chapter_name.trim();
    let chapter = if !is_local(book) && !mark.chapter_url.is_empty() {
        unique(chapters.iter().filter(|chapter| chapter.url == mark.chapter_url))
    } else {
        unique(chapters.iter().filter(title))
    };
    let Some(chapter) = chapter else { return Ok(None); };
    let Some(body) = chapter_body(core, state, book, &chapter.url).await? else { return Ok(None); };
    Ok(android_epub::annotation_range(&body, phrase)?.map(|range| (chapter.url.clone(), body, range)))
}

fn item(kind: Kind, mark: &PhoneMark, chapter: String, body: &str, range: Range<usize>) -> Option<Value> {
    let bookmark = matches!(kind, Kind::Bookmark);
    let note = if bookmark { &mark.content } else { &mark.note };
    let mut last = range.end;
    if bookmark && last - range.start > 96 {
        last = range.start + 96;
        while !body.is_char_boundary(last) { last -= 1; }
    }
    if chapter.len() >= 4096 || body.len() > 2 * 1024 * 1024 || last - range.start > 2048 ||
        note.len() > 256 || note.contains('\0') { return None; }
    let quote = &body[range.start..last];
    let mut before = range.start.saturating_sub(48);
    while !body.is_char_boundary(before) { before += 1; }
    let mut after = body.len().min(last + 48);
    while !body.is_char_boundary(after) { after -= 1; }
    let key = format!("{}:{}", if bookmark { 'b' } else { 'h' }, mark.time);
    let unique = body.find(quote).is_some_and(|start| start == range.start &&
        !body[start + quote.chars().next().unwrap().len_utf8()..].contains(quote));
    Some(json!({"chapter":chapter, "document":android_sync::document(body), "start":range.start,
        "end":if bookmark {range.start} else {last}, "quote":quote, "note":note,
        "before":&body[before..range.start], "after":&body[last..after], "uniqueQuote":unique,
        "androidKey":key, "androidNote":note}))
}

enum Merge { Imported, Matched, Pending }

fn merge(file: &mut MarkFile, incoming: Value) -> Merge {
    let key = incoming["androidKey"].as_str().expect("generated key");
    let same_anchor = |saved: &Value| ["chapter", "start", "end", "quote"].iter().all(|field| saved[field] == incoming[field]);
    if file.android_imports.contains(key) {
        let mut matching = file.items.iter_mut().filter(|row| row["androidKey"] == key);
        let Some(saved) = matching.next() else { return Merge::Matched; };
        if matching.next().is_some() { return Merge::Pending; }
        if !same_anchor(saved) { return Merge::Pending; }
        if saved["androidNote"] == incoming["note"] { return Merge::Matched; }
        if saved["androidNote"] != saved["note"] && saved["note"] != incoming["note"] { return Merge::Pending; }
        saved["note"] = incoming["note"].clone();
        saved["androidNote"] = incoming["note"].clone();
        saved["syncNonce"] = json!(uuid::Uuid::new_v4().simple().to_string());
        return Merge::Imported;
    }
    if let Some(saved) = file.items.iter_mut().find(|row| same_anchor(row)) {
        if saved["note"] != incoming["note"] { return Merge::Pending; }
        file.android_imports.insert(key.into());
        if saved.get("androidKey").is_none() {
            saved["androidKey"] = incoming["androidKey"].clone();
            saved["androidNote"] = incoming["note"].clone();
        }
        return Merge::Matched;
    }
    if file.items.len() >= ITEM_LIMIT { return Merge::Pending; }
    file.android_imports.insert(key.into());
    file.items.push(incoming);
    Merge::Imported
}

fn pending_key(kind: Kind, record: &Value) -> String {
    use sha2::{Digest, Sha256};
    let identity = if record["time"].as_i64().is_some() {
        json!([kind, record["time"], record["bookName"], record["bookAuthor"], record["bookUrl"]])
    } else { json!([kind, record]) };
    hex::encode(Sha256::digest(identity.to_string()))
}

#[allow(clippy::too_many_arguments)]
pub(super) async fn import(core: &ReaderCore, state: &Path, progress: &Path, inbox: &Path,
    shelf: &[ShelfBook], origins: &BTreeMap<&str, &str>, books: &[super::shelf_exchange::Book],
    bookmarks: Vec<Value>, highlights: Vec<Value>) -> Result<Counts> {
    let path = inbox.join("legado-annotations-pending.json");
    let mut pending = sync::load::<BTreeMap<String, Pending>>(&path, 2 * MAX_SOURCE_IMPORT_BYTES)?.unwrap_or_default();
    let mut groups = BTreeMap::<&str, (&ShelfBook, Vec<_>)>::new();
    let records = bookmarks.into_iter().map(|record| (Kind::Bookmark, record))
        .chain(highlights.into_iter().map(|record| (Kind::Highlight, record)));
    for (kind, record) in records {
        let key = pending_key(kind, &record);
        let parsed = PhoneMark::deserialize(&record).ok().filter(|mark| mark.time > 0);
        if let Some((book, mark)) = parsed.and_then(|mark| owner(shelf, origins, books, &mark).map(|book| (book, mark))) {
            groups.entry(&book.id).or_insert_with(|| (book, Vec::new())).1.push((key, kind, record, mark));
        } else { pending.insert(key, Pending { kind, record }); }
    }
    let mut counts = Counts::default();
    for (_, (book, records)) in groups {
        let mark_path = bookmark_path(progress, &book.id, &book.binding.id()?)?.with_extension("json.annotations.json");
        let stored = sync::load::<MarkFile>(&mark_path, FILE_LIMIT);
        let mut file = match stored {
            Ok(Some(file)) if file.version == 1 && file.items.len() <= ITEM_LIMIT => file,
            Ok(None) => MarkFile::default(),
            _ => {
                pending.extend(records.into_iter().map(|(key, kind, record, _)| (key, Pending { kind, record })));
                continue;
            }
        };
        let old = serde_json::to_vec(&file)?;
        let epub = is_local(book).then(|| android_epub::Book::open(state, &book.binding.book_url)).transpose();
        let chapters = match &epub { Ok(Some(Some(_))) => Vec::new(), _ => catalog(core, state, book).await.unwrap_or_default() };
        let mut resolved = Vec::new();
        for (key, kind, record, mark) in records {
            let phrase = android_epub::annotation_phrase(&mark.book_text, &mark.chapter_name, matches!(kind, Kind::Bookmark));
            if !phrase.chars().any(char::is_alphanumeric) {
                pending.insert(key, Pending { kind, record });
                continue;
            }
            let anchor = match &epub {
                Ok(Some(Some(epub))) => epub.annotation(&book.binding.book_url, mark.chapter_index, &mark.chapter_name, &phrase),
                Ok(_) => plain_anchor(core, state, book, &chapters, &mark, &phrase).await,
                Err(_) => Ok(None),
            };
            let action = anchor.ok().flatten().and_then(|(chapter, body, range)| item(kind, &mark, chapter, &body, range))
                .map_or(Merge::Pending, |item| merge(&mut file, item));
            match action {
                Merge::Pending => { pending.insert(key, Pending { kind, record }); }
                _ => resolved.push((key, kind, record, action)),
            }
        }
        let bytes = serde_json::to_vec(&file)?;
        if bytes.len() > FILE_LIMIT {
            pending.extend(resolved.into_iter().map(|(key, kind, record, _)| (key, Pending { kind, record })));
            continue;
        }
        if bytes != old { sync::save_bytes(&mark_path, &bytes)?; }
        for (key, _, _, action) in resolved {
            pending.remove(&key);
            match action { Merge::Imported => counts.imported += 1, _ => counts.matched += 1 }
        }
    }
    if !pending.is_empty() || path.is_file() {
        let bytes = serde_json::to_vec(&pending)?;
        if bytes.len() > 2 * MAX_SOURCE_IMPORT_BYTES { return Err("pending Android annotations are too large".into()); }
        sync::save_bytes(&path, &bytes)?;
    }
    counts.pending = pending.len();
    Ok(counts)
}

fn load_mark_file(path: &Path) -> Result<Option<MarkFile>> {
    let data = sync::load::<MarkFile>(path, FILE_LIMIT)?;
    if data.as_ref().is_some_and(|file| file.version != 1 || file.items.len() > ITEM_LIMIT) {
        return Err("unsupported Kindle annotation file".into());
    }
    Ok(data)
}

async fn plain_export(core: &ReaderCore, state: &Path, book: &ShelfBook, chapters: &[ChapterItem],
                      mark: &SavedMark, options: &android_sync::Options) -> Result<PhoneAnchor> {
    let (index, chapter) = unique(chapters.iter().enumerate().filter(|(_, item)| item.url == mark.chapter))
        .ok_or("Kindle annotation chapter is missing or ambiguous")?;
    let body = chapter_body(core, state, book, &chapter.url).await?.ok_or("chapter has no cached text")?;
    let range = mark.resolve(&body).ok_or("annotation quote could not be located")?;
    let anchored = body[range.clone()].trim();
    if anchored.is_empty() { return Err("annotation has no text".into()); }
    let trim = body[range.clone()].len() - body[range.clone()].trim_start().len();
    let at = range.start + trim;
    let title = chapter.name.trim();
    let paragraphs = android_sync::layout(&body, title, &book.name, options)?;
    let start = android_sync::to_phone(&paragraphs, at)?;
    let end = if mark.bookmark() { start } else { android_sync::to_phone(&paragraphs, at + anchored.len())? };
    if end == start && !mark.bookmark() { return Err("annotation falls outside Android text".into()); }
    Ok(PhoneAnchor { title: title.into(), index, chapter: if is_local(book) { String::new() } else { chapter.url.clone() },
        start, end, title_units: options.display_title_units(title), quote: anchored.into() })
}

fn out_mark(book: &ShelfBook, mark: &SavedMark, target: PhoneAnchor, time: i64) -> Value {
    let mut row = json!({"time":time,"bookName":book.name,"bookAuthor":book.author,
        "chapterIndex":target.index,"chapterName":target.title,"chapterPos":target.start,"bookText":target.quote});
    if mark.bookmark() {
        row["content"] = json!(mark.note);
    } else {
        row["bookUrl"] = json!(if is_local(book) { "" } else { &book.binding.book_url });
        row["chapterUrl"] = json!(target.chapter);
        row["layoutTitleLength"] = json!(target.title_units);
        row["chapterPosEnd"] = json!(target.end);
        row["note"] = json!(mark.note);
        row["style"] = json!(r#"{"underline":{"kind":"SOLID","color":-16777216,"width":1.0,"distance":0.0}}"#);
    }
    row
}

pub(super) async fn export(core: &ReaderCore, state: &Path, progress: &Path, inbox: &Path,
                          shelf: &[ShelfBook]) -> Result<Value> {
    use std::io::Cursor;
    let options = sync::load::<sync::Connection>(&inbox.join("webdav.json"), 16 * 1024)?
        .and_then(|connection| connection.android_progress).unwrap_or_default();
    let mut by_name = BTreeMap::new();
    let mut by_url = BTreeMap::new();
    let mut paths = Vec::new();
    for book in shelf {
        *by_name.entry((&book.name, &book.author)).or_insert(0usize) += 1;
        *by_url.entry(&book.binding.book_url).or_insert(0usize) += 1;
        let path = bookmark_path(progress, &book.id, &book.binding.id()?)?.with_extension("json.annotations.json");
        if path.try_exists()? { paths.push((book, path)); }
    }
    let mut reserved = BTreeSet::new();
    let mut id_counts = BTreeMap::new();
    for (_, path) in &paths {
        let Ok(Some(file)) = load_mark_file(path) else { continue; };
        reserved.extend(file.android_imports.into_iter());
        for mark in file.items {
            if let Some(key) = mark["androidKey"].as_str() {
                reserved.insert(key.to_owned());
                *id_counts.entry(key.to_owned()).or_insert(0usize) += 1;
            }
        }
    }
    let mut time = i64::try_from(SystemTime::now().duration_since(UNIX_EPOCH)?.as_millis())?;
    let (mut bookmarks, mut highlights, mut pending) = (Vec::new(), Vec::new(), Vec::new());
    for (book, path) in paths {
        let mut file = match load_mark_file(&path) {
            Ok(Some(file)) => file,
            Ok(None) => continue,
            Err(_) => { pending.push(json!({"book":book.name,"author":book.author,"reason":"unreadable"})); continue; }
        };
        if file.items.is_empty() { continue; }
        let can_share = by_name[&(&book.name, &book.author)] == 1 && by_url[&book.binding.book_url] == 1;
        let epub_book = if can_share && is_local(book) { android_epub::Book::open(state, &book.binding.book_url).ok().flatten() }
                        else { None };
        let chapters = if can_share && epub_book.is_none() { catalog(core, state, book).await.unwrap_or_default() }
                       else { Vec::new() };
        let mut changed = false;
        for row in &mut file.items {
            let result: Result<Value> = async {
                if !can_share { return Err("identity conflict".into()); }
                let mark = SavedMark::deserialize(&*row)?;
                let key_kind = if mark.bookmark() { "b:" } else { "h:" };
                let saved_time = if let Some(key) = &mark.android_key {
                    if id_counts.get(key) != Some(&1) { return Err("annotation identifier conflict".into()); }
                    Some(key.strip_prefix(key_kind).and_then(|raw| raw.parse::<i64>().ok()).filter(|time| *time > 0)
                         .ok_or("invalid annotation identifier")?)
                } else { None };
                let target = if let Some(epub) = &epub_book {
                    epub.export_annotation(&book.binding.book_url, &mark, &options)?
                } else { plain_export(core, state, book, &chapters, &mark, &options).await? };
                let id = match saved_time {
                    Some(id) => id,
                    None => loop {
                        let id = time;
                        time = time.checked_add(1).ok_or("annotation identifier overflow")?;
                        let key = format!("{key_kind}{id}");
                        if reserved.insert(key.clone()) {
                            row["androidKey"] = json!(&key);
                            row["androidNote"] = json!(&mark.note);
                            file.android_imports.insert(key);
                            changed = true;
                            break id;
                        }
                    },
                };
                Ok(out_mark(book, &mark, target, id))
            }.await;
            match result {
                Ok(mark) if mark.get("chapterPosEnd").is_none() => bookmarks.push(mark),
                Ok(mark) => highlights.push(mark),
                Err(reason) => pending.push(json!({"book":book.name,"author":book.author,"reason":reason.to_string(),"annotation":row})),
            }
        }
        if changed {
            let bytes = serde_json::to_vec(&file)?;
            if bytes.len() > FILE_LIMIT { return Err("exported annotation identities exceed the Kindle file limit".into()); }
            sync::save_bytes(&path, &bytes)?;
        }
    }
    let mut zip = zip::ZipWriter::new(Cursor::new(Vec::new()));
    for (name, rows) in [("bookmark.json", &bookmarks), ("highlight.json", &highlights)] {
        let bytes = serde_json::to_vec(rows)?;
        if bytes.len() > MAX_SOURCE_IMPORT_BYTES { return Err("exported Android annotations exceed the backup limit".into()); }
        super::epub::write_member(&mut zip, name, &bytes)?;
    }
    let review = inbox.join("kindle-legado-annotations-pending.json");
    if !pending.is_empty() || review.is_file() { sync::save(&review, &pending)?; }
    sync::save_bytes(&inbox.join("kindle-legado-annotations.zip"), &zip.finish()?.into_inner())?;
    Ok(json!({"status":"annotations_exported","bookmarks":bookmarks.len(),"highlights":highlights.len(),"unmapped":pending.len()}))
}
