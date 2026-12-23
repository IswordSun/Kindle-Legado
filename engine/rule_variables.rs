//! Legado field variables. Keep the extracted data separate from executable rules.
use super::{apply_legado_regex, eval_field_script, extract_js, find_next_delimiter};
use crate::model::book_source::BookSource;
use crate::parser::js::with_catalog;
use crate::parser::rule_analyzer::split_top_level;
use sha2::{Digest, Sha256};
use std::borrow::Cow;
use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap};
use std::rc::Rc;
use std::sync::{Arc, LazyLock, Mutex, OnceLock};

type Fields = HashMap<String, String>;
const MAX_FIELDS: usize = 256;
const MAX_BYTES: usize = 256 * 1024;

// QuickJS host callbacks outlive a borrowed parser field. Bind the field map
// only for the synchronous evaluation, including any nested callbacks.
tokio::task_local! {
    static ACTIVE: RefCell<Variables>;
}

pub(crate) fn script_get(key: &str) -> Option<String> {
    ACTIVE.try_with(|v| v.borrow().get(key).cloned()).ok().flatten()
}

pub(crate) fn script_put(key: &str, value: &str) -> bool {
    ACTIVE.try_with(|v| v.borrow_mut().put(key, value.to_owned())).is_ok()
}

// A catalog row inherits the initialization fields. A write is private to that row.
#[derive(Default)]
pub(super) struct Variables {
    values: Fields,
    inherited: Option<Rc<Fields>>,
    bytes: usize,
    nesting: usize,
    catalog: bool,
}

impl Variables {
    pub(super) fn script<T>(&mut self, evaluate: impl FnOnce() -> T) -> T {
        ACTIVE.sync_scope(RefCell::new(std::mem::take(self)), || {
            let result = evaluate();
            *self = ACTIVE.with(RefCell::take);
            result
        })
    }

    // Freeze the catalog's initial values on the first row. Even when a rule
    // writes a chapter ID per row, it never copies the book's metadata.
    pub(super) fn row(&mut self) -> Self {
        if !self.values.is_empty() {
            self.inherited = Some(Rc::new(std::mem::take(&mut self.values)));
            self.bytes = 0;
        }
        Self { inherited: self.inherited.clone(), ..Self::default() }
    }

    pub(super) fn get(&self, key: &str) -> Option<&String> {
        self.values.get(key).or_else(|| self.inherited.as_ref()?.get(key))
    }

    fn put(&mut self, key: &str, value: String) {
        if key.is_empty() || key.len() > 8192 || value.len() > 64 * 1024 {
            return;
        }
        let previous = self.values.get(key);
        if previous.is_none() && self.values.len() >= MAX_FIELDS {
            return;
        }
        let size = self.bytes + key.len() + value.len() - previous.map_or(0, |v| key.len() + v.len());
        if size <= MAX_BYTES {
            if self.catalog {
                with_catalog(|catalog| catalog.change(key, &value));
            }
            self.values.insert(key.to_owned(), value);
            self.bytes = size;
        }
    }

    pub(super) fn record(&self, url: &str, volume: bool) {
        if !volume && !self.values.is_empty() {
            with_catalog(|catalog| catalog.record(url, &self.values));
        }
    }

