use super::{android_annotations, android_history, epub, fs, json, json_source_name, local_books, open_state_lock, read_shelf, read_shelf_file, save_shelf_file,
            search_hits, shelf_groups::Organization, state_lock, sync, BookBinding, Deserialize,
            Error, File, Path, Read, ReaderCore, Serialize, ShelfBook, Value, MAX_SOURCE_IMPORT_BYTES};
use reader_core::model::book_source::{book_source_from_value, BookSource};
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::io::{BufReader, Cursor};
use tokio::time::{timeout, Duration};

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const MAX_ARCHIVE: u64 = 64 * 1024 * 1024;
const MAX_BOOKS: usize = 16384;

#[derive(Clone, Copy, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
pub(super) enum FileKind { List, Backup }

#[derive(Deserialize)]
#[serde(tag = "action", rename_all = "snake_case", deny_unknown_fields)]
pub(super) enum Exchange {
    Preview { file: FileKind },
    Apply { file: FileKind, token: String },
    Export,
    ExportAnnotations,
    PreviewHistory,
    ApplyHistory { token: String },
    ExportHistory,
}

#[derive(Clone, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub(super) struct Book {
    pub(super) name: String,
    #[serde(default, deserialize_with = "optional_text")]
    pub(super) author: String,
    #[serde(default, deserialize_with = "optional_text")]
    intro: String,
    #[serde(default)]
    pub(super) origin: String,
    #[serde(default, deserialize_with = "optional_text")]
    pub(super) book_url: String,
    #[serde(default, deserialize_with = "optional_text")]
    toc_url: String,
    #[serde(default)]
    group: i64,
    #[serde(default, skip_serializing_if = "Option::is_none", deserialize_with = "optional_bool")]
    can_update: Option<bool>,
}

fn optional_bool<'de, D: serde::Deserializer<'de>>(input: D) -> std::result::Result<Option<bool>, D::Error> {
    Ok(Value::deserialize(input)?.as_bool())
}

fn optional_text<'de, D: serde::Deserializer<'de>>(input: D) -> std::result::Result<String, D::Error> {
    Ok(Option::<String>::deserialize(input)?.unwrap_or_default())
}

#[derive(Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
struct Group { group_id: i64, group_name: String }

#[derive(Serialize)]
struct Backup {
    books: Vec<Book>, groups: Vec<Group>, sources: Vec<Value>,
    bookmarks: Vec<Value>, highlights: Vec<Value>,
}

pub(super) type Sources = BTreeMap<String, Value>;

fn source_rule(value: Value) -> Option<BookSource> {
    let mut rule = book_source_from_value(value).ok()?;
    if rule.book_source_url.trim().is_empty() || rule.book_source_url.len() > 4096 ||
        rule.book_source_name.trim().is_empty() || rule.book_source_url.chars().any(char::is_control) {
        return None;
    }
    rule.kindle_source_file = None;
    Some(rule)
}

pub(super) fn source_rules(values: Vec<Value>) -> Result<(Sources, usize)> {
    let mut rules = BTreeMap::new();
    let mut skipped = 0;
    for value in values {
        let Some(rule) = source_rule(value) else { skipped += 1; continue; };
        let key = rule.book_source_url.clone();
        use std::collections::btree_map::Entry;
        match rules.entry(key) {
            Entry::Vacant(entry) => { entry.insert(serde_json::to_value(rule)?); }
            Entry::Occupied(_) => skipped += 1,
        }
    }
    Ok((rules, skipped))
}

async fn sources(core: &ReaderCore) -> Result<Sources> {
    collect_sources(core, false).await
}

pub(super) async fn collect_sources(core: &ReaderCore, keep_binding: bool) -> Result<Sources> {
    let mut rules = BTreeMap::new();
    for info in core.list_sources().await? {
        if json_source_name(&info.file_name).is_err() { continue; }
        let text = core.read_source(&info.file_name, None).await?;
        if let Some(mut rule) = source_rule(serde_json::from_str(&text)?) {
            rule.enabled = Some(info.enabled);
            if keep_binding { rule.kindle_source_file = Some(info.file_name); }
            rules.insert(rule.book_source_url.clone(), serde_json::to_value(rule)?);
        }
    }
    Ok(rules)
}

