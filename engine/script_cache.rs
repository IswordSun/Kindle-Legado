//! Legado's script cache, scoped to the current book source.
use crate::parser::js::js_callback_arg_to_string;
use crate::parser::rule_engine::variables;
use rquickjs::function::{Func, Opt};
use rquickjs::{Ctx, Object, Value};
use serde::{Deserialize, Serialize};
use serde_json::Value as Json;
use std::collections::{BTreeMap, HashMap};
use std::io;
use std::rc::Rc;
use std::sync::{LazyLock, Mutex};
use std::time::{SystemTime, UNIX_EPOCH};

#[cfg(unix)]
use crate::kindle_source_session::SourceFile;
#[cfg(unix)]
use std::cell::OnceCell;

const MAX_ENTRIES: usize = 256;
const MAX_KEY: usize = 8192;
const MAX_VALUE: usize = 64 * 1024;
#[cfg(unix)]
const MAX_FILE: usize = 256 * 1024;

type Values<T> = BTreeMap<String, T>;

#[derive(Deserialize, Serialize)]
struct Entry {
    text: String,
    expires_at: Option<u64>,
}

#[derive(Default, Deserialize, Serialize)]
struct Persistent {
    values: Values<Entry>,
    files: Values<Entry>,
}

#[derive(Default)]
struct State {
    disk: Persistent,
    memory: Values<Json>,
}

impl State {
    fn expire(&mut self) {
        let now = now_ms();
        let live = |_: &String, entry: &mut Entry| entry.expires_at.is_none_or(|end| end > now);
        self.disk.values.retain(live);
        self.disk.files.retain(live);
    }
}

#[derive(Default)]
struct Changes {
    disk: bool,
    memory: bool,
    memo: Option<(String, String)>,
}

#[derive(Clone, Copy)]
enum Layer {
    Disk,
    File,
    Memory,
}

static LOCAL: LazyLock<Mutex<HashMap<String, State>>> = LazyLock::new(Mutex::default);

#[derive(Default, Deserialize, Serialize)]
struct SourceValues {
    default: Option<String>,
    named: Values<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    captured: Option<Captured>,
}

#[derive(Deserialize, Serialize)]
struct Captured {
    revision: String,
    fields: HashMap<String, String>,
}