    // A directive can surround a normal selector. Parse the original rule once,
    // honoring quotes, CSS attributes, JSONPath brackets and nested expressions.
    pub(super) fn prepare<'a>(
        &mut self,
        rule: &'a str,
        mut select: impl FnMut(&str, &mut Self) -> Option<String>,
    ) -> Cow<'a, str> {
        if !rule.contains("@p") && !rule.contains("@P") {
            return Cow::Borrowed(rule);
        }
        let lower = rule.to_ascii_lowercase();
        let mut rest = 0;
        let mut output = String::new();
        while let Some((at, "@put:")) = find_next_delimiter(&lower[rest..], &["@put:", "@js:", "<js>"], 0) {
            let at = rest + at;
            let declaration = rule[at + 5..].trim_start();
            if !declaration.starts_with('{') || self.nesting >= 8 {
                break;
            }
            let Some((end, _)) = find_next_delimiter(declaration, &["}"], 0) else { break };
            let Some(pairs) = assignments(&declaration[1..end]) else { break };
            output.push_str(&rule[rest..at]);
            rest = rule.len() - declaration.len() + end + 1;
            self.nesting += 1;
            for (key, selector) in pairs {
                let value = select(&selector, self).unwrap_or_default();
                self.put(key.trim(), value);
            }
            self.nesting -= 1;
        }
        if rest == 0 {
            return Cow::Borrowed(rule);
        }
        output.push_str(&rule[rest..]);
        Cow::Owned(output)
    }

    // Expand @get and inline expressions from the template, never from an
    // interpolated value. Only the original rule can supply a regex or JS tail.
    pub(super) fn reference(
        &mut self, rule: &str, base_url: &str,
        mut inline: impl FnMut(&str, &mut Self) -> String,
    ) -> Option<String> {
        static TOKENS: LazyLock<regex::Regex> = LazyLock::new(||
            regex::Regex::new(r"(?i)@get:\{([^}]+)\}|\{\{.*?\}\}").unwrap());
        if !rule.contains("@g") && !rule.contains("@G") {
            return None;
        }
        let (prefix, script, tail) = extract_js(rule);
        let (template, regex) = find_next_delimiter(prefix, &["##"], 0)
            .map_or((prefix, None), |(i, _)| (&prefix[..i], Some(&prefix[i..])));
        if !template.to_ascii_lowercase().contains("@get:{") {
            return None;
        }
        let mut text = String::new();
        let mut end = 0;
        for capture in TOKENS.captures_iter(template) {
            let part = capture.get(0).unwrap();
            text.push_str(&template[end..part.start()]);
            if let Some(key) = capture.get(1) {
                if let Some(value) = self.get(key.as_str().trim()) {
                    text.push_str(value);
                }
            } else {
                text.push_str(&inline(part.as_str(), self));
            }
            if text.len() > MAX_BYTES {
                return Some(String::new());
            }
            end = part.end();
        }
        text.push_str(&template[end..]);
        if let Some(regex) = regex {
            text = apply_legado_regex(&text, regex);
        }
        if let Some(script) = script {
            if let Ok(value) = self.script(|| eval_field_script(script, &text, &text, base_url)) {
                text = if let Some(tail) = tail { tail.replace("{{result}}", &value) } else { value };
            }
        }
        Some(text)
    }
}

fn assignments(input: &str) -> Option<Vec<(String, String)>> {
    fn atom(raw: &str) -> Option<String> {
        let raw = raw.trim();
        if raw.starts_with('"') {
            if raw.contains(['\n', '\r', '\t']) {
                let escaped = raw.replace('\n', "\\n").replace('\r', "\\r").replace('\t', "\\t");
                return serde_json::from_str(&escaped).ok();
            }
            return serde_json::from_str(raw).ok();
        }
        if raw.starts_with('\'') {
            return Some(raw.strip_prefix('\'')?.strip_suffix('\'')?.replace("\\'", "'"));
        }
        Some(raw.to_string())
    }
    let parts = split_top_level(input, &[","]);
    if parts.parts.len() > MAX_FIELDS { return None; }
    parts.parts.iter().filter(|part| !part.is_empty()).map(|part| {
        let (at, _) = find_next_delimiter(part, &[":"], 0)?;
        Some((atom(&part[..at])?, atom(&part[at + 1..])?))
    }).collect()
}

// Only keep results long enough to open their detail page. One bounded file per
// source avoids creating a persistent work file for every row of every search.
#[derive(Default)]
pub(super) struct SearchFields {
    pending: Vec<(String, Fields)>,
    bytes: usize,
}

impl SearchFields {
    pub(super) fn remember(&mut self, url: &str, vars: Variables) {
        let size = self.bytes + vars.bytes + url.len();
        if url.is_empty() || vars.values.is_empty() || size > MAX_BYTES || self.pending.len() >= MAX_FIELDS {
            return;
        }
        self.bytes = size;
        self.pending.push((url.to_string(), vars.values));
    }

    pub(super) fn publish(self, source: &BookSource) {
        #[cfg(unix)]
        if !self.pending.is_empty() {
            recent::write(source, self.pending);
        }
    }
}