pub(super) fn same_rule(a: &Value, b: &Value) -> bool {
    let ignore = |key: &str| matches!(key, "enabled" | "lastUpdateTime" | "customOrder" | "weight");
    let (Some(a), Some(b)) = (a.as_object(), b.as_object()) else { return false };
    a.iter().filter(|(key, _)| !ignore(key)).eq(b.iter().filter(|(key, _)| !ignore(key)))
}

pub(super) async fn import_missing(core: &ReaderCore, state: &Path, remote: &Sources) -> Result<(usize, usize)> {
    let _lock = state_lock(state, "kindle-sources.lock")?;
    let local = sources(core).await?;
    let mut incoming = Vec::new();
    let mut conflicts = 0;
    for (key, value) in remote {
        if let Some(saved) = local.get(key) {
            if !same_rule(saved, value) { conflicts += 1; }
        } else {
            incoming.push(value.clone());
        }
    }
    let added = incoming.len();
    if added > 0 { super::sync_edits::import_sources(core, state, incoming).await?; }
    Ok((added, conflicts))
}

fn read_backup(inbox: &Path, file: FileKind) -> Result<Backup> {
    if matches!(file, FileKind::List) {
        let mut bytes = Vec::new();
        File::open(inbox.join("books.json"))?.take((MAX_SOURCE_IMPORT_BYTES + 1) as u64).read_to_end(&mut bytes)?;
        if bytes.len() > MAX_SOURCE_IMPORT_BYTES { return Err("book list too large".into()); }
        let books = serde_json::from_slice(bytes.strip_prefix(b"\xef\xbb\xbf").unwrap_or(&bytes))?;
        return Ok(Backup { books, groups: vec![], sources: vec![], bookmarks: vec![], highlights: vec![] });
    }
    let archive = File::open(inbox.join("legado-backup.zip"))?;
    if archive.metadata()?.len() > MAX_ARCHIVE { return Err("backup too large".into()); }
    let mut zip = epub::archive(BufReader::new(archive))?;
    fn read<T: serde::de::DeserializeOwned>(zip: &mut zip::ZipArchive<BufReader<File>>, name: &str) -> Result<Vec<T>> {
        match zip.file_names().filter(|entry| entry.as_deref().is_ok_and(|entry| entry == name)).take(2).count() {
            0 => return Ok(vec![]),
            1 => (),
            _ => return Err("duplicate backup entries".into()),
        }
        Ok(serde_json::from_slice(&epub::member(zip, name, MAX_SOURCE_IMPORT_BYTES)?)?)
    }
    let output = Backup { books: read(&mut zip, "bookshelf.json")?, groups: read(&mut zip, "bookGroup.json")?,
        sources: read(&mut zip, "bookSource.json")?, bookmarks: read(&mut zip, "bookmark.json")?,
        highlights: read(&mut zip, "highlight.json")? };
    if output.books.is_empty() && output.groups.is_empty() && output.sources.is_empty() &&
        output.bookmarks.is_empty() && output.highlights.is_empty() {
        return Err("backup has no supported data".into());
    }
    Ok(output)
}

fn valid_book(book: &Book) -> bool {
    let valid = |text: &str, limit| text.len() < limit && !text.chars().any(char::is_control);
    !book.name.trim().is_empty() && valid(&book.name, 256) && valid(&book.author, 256)
}

async fn source_names(core: &ReaderCore) -> Result<BTreeMap<String, String>> {
    Ok(core.list_sources().await?.into_iter().filter(|item| json_source_name(&item.file_name).is_ok())
        .map(|item| (item.url, item.file_name)).collect())
}

async fn resolve_list_book(core: &ReaderCore, book: &Book) -> Option<BookBinding> {
    timeout(Duration::from_secs(3), async {
        let result = search_hits(core, None, &book.name, 1, None, Default::default()).await.ok()?;
        // Avoid silently selecting a different edition when more than one source matches.
        let mut hits = result["books"].as_array()?.iter().filter(|hit|
            hit["name"].as_str() == Some(&book.name) && hit["author"].as_str() == Some(&book.author));
        let one = hits.next()?;
        if hits.next().is_some() { return None; }
        let source = one["source"].as_str()?;
        let book_url = one["bookUrl"].as_str()?;
        let info = serde_json::to_value(core.book_info(source, book_url, None).await.ok()?).ok()?;
        let toc = info.get("tocUrl").or_else(|| info.get("toc_url")).and_then(Value::as_str).unwrap_or(book_url);
        Some(BookBinding { source: source.into(), book_url: book_url.into(), toc_url: toc.into() })
    }).await.ok().flatten()
}

