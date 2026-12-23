// All import paths go through the same normalizer and WebDAV change ledger.
use super::{json, sync, Deserialize, Error, Path, ReaderCore, Serialize, Value};
use reader_core::model::book_source::BookSource;
use std::collections::BTreeMap;
use std::time::{Duration, SystemTime, UNIX_EPOCH};
use url::Url;

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const PREFS: &str = "kindle-updates.json";
const DAY: u64 = 86400;

#[derive(Default, Serialize, Deserialize)]
struct Schedule {
    hours: u64,
    last: u64,
    #[serde(default)]
    remaining: Vec<String>,
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    limited_until: BTreeMap<String, u64>,
    subscriptions: Vec<Subscription>,
}
#[derive(Serialize, Deserialize)]
struct Subscription {
    url: String,
    checked: u64,
    failed: bool,
    #[serde(default)]
    content_hash: String,
    #[serde(default)]
    protected: usize,
}

fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_secs()
}

fn feed_period(feed: &Subscription) -> u64 {
    if feed.failed { 3600 } else { DAY }
}

// Tell the idle shelf when work can actually be due. The shelf still checks
// connectivity at that time and never schedules a device wake-up.
fn with_next_check(mut reply: Value, schedule: &Schedule) -> Value {
    let time = now();
    let deadline = |last: u64, period| if last > time { time } else { last.saturating_add(period) };
    let feeds = schedule.subscriptions.iter().map(|s| deadline(s.checked, feed_period(s)));
    let catalog = (schedule.hours > 0).then(|| {
        if schedule.remaining.is_empty() { deadline(schedule.last, schedule.hours.saturating_mul(3600)) }
        else { time }
    });
    let next = feeds.chain(catalog).min();
    reply["more"] = json!(next.is_some_and(|at| at <= time));
    if let Some(at) = next.filter(|at| *at > time) { reply["nextCheckAt"] = json!(at); }
    reply
}

fn load(state: &Path) -> Result<Schedule> {
    Ok(sync::load(&state.join(PREFS), 2 * 1024 * 1024)?.unwrap_or_default())
}

fn report(settings: &Schedule) -> Value {
    let subscriptions = settings.subscriptions.iter().map(|s| {
        // URLs may contain access tokens. Never include the original URL in a label.
        let domain = Url::parse(&s.url).ok().and_then(|u| u.host_str().map(str::to_owned));
        json!({"id":sync::digest(s.url.as_bytes()),"domain":domain,"failed":s.failed,
               "checked":s.checked,"protected":s.protected})
    }).collect::<Vec<_>>();
    json!({"hours":settings.hours,"subscriptions":subscriptions})
}

pub(super) fn settings(state: &Path, hours: Option<u64>, remove: Option<String>) -> Result<Value> {
    let _lock = super::state_lock(state, "kindle-updates.lock")?;
    let mut schedule = load(state)?;
    if let Some(hours) = hours {
        if !matches!(hours, 0 | 1 | 6 | 12 | 24) { return Err("invalid refresh interval".into()); }
        schedule.hours = hours;
        schedule.last = 0;
        schedule.remaining.clear();
    }
    if let Some(id) = &remove {
        if let Some(index) = schedule.subscriptions.iter().position(|s| &sync::digest(s.url.as_bytes()) == id) {
            let path = rule_path(state, &schedule.subscriptions.remove(index).url);
            if path.try_exists()? { std::fs::remove_file(path)?; }
        }
    }
    if hours.is_some() || remove.is_some() {
        let file = state.join(PREFS);
        if schedule.hours == 0 && schedule.subscriptions.is_empty() {
            if file.try_exists()? { std::fs::remove_file(file)?; }
        } else { sync::save(&file, &schedule)?; }
    }
    Ok(report(&schedule))
}

