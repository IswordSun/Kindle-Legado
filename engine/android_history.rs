use super::{epub, fs, json, read_shelf, read_shelf_file, reading_stats, state_lock, sync, Deserialize,
            Error, File, Path, Read, Serialize, ShelfBook, Value, MAX_SOURCE_IMPORT_BYTES};
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::io::{BufReader, Cursor};

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const RECORDS: &str = "android-read-records.json";
const DEVICE: &str = "android-read-device.json";
const MEMBER: &str = "readRecord.json";
const MAX_ROWS: usize = 16384;
const MAX_LEDGER: usize = 8 * 1024 * 1024;

#[derive(Clone, Deserialize, Serialize, PartialEq)]
#[serde(rename_all = "camelCase")]
struct Record {
    device_id: String,
    book_name: String,
    #[serde(default)]
    author: String,
    read_time: u64,
    #[serde(default)]
    last_read: u64,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    resolved_author: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    last_chapter_title: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    last_chapter_index: Option<i32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    last_chapter_pos: Option<i32>,
}

impl Record {
    fn key(&self) -> (String, String, String) {
        (self.device_id.clone(), self.book_name.clone(), self.author.clone())
    }

    fn identity(&self) -> (&str, &str, &str) {
        (&self.device_id, &self.book_name, &self.author)
    }

    fn valid(&self) -> bool {
        !self.device_id.trim().is_empty() && self.device_id.len() <= 160 &&
            !self.device_id.chars().any(char::is_control) &&
            !self.book_name.trim().is_empty() && self.book_name.len() <= 512 &&
            !self.book_name.chars().any(char::is_control) &&
            self.author.len() <= 1024 && self.resolved_author.as_ref().is_none_or(|value| value.len() <= 1024) &&
            self.last_chapter_title.as_ref().is_none_or(|title| title.len() <= 4096) &&
            self.read_time > 0 && self.read_time <= i64::MAX as u64 && self.last_read <= i64::MAX as u64
    }
}

fn load(state: &Path) -> Result<Vec<Record>> {
    let rows = sync::load::<Vec<Record>>(&state.join(RECORDS), MAX_SOURCE_IMPORT_BYTES)?.unwrap_or_default();
    if rows.len() > MAX_ROWS || rows.iter().any(|row| !row.valid()) ||
        rows.windows(2).any(|pair| pair[0].identity() >= pair[1].identity()) {
        return Err("invalid saved reading records".into());
    }
    Ok(rows)
}

fn device_id(state: &Path) -> Result<Option<String>> {
    let Some(text) = sync::load::<String>(&state.join(DEVICE), 128)? else { return Ok(None); };
    Ok(Some(format!("kindle-legado-{}", uuid::Uuid::parse_str(&text)?)))
}

fn incoming(inbox: &Path) -> Result<Vec<Value>> {
    let archive = File::open(inbox.join("legado-backup.zip"))?;
    if archive.metadata()?.len() > 64 * 1024 * 1024 {
        return Err("backup too large".into());
    }
    let mut zip = epub::archive(BufReader::new(archive))?;
    match zip.file_names().filter(|name| name.as_deref().is_ok_and(|name| name == MEMBER)).take(2).count() {
        0 => Ok(vec![]),
        1 => Ok(serde_json::from_slice(&epub::member(&mut zip, MEMBER, MAX_SOURCE_IMPORT_BYTES)?)?),
        _ => Err("duplicate reading record entries".into()),
    }
}