static LOCAL_VARIABLES: LazyLock<Mutex<HashMap<(&'static str, String), SourceValues>>> =
    LazyLock::new(Mutex::default);

pub(crate) struct SourceVariables {
    namespace: &'static str,
    source: String,
    #[cfg(unix)]
    file: OnceCell<Option<SourceFile>>,
}

impl SourceVariables {
    fn new(namespace: &'static str, source: String) -> Self {
        Self { namespace, source, #[cfg(unix)] file: OnceCell::new() }
    }

    fn access<T>(
        &self,
        write: bool,
        apply: impl FnOnce(&mut SourceValues) -> (T, bool),
    ) -> io::Result<T> {
        #[cfg(unix)]
        if let Some(file) = self.file.get_or_init(|| {
            SourceFile::open("KL_SOURCE_CACHE", self.namespace, &self.source)
        }) {
            let _lock = write.then(|| file.lock()).transpose()?;
            let mut values = serde_json::from_slice(&file.read(MAX_FILE)?).unwrap_or_default();
            let (result, changed) = apply(&mut values);
            if changed {
                file.publish(&encode(&values)?)?;
            }
            return Ok(result);
        }

        #[cfg(not(unix))]
        let _ = write;
        let mut local = LOCAL_VARIABLES.lock().unwrap_or_else(|e| e.into_inner());
        Ok(apply(local.entry((self.namespace, self.source.clone())).or_default()).0)
    }

    fn find(&self, key: Option<&str>) -> Option<String> {
        let value = self.access(false, |values| {
            let value = match key {
                Some(key) => values.named.get(key),
                None => values.default.as_ref(),
            };
            let captured = values.captured.as_ref().and_then(|c| {
                if crate::parser::js::matches_reading_revision(&c.revision) {
                    c.fields.get(key?).cloned()
                } else { None }
            });
            ((value.cloned(), captured), false)
        }).unwrap_or_default();
        value.0.or_else(|| {
            let chapter = match self.namespace {
                "chapter-variables" => true,
                "book-variables" => false,
                _ => return None,
            };
            crate::parser::js::catalog_value(key?, chapter)
        }).or(value.1)
    }

    fn put(&self, key: Option<String>, value: Option<String>) -> bool {
        if value.as_ref().is_some_and(|text| text.len() > MAX_VALUE) {
            return false;
        }
        self.access(true, |values| match (key, value) {
            (Some(key), Some(text)) => {
                let saved = insert(&mut values.named, key, text);
                (saved, saved)
            }
            (Some(key), None) => (true, values.named.remove(&key).is_some()),
            (None, value) => {
                let changed = values.default != value;
                values.default = value;
                (true, changed)
            }
        })
        .unwrap_or(false)
    }
}

pub(crate) fn install_source_variables(object: &Object<'_>, source: String) -> rquickjs::Result<Rc<SourceVariables>> {
    let vars = Rc::new(SourceVariables::new("variables", source));
    let store = vars.clone();
    object.set("get", Func::new(move |key: String| store.find(Some(&key)).unwrap_or_default()))?;
    let store = vars.clone();
    object.set("put", Func::new(move |key: String, value: String| {
        if store.put(Some(key), Some(value.clone())) { value } else { String::new() }
    }))?;
    install_variable_methods(object, Some(vars.clone()), None)?;
    Ok(vars)
}

fn book_variables(source: &str, book: &str) -> SourceVariables {
    SourceVariables::new("book-variables", serde_json::json!([source, book]).to_string())
}

// A fresh detail replaces the captured fields, leaving the script's own
// variables intact. Never reuse captures after editing a source's rules.
pub(crate) fn read_fields(source: &str, book: &str, revision: &str) -> Values<String> {
    book_variables(source, book)
        .access(false, |values| {
            let mut fields = values.named.clone();
            if let Some(captured) = values.captured.as_ref().filter(|v| v.revision == revision) {
                fields.extend(captured.fields.clone());
            }
            (fields, false)
        })
        .unwrap_or_default()
}

pub(crate) fn save_fields(source: &str, book: &str, revision: String, fields: &HashMap<String, String>) {
    if book.is_empty() { return; }
    let _ = book_variables(source, book).access(true, |values| {
        if values.captured.as_ref().is_some_and(|v| v.revision == revision && v.fields == *fields) {
            return ((), false);
        }
        values.captured = Some(Captured { revision, fields: fields.clone() });
        ((), true)
    });
}

pub(crate) fn install_book_variables(
    object: &Object<'_>, source: &str, book: Option<&str>, legacy: Rc<SourceVariables>,
) -> rquickjs::Result<Option<Rc<SourceVariables>>> {
    let vars = book.filter(|book| !book.is_empty()).map(|book| {
        Rc::new(book_variables(source, book))
    });
    install_variable_methods(object, vars.clone(), Some(legacy))?;
    Ok(vars)
}

pub(crate) fn install_chapter_variables(
    object: &Object<'_>, source: &str, book: Option<&str>, chapter: Option<&str>,
) -> rquickjs::Result<Option<Rc<SourceVariables>>> {
    let vars = chapter.filter(|chapter| !chapter.is_empty()).map(|chapter| {
        Rc::new(SourceVariables::new("chapter-variables", serde_json::json!([source, book, chapter]).to_string()))
    });
    install_variable_methods(object, vars.clone(), None)?;
    Ok(vars)
}

// The same JavaScript may run as a parser field, a catalog formatter, or a
// content script. Keep ordinary keys in the nearest available scope.
pub(crate) struct ScriptBindings {
    pub source: Rc<SourceVariables>,
    pub book: Option<Rc<SourceVariables>>,
    pub chapter: Option<Rc<SourceVariables>>,
}

impl ScriptBindings {
    pub(crate) fn get(&self, key: &str) -> String {
        let nonempty = |s: &String| !s.is_empty();
        variables::script_get(key).filter(nonempty)
            .or_else(|| self.chapter.as_ref()?.find(Some(key)).filter(nonempty))
            .or_else(|| self.book.as_ref()?.find(Some(key)).filter(nonempty))
            .or_else(|| self.source.find(Some(key)))
            .unwrap_or_default()
    }

    pub(crate) fn put(&self, key: String, value: &str) {
        if key.is_empty() || key.len() > MAX_KEY || value.len() > MAX_VALUE { return; }
        if variables::script_put(&key, value) { return; }
        let target = self.chapter.as_ref().or(self.book.as_ref()).unwrap_or(&self.source);
        target.put(Some(key), Some(value.to_owned()));
    }
}

fn install_variable_methods(
    object: &Object<'_>, vars: Option<Rc<SourceVariables>>, fallback: Option<Rc<SourceVariables>>,
) -> rquickjs::Result<()> {
    let store = vars.clone();
    object.set("getVariable", Func::new(move |key: Opt<Option<String>>| {
        let key = key.0.flatten();
        let key = key.as_deref().filter(|key| !key.trim().is_empty());
        if fallback.is_some() {
            if let Some(value) = key.and_then(variables::script_get) { return value; }
        }
        store.as_ref().and_then(|values| values.find(key))
            .or_else(|| fallback.as_ref().and_then(|values| values.find(key)))
            .unwrap_or_default()
    }))?;
    object.set("putVariable", Func::new(move |key_or_value: Option<String>, value: Opt<Option<String>>| {
        // Keep the existing keyed overload. Android's one-argument API addresses the default.
        let Some(vars) = &vars else { return false; };
        match value.0 {
            Some(value) => vars.put(key_or_value.filter(|key| !key.trim().is_empty()), value),
            None => vars.put(None, key_or_value),
        }
    }))?;
    let setter: rquickjs::Function<'_> = object.get("putVariable")?;
    object.set("setVariable", setter)?;
    Ok(())
}

struct Cache {
    source: String,
    #[cfg(unix)]
    shared: OnceCell<Option<(SourceFile, SourceFile)>>,
}

impl Cache {
    fn access<T>(&self, apply: impl FnOnce(&mut State, &mut Changes) -> T) -> io::Result<T> {
        #[cfg(unix)]
        if let Some((disk, memory)) = self.shared.get_or_init(|| {
            let disk = SourceFile::open("KL_SOURCE_CACHE", "cache", &self.source)?;
            let memory = SourceFile::open("KL_SOURCE_MEMORY", "cache", &self.source)?;
            Some((disk, memory))
        }) {
            // One lock orders durable writes and session overrides from all workers.
            let _lock = disk.lock()?;
            let mut state = State {
                disk: serde_json::from_slice(&disk.read(MAX_FILE)?).unwrap_or_default(),
                memory: serde_json::from_slice(&memory.read(MAX_FILE)?).unwrap_or_default(),
            };
            state.expire();
            let mut changes = Changes::default();
            let result = apply(&mut state, &mut changes);
            // Validate both writes before touching either file. Remove old memory overrides
            // first so a cancelled or failed disk update cannot leave stale data masking it.
            let disk_data = changes.disk.then(|| encode(&state.disk)).transpose()?;
            let memory_data = changes.memory.then(|| encode(&state.memory)).transpose()?;
            if let Some(data) = memory_data {
                memory.publish(&data)?;
            }
            if let Some(data) = disk_data {
                disk.publish(&data)?;
            }
            if let Some((key, text)) = changes.memo {
                if insert(&mut state.memory, key, Json::String(text)) {
                    // The memo is just an optimization. A failed memo write never invalidates
                    // a successful disk write or lookup.
                    let _ = encode(&state.memory).and_then(|data| memory.publish(&data));
                }
            }
            return Ok(result);
        }

        let mut sources = LOCAL.lock().unwrap_or_else(|e| e.into_inner());
        let state = sources.entry(self.source.clone()).or_default();
        state.expire();
        let mut changes = Changes::default();
        let result = apply(state, &mut changes);
        if let Some((key, text)) = changes.memo {
            insert(&mut state.memory, key, Json::String(text));
        }
        Ok(result)
    }

    fn get(&self, key: String, layer: Layer, only_disk: bool) -> Option<Json> {
        self.access(|state, changes| {
            if matches!(layer, Layer::Memory) {
                return state.memory.get(&key).cloned();
            }
            if matches!(layer, Layer::Disk) && !only_disk {
                if let Some(value @ Json::String(_)) = state.memory.get(&key) {
                    return Some(value.clone());
                }
            }
            let entries = match layer {
                Layer::File => &state.disk.files,
                _ => &state.disk.values,
            };
            let entry = entries.get(&key)?;
            if matches!(layer, Layer::Disk) && !only_disk && entry.expires_at.is_none() {
                changes.memo = Some((key, entry.text.clone()));
            }
            Some(Json::String(entry.text.clone()))
        })
        .ok()
        .flatten()
    }

    fn put(&self, key: String, text: String, seconds: i32, layer: Layer) -> bool {
        if text.len() > MAX_VALUE {
            return false;
        }
        self.access(|state, changes| {
            let expires_at = (seconds != 0)
                .then(|| now_ms().saturating_add_signed(i64::from(seconds) * 1000));
            let entries = match layer {
                Layer::File => &mut state.disk.files,
                _ => &mut state.disk.values,
            };
            let saved = insert(entries, key.clone(), Entry { text, expires_at });
            if saved {
                changes.disk = true;
                if matches!(layer, Layer::Disk) {
                    changes.memory = state.memory.remove(&key).is_some();
                    if expires_at.is_none() {
                        changes.memo = Some((key.clone(), entries[&key].text.clone()));
                    }
                }
            }
            saved
        })
        .unwrap_or(false)
    }

    fn put_memory(&self, key: String, value: Json) -> bool {
        self.access(|state, changes| {
            changes.memory = insert(&mut state.memory, key, value);
            changes.memory
        })
        .unwrap_or(false)
    }

    fn delete(&self, key: &str, memory_only: bool) {
        let _ = self.access(|state, changes| {
            changes.memory = state.memory.remove(key).is_some();
            if !memory_only {
                let value = state.disk.values.remove(key);
                let file = state.disk.files.remove(key);
                changes.disk = value.is_some() || file.is_some();
            }
        });
    }
}

fn insert<T>(entries: &mut Values<T>, key: String, value: T) -> bool {
    if key.len() > MAX_KEY || (entries.len() >= MAX_ENTRIES && !entries.contains_key(&key)) {
        return false;
    }
    entries.insert(key, value);
    true
}

#[cfg(unix)]
fn encode<T: Serialize>(value: &T) -> io::Result<Vec<u8>> {
    let data = serde_json::to_vec(value)?;
    if data.len() > MAX_FILE {
        return Err(io::Error::other("source script cache exceeds its size limit"));
    }
    Ok(data)
}

fn now_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_millis() as u64
}

pub(crate) fn object(ctx: Ctx<'_>, source: String) -> rquickjs::Result<Object<'_>> {
    let cache = Rc::new(Cache {
        source,
        #[cfg(unix)]
        shared: OnceCell::new(),
    });
    let object = Object::new(ctx.clone())?;

    let store = cache.clone();
    object.set(
        "get",
        Func::new(move |key: String, disk: Opt<bool>| -> Option<String> {
            store.get(key, Layer::Disk, disk.0.unwrap_or_default())
                .and_then(|value| value.as_str().map(str::to_owned))
        }),
    )?;
    let store = cache.clone();
    object.set(
        "getFile",
        Func::new(move |key: String| -> Option<String> {
            store.get(key, Layer::File, true)
                .and_then(|value| value.as_str().map(str::to_owned))
        }),
    )?;
    for (name, layer) in [("put", Layer::Disk), ("putFile", Layer::File)] {
        let store = cache.clone();
        object.set(
            name,
            Func::new(move |key: String, value: Value<'_>, seconds: Opt<i32>| -> bool {
                store.put(key, js_callback_arg_to_string(value), seconds.0.unwrap_or_default(), layer)
            }),
        )?;
    }
    let store = cache.clone();
    object.set("delete", Func::new(move |key: String| {
        store.delete(&key, false);
        String::new()
    }))?;
    let store = cache.clone();
    object.set("deleteMemory", Func::new(move |key: String| store.delete(&key, true)))?;

    let store = cache.clone();
    let get_memory = Func::new(move |ctx, key| memory_value(&store, ctx, key));
    object.set("getFromMemory", get_memory)?;
    let getter: rquickjs::Function<'_> = object.get("getFromMemory")?;
    object.set("getMemory", getter)?;

    let put_memory = Func::new(move |key: String, value: Value<'_>| -> bool {
        let Some(text) = value.ctx().json_stringify(value.clone()).ok().flatten()
            .and_then(|json| json.to_string().ok()) else { return false; };
        if text.len() > MAX_VALUE { return false; }
        let Ok(parsed) = serde_json::from_str(&text) else { return false; };
        cache.put_memory(key, parsed)
    });
    object.set("putMemory", put_memory)?;
    let setter: rquickjs::Function<'_> = object.get("putMemory")?;
    object.set("putFromMemory", setter)?;
    Ok(object)
}

fn memory_value<'js>(cache: &Cache, ctx: Ctx<'js>, key: String) -> rquickjs::Result<Option<Value<'js>>> {
    cache.get(key, Layer::Memory, false)
        .map(|value| ctx.json_parse(value.to_string()))
        .transpose()
}
