use super::{json, state_lock, sync, Deserialize, Error, Path, Serialize, Value};
use chrono::NaiveDate;
use reader_core::service::sync_webdav::WebDavClient;
use serde::de::{Deserializer, Error as _, MapAccess, Visitor};
use std::collections::BTreeMap;
use std::fmt::Write as _;
use tokio::time::{timeout, Duration};

type Result<T> = std::result::Result<T, Box<dyn Error>>;
pub(super) const DOMAIN: &str = "reading_stats_v1";
const LOCAL: &str = "reading-time-v2";
pub(super) const PEERS: &str = "reading-time-peers-v1";
const DEVICE: &str = "kindle-reading-device.json";
const MAX_LOCAL: usize = 8 * 1024 * 1024;
const MAX_SHARED: usize = 16 * 1024 * 1024;
const DAYS: usize = 930;
const YEARS: usize = 5;
const MAX_BOOKS: usize = 16_384;

// Check the next key before decoding its value. A byte limit alone does not
// bound the memory consumed by thousands of tiny JSON object entries.
fn bounded_map<'de, D, K, V, const LIMIT: usize>(deserializer: D) -> std::result::Result<BTreeMap<K, V>, D::Error>
where
    D: Deserializer<'de>,
    K: Deserialize<'de> + Ord,
    V: Deserialize<'de>,
{
    struct Entries<K, V, const N: usize>(std::marker::PhantomData<(K, V)>);
    impl<'de, K: Deserialize<'de> + Ord, V: Deserialize<'de>, const N: usize> Visitor<'de> for Entries<K, V, N> {
        type Value = BTreeMap<K, V>;

        fn expecting(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
            f.write_str("reading statistics with unique keys")
        }

        fn visit_map<A: MapAccess<'de>>(self, mut input: A) -> std::result::Result<Self::Value, A::Error> {
            let mut rows = BTreeMap::new();
            while let Some(key) = input.next_key()? {
                if rows.len() >= N {
                    return Err(A::Error::custom("too many reading statistics entries"));
                }
                let std::collections::btree_map::Entry::Vacant(slot) = rows.entry(key) else {
                    return Err(A::Error::custom("duplicate reading statistics key"));
                };
                slot.insert(input.next_value()?);
            }
            Ok(rows)
        }
    }
    deserializer.deserialize_map(Entries::<K, V, LIMIT>(std::marker::PhantomData))
}