pub(super) fn import(state: &Path, inbox: &Path, confirmed: Option<&str>) -> Result<Value> {
    let _lock = state_lock(state, "kindle-reading-history.lock")?;
    let original = load(state)?;
    let rows = incoming(inbox)?;
    if rows.is_empty() { return Ok(json!({"status":"history_empty"})); }
    if rows.len() > MAX_ROWS { return Err("reading record backup too large".into()); }
    let id = device_id(state)?;
    let token = hex::encode(Sha256::digest(serde_json::to_vec(&(&rows, &original, &id))?));
    if confirmed.is_some_and(|value| value != token) {
        return Ok(json!({"status":"history_stale"}));
    }
    let mut merged: BTreeMap<_, _> = original.iter().map(|row| (row.key(), row.clone())).collect();
    let mut ignored = 0;
    for value in rows {
        let row: Record = match serde_json::from_value::<Record>(value) {
            Ok(row) if row.valid() && Some(row.device_id.as_str()) != id.as_deref() => row,
            _ => { ignored += 1; continue; }
        };
        merged.entry(row.key()).and_modify(|saved| {
            let duration = saved.read_time.max(row.read_time);
            let has_chapter = row.last_chapter_title.is_some() || row.last_chapter_index.is_some();
            let needs_chapter = saved.last_chapter_title.is_none() && saved.last_chapter_index.is_none();
            if row.last_read > saved.last_read || (row.last_read == saved.last_read && has_chapter && needs_chapter) {
                saved.last_read = row.last_read;
                if has_chapter {
                    saved.last_chapter_title.clone_from(&row.last_chapter_title);
                    saved.last_chapter_index = row.last_chapter_index;
                    saved.last_chapter_pos = row.last_chapter_pos;
                }
                if row.resolved_author.is_some() { saved.resolved_author.clone_from(&row.resolved_author); }
            }
            if saved.resolved_author.is_none() { saved.resolved_author.clone_from(&row.resolved_author); }
            saved.read_time = duration;
        }).or_insert(row);
    }
    let merged: Vec<_> = merged.into_values().collect();
    let bytes = serde_json::to_vec(&merged)?;
    if merged.len() > MAX_ROWS || bytes.len() > MAX_SOURCE_IMPORT_BYTES {
        return Err("merged reading records too large".into());
    }
    let added = merged.len() - original.len();
    let updated = original.iter().filter(|row| {
        merged.binary_search_by(|candidate| candidate.identity().cmp(&row.identity()))
            .is_ok_and(|index| merged[index] != **row)
    }).count();
    if confirmed.is_some() && (added > 0 || updated > 0) {
        sync::save_bytes(&state.join(RECORDS), &bytes)?;
    }
    Ok(json!({"status":if confirmed.is_some() {"history_applied"} else {"history_preview"},
             "token":token, "added":added, "updated":updated, "ignored":ignored}))
}

struct LocalRecord { id: String, title: String, seconds: u64, last_read: u64 }

fn local_records(state: &Path) -> Result<Vec<LocalRecord>> {
    let file = match File::open(state.join("reading-time-v2")) {
        Ok(file) => file,
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok(vec![]),
        Err(error) => return Err(error.into()),
    };
    let mut data = String::new();
    file.take((MAX_LEDGER + 1) as u64).read_to_string(&mut data)?;
    if data.len() > MAX_LEDGER || !data.starts_with("1 ") || !data.ends_with('\n') {
        return Err("invalid Kindle reading ledger".into());
    }
    let Some((_, books)) = data.split_once("\nbooks\n") else { return Ok(vec![]) };
    let mut records = Vec::new();
    for line in books.lines() {
        let (id, rest) = line.split_once(' ').ok_or("invalid Kindle reading row")?;
        let (seconds, title) = rest.split_once(' ').ok_or("invalid Kindle reading row")?;
        let (title, days) = title.split_once('\t').unwrap_or((title, ""));
        let title = serde_json::from_str(title)?;
        let seconds = seconds.parse::<u64>()?;
        if id.len() != 32 || !id.bytes().all(|byte| byte.is_ascii_hexdigit() && !byte.is_ascii_uppercase()) ||
            seconds == 0 { return Err("invalid Kindle reading row".into()); }
        // The local ledger records calendar dates. Preserve that precision when exporting.
        let last_read = days.rsplit(',').next().and_then(|day| day.split_once(':'))
            .and_then(|(date, _)| chrono::NaiveDate::parse_from_str(date, "%Y%m%d").ok())
            .and_then(|date| date.and_hms_opt(0, 0, 0))
            .and_then(|date| u64::try_from(date.and_utc().timestamp_millis()).ok()).unwrap_or(0);
        records.push(LocalRecord { id: id.to_owned(), title, seconds, last_read });
    }
    Ok(records)
}

fn catalog(state: &Path) -> Result<BTreeMap<String, ShelfBook>> {
    let mut books = read_shelf_file(&state.join("kindle-shelf-removed.json"))?;
    books.extend(read_shelf(state)?);
    Ok(books.into_iter().map(|book| (book.id.clone(), book)).collect())
}