pub(crate) fn revision(source: &BookSource) -> String {
    let mut digest = Sha256::new();
    serde_json::to_writer(&mut digest, source).expect("serializing a book source");
    format!("{:x}", digest.finalize())
}

fn scripted(rule: &str) -> bool {
    rule.contains("js:") || rule.contains("<js>") || rule.contains("{{")
}

impl Variables {
    pub(super) fn detail(source: &BookSource, book: &str) -> Self {
        let mut vars = Self::default();
        #[cfg(unix)]
        if [&source.rule_search, &source.rule_explore].into_iter().flatten().any(|rule| {
            [&rule.name, &rule.author, &rule.intro, &rule.kind, &rule.book_url, &rule.cover_url,
             &rule.word_count, &rule.last_chapter, &rule.update_time].into_iter().flatten()
                .any(|field| field.contains("@p") || field.contains("@P") || scripted(field))
        }) {
            for (key, value) in recent::read(source, book).unwrap_or_default() {
                vars.put(&key, value);
            }
        }
        vars
    }

    pub(super) fn save(&self, source: &BookSource, book: &str) {
        if !self.values.is_empty() {
            crate::kindle_script_cache::save_fields(&source.book_source_url, book, revision(source), &self.values);
        }
    }

    pub(super) fn catalog(source: &BookSource, rule: &super::TocRule) -> Self {
        let mut vars = Self::default();
        if [&rule.pre_update_js, &rule.chapter_list, &rule.init, &rule.chapter_name, &rule.chapter_url, &rule.update_time, &rule.is_volume,
            &rule.is_vip, &rule.is_pay, &rule.next_toc_url].into_iter().flatten()
            .any(|field| field.contains("@g") || field.contains("@G") || scripted(field)) {
            if let Some(book) = crate::parser::js::reading_book_url() {
                for (key, value) in crate::kindle_script_cache::read_fields(&source.book_source_url, &book, &revision(source)) {
                    vars.put(&key, value);
                }
            }
        }
        with_catalog(|catalog| {
            for (key, value) in &catalog.pending.lock().unwrap_or_else(|e| e.into_inner()).fields {
                vars.put(key, value.clone());
            }
        });
        vars.catalog = true;
        vars
    }
}

#[cfg(unix)]
mod recent {
    use super::{BookSource, Fields, MAX_BYTES, MAX_FIELDS};
    use crate::kindle_source_session::SourceFile;
    use std::time::{SystemTime, UNIX_EPOCH};

    #[derive(serde::Serialize, serde::Deserialize)]
    struct Page {
        revision: String,
        rows: Vec<(u64, String, Fields)>,
    }

    fn open(source: &BookSource) -> Option<(SourceFile, String, u64)> {
        let file = SourceFile::open("KL_SOURCE_SESSION", "search-fields", &source.book_source_url)?;
        let revision = super::revision(source);
        let now = SystemTime::now().duration_since(UNIX_EPOCH).ok()?.as_secs();
        Some((file, revision, now))
    }

    fn load(file: &SourceFile, revision: String, now: u64) -> Page {
        let mut page: Page = file.read(MAX_BYTES).ok()
            .and_then(|data| serde_json::from_slice::<Page>(&data).ok())
            .filter(|page| page.revision == revision)
            .unwrap_or_else(|| Page { revision, rows: Vec::new() });
        page.rows.retain(|(saved, _, _)| now.checked_sub(*saved).is_some_and(|age| age < 300));
        page
    }

    pub(super) fn read(source: &BookSource, book: &str) -> Option<Fields> {
        let (file, revision, now) = open(source)?;
        load(&file, revision, now).rows.into_iter().find(|(_, url, _)| url == book).map(|row| row.2)
    }

    pub(super) fn write(source: &BookSource, rows: Vec<(String, Fields)>) -> Option<()> {
        let (file, revision, now) = open(source)?;
        let _lock = file.lock().ok()?;
        let mut page = load(&file, revision, now);
        page.rows.retain(|(_, url, _)| !rows.iter().any(|(key, _)| key == url));
        page.rows.splice(0..0, rows.into_iter().map(|(url, vars)| (now, url, vars)));
        page.rows.truncate(MAX_FIELDS);
        while !page.rows.is_empty() {
            let data = serde_json::to_vec(&page).ok()?;
            if data.len() <= MAX_BYTES {
                return file.publish(&data).ok();
            }
            page.rows.truncate(page.rows.len() / 2);
        }
        None
    }
}

