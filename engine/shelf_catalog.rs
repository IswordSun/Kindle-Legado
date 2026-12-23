use super::{cache_book_index, catalog_cache_scope, json, local_books, read_shelf, save_shelf_file, state_lock,
            sync, sync_published_shelf_file, validate_toc, with_reading_context, BookBinding, ChapterItem, Deserialize,
            Error, Path, PathBuf, ReaderCore, Serialize, Value};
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
    // Only one refresh may compare and publish a snapshot at a time. Reads can
    // still acknowledge chapters while the network request is in flight.
    let _refresh = state_lock(state, "kindle-catalog-refresh.lock")?;
    let Some(book) = read_shelf(state)?.into_iter().find(|book| book.id == id) else {
        return Ok(json!({"status":"changed"}));
    };
    let target = &book.binding;
    target.validate()?;
    if target.id()? != binding { return Ok(json!({"status":"changed"})); }
    if target.source == local_books::SOURCE { return Ok(json!({"status":"local"})); }
    if batch && book.skip_shelf_refresh { return Ok(json!({"status":"skipped"})); }
    let books = cache_book_index(state)?;
    let path = path_for(&state.join(DIRECTORY), binding);
    let scope = catalog_cache_scope(&books, &target.source, &target.toc_url, Some(&target.book_url));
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
        super::reading_info(&book.name, &book.author),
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
    Ok(json!({"status":"refreshed", "baseline":baseline, "added":added,
              "unread":snapshot.unread.len(), "total":chapters.len()}))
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