// Device count has no separate limit in v1. Reject duplicate IDs here too.
#[derive(Deserialize)]
#[serde(transparent)]
struct Remote(#[serde(deserialize_with = "bounded_map::<_, _, _, { usize::MAX }>")] BTreeMap<String, Ledger>);

#[derive(Clone, Default, Deserialize, Serialize, PartialEq)]
#[serde(deny_unknown_fields)]
pub(super) struct Ledger {
    pub(super) total: u64,
    #[serde(deserialize_with = "bounded_map::<_, _, _, DAYS>")]
    days: BTreeMap<u32, u64>,
    #[serde(deserialize_with = "bounded_map::<_, _, _, YEARS>")]
    years: BTreeMap<u32, u64>,
    #[serde(deserialize_with = "bounded_map::<_, _, _, MAX_BOOKS>")]
    pub(super) books: BTreeMap<String, BookTime>,
}

#[derive(Clone, Deserialize, Serialize, PartialEq)]
#[serde(deny_unknown_fields)]
pub(super) struct BookTime {
    pub(super) title: String,
    pub(super) seconds: u64,
    #[serde(deserialize_with = "bounded_map::<_, _, _, DAYS>")]
    pub(super) days: BTreeMap<u32, u64>,
}

fn valid_day(day: u32) -> bool {
    let year = day / 10_000;
    (1..=9999).contains(&year) &&
        NaiveDate::from_ymd_opt(year as i32, day / 100 % 100, day % 100).is_some()
}

fn within(values: impl Iterator<Item = u64>, total: u64) -> bool {
    values.map(u128::from).sum::<u128>() <= u128::from(total)
}

fn add_periods(to: &mut BTreeMap<u32, u64>, from: &BTreeMap<u32, u64>, limit: usize) -> Result<()> {
    for (&key, &value) in from {
        let slot = to.entry(key).or_default();
        *slot = slot.checked_add(value).ok_or("reading duration overflow")?;
    }
    while to.len() > limit { to.pop_first(); }
    Ok(())
}

impl Ledger {
    fn validate(&self) -> Result<()> {
        if self.days.len() > DAYS || self.years.len() > YEARS || self.books.len() > MAX_BOOKS ||
            !self.days.keys().copied().all(valid_day) ||
            !self.years.keys().all(|year| (1..=9999).contains(year)) ||
            !within(self.days.values().copied(), self.total) ||
            !within(self.years.values().copied(), self.total) ||
            !within(self.books.values().map(|book| book.seconds), self.total) ||
            self.books.iter().any(|(id, book)| !sync::hex_id(id, 32) || book.seconds == 0 ||
                book.title.len() > 255 || book.title.contains('\0') || book.days.len() > DAYS ||
                !book.days.keys().copied().all(valid_day) || !within(book.days.values().copied(), book.seconds)) {
            return Err("invalid reading statistics ledger".into());
        }
        Ok(())
    }

    fn accumulate(&mut self, other: Self) -> Result<()> {
        self.total = self.total.checked_add(other.total).ok_or("reading duration overflow")?;
        add_periods(&mut self.days, &other.days, DAYS)?;
        add_periods(&mut self.years, &other.years, YEARS)?;
        for (id, row) in other.books {
            if let Some(book) = self.books.get_mut(&id) {
                book.seconds = book.seconds.checked_add(row.seconds).ok_or("book duration overflow")?;
                let latest = row.days.last_key_value().map(|(&day, _)| day);
                if latest > book.days.last_key_value().map(|(&day, _)| day) { book.title = row.title; }
                add_periods(&mut book.days, &row.days, DAYS)?;
            } else {
                if self.books.len() >= MAX_BOOKS { return Err("too many reading book entries".into()); }
                self.books.insert(id, row);
            }
        }
        Ok(())
    }

    fn parse(text: &str) -> Result<Self> {
        let mut lines = text.lines();
        let total = lines.next().and_then(|line| line.strip_prefix("1 ")).ok_or("invalid reading ledger")?.parse()?;
        let mut ledger = Self { total, ..Self::default() };
        let mut annual = false;
        for line in lines.by_ref() {
            if line == "books" { break; }
            if line == "years" && !annual { annual = true; continue; }
            let (key, seconds) = line.split_once(' ').ok_or("invalid reading time entry")?;
            let periods = if annual { &mut ledger.years } else { &mut ledger.days };
            if periods.len() >= (if annual { YEARS } else { DAYS }) {
                return Err("too many reading time entries".into());
            }
            if periods.insert(key.parse()?, seconds.parse()?).is_some() {
                return Err("duplicate reading time entry".into());
            }
        }
        if !annual {
            for (&date, &seconds) in &ledger.days {
                let value = ledger.years.entry(date / 10_000).or_default();
                *value = value.checked_add(seconds).ok_or("reading duration overflow")?;
            }
            while ledger.years.len() > YEARS { ledger.years.pop_first(); }
        }
        for line in lines {
            let (id, row) = line.split_once(' ').ok_or("invalid reading book entry")?;
            if ledger.books.len() >= MAX_BOOKS || !sync::hex_id(id, 32) {
                return Err("invalid reading book entry".into());
            }
            let (seconds, row) = row.split_once(' ').ok_or("invalid reading book entry")?;
            let (title, dates) = row.split_once('\t').unwrap_or((row, ""));
            let mut days = BTreeMap::new();
            for pair in dates.split(',').filter(|pair| !pair.is_empty()) {
                let (day, time) = pair.split_once(':').ok_or("invalid reading book time entry")?;
                if days.len() >= DAYS { return Err("too many reading book days".into()); }
                if days.insert(day.parse()?, time.parse()?).is_some() {
                    return Err("duplicate reading book time entry".into());
                }
            }
            let book = BookTime { title: serde_json::from_str(title)?, seconds: seconds.parse()?, days };
            if ledger.books.insert(id.to_owned(), book).is_some() { return Err("duplicate reading book entry".into()); }
        }
        ledger.validate()?;
        Ok(ledger)
    }

    fn encode(&self) -> Result<String> {
        self.validate()?;
        let mut text = format!("1 {}\n", self.total);
        for (date, seconds) in &self.days { writeln!(text, "{date} {seconds}")?; }
        text.push_str("years\n");
        for (year, seconds) in &self.years { writeln!(text, "{year} {seconds}")?; }
        text.push_str("books\n");
        for (id, book) in &self.books {
            write!(text, "{id} {} {}", book.seconds, serde_json::to_string(&book.title)?)?;
            let mut separator = '\t';
            for (day, seconds) in &book.days {
                write!(text, "{separator}{day}:{seconds}")?;
                separator = ',';
            }
            text.push('\n');
        }
        if text.len() > MAX_LOCAL { return Err("reading statistics view exceeds size limit".into()); }
        Ok(text)
    }
}

fn local_ledger(state: &Path) -> Result<Ledger> {
    if let Some(bytes) = sync::load_bytes(&state.join(LOCAL), MAX_LOCAL)? {
        return Ledger::parse(std::str::from_utf8(&bytes)?);
    }
    let Some(bytes) = sync::load_bytes(&state.join("reading-time"), 128)? else {
        return Ok(Ledger::default());
    };
    let parts: Vec<_> = std::str::from_utf8(&bytes)?.split_whitespace().collect();
    let [date, seconds, total] = parts.as_slice() else { return Err("invalid legacy reading time".into()); };
    Ledger::parse(&format!("1 {total}\n{date} {seconds}\n"))
}

pub(super) fn combined(state: &Path) -> Result<Ledger> {
    let mut local = local_ledger(state)?;
    if let Some(bytes) = sync::load_bytes(&state.join(PEERS), MAX_LOCAL)? {
        let peers = Ledger::parse(std::str::from_utf8(&bytes)?)?;
        local.accumulate(peers)?;
    }
    Ok(local)
}

pub(super) async fn exchange(state: &Path, dav: &WebDavClient) -> Result<Value> {
    let _lock = state_lock(state, "kindle-reading-stats.lock")?;
    let device_path = state.join(DEVICE);
    let device = match sync::load::<String>(&device_path, 128)? {
        Some(id) if sync::hex_id(&id, 32) => id,
        Some(_) => return Err("invalid reading statistics device identifier".into()),
        None => {
            let id = uuid::Uuid::new_v4().simple().to_string();
            sync::save(&device_path, &id)?;
            id
        }
    };
    let local = local_ledger(state)?;
    let remote = timeout(Duration::from_secs(10), async {
        for _ in 0..4 {
            let (mut devices, validator) = match dav.get_versioned_domain_as::<Remote>(DOMAIN, MAX_SHARED).await
                .map_err(|error| sync::dav_error(error, "WebDAV reading statistics read failed"))? {
                Some((Remote(devices), tag)) => (devices, Some(tag)),
                None => (BTreeMap::new(), None),
            };
            for (id, ledger) in &devices {
                if !sync::hex_id(id, 32) { return Err("invalid reading statistics device identifier".into()); }
                ledger.validate()?;
            }
            if local.total == 0 || devices.get(&device).is_some_and(|saved| saved.total >= local.total) {
                return Ok(devices);
            }
            devices.insert(device.clone(), local.clone());
            let bytes = serde_json::to_vec(&devices)?;
            if bytes.len() > MAX_SHARED { return Err("WebDAV reading statistics exceed size limit".into()); }
            if dav.put_versioned_domain(DOMAIN, bytes, validator.as_ref()).await
                .map_err(|error| sync::dav_error(error, "WebDAV reading statistics write failed"))? {
                return Ok(devices);
            }
        }
        Err::<BTreeMap<String, Ledger>, Box<dyn Error>>("WebDAV reading statistics changed repeatedly".into())
    }).await??;
    let mut peers = Ledger::default();
    let mut devices = 0;
    for (id, ledger) in remote {
        if id == device { continue; }
        peers.accumulate(ledger)?;
        devices += 1;
    }
    let saved = state.join(PEERS);
    let view = peers.encode()?;
    let previous = sync::load_bytes(&saved, MAX_LOCAL)?;
    let changed = if devices == 0 { previous.is_some() } else { previous.as_deref() != Some(view.as_bytes()) };
    if changed {
        if devices == 0 { std::fs::remove_file(saved)?; }
        else { sync::save_bytes(&saved, view.as_bytes())?; }
    }
    Ok(json!({"status":"synced","devices":devices,"changed":changed}))
}
