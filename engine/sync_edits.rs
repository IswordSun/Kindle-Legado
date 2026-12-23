// Explicit edits are separate from the original additive v1 snapshots. Old
// clients can still update progress and groups, but cannot undo a removal by
// sending their (possibly offline for months) copy of the catalog.
use super::{covers, fs, read_shelf, state_lock, sync::{self, dav_error, digest, hex_id},
            Deserialize, Error, Path, Serialize, MAX_RESPONSE};
use reader_core::service::sync_webdav::WebDavClient;
use reader_core::model::book_source::BookSource;
use std::collections::BTreeMap;
use tokio::time::{timeout, Duration};

type Result<T> = std::result::Result<T, Box<dyn Error>>;
pub(super) const BOOKS: &str = "shelf_edits_v1";
pub(super) const SOURCES: &str = "source_edits_v1";
pub(super) const COVERS: &str = "cover_edits_v1";

// A revision is local to one item. For concurrent edits based on the same
// revision, removal wins over restore, and equal revisions converge by value.
#[derive(Clone, Deserialize, Eq, Ord, PartialEq, PartialOrd, Serialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Edit<T> {
    revision: u64,
    pub value: T,
}
type Edits<T> = BTreeMap<String, Edit<T>>;

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Ledger<T> {
    account: String,
    entries: Edits<T>,
}

impl<T: Clone + Ord + Serialize + serde::de::DeserializeOwned> Ledger<T> {
    pub fn load(state: &Path, domain: &str, account: Option<&str>) -> Result<Self> {
        let mut local = sync::load::<Self>(&state.join(format!("kindle-{domain}.json")), MAX_RESPONSE)?
            .unwrap_or_else(|| Self { account: String::new(), entries: BTreeMap::new() });
        if let Some(account) = account {
            if !local.account.is_empty() && local.account != account { local.entries.clear(); }
            local.account = account.to_owned();
        }
        Ok(local)
    }

    pub fn save(&self, state: &Path, domain: &str) -> Result<()> {
        let path = state.join(format!("kindle-{domain}.json"));
        let bytes = serde_json::to_vec(self)?;
        if bytes.len() > MAX_RESPONSE { return Err("WebDAV edit ledger too large".into()); }
        if sync::load_bytes(&path, MAX_RESPONSE)?.as_ref() != Some(&bytes) {
            sync::save_bytes(&path, &bytes)?;
        }
        Ok(())
    }

    pub fn change(&mut self, key: String, value: T) -> Result<()> {
        let revision = self.entries.get(&key).map_or(0, |row| row.revision)
            .checked_add(1).ok_or("edit revision overflow")?;
        self.entries.insert(key, Edit { revision, value });
        Ok(())
    }

    pub fn merge(&mut self, incoming: &Edits<T>) {
        for (key, edit) in incoming {
            if self.entries.get(key).is_none_or(|current| current < edit) {
                self.entries.insert(key.clone(), edit.clone());
            }
        }
    }

    async fn exchange(&self, dav: &WebDavClient, domain: &str, key_size: usize,
                      validate: impl Fn(&T) -> bool,
                      before_write: impl AsyncFn(&str, &T) -> Result<()>) -> Result<Edits<T>> {
        timeout(Duration::from_secs(25), async {
            for _ in 0..4 {
                let (mut entries, tag) = match dav.get_versioned_domain(domain, MAX_RESPONSE).await
                    .map_err(|error| dav_error(error, "WebDAV edit read failed"))? {
                    Some((value, tag)) => (serde_json::from_value::<Edits<T>>(value)?, Some(tag)),
                    None => (BTreeMap::new(), None),
                };
                if entries.iter().any(|(key, row)| !hex_id(key, key_size) || row.revision == 0 ||
                    row.revision == u64::MAX || !validate(&row.value)) {
                    return Err("invalid WebDAV edit".into());
                }
                let mut changed = false;
                for (key, edit) in &self.entries {
                    if entries.get(key).is_none_or(|remote| remote < edit) {
                        before_write(key, &edit.value).await?;
                        entries.insert(key.clone(), edit.clone());
                        changed = true;
                    }
                }
                if !changed { return Ok(entries); }
                let bytes = serde_json::to_vec(&entries)?;
                if bytes.len() > MAX_RESPONSE { return Err("WebDAV edits too large".into()); }
                if dav.put_versioned_domain(domain, bytes, tag.as_ref()).await
                    .map_err(|error| dav_error(error, "WebDAV edit write failed"))? {
                    return Ok(entries);
                }
            }
            Err("WebDAV edits changed repeatedly".into())
        }).await?
    }
}