// A catalog spans multiple requests. Stage its variables in the reading task
// until every page and title formatter has succeeded. One snapshot per work
// avoids syncing a separate file for each chapter on e-ink devices.
const MAX_CATALOG: usize = 2 * 1024 * 1024;
const DIGEST_LEN: usize = 64;
const MAX_LINE: usize = MAX_BYTES + DIGEST_LEN + 1;
const MAX_SNAPSHOT: usize = MAX_CATALOG + MAX_LINE;

#[derive(Default)]
struct Pending {
    fields: BTreeMap<String, String>,
    rows: BTreeMap<String, Vec<u8>>,
    bytes: usize,
}

#[derive(Default)]
struct Snapshot {
    fields: Fields,
    row: Fields,
    route: Option<Arc<CatalogRoute>>,
}

// The source can change its addresses independently of the shelf binding.
// Store them in the same revisioned snapshot as the extracted chapter fields.
#[derive(serde::Serialize, serde::Deserialize)]
pub(crate) struct CatalogRoute {
    pub(crate) book: String,
    pub(crate) toc: String,
}

pub(crate) struct Catalog {
    key: String,
    revision: String,
    chapter: Option<String>,
    reverse: bool,
    updates: bool,
    route: OnceLock<Option<Arc<CatalogRoute>>>,
    pending: Mutex<Pending>,
    loaded: OnceLock<Snapshot>,
}

impl Catalog {
    pub(crate) fn new(source: &BookSource, revision: &str, book: &str, chapter: Option<&str>) -> Option<Self> {
        let rule = source.rule_toc.as_ref()?;
        if rule.pre_update_js.is_none() &&
            ![&rule.init, &rule.chapter_list, &rule.chapter_name, &rule.chapter_url, &rule.update_time,
              &rule.is_volume, &rule.is_vip, &rule.is_pay].into_iter().flatten()
                .any(|s| s.contains("@p") || s.contains("@P") || scripted(s)) {
            return None;
        }
        Some(Self {
            key: serde_json::json!([source.book_source_url, book]).to_string(),
            revision: revision.to_owned(),
            chapter: chapter.map(str::to_owned),
            reverse: super::normalize_list_rule(rule.chapter_list.as_deref().unwrap_or("")).1,
            updates: rule.pre_update_js.as_deref().is_some_and(|s| !s.trim().is_empty()),
            route: OnceLock::new(),
            pending: Mutex::default(),
            loaded: OnceLock::new(),
        })
    }

    pub(crate) fn stage_route(&self, book: &str, toc: &str) {
        let _ = self.route.set(Some(Arc::new(CatalogRoute { book: book.into(), toc: toc.into() })));
    }

    pub(crate) fn route(&self) -> Option<Arc<CatalogRoute>> {
        if !self.updates { return None; }
        if self.chapter.is_none() { return self.route.get().cloned().flatten(); }
        // Reading the addresses alone should never scan a large catalog.
        self.route.get_or_init(|| self.load("")?.route).clone()
    }

    fn change(&self, key: &str, value: &str) {
        let mut pending = self.pending.lock().unwrap_or_else(|e| e.into_inner());
        pending.fields.insert(key.to_owned(), value.to_owned());
    }

    fn record(&self, url: &str, fields: &Fields) {
        if url.is_empty() { return; }
        let key = format!("{:x}", Sha256::digest(url.as_bytes()));
        let mut pending = self.pending.lock().unwrap_or_else(|e| e.into_inner());
        let old = pending.rows.get(&key);
        if self.reverse && old.is_some() { return; }
        let Ok(data) = serde_json::to_vec(&fields.iter().collect::<BTreeMap<_, _>>()) else { return };
        if data.len() > MAX_BYTES { return; }
        let size = pending.bytes + key.len() + 1 + data.len()
            - old.map_or(0, |data| key.len() + 1 + data.len());
        if size <= MAX_CATALOG {
            pending.bytes = size;
            pending.rows.insert(key, data);
        }
    }

