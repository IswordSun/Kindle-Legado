//! Login headers set by a source script live only for the current app session.
//! They are independent of form fields, book variables and HTTP cookie jars.
use super::SourceFile;
use reqwest::{header::{HeaderName, HeaderValue}, redirect::Policy, Url};
use rquickjs::{function::Func, Object};
use std::collections::{HashMap, HashSet};
use std::sync::{LazyLock, Mutex};

const LIMIT: usize = 16 * 1024;
static LOCAL: LazyLock<Mutex<HashMap<String, String>>> = LazyLock::new(Mutex::default);

fn read(source: &str) -> Option<String> {
    if source.is_empty() { return None; }
    let raw = match SourceFile::open("KL_SOURCE_SESSION", "login", source) {
        Some(file) => serde_json::from_slice::<String>(&file.read(2 * LIMIT + 2).ok()?).ok()?,
        None => LOCAL.lock().ok()?.get(source)?.clone(),
    };
    (!raw.is_empty() && raw.len() <= LIMIT).then_some(raw)
}

// Some scripts store an opaque token for their own use. Only a validated
// JSON object can supply automatic HTTP headers. Never send a partial map.
fn fields(raw: &str) -> Option<Vec<(String, String)>> {
    if !raw.trim_start().starts_with('{') { return Some(Vec::new()); }
    let values: HashMap<String, String> = serde_json::from_str(raw).ok()?;
    let mut names = HashSet::new();
    for (name, value) in &values {
        let key = HeaderName::from_bytes(name.as_bytes()).ok()?;
        if matches!(key.as_str(), "host" | "proxy" | "proxy-authorization" | "proxy-connection"
            | "content-length" | "connection" | "transfer-encoding" | "upgrade" | "te" | "trailer")
            || !names.insert(key) || HeaderValue::from_str(value).is_err()
        {
            return None;
        }
    }
    Some(values.into_iter().collect())
}

fn store(source: &str, raw: &str) -> Option<()> {
    if source.is_empty() || raw.len() > LIMIT || raw.contains(['\r', '\n', '\0']) { return None; }
    fields(raw)?;
    if let Some(file) = SourceFile::open("KL_SOURCE_SESSION", "login", source) {
        let _lock = file.lock().ok()?;
        if raw.is_empty() {
            return match std::fs::remove_file(&file.file) {
                Ok(()) => Some(()),
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => Some(()),
                Err(_) => None,
            };
        }
        let bytes = serde_json::to_vec(raw).ok()?;
        if bytes.len() > 2 * LIMIT + 2 { return None; }
        if file.read(2 * LIMIT + 2).ok()? != bytes { file.publish(&bytes).ok()?; }
    } else {
        let mut local = LOCAL.lock().ok()?;
        if raw.is_empty() { local.remove(source); }
        else { local.insert(source.to_owned(), raw.to_owned()); }
    }
    Some(())
}

pub(crate) fn install(object: &Object<'_>, source: String) -> rquickjs::Result<()> {
    let reader = source.clone();
    object.set("getLoginHeader", Func::new(move || read(&reader)))?;
    object.set("__saveLoginHeader", Func::new(move |raw: String| store(&source, &raw).is_some()))
}

// Use the final URL after script rewriting. A different scheme, host or
// effective port never inherits credentials, even on the same machine.
pub(crate) fn for_request(source: &str, target: &str) -> Vec<(String, String)> {
    let Some(raw) = read(source) else { return Vec::new() };
    let (Ok(base), Ok(url)) = (Url::parse(source), Url::parse(target)) else { return Vec::new() };
    if !matches!(url.scheme(), "http" | "https") || url.origin() != base.origin()
        || !url.username().is_empty() || url.password().is_some() {
        return Vec::new();
    }
    fields(&raw).unwrap_or_default()
}

// reqwest removes standard credentials on a host change, but source-defined
// fields can have arbitrary names. Limit only clients carrying login headers.
pub(crate) fn redirects() -> Policy {
    Policy::custom(|attempt| {
        if attempt.previous().len() > 10 {
            attempt.error("too many login redirects")
        } else if attempt.previous().first().is_some_and(|first| first.origin() == attempt.url().origin())
            && attempt.url().username().is_empty() && attempt.url().password().is_none() {
            attempt.follow()
        } else {
            attempt.stop()
        }
    })
}