pub(super) type Membership = Ledger<bool>;
impl Membership {
    pub fn removed(&self, id: &str) -> bool {
        self.entries.get(id).is_some_and(|e| e.value)
    }

    pub fn restored(&self, id: &str) -> bool {
        self.entries.get(id).is_some_and(|e| !e.value)
    }

    pub async fn publish(&self, dav: &WebDavClient, domain: &str) -> Result<Edits<bool>> {
        self.exchange(dav, domain, if domain == BOOKS { 32 } else { 64 }, |_| true, async |_, _| Ok(())).await
    }
}

// Called only under the corresponding shelf/source lock after a successful
// user operation. Never infer deletion from a missing file or an empty list.
pub(super) fn membership(state: &Path, domain: &str, keys: Vec<String>, removed: bool) -> Result<()> {
    if keys.is_empty() { return Ok(()); }
    let mut ledger = Membership::load(state, domain, None)?;
    let mut changed = false;
    for id in keys {
        if ledger.removed(&id) == removed { continue; }
        ledger.change(id, removed)?;
        changed = true;
    }
    if changed { ledger.save(state, domain)?; }
    Ok(())
}

// ReaderCore caches the source list for the lifetime of a worker. A second
// process can edit that list while a WebDAV request is pending. Check a
// durable counter under kindle-sources.lock instead of scanning cached rules.
#[derive(Default, Deserialize, Serialize)]
pub(super) struct SourceChanges {
    pub generation: u64,
    // A renamed rule must still resolve existing shelf and cache references
    // after deletion and explicit re-import.
    pub retired: BTreeMap<String, String>,
}

impl SourceChanges {
    pub fn load(state: &Path) -> Result<Self> {
        Ok(sync::load(&state.join("kindle-source-changes.json"), MAX_RESPONSE)?.unwrap_or_default())
    }

    pub fn record(&mut self, state: &Path) -> Result<()> {
        self.generation = self.generation.checked_add(1).ok_or("source revision overflow")?;
        sync::save(&state.join("kindle-source-changes.json"), self)
    }
}

pub(super) async fn import_sources(core: &super::ReaderCore, state: &Path, items: Vec<super::Value>)
    -> Result<super::Value>
{
    merge_sources(core, state, items, |_, _| Ok(true)).await
}

pub(super) async fn merge_sources(core: &super::ReaderCore, state: &Path, mut items: Vec<super::Value>,
    allow: impl FnMut(&BookSource, Option<&BookSource>) -> serde_json::Result<bool>) -> Result<super::Value>
{
    let mut changes = SourceChanges::load(state)?;
    for item in &mut items {
        let Some(fields) = item.as_object_mut() else { continue };
        // File names in external JSON are untrusted. Only restore local keys,
        // validated by the core against the URL before any file is opened.
        fields.remove("kindleSourceFile");
        if let Some(url) = fields.get("bookSourceUrl").and_then(|v| v.as_str()) {
            if let Some(name) = changes.retired.get(&digest(url.as_bytes())) {
                fields.insert("kindleSourceFile".into(), name.clone().into());
            }
        }
    }
    let result = core.kindle_merge_sources(items, false, allow).await?;
    if result["added"] != 0 || result["updated"] != 0 {
        let files: std::collections::HashSet<_> = result["files"].as_array().into_iter()
            .flatten().filter_map(|file| file.as_str()).collect();
        let ledger = Membership::load(state, SOURCES, None)?;
        if ledger.entries.values().any(|entry| entry.value) {
            let restored = core.list_sources().await?.into_iter()
                .filter(|item| files.contains(item.file_name.as_str()))
                .map(|item| digest(item.url.as_bytes())).collect();
            membership(state, SOURCES, restored, false)?;
        }
        changes.retired.retain(|_, name| !files.contains(name.as_str()));
        changes.record(state)?;
    }
    Ok(result)
}

type Covers = Ledger<Option<String>>;
fn thumbnail_file(state: &Path, hash: &str) -> std::path::PathBuf {
    state.join("reader/cache/covers").join(format!("{}.png", &hash[..32]))
}

pub(super) fn cover_changed(state: &Path, binding: &str, bytes: Option<&[u8]>) -> Result<()> {
    let mut ledger = Covers::load(state, COVERS, None)?;
    let image = bytes.map(|bytes| stage_thumbnail(state, bytes)).transpose()?;
    ledger.change(binding.to_owned(), image)?;
    ledger.save(state, COVERS)
}

