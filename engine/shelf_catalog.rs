use super::{cache_book_index, catalog_cache_scope, json, local_books, read_shelf, save_shelf_file, state_lock,
            sync, sync_published_shelf_file, validate_toc, with_reading_context, BookBinding, ChapterItem, Deserialize,
            Error, KindleCacheScope, Path, PathBuf, ReaderCore, ReadingInfo, Serialize, Value};
use reader_core::util::hash::md5_hex;
use std::collections::BTreeSet;
use tokio::time::{timeout, Duration};

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const DIRECTORY: &str = "catalog-updates";
const LOCK: &str = "kindle-catalog-updates.lock";
const RECORD_LIMIT: usize = 2 * 1024 * 1024;

#[derive(Default, Deserialize, Serialize)]
struct Catalog {
    known: BTreeSet<String>,
    unread: BTreeSet<String>,
}

#[derive(Deserialize)]
struct Unread { unread: BTreeSet<String> }

fn path_for(directory: &Path, binding: &str) -> PathBuf {
    directory.join(format!("{binding}.json"))
}

fn chapter_ids(chapters: &[ChapterItem]) -> BTreeSet<String> {
    chapters.iter().map(|chapter| md5_hex(&chapter.url)).collect()
}

pub(super) fn decorate(state: &Path, rows: &mut [Value]) {
    let directory = state.join(DIRECTORY);
    if !directory.is_dir() { return; }
    for row in rows {
        let Some(binding) = row["bindingId"].as_str() else { continue; };
        if let Ok(Some(saved)) = sync::load::<Unread>(&path_for(&directory, binding), RECORD_LIMIT) {
            if !saved.unread.is_empty() { row["unreadChapters"] = json!(saved.unread.len()); }
        }
    }
}

pub(super) fn set_refresh(state: &Path, id: &str, binding: &str, skip: bool) -> Result<Value> {
    let _lock = state_lock(state, "kindle-shelf.lock")?;
    let mut books = read_shelf(state)?;
    let Some(book) = books.iter_mut().find(|book| book.id == id) else {
        return Ok(json!({"status":"changed"}));
    };
    if book.binding.id()? != binding { return Ok(json!({"status":"changed"})); }
    if book.binding.source == local_books::SOURCE { return Ok(json!({"status":"local"})); }
    let path = state.join("kindle-shelf.json");
    if book.skip_shelf_refresh != skip {
        book.skip_shelf_refresh = skip;
        save_shelf_file(&path, &books, None, true)?;
    } else {
        sync_published_shelf_file(&path)?;
    }
    Ok(json!({"status":"saved","skipShelfRefresh":skip}))
}

pub(super) async fn refresh(core: &ReaderCore, state: &Path, id: &str, binding: &str, batch: bool) -> Result<Value> {
    let Some(book) = read_shelf(state)?.into_iter().find(|book| book.id == id) else {
        return Ok(json!({"status":"changed"}));
    };
    let target = &book.binding;
    target.validate()?;
    if target.id()? != binding { return Ok(json!({"status":"changed"})); }
    if target.source == local_books::SOURCE { return Ok(json!({"status":"local"})); }
    if batch && book.skip_shelf_refresh { return Ok(json!({"status":"skipped"})); }
    let books = cache_book_index(state)?;
    let scope = catalog_cache_scope(&books, &target.source, &target.toc_url, Some(&target.book_url));
    let info = super::reading_info(&book.name, &book.author);
    let (_, summary) = refresh_chapters(core, state, target, scope, info).await?;
    Ok(summary)
}

pub(super) async fn refresh_chapters(core: &ReaderCore, state: &Path, target: &BookBinding,
                                    scope: KindleCacheScope<'_>, info: ReadingInfo) -> Result<(Vec<ChapterItem>, Value)> {
    // Serialize the two refresh paths for this book, without blocking reads
    // or an interactive refresh of a different book behind network I/O.
    let directory = state.join(DIRECTORY);
    std::fs::create_dir_all(&directory)?;
    let binding = target.id()?;
    let _refresh = state_lock(&directory, &format!("{binding}.lock"))?;
    let path = path_for(&directory, &binding);
    if !path.try_exists()? {
        // Save the old catalog first. If publishing the new marker fails after
        // the engine saved the catalog, a retry can still recover the comparison.
        let cached = core.kindle_cached_catalog(&target.source, &target.toc_url, scope).await.ok().flatten();
        if let Some(chapters) = cached.filter(|chapters| validate_toc(chapters).is_ok()) {
            let _lock = state_lock(state, LOCK)?;
            sync::save(&path, &Catalog { known: chapter_ids(&chapters), ..Catalog::default() })?;
        }
    }
    let chapters = timeout(Duration::from_secs(25), with_reading_context(scope.book_url, Some(&target.toc_url), None,
        info,
        core.kindle_legado_toc(&target.source, &target.toc_url, true, scope, validate_toc))).await??;
    let _lock = state_lock(state, LOCK)?;
    let mut snapshot = sync::load::<Catalog>(&path, RECORD_LIMIT)?.unwrap_or_default();
    let known = chapter_ids(&chapters);
    let baseline = snapshot.known.is_empty();
    snapshot.unread.retain(|id| known.contains(id));
    let added = if baseline { 0 } else { known.difference(&snapshot.known).count() };
    if added != 0 { snapshot.unread.extend(known.difference(&snapshot.known).cloned()); }
    if baseline || known != snapshot.known {
        snapshot.known = known;
        sync::save(&path, &snapshot)?;
    }
    let summary = json!({"status":"refreshed", "baseline":baseline, "added":added,
                         "unread":snapshot.unread.len(), "total":chapters.len()});
    Ok((chapters, summary))
}

