use super::{android_annotations::SavedMark, bookmark_path, json, local_books,
    read_shelf, state_lock, sync, BookBinding, Deserialize, Error, File, Path, PathBuf,
    Serialize, Value, MAX_SOURCE_IMPORT_BYTES};
use reader_core::service::sync_webdav::WebDavClient;
use std::collections::{BTreeMap, BTreeSet};
use tokio::time::{timeout, Duration};

pub(super) const DOMAIN: &str = "annotations_v1";
pub(super) const FILE_LIMIT: usize = 4 * 1024 * 1024;
pub(super) const ITEM_LIMIT: usize = 2048;
type Result<T> = std::result::Result<T, Box<dyn Error>>;

#[derive(Clone, Deserialize, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub(super) struct MarkFile {
    pub(super) version: usize,
    pub(super) items: Vec<Value>,
    #[serde(default)]
    pub(super) android_imports: BTreeSet<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    webdav_observed: Option<Observed>,
}

impl Default for MarkFile {
    fn default() -> Self {
        Self { version: 1, items: Vec::new(), android_imports: BTreeSet::new(), webdav_observed: None }
    }
}

#[derive(Clone, Deserialize, PartialEq, Serialize)]
struct Observed {
    account: String,
    ids: BTreeSet<String>,
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Collection {
    version: u8,
    books: BTreeMap<String, BookMarks>,
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct BookMarks {
    binding: BookBinding,
    // A null value records the removal of this exact revision.
    marks: BTreeMap<String, Option<Value>>,
}

fn revision(mark: &Value, include_nonce: bool) -> Result<String> {
    let fields: BTreeMap<_, _> = mark.as_object().ok_or("invalid annotation")?.iter()
        .filter(|(key, _)| include_nonce || key.as_str() != "syncNonce").collect();
    Ok(sync::digest(&serde_json::to_vec(&fields)?))
}

fn validate_mark(mark: &Value, binding: &BookBinding) -> Result<()> {
    let saved = SavedMark::deserialize(mark)?;
    let local_chapter = || saved.chapter.strip_prefix(&binding.book_url).and_then(|tail| tail.strip_prefix('/'))
        .is_some_and(|index| index.parse::<usize>().is_ok());
    if !saved.valid_for_sync() || (binding.source == local_books::SOURCE && !local_chapter()) ||
        mark.get("syncNonce").is_some_and(|value| !value.as_str().is_some_and(|s| sync::hex_id(s, 32))) ||
        mark.get("uniqueQuote").is_some_and(|value| !value.is_boolean() ||
            !mark["before"].is_string() || !mark["after"].is_string()) ||
        mark.get("androidKey").is_some_and(|key| !key.is_string() ||
            !mark["androidNote"].as_str().is_some_and(|s| s.len() <= 256 && !s.contains('\0'))) {
        return Err("invalid annotation fields".into());
    }
    if mark.as_object().is_none_or(|fields| fields.values().any(|value| value.is_array() || value.is_object())) {
        return Err("unsupported annotation fields".into());
    }
    Ok(())
}

impl Collection {
    fn empty() -> Self { Self { version: 1, books: BTreeMap::new() } }

    fn validate(&self) -> Result<()> {
        if self.version != 1 { return Err("unsupported annotation collection".into()); }
        for (id, book) in &self.books {
            book.binding.validate()?;
            if &book.binding.id()? != id || book.marks.values().flatten().count() > ITEM_LIMIT {
                return Err("invalid annotation collection book".into());
            }
            for (id, value) in &book.marks {
                if !sync::hex_id(id, 64) { return Err("invalid annotation revision".into()); }
                if let Some(mark) = value {
                    validate_mark(mark, &book.binding)?;
                    if revision(mark, true)? != *id { return Err("invalid annotation revision digest".into()); }
                }
            }
        }
        Ok(())
    }
}

#[derive(Default)]
struct Snapshot {
    books: BTreeMap<String, Local>,
    skipped: usize,
}

struct Local {
    binding: BookBinding,
    path: PathBuf,
    file: MarkFile,
    ids: BTreeSet<String>,
    removed: BTreeSet<String>,
}

fn read(path: &Path) -> Result<MarkFile> {
    let file = sync::load::<MarkFile>(path, FILE_LIMIT)?.unwrap_or_default();
    if file.version != 1 || file.items.len() > ITEM_LIMIT ||
        file.webdav_observed.as_ref().is_some_and(|seen| !sync::hex_id(&seen.account, 64) ||
            seen.ids.iter().any(|id| !sync::hex_id(id, 64))) {
        return Err("invalid local annotation file".into());
    }
    Ok(file)
}

// Use original UTF-8 offsets, like the reader, independent of screen and font.
// A bookmark is not a highlight. Do not quote stale text from a different edition.
pub(super) fn nearby_quote(path: &Path, book: &BookBinding, chapter: &str,
                          locations: &[(&str, usize)]) -> Option<String> {
    let file = read(&path.with_extension("json.annotations.json")).ok()?;
    file.items.iter().filter_map(|item| {
        if item["chapter"] != chapter { return None; }
        let document = item["document"].as_str()?;
        let &(_, offset) = locations.iter().find(|(id, _)| *id == document)?;
        let start = item["start"].as_u64()? as usize;
        let end = item["end"].as_u64()? as usize;
        let distance = start.saturating_sub(offset).max(offset.saturating_sub(end));
        let text = item["quote"].as_str()?.trim();
        if start >= end || distance > 3072 || text.is_empty() || validate_mark(item, book).is_err() { return None; }
        Some((distance, start > offset, text))
    }).min_by_key(|&(distance, after, _)| (distance, after)).map(|(_, _, text)| text.to_owned())
}

fn save(path: &Path, file: &MarkFile) -> Result<()> {
    let bytes = serde_json::to_vec(file)?;
    if bytes.len() > FILE_LIMIT { return Err("annotations exceed file size limit".into()); }
    sync::save_bytes(path, &bytes)
}

fn reading_lease(state: &Path) -> Result<Option<File>> {
    sync::try_lease(state, "kindle-reading.lock")
}

// Opening a book is download-only. Never acknowledge a local deletion here:
// its revision has to stay observed until a later exchange can PUT the tombstone.
pub(super) async fn opening_marks(dav: &WebDavClient, binding: &str, book: &BookBinding)
    -> Result<Option<BTreeMap<String, Option<Value>>>>
{
    let Some(mut remote) = sync::opening_domain::<Collection>(dav, DOMAIN).await? else { return Ok(None); };
    remote.books.retain(|id, _| id == binding);
    remote.validate()?;
    Ok(remote.books.remove(binding).filter(|row| row.binding.same_book(book)).map(|row| row.marks))
}

pub(super) fn receive_opening_marks(path: &Path, book: &BookBinding, account: &str,
                                    mut incoming: BTreeMap<String, Option<Value>>) -> Result<bool> {
    let mut file = read(path)?;
    let mut observed = file.webdav_observed.take().filter(|seen| seen.account == account)
        .unwrap_or_else(|| Observed { account: account.into(), ids: BTreeSet::new() });
    let mut items = Vec::new();
    let mut changed = false;
    for mark in file.items {
        validate_mark(&mark, book)?;
        let id = revision(&mark, true)?;
        if incoming.get(&id) == Some(&None) {
            changed = true;
        } else {
            // A locally created or edited mark may not have been sent yet.
            if incoming.remove(&id).is_some() { changed |= observed.ids.insert(id); }
            items.push(mark);
        }
    }
    for (id, mark) in incoming {
        if let Some(mark) = mark {
            if !observed.ids.insert(id) { continue; }
            if let Some(key) = mark["androidKey"].as_str() { file.android_imports.insert(key.into()); }
            items.push(mark);
            changed = true;
        } else {
            observed.ids.remove(&id);
        }
    }
    if changed {
        if items.len() > ITEM_LIMIT { return Err("too many merged annotations".into()); }
        file.items = items;
        file.webdav_observed = Some(observed);
        save(path, &file)?;
    }
    Ok(changed)
}

fn capture(state: &Path, progress: &Path, account: &str) -> Result<Option<Snapshot>> {
    let _shelf = state_lock(state, "kindle-shelf.lock")?;
    let Some(_reader) = reading_lease(state)? else { return Ok(None); };
    let mut snapshot = Snapshot::default();
    for book in read_shelf(state)? {
        book.binding.validate()?;
        let id = book.binding.id()?;
        let path = bookmark_path(progress, &book.id, &id)?.with_extension("json.annotations.json");
        if book.cloud_only && !path.is_file() && !sync::installed(state, &book.binding)? { continue; }
        let Ok(mut file) = read(&path) else { snapshot.skipped += 1; continue; };
        let mut ids = BTreeSet::new();
        if file.items.iter().try_for_each(|mark| -> Result<()> {
            validate_mark(mark, &book.binding)?;
            ids.insert(revision(mark, true)?);
            Ok(())
        }).is_err() { snapshot.skipped += 1; continue; }
        let previous = file.webdav_observed.clone().filter(|seen| seen.account == account);
        let mut observed = previous.unwrap_or_else(|| Observed { account: account.into(), ids: BTreeSet::new() });
        let removed = observed.ids.difference(&ids).cloned().collect();
        observed.ids.extend(ids.iter().cloned());
        if !observed.ids.is_empty() && file.webdav_observed.as_ref() != Some(&observed) {
            // Record outgoing revisions before PUT. A lost reply cannot undo a subsequent local deletion.
            file.webdav_observed = Some(observed);
            if save(&path, &file).is_err() { snapshot.skipped += 1; continue; }
        }
        snapshot.books.insert(id, Local { binding: book.binding, path, file, ids, removed });
    }
    Ok(Some(snapshot))
}

fn merge(remote: &mut Collection, snapshot: &Snapshot) -> Result<bool> {
    let mut changed = false;
    for (id, local) in &snapshot.books {
        if local.ids.is_empty() && local.removed.is_empty() { continue; }
        let record = remote.books.entry(id.clone()).or_insert_with(|| BookMarks {
            binding: local.binding.clone(), marks: BTreeMap::new(),
        });
        for revision in &local.removed {
            changed |= record.marks.insert(revision.clone(), None) != Some(None);
        }
        for mark in &local.file.items {
            if let std::collections::btree_map::Entry::Vacant(entry) = record.marks.entry(revision(mark, true)?) {
                entry.insert(Some(mark.clone()));
                changed = true;
            }
        }
        let mut identical = BTreeSet::new();
        for value in record.marks.values_mut() {
            if let Some(mark) = value {
                if !identical.insert(revision(mark, false)?) {
                    *value = None;
                    changed = true;
                }
            }
        }
    }
    Ok(changed)
}

fn apply(state: &Path, snapshot: Snapshot, remote: Collection, account: &str) -> Result<Value> {
    let _shelf = state_lock(state, "kindle-shelf.lock")?;
    let Some(_reader) = reading_lease(state)? else { return Ok(json!({"status":"deferred"})); };
    let mut received = 0;
    let mut removed = 0;
    let mut skipped = snapshot.skipped;
    for current in read_shelf(state)? {
        let id = current.binding.id()?;
        let Some((local, remote)) = snapshot.books.get(&id).zip(remote.books.get(&id)) else { continue; };
        if local.binding != current.binding || read(&local.path).ok().as_ref() != Some(&local.file) {
            skipped += 1;
            continue;
        }
        let live: BTreeSet<_> = remote.marks.iter().filter_map(|(id, value)| value.as_ref().map(|_| id.clone())).collect();
        let mut file = local.file.clone();
        file.items.clear();
        let mut seen = BTreeSet::new();
        for mark in &local.file.items {
            let id = revision(mark, true)?;
            if live.contains(&id) && seen.insert(id) { file.items.push(mark.clone()); }
        }
        for id in live.difference(&seen) {
            let mark = remote.marks[id].as_ref().expect("live revision");
            if let Some(key) = mark["androidKey"].as_str() { file.android_imports.insert(key.into()); }
            file.items.push(mark.clone());
        }
        file.webdav_observed = Some(Observed { account: account.into(), ids: live.clone() });
        if file != local.file && save(&local.path, &file).is_err() { skipped += 1; continue; }
        received += live.difference(&local.ids).count();
        removed += local.ids.difference(&live).count();
    }
    Ok(json!({"status": if skipped == 0 { "synced" } else { "partial" },
              "received": received, "removed": removed, "skipped": skipped}))
}

pub(super) async fn exchange(state: &Path, progress: &Path, dav: &WebDavClient, account: &str,
                             checkpoint: bool) -> Result<Option<Value>> {
    let _sync = state_lock(state, "kindle-webdav-annotations.lock")?;
    let Some(snapshot) = capture(state, progress, account)? else { return Ok(Some(json!({"status":"deferred"}))); };
    let remote = timeout(Duration::from_secs(25), async {
        for _ in 0..4 {
            let (mut remote, tag) = match dav.get_versioned_domain(DOMAIN, MAX_SOURCE_IMPORT_BYTES).await
                .map_err(|error| sync::dav_error(error, "WebDAV annotations read failed"))? {
                Some((value, tag)) => (serde_json::from_value::<Collection>(value)?, Some(tag)),
                None => (Collection::empty(), None),
            };
            remote.validate()?;
            if !merge(&mut remote, &snapshot)? { return Ok(remote); }
            remote.validate()?;
            let bytes = serde_json::to_vec(&remote)?;
            if bytes.len() > MAX_SOURCE_IMPORT_BYTES { return Err("WebDAV annotation collection exceeds size limit".into()); }
            if dav.put_versioned_domain(DOMAIN, bytes, tag.as_ref()).await
                .map_err(|error| sync::dav_error(error, "WebDAV annotations write failed"))? { return Ok(remote); }
        }
        Err::<Collection, Box<dyn Error>>("WebDAV annotations changed repeatedly".into())
    }).await??;
    if checkpoint {
        return Ok(Some(json!({"status":if snapshot.skipped == 0 { "synced" } else { "partial" }})));
    }
    if remote.books.is_empty() && snapshot.skipped == 0 { return Ok(None); }
    Ok(Some(apply(state, snapshot, remote, account)?))
}