pub(super) fn export(state: &Path, inbox: &Path) -> Result<Value> {
    let _lock = state_lock(state, "kindle-reading-history.lock")?;
    let _shelf = state_lock(state, "kindle-shelf.lock")?;
    let imported = load(state)?;
    let books = catalog(state)?;
    let mut local = BTreeMap::<_, (u64, u64)>::new();
    let mut skipped = 0;
    for row in local_records(state)? {
        let Some(book) = books.get(&row.id) else { skipped += 1; continue; };
        let value = local.entry((&book.name, &book.author)).or_default();
        value.0 = value.0.checked_add(row.seconds).ok_or("reading duration overflow")?;
        value.1 = value.1.max(row.last_read);
    }
    let mut rows = imported;
    if !local.is_empty() {
        let id = if let Some(id) = device_id(state)? { id } else {
            let id = uuid::Uuid::new_v4();
            sync::save(&state.join(DEVICE), &id.to_string())?;
            format!("kindle-legado-{id}")
        };
        for ((name, author), (seconds, last_read)) in local {
            let row = Record { device_id: id.clone(), book_name: name.clone(), author: author.clone(),
                read_time: seconds.checked_mul(1000).ok_or("reading duration overflow")?,
                last_read, resolved_author: None, last_chapter_title: None, last_chapter_index: Some(-1),
                last_chapter_pos: None };
            if row.valid() { rows.push(row); } else { skipped += 1; }
        }
    }
    if rows.is_empty() { return Ok(json!({"status":"history_empty","ignored":skipped})); }
    let bytes = serde_json::to_vec(&rows)?;
    if rows.len() > MAX_ROWS || bytes.len() > MAX_SOURCE_IMPORT_BYTES {
        return Err("reading record export too large".into());
    }
    fs::create_dir_all(inbox)?;
    let mut zip = zip::ZipWriter::new(Cursor::new(Vec::new()));
    epub::write_member(&mut zip, MEMBER, &bytes)?;
    sync::save_bytes(&inbox.join("kindle-reading-history.zip"), &zip.finish()?.into_inner())?;
    Ok(json!({"status":"history_exported","records":rows.len(),"ignored":skipped}))
}

pub(super) fn statistics(state: &Path) -> Result<Value> {
    let rows = load(state)?;
    let books = catalog(state)?;
    let ledger = reading_stats::combined(state)?;
    let mut ranks = ledger.books.iter().map(|(id, book)| LocalRecord {
        id: id.clone(), title: book.title.clone(), seconds: book.seconds, last_read: 0,
    }).collect::<Vec<_>>();
    let mut matches = BTreeMap::new();
    for book in books.values() {
        matches.entry((&book.name, &book.author))
            .and_modify(|id| *id = None).or_insert(Some(book.id.as_str()));
    }
    let indices: BTreeMap<_, _> = ranks.iter().enumerate().map(|(index, row)| (row.id.clone(), index)).collect();
    let total = rows.iter().map(|row| u128::from(row.read_time)).sum::<u128>() / 1000;
    let mut imported = BTreeMap::new();
    for row in &rows {
        *imported.entry((&row.book_name, &row.author)).or_insert(0_u128) += u128::from(row.read_time);
    }
    for ((name, author), duration) in imported {
        let seconds = (duration / 1000).min(u128::from(u64::MAX)) as u64;
        if seconds == 0 { continue; }
        if let Some(index) = matches.get(&(name, author)).and_then(|id| id.and_then(|id| indices.get(id))) {
            ranks[*index].seconds = ranks[*index].seconds.saturating_add(seconds);
        } else {
            ranks.push(LocalRecord { id: String::new(), title: name.clone(), seconds, last_read: 0 });
        }
    }
    let today = chrono::Local::now().date_naive();
    let first = today - chrono::Days::new(29);
    let start: u32 = first.format("%Y%m%d").to_string().parse()?;
    let end: u32 = today.format("%Y%m%d").to_string().parse()?;
    let recent = ledger.books.into_iter().filter_map(|(id, book)| {
        let seconds = book.days.range(start..=end).map(|(_, seconds)| *seconds).sum();
        (seconds > 0).then_some(LocalRecord { id, title: book.title, seconds, last_read: 0 })
    }).collect();
    Ok(json!({"imported":total.min(u128::from(u64::MAX)).to_string(),
              "ranking":top_ranks(ranks),"recent":top_ranks(recent)}))
}

fn top_ranks(mut ranks: Vec<LocalRecord>) -> Vec<Value> {
    ranks.sort_by(|a, b| b.seconds.cmp(&a.seconds).then(a.title.cmp(&b.title)).then(a.id.cmp(&b.id)));
    ranks.into_iter().take(10).map(|row| {
        let title: String = row.title.chars().take(63).collect();
        json!({"title":title,"seconds":row.seconds.to_string()})
    }).collect()
}