pub(super) fn reader_rows(state: &Path, target: &BookBinding, chapters: Vec<ChapterItem>) -> Result<Value> {
    let path = path_for(&state.join(DIRECTORY), &target.id()?);
    let mut rows = serde_json::to_value(chapters)?;
    let Ok(Some(saved)) = sync::load::<Unread>(&path, RECORD_LIMIT) else { return Ok(rows); };
    if saved.unread.is_empty() { return Ok(rows); }
    preserve_catalog_hash(&mut rows)?;
    mark_updates(&mut rows, &saved);
    compact_rows(rows)
}

pub(super) fn preserve_catalog_hash(rows: &mut Value) -> Result<()> {
    let Some(items) = rows.as_array_mut() else { return Ok(()); };
    if items.is_empty() { return Ok(()); }
    // Native downloads and pagination use the exact, undecorated worker
    // response as their cache key. Reading a chapter must not reset either.
    let mut wire = br#"{"ok":true,"result":"#.to_vec();
    serde_json::to_writer(&mut wire, &items)?;
    wire.extend_from_slice(b"}\n");
    let hash = super::reviews::document_hash(std::str::from_utf8(&wire)?);
    drop(wire);
    items[0]["catalogHash"] = hash.into();
    Ok(())
}

fn mark_updates(rows: &mut Value, saved: &Unread) {
    for row in rows.as_array_mut().into_iter().flatten() {
        if row["url"].as_str().is_some_and(|url| saved.unread.contains(&md5_hex(url))) {
            row["newChapter"] = true.into();
        }
    }
}

// Preserve the real chapter indices, adjacent URLs and script context. A
// filtered TOC would make two non-contiguous updates look like neighbours.
pub(super) async fn download_rows(core: &ReaderCore, state: &Path, target: &BookBinding,
                                 scope: KindleCacheScope<'_>) -> Result<Value> {
    let path = path_for(&state.join(DIRECTORY), &target.id()?);
    let saved = sync::load::<Unread>(&path, RECORD_LIMIT)?.ok_or("missing catalog snapshot")?;
    let chapters = core.kindle_cached_catalog(&target.source, &target.toc_url, scope).await?
        .ok_or("missing cached catalog")?;
    validate_toc(&chapters)?;
    let mut rows = serde_json::to_value(&chapters)?;
    mark_updates(&mut rows, &saved);
    // Check the first batch here. The native queue sends later batches by URL.
    let mut check = super::OfflineCheck { source: &target.source, book: Some(&target.book_url),
        toc: &target.toc_url, candidates: chapters.iter().map(|c| c.url.as_str()), legacy: None };
    for row in rows.as_array_mut().into_iter().flatten().filter(|r| r["newChapter"] == true).take(super::OFFLINE_BATCH) {
        if let Some(url) = row["url"].as_str() {
            if matches!(check.check(core, state, url, false).await, super::OfflineBody::Ready { .. }) {
                row["offlineReady"] = true.into();
            }
        }
    }
    compact_rows(rows)
}

fn compact_rows(mut rows: Value) -> Result<Value> {
    if !super::fits_response(&rows)? {
        // The native reader never displays these three metadata fields.
        // Even when null they cost more per row than the update indicator.
        // Keep the original catalog, its hash and all script data intact.
        for fields in rows.as_array_mut().into_iter().flatten().filter_map(Value::as_object_mut) {
            fields.remove("group");
            fields.remove("price");
            fields.remove("currency");
        }
    }
    Ok(rows)
}

pub(super) fn mark_read(state: &Path, source: &str, book_url: &str, chapter: &str) -> Result<()> {
    let directory = state.join(DIRECTORY);
    if !directory.is_dir() { return Ok(()); }
    let binding = BookBinding { source: source.into(), book_url: book_url.into(), toc_url: String::new() }.id()?;
    let path = path_for(&directory, &binding);
    if !path.try_exists()? { return Ok(()); }
    let id = md5_hex(chapter);
    let Some(initial) = sync::load::<Unread>(&path, RECORD_LIMIT)? else { return Ok(()); };
    if !initial.unread.contains(&id) { return Ok(()); }
    let _lock = state_lock(state, LOCK)?;
    if let Some(mut snapshot) = sync::load::<Catalog>(&path, RECORD_LIMIT)? {
        if snapshot.unread.remove(&id) { sync::save(&path, &snapshot)?; }
    }
    Ok(())
}