async fn fetch(link: &str) -> Result<Vec<u8>> {
    use super::{MAX_SOURCE_IMPORT_BYTES as LIMIT, SourceImportError};
    if link.len() > 2048 || link.chars().any(char::is_control) { return Err("invalid address".into()); }
    let url = Url::parse(link).map_err(|_| "invalid address")?;
    if !matches!(url.scheme(), "http" | "https") || url.host().is_none() ||
        !url.username().is_empty() || url.password().is_some() {
        return Err("expected a public HTTP(S) link".into());
    }
    let client = reqwest::Client::builder().timeout(Duration::from_secs(20))
        .redirect(reqwest::redirect::Policy::limited(5)).build()?;
    let mut response = client.get(url).send().await.map_err(|_| "subscription unavailable")?;
    if !response.status().is_success() { return Err("subscription HTTP error".into()); }
    if response.content_length().is_some_and(|len| len > LIMIT as u64) {
        return Err(SourceImportError::TooLarge.into());
    }
    let mut data = Vec::new();
    while let Some(chunk) = response.chunk().await.map_err(|_| "interrupted source transfer")? {
        if chunk.len() > LIMIT - data.len() { return Err(SourceImportError::TooLarge.into()); }
        data.extend_from_slice(&chunk);
    }
    Ok(data)
}

fn rule_path(state: &Path, url: &str) -> std::path::PathBuf {
    state.join(format!("kindle-feed-{}.json", sync::digest(url.as_bytes())))
}

fn rule_hash(source: &BookSource) -> serde_json::Result<String> {
    // Serialize the same struct shape on both sides. Removing optional keys
    // from an ordered JSON map can reorder the remaining fields.
    let mut rule = source.clone();
    rule.kindle_source_file = None;
    rule.enabled = None;
    Ok(sync::digest(&serde_json::to_vec(&rule)?))
}

async fn refresh_feed(core: &ReaderCore, state: &Path, feed: &mut Subscription, force: bool) -> Result<Value> {
    let data = fetch(&feed.url).await?;
    let hash = sync::digest(&data);
    let path = rule_path(state, &feed.url);
    if !force && feed.content_hash == hash && path.try_exists()? {
        return Ok(json!({"added":0,"updated":0,"protected":feed.protected}));
    }
    let items = super::source_import_items(super::parse_source_import(&data)?)?;
    drop(data);
    // Compare under the same lock and against the same normalized records used
    // for the write. A WebDAV edit may have arrived while the feed was loading.
    let _lock = super::state_lock(state, "kindle-sources.lock")?;
    let removed = super::sync_edits::Membership::load(state, super::sync_edits::SOURCES, None)?;
    let previous = sync::load::<BTreeMap<String, String>>(&path, super::MAX_SOURCE_IMPORT_BYTES)?
        .unwrap_or_default();
    let mut next = BTreeMap::new();
    let mut protected = 0usize;
    let mut result = super::sync_edits::merge_sources(core, state, items, |incoming, current| {
        let key = sync::digest(incoming.book_source_url.as_bytes());
        // merge_sources strips external file names and only restores retired bindings.
        if removed.removed(&key) || incoming.kindle_source_file.is_some() {
            protected += 1;
            return Ok(false);
        }
        let new = rule_hash(incoming)?;
        if let Some(local) = current {
            let ours = rule_hash(local)?;
            // For older subscriptions without a baseline, adopt identical rules
            // only. Never silently take ownership of another feed's edits.
            if ours != new && previous.get(&key) != Some(&ours) {
                if let Some(old) = previous.get(&key) { next.insert(key, old.clone()); }
                protected += 1;
                return Ok(false);
            }
        }
        next.insert(key, new);
        Ok(true)
    }).await?;
    if result["imported"] == 0 && protected == 0 { return Err(super::SourceImportError::Empty.into()); }
    if next != previous || !path.try_exists()? { sync::save(&path, &next)?; }
    feed.content_hash = hash;
    feed.protected = protected;
    result["protected"] = json!(protected);
    Ok(result)
}