pub(super) async fn run(core: &ReaderCore, state: &Path, inbox: &Path, progress: Option<&Path>, exchange: Exchange) -> Result<Value> {
    if !inbox.is_absolute() { return Err("invalid inbox".into()); }
    let file = match &exchange {
        Exchange::Preview { file } | Exchange::Apply { file, .. } => *file,
        Exchange::Export => return export(core, state, inbox).await,
        Exchange::PreviewHistory => return android_history::import(state, inbox, None),
        Exchange::ApplyHistory { token } => return android_history::import(state, inbox, Some(token)),
        Exchange::ExportHistory => return android_history::export(state, inbox),
        Exchange::ExportAnnotations => {
            let progress = progress.filter(|path| path.is_absolute()).ok_or("missing annotation storage directory")?;
            let _exchange = state_lock(state, "kindle-shelf-exchange.lock")?;
            let _shelf = state_lock(state, "kindle-shelf.lock")?;
            let lease = open_state_lock(state, "kindle-reading.lock")?;
            if lease.try_lock().is_err() { return Ok(json!({"status":"reading"})); }
            return android_annotations::export(core, state, progress, inbox, &read_shelf(state)?).await;
        }
    };
    let _exchange = state_lock(state, "kindle-shelf-exchange.lock")?;
    let backup = read_backup(inbox, file)?;
    let annotations = backup.bookmarks.len() + backup.highlights.len();
    if backup.books.len() > MAX_BOOKS || backup.groups.len() > 256 || annotations > MAX_BOOKS {
        return Err("backup is too large".into());
    }
    let local_rules = sources(core).await?;
    let (incoming, invalid) = source_rules(backup.sources.clone())?;
    let (mut shelf, mut data) = {
        let _lock = state_lock(state, "kindle-shelf.lock")?;
        (read_shelf(state)?, Organization::load(state)?)
    };
    let token = hex::encode(Sha256::digest(serde_json::to_vec(&(&backup, &shelf, &data, &local_rules))?));
    let apply = match exchange {
        Exchange::Apply { token: confirmed, .. } if token != confirmed => return Ok(json!({"status":"stale"})),
        Exchange::Apply { .. } => true,
        _ => false,
    };
    let rules_added = incoming.keys().filter(|key| !local_rules.contains_key(*key)).count();
    let conflicts = incoming.iter().filter(|(key, rule)| local_rules.get(*key).is_some_and(|local| !same_rule(local, rule))).count();
    let names = source_names(core).await?;
    let origin_ids: BTreeMap<_, _> = names.iter().map(|(url, file)| (file.as_str(), url.as_str())).collect();
    let mut matched = 0;
    let mut ready = 0;
    let mut missing = 0;
    for book in &backup.books {
        let local = shelf.iter().filter(|row| if book.origin.is_empty() {
            row.name == book.name && row.author == book.author
        } else {
            origin_ids.get(row.binding.source.as_str()).copied() == Some(book.origin.as_str()) && row.binding.book_url == book.book_url
        }).count();
        if !valid_book(book) || local > 1 || book.origin == "loc_book" { missing += 1; }
        else if local == 1 { matched += 1; }
        else if matches!(file, FileKind::List) || ((incoming.contains_key(&book.origin) || names.contains_key(&book.origin)) &&
                 !book.book_url.is_empty()) { ready += 1; }
        else { missing += 1; }
    }
    let groups = backup.groups.iter().filter(|group| group.group_id > 0 && group.group_id.count_ones() == 1 &&
        !group.group_name.trim().is_empty() && group.group_name.len() <= 96 && !group.group_name.chars().any(char::is_control)).count();
    if !apply {
        return Ok(json!({"status":"preview", "token":token, "ready":ready, "matched":matched, "missing":missing,
                         "groups":groups, "sources":rules_added, "conflicts":conflicts, "skippedSources":invalid,
                         "annotations":annotations}));
    }
    let progress = if annotations > 0 {
        Some(progress.filter(|dir| dir.is_absolute()).ok_or("missing annotation storage directory")?)
    } else { None };
    let mut resolved = BTreeMap::new();
    if matches!(file, FileKind::List) {
        // Check missing titles with enabled sources. A whole batch shares a deadline.
        use futures::{stream, StreamExt};
        let checked = stream::iter(backup.books.iter().filter(|book| valid_book(book) &&
            !shelf.iter().any(|row| row.name == book.name && row.author == book.author)))
            .map(|book| async { ((book.name.clone(), book.author.clone()), resolve_list_book(core, book).await) })
            .buffer_unordered(4);
        tokio::pin!(checked);
        let _ = timeout(Duration::from_secs(18), async {
            while let Some((key, value)) = checked.next().await { resolved.insert(key, value); }
        }).await;
    }
    let _shelf = state_lock(state, "kindle-shelf.lock")?;
    if serde_json::to_vec(&shelf)? != serde_json::to_vec(&read_shelf(state)?)? ||
        data != Organization::load(state)? || local_rules != sources(core).await? {
        return Ok(json!({"status":"stale"}));
    }
    let _reading = if annotations > 0 {
        let guard = open_state_lock(state, "kindle-reading.lock")?;
        if guard.try_lock().is_err() { return Ok(json!({"status":"reading"})); }
        Some(guard)
    } else { None };
    let (sources_added, conflicts) = import_missing(core, state, &incoming).await?;
    let names = source_names(core).await?;
    let revision = data.next_revision()?;
    let mut mapped = BTreeMap::new();
    for group in &backup.groups {
        let name = group.group_name.trim();
        if group.group_id <= 0 || group.group_id.count_ones() != 1 || mapped.contains_key(&group.group_id) { continue; }
        let known = data.active().into_iter().find_map(|(id, saved)| (saved == name).then(|| id.to_string()));
        if let Some(id) = known.or_else(|| data.add_group(name, revision).ok()) { mapped.insert(group.group_id, id); }
    }
    let removed = read_shelf_file(&state.join("kindle-shelf-removed.json"))?;
    let (mut added, mut skipped, mut matched) = (0, 0, 0);
    let mut refresh_settings_changed = false;
    let from_backup = matches!(file, FileKind::Backup);
    for book in &backup.books {
        if !valid_book(&book) || book.origin == "loc_book" || book.origin == local_books::SOURCE { skipped += 1; continue; }
        let binding = if matches!(file, FileKind::List) {
            resolved.remove(&(book.name.clone(), book.author.clone())).flatten()
        } else { names.get(&book.origin).map(|source| BookBinding { source: source.clone(), book_url: book.book_url.clone(),
            toc_url: if book.toc_url.is_empty() { book.book_url.clone() } else { book.toc_url.clone() } }) };
        let mut hits = shelf.iter_mut().filter(|row| if matches!(file, FileKind::List) {
            row.name == book.name && row.author == book.author
        } else { binding.as_ref().is_some_and(|binding| row.owns(binding)) });
        let found = hits.next();
        if hits.next().is_some() { skipped += 1; continue; }
        let id = if let Some(found) = found {
            matched += 1;
            if let Some(can_update) = book.can_update.filter(|_| from_backup) {
                let skip = !can_update;
                refresh_settings_changed |= found.skip_shelf_refresh != skip;
                found.skip_shelf_refresh = skip;
            }
            found.id.clone()
        }
        else if let Some(binding) = binding.filter(|binding| binding.validate().is_ok()) {
            if removed.iter().any(|row| row.owns(&binding)) || shelf.iter().any(|row| row.owns(&binding)) {
                skipped += 1;
                continue;
            }
            let id = binding.id()?;
            shelf.push(ShelfBook { id: id.clone(), binding, name: book.name.clone(), author: book.author.clone(),
                previous_bindings: vec![], last_opened: 0, cover_file: None,
                skip_shelf_refresh: from_backup && book.can_update == Some(false), cloud_only: false });
            added += 1;
            id
        } else { skipped += 1; continue; };
        for (_, group) in mapped.iter().filter(|(bit, _)| book.group > 0 && book.group & *bit != 0) {
            if !data.contains(group, &id) { data.set_member(group, id.clone(), revision, true); }
        }
    }
    if added > 0 || refresh_settings_changed { save_shelf_file(&state.join("kindle-shelf.json"), &shelf, None, true)?; }
    if data != Organization::load(state)? { data.save(state)?; }
    let marks = if let Some(progress) = progress {
        let origins = names.iter().map(|(url, file)| (file.as_str(), url.as_str())).collect();
        android_annotations::import(core, state, progress, inbox, &shelf, &origins, &backup.books,
                                    backup.bookmarks, backup.highlights).await?
    } else { android_annotations::Counts::default() };
    Ok(json!({"status":"applied", "added":added, "matched":matched, "missing":skipped, "groups":mapped.len(),
              "sources":sources_added, "conflicts":conflicts, "skippedSources":invalid, "annotations":annotations,
              "marks":marks}))
}