    pub(crate) fn get(&self, key: &str, chapter: bool, current: Option<&str>) -> Option<String> {
        if let Some(url) = self.chapter.as_deref() {
            let saved = self.loaded.get_or_init(|| self.load(url).unwrap_or_default());
            return if chapter { &saved.row } else { &saved.fields }.get(key).cloned();
        }
        let pending = self.pending.lock().unwrap_or_else(|e| e.into_inner());
        if !chapter { return pending.fields.get(key).cloned(); }
        let digest = format!("{:x}", Sha256::digest(current?.as_bytes()));
        let data = pending.rows.get(&digest)?;
        serde_json::from_slice::<Fields>(data).ok()?.remove(key)
    }

    #[cfg(unix)]
    fn file(&self) -> Option<crate::kindle_source_session::SourceFile> {
        crate::kindle_source_session::SourceFile::open("KL_SOURCE_CACHE", "catalog-fields", &self.key)
    }

    // Each line starts with the digest of a resolved chapter URL. Only
    // deserialize the selected chapter, even for a catalog of thousands.
    #[cfg(unix)]
    fn load(&self, url: &str) -> Option<Snapshot> {
        use std::io::{BufRead, BufReader, Read};
        let file = self.file()?.open_read().ok()??;
        if file.metadata().ok()?.len() > MAX_SNAPSHOT as u64 { return None; }
        let mut reader = BufReader::new(file.take(MAX_SNAPSHOT as u64));
        let mut line = Vec::new();
        let mut next = |line: &mut Vec<u8>| {
            line.clear();
            reader.by_ref().take(MAX_LINE as u64).read_until(b'\n', line).ok()?;
            if !line.ends_with(b"\n") { return None; }
            Some(())
        };
        next(&mut line)?;
        let header = line.strip_prefix(self.revision.as_bytes())?;
        // Legacy snapshots have only the field map. A tuple avoids reserving
        // any source-defined variable name for the two addresses.
        let (route, fields) = if header.starts_with(b"[") {
            let (route, fields): (CatalogRoute, Fields) = serde_json::from_slice(header).ok()?;
            (Some(Arc::new(route)), fields)
        } else {
            (None, serde_json::from_slice(header).ok()?)
        };
        let mut saved = Snapshot { fields, route, row: Fields::new() };
        if url.is_empty() { return Some(saved); }
        let key = format!("{:x}", Sha256::digest(url.as_bytes()));
        while next(&mut line).is_some() {
            if let Some(data) = line.strip_prefix(key.as_bytes()) {
                saved.row = serde_json::from_slice(data).ok()?;
                break;
            }
        }
        Some(saved)
    }

    #[cfg(not(unix))]
    fn load(&self, _: &str) -> Option<Snapshot> { None }

    #[cfg(unix)]
    pub(crate) fn publish(&self) -> Option<()> {
        use std::io::Read;
        let pending = std::mem::take(&mut *self.pending.lock().unwrap_or_else(|e| e.into_inner()));
        let file = self.file()?;
        let route = self.route.get().and_then(Option::as_deref);
        if route.is_none() && pending.fields.is_empty() && pending.rows.is_empty() && file.open_read().ok()?.is_none() {
            return None;
        }
        let mut data = self.revision.as_bytes().to_vec();
        match route {
            Some(route) => serde_json::to_writer(&mut data, &(route, &pending.fields)),
            None => serde_json::to_writer(&mut data, &pending.fields),
        }.ok()?;
        data.push(b'\n');
        if data.len() > MAX_LINE { return None; }
        data.reserve(pending.bytes);
        for (key, fields) in pending.rows {
            data.extend_from_slice(key.as_bytes());
            data.extend_from_slice(&fields);
            data.push(b'\n');
        }
        let _lock = file.lock().ok()?;
        if let Some(mut old) = file.open_read().ok()? {
            let mut buffer = [0u8; 8192];
            if old.metadata().ok()?.len() == data.len() as u64 &&
                data.chunks(buffer.len()).all(|chunk| {
                    let bytes = &mut buffer[..chunk.len()];
                    old.read_exact(bytes).is_ok() && bytes == chunk
                }) {
                return Some(());
            }
        }
        file.publish(&data).ok()
    }
}