pub(super) async fn import_link(core: &ReaderCore, state: &Path, link: &str, subscribe: bool) -> Result<Value> {
    let url = link.trim();
    if !subscribe {
        return super::import_sources(core, state, super::parse_source_import(&fetch(url).await?)?).await;
    }
    let _lock = super::state_lock(state, "kindle-updates.lock")?;
    let mut schedule = load(state)?;
    schedule.subscriptions.retain(|s| s.url != url);
    if schedule.subscriptions.len() >= 32 { return Err("subscription limit".into()); }
    let mut feed = Subscription { url: url.to_owned(), checked:now(), failed:false, content_hash:String::new(), protected:0 };
    let reply = refresh_feed(core, state, &mut feed, true).await?;
    schedule.subscriptions.push(feed);
    sync::save(&state.join(PREFS), &schedule)?;
    Ok(reply)
}

// One network operation per turn. The UI can stop the worker between books
// without losing the queue or advancing the interval for an unfinished pass.
pub(super) async fn tick(core: &ReaderCore, state: &Path, manual: Option<String>) -> Result<Value> {
    let _lock = super::state_lock(state, "kindle-updates.lock")?;
    let mut schedule = load(state)?;
    let time = now();
    let due = |stamp, period| time < stamp || time - stamp >= period;
    if let Some(s) = schedule.subscriptions.iter_mut().find(|s| match &manual {
        Some(id) => *id == sync::digest(s.url.as_bytes()),
        None => due(s.checked, feed_period(s)),
    }) {
        let result = refresh_feed(core, state, s, manual.is_some()).await;
        s.checked = time;
        s.failed = result.is_err();
        sync::save(&state.join(PREFS), &schedule)?;
        return result.map(|reply| with_next_check(reply, &schedule));
    }
    if manual.is_some() { return Err("unknown subscription".into()); }
    if schedule.hours == 0 || (schedule.remaining.is_empty() && !due(schedule.last, schedule.hours.saturating_mul(3600))) {
        return Ok(with_next_check(json!({}), &schedule));
    }
    let books = super::read_shelf(state)?;
    schedule.limited_until.retain(|_, until| *until > time && *until - time <= DAY + 1);
    if schedule.remaining.is_empty() {
        schedule.remaining = books.iter().rev().filter(|b| !b.skip_shelf_refresh &&
            b.binding.source != super::local_books::SOURCE).map(|b| b.id.clone()).collect();
    }
    let mut result = json!({});
    let mut skipped = 0usize;
    // Most turns read just one book. Build an index only when a limited
    // source may require skipping many entries in the same turn.
    let by_id = (!schedule.limited_until.is_empty()).then(||
        books.iter().map(|b| (&b.id, b)).collect::<std::collections::HashMap<_, _>>());
    while let Some(id) = schedule.remaining.pop() {
        let book = match &by_id {
            Some(index) => index.get(&id).copied(),
            None => books.iter().find(|b| b.id == id),
        };
        let Some(book) = book else { continue };
        if schedule.limited_until.contains_key(&book.binding.source) {
            skipped += 1;
            continue;
        }
        let binding = book.binding.id()?;
        result = super::shelf_catalog::refresh(core, state, &id, &binding, true).await
            .unwrap_or_else(|error| {
                if let Some(seconds) = error.downcast_ref::<super::ReaderCoreError>()
                    .and_then(super::retry_seconds).filter(|&n| n > 0) {
                    schedule.limited_until.insert(book.binding.source.clone(), now() + seconds + 1);
                    return json!({"status":"limited","limitedSource":book.binding.source,
                                  "retryAfterSeconds":seconds});
                }
                json!({"status":"failed"})
            });
        break;
    }
    if skipped > 0 { result["limitedSkipped"] = json!(skipped); }
    if schedule.remaining.is_empty() { schedule.last = time; }
    sync::save(&state.join(PREFS), &schedule)?;
    Ok(with_next_check(result, &schedule))
}