fn stage_thumbnail(state: &Path, bytes: &[u8]) -> Result<String> {
    let thumbnail = covers::thumbnail(bytes)?.ok_or("cannot create custom cover thumbnail")?;
    let image = digest(&thumbnail);
    sync::save_bytes(&thumbnail_file(state, &image), &thumbnail)?;
    Ok(image)
}

fn custom_path(state: &Path, id: &str) -> Result<std::path::PathBuf> {
    Ok(state.join("covers").join(covers::custom_name(id).ok_or("invalid book id")?))
}

fn cached_thumbnail(state: &Path, hash: &str) -> Result<Option<Vec<u8>>> {
    if !hex_id(hash, 64) { return Err("invalid custom cover digest".into()); }
    Ok(sync::load_bytes(&thumbnail_file(state, hash), covers::SHARED_COVER_LIMIT)?
        .filter(|bytes| digest(bytes) == hash && covers::valid_thumbnail(bytes)))
}

async fn fetch_thumbnail(state: &Path, dav: &WebDavClient, hash: &str) -> Result<Vec<u8>> {
    if let Some(bytes) = cached_thumbnail(state, hash)? { return Ok(bytes); }
    timeout(Duration::from_secs(6), sync::cache_cloud_cover(dav, &thumbnail_file(state, hash), hash)).await??;
    cached_thumbnail(state, hash)?.ok_or_else(|| "invalid custom cover".into())
}

pub(super) async fn sync_custom_covers(state: &Path, dav: &WebDavClient, account: &str) -> Result<(usize, bool)> {
    let _sync = state_lock(state, "kindle-webdav-custom-covers.lock")?;
    let (mut snapshot, books) = {
        let _lock = state_lock(state, "kindle-shelf.lock")?;
        let books = read_shelf(state)?.into_iter().map(|book| Ok((book.binding.id()?, book.id)))
            .collect::<Result<BTreeMap<_, _>>>()?;
        let ledger = Covers::load(state, COVERS, Some(account))?;
        ledger.save(state, COVERS)?;
        (ledger, books)
    };
    let directory = state.join("covers");
    // Bootstrap pre-upgrade custom covers. The old .img remains full size on
    // its authoring device, only the bounded grayscale rendition goes online.
    let before = snapshot.entries.clone();
    snapshot.entries.retain(|key, _| books.contains_key(key));
    for (key, id) in &books {
        if !snapshot.entries.contains_key(key) && covers::custom_cover(&directory, id).is_some() {
            let bytes = fs::read(custom_path(state, id)?)?;
            snapshot.change(key.clone(), Some(stage_thumbnail(state, &bytes)?))?;
        }
    }
    let remote = snapshot.exchange(dav, COVERS, 32,
        |image| image.as_ref().is_none_or(|hash| hex_id(hash, 64)),
        async |key, image| {
            if let Some(hash) = image {
                let bytes = match cached_thumbnail(state, hash)? {
                    Some(bytes) => bytes,
                    None => {
                        let raw = fs::read(custom_path(state, &books[key])?)?;
                        covers::thumbnail(&raw)?.filter(|bytes| digest(bytes) == *hash)
                            .ok_or("custom cover changed during upload")?
                    }
                };
                sync::publish_cover(dav, &bytes).await?;
            }
            Ok(())
        }).await?;
    let mut changed = 0;
    let mut failed = false;
    for (key, edit) in remote {
        let Some(id) = books.get(&key) else { continue };
        let exists = covers::custom_cover(&directory, id).is_some();
        let same = snapshot.entries.get(&key) == Some(&edit) && exists == edit.value.is_some();
        if same && before.get(&key) == Some(&edit) { continue; }
        let mut replacement = None;
        if !same {
            if let Some(hash) = &edit.value {
                match fetch_thumbnail(state, dav, hash).await {
                    Ok(bytes) => replacement = Some(bytes),
                    Err(error) => {
                        // Leave the old image and revision untouched so this book retries independently.
                        eprintln!("WebDAV custom cover: {error}");
                        failed = true;
                        continue;
                    }
                }
            }
        }
        let _lock = state_lock(state, "kindle-shelf.lock")?;
        let mut current = Covers::load(state, COVERS, Some(account))?;
        if current.entries.get(&key) != before.get(&key) ||
            !read_shelf(state)?.iter().any(|b| &b.id == id && b.binding.id().ok().as_ref() == Some(&key)) {
            continue;
        }
        if !same {
            let path = custom_path(state, id)?;
            if let Some(bytes) = replacement { sync::save_bytes(&path, &bytes)?; }
            else if exists { fs::remove_file(path)?; }
            changed += 1;
        }
        current.entries.insert(key, edit);
        current.save(state, COVERS)?;
    }
    Ok((changed, failed))
}