async fn export(core: &ReaderCore, state: &Path, inbox: &Path) -> Result<Value> {
    let _lock = state_lock(state, "kindle-shelf.lock")?;
    let shelf = read_shelf(state)?;
    let data = Organization::load(state)?;
    let names = source_names(core).await?;
    let origins: BTreeMap<_, _> = names.into_iter().map(|(origin, name)| (name, origin)).collect();
    let rules = sources(core).await?;
    let groups = data.active();
    let mut identities = BTreeMap::new();
    let mut urls = BTreeMap::new();
    for book in shelf.iter().filter(|book| origins.contains_key(&book.binding.source)) {
        *identities.entry((&book.name, &book.author)).or_insert(0) += 1;
        *urls.entry(&book.binding.book_url).or_insert(0) += 1;
    }
    let books: Vec<_> = shelf.iter().filter_map(|book| {
        let origin = origins.get(&book.binding.source)?;
        // The Android database requires both the URL and the title/author pair to be unique.
        if identities[&(&book.name, &book.author)] > 1 || urls[&book.binding.book_url] > 1 { return None; }
        let flags = groups.iter().enumerate().fold(0_i64, |mask, (index, (group, _))|
            mask | (i64::from(data.contains(group, &book.id)) << index));
        Some(json!({"name":book.name,"author":book.author,"origin":origin,"bookUrl":book.binding.book_url,
                    "originName":rules.get(origin).and_then(|rule| rule["bookSourceName"].as_str()).unwrap_or(origin),
                    "tocUrl":book.binding.toc_url,"group":flags,"type":8,"canUpdate":!book.skip_shelf_refresh}))
    }).collect();
    let mut listed = std::collections::BTreeSet::new();
    let list: Vec<_> = shelf.iter().filter(|book| listed.insert((&book.name, &book.author)))
        .map(|book| json!({"name":book.name,"author":book.author,"intro":""})).collect();
    let groups: Vec<_> = groups.iter().enumerate().map(|(index, (_, name))| json!({"groupId":1_i64 << index,
        "groupName":name,"order":index,"enableRefresh":true,"show":true,"bookSort":-1,"onlyUpdateRead":false})).collect();
    let rules: Vec<_> = rules.into_values().collect();
    fs::create_dir_all(inbox)?;
    sync::save(&inbox.join("kindle-books.json"), &list)?;
    let mut zip = zip::ZipWriter::new(Cursor::new(Vec::new()));
    epub::write_member(&mut zip, "bookshelf.json", &serde_json::to_vec(&books)?)?;
    epub::write_member(&mut zip, "bookGroup.json", &serde_json::to_vec(&groups)?)?;
    epub::write_member(&mut zip, "bookSource.json", &serde_json::to_vec(&rules)?)?;
    let bytes = zip.finish()?.into_inner();
    sync::save_bytes(&inbox.join("kindle-legado-backup.zip"), &bytes)?;
    Ok(json!({"status":"exported","books":books.len(),"groups":groups.len(),"sources":rules.len(),
              "missing":shelf.len()-books.len()}))
}