pub(super) async fn view(core: &ReaderCore, filter: Option<String>) -> Result<Value> {
    let mut rows = Vec::new();
    for s in core.list_sources().await? {
        if super::json_source_name(&s.file_name).is_err() { continue; }
        let kind = match s.source_type.as_str() {
            "audio" => "音频", "comic" => "漫画", "file" => "文件", _ => "小说",
        };
        let group = if s.tags.is_empty() { "未分组".to_owned() } else { s.tags.join(",") };
        if let Some(f) = filter.as_deref().filter(|f| !f.is_empty()) {
            let matches = match f {
                "音频" | "漫画" | "小说" | "文件" => kind == f,
                "段评" => s.capabilities.iter().any(|c| c == "paragraphReview"),
                "章评" => s.capabilities.iter().any(|c| c == "chapterReview"),
                "未分组" => s.tags.is_empty(),
                _ => group.contains(f),
            };
            if !matches { continue; }
        }
        rows.push(json!({"source":s.file_name,"name":s.name,"enabled":s.enabled,
            "group":group.chars().take(48).collect::<String>(),"kind":kind,"capabilities":s.capabilities}));
    }
    Ok(Value::Array(rows))
}

pub(super) async fn assign(core: &ReaderCore, state: &Path, names: Vec<String>, group: String) -> Result<Value> {
    let _lock = super::state_lock(state, "kindle-sources.lock")?;
    let group = group.trim().replace('，', ",");
    if names.is_empty() || group.len() > 192 || group.chars().any(char::is_control) {
        return Err("invalid group selection".into());
    }
    let mut changes = Vec::new();
    let mut total: usize = 0;
    for name in names {
        let text = core.read_source(super::json_source_name(&name)?, None).await?;
        total += text.len() + group.len();
        if total > super::MAX_SOURCE_IMPORT_BYTES { return Err("select fewer sources".into()); }
        let mut source: Value = serde_json::from_str(&text)?;
        if !source.is_object() { return Err("invalid source".into()); }
        source["bookSourceGroup"] = json!(group);
        changes.push(source);
    }
    let count = changes.len();
    let result = super::sync_edits::import_sources(core, state, changes).await?;
    if result["imported"] != count { return Err("incomplete source group update".into()); }
    Ok(result)
}

pub(super) async fn edit(core: &ReaderCore, state: &Path, name: &str, revision: Option<String>,
                         field: Option<String>, value: Option<Value>) -> Result<Value> {
    let _lock = super::state_lock(state, "kindle-sources.lock")?;
    let text = core.read_source(super::json_source_name(name)?, None).await?;
    let hash = sync::digest(text.as_bytes());
    let mut current: Value = serde_json::from_str(&text)?;
    let key = field.as_deref().unwrap_or("");
    if !matches!(key, "" | "bookSourceName" | "bookSourceGroup" | "searchUrl" |
        "ruleSearch.bookList" | "ruleSearch.name" | "ruleSearch.bookUrl" |
        "ruleBookInfo.tocUrl" | "ruleToc.chapterList" | "ruleToc.chapterName" |
        "ruleToc.chapterUrl" | "ruleContent.content") { return Err("invalid rule field".into()); }
    let url = current["bookSourceUrl"].clone();
    let target = if key.is_empty() { &mut current }
        else if let Some((section, entry)) = key.split_once('.') {
            if !current[section].is_null() && !current[section].is_object() { return Err("edit full JSON".into()); }
            &mut current[section][entry]
        } else { &mut current[key] };
    let Some(value) = value else {
        return Ok(json!({"revision":hash,"value":if target.is_null() { json!("") } else { target.clone() }}));
    };
    if revision.as_deref() != Some(hash.as_str()) { return Err("source was updated, reopen it".into()); }
    if !key.is_empty() && !value.is_string() { return Err("expected a string".into()); }
    *target = if key == "bookSourceGroup" {
        json!(value.as_str().unwrap().trim().replace('，', ","))
    } else { value };
    if current["bookSourceUrl"] != url || !url.is_string() { return Err("cannot change source identity".into()); }
    let result = super::sync_edits::import_sources(core,state,vec![current]).await?;
    if result["imported"] != 1 { return Err("invalid source".into()); }
    Ok(result)
}
