//! Explicit script changes affect both request clients for this book source.
//! Automatic Set-Cookie processing stays local to the receiving transport.
use super::{jar, request_cookies, SessionJar, COOKIE_COUNT_LIMIT, COOKIE_LIMIT, REQUEST_COOKIE_LIMIT};
use cookie_store::CookieStore;
use reqwest::Url;
use rquickjs::{function::{Func, Opt}, Ctx, Function, Object};
use std::{cell::OnceCell, collections::BTreeMap, io, rc::Rc, sync::Arc};

type Jars = [Arc<SessionJar>; 2];

struct Scope {
    source: String,
    reuse: bool,
    jars: OnceCell<Option<Jars>>,
}

type Pairs<'a> = BTreeMap<&'a str, &'a str>;

enum Change<'a> {
    Set(Pairs<'a>),
    Merge(Pairs<'a>),
    Remove(Option<&'a str>),
}

fn address(site: &str) -> Option<Url> {
    let site = site.trim();
    let url = if site.contains("://") {
        Url::parse(site).ok()?
    } else {
        Url::parse(&format!("https://{}", site.trim_start_matches('.'))).ok()?
    };
    (matches!(url.scheme(), "http" | "https") && url.has_host()
        && url.username().is_empty() && url.password().is_none()).then_some(url)
}

// A script supplies a Cookie request header, not a list of Set-Cookie headers.
// Parse the whole change before replacing any saved state.
fn pairs(header: &str) -> Option<Pairs<'_>> {
    if header.len() > REQUEST_COOKIE_LIMIT || header.contains(['\r', '\n']) {
        return None;
    }
    let mut result = Pairs::new();
    for pair in header.split(';').map(str::trim).filter(|s| !s.is_empty()) {
        let (name, value) = pair.split_once('=')?;
        let (name, value) = (name.trim(), value.trim());
        if !valid_pair(name, value) { return None; }
        result.insert(name, value);
        if result.len() > COOKIE_COUNT_LIMIT { return None; }
    }
    Some(result)
}

fn valid_pair(name: &str, value: &str) -> bool {
    !name.is_empty() && name.len() + value.len() + 1 <= COOKIE_LIMIT
        && name.bytes().all(|c| c.is_ascii_alphanumeric() || b"!#$%&'*+-.^_`|~".contains(&c))
        && value.bytes().all(|c| (0x20..=0x7e).contains(&c) && c != b';')
}

impl Scope {
    fn jars(&self) -> Option<&Jars> {
        self.jars.get_or_init(|| Some([
            jar("page", &self.source, self.reuse)?,
            jar("javascript", &self.source, self.reuse)?,
        ])).as_ref()
    }

    fn get(&self, site: &str, key: Option<&str>) -> Option<String> {
        let url = address(site)?;
        let mut fields = BTreeMap::new();
        for jar in self.jars()? {
            let store = jar.read().ok()?;
            for cookie in request_cookies(&store, &url) {
                if cookie.http_only() == Some(true) { continue; }
                let size = cookie.path.len();
                let entry = fields.entry(cookie.name().to_owned()).or_insert((0, String::new()));
                if size >= entry.0 { *entry = (size, cookie.value().to_owned()); }
            }
        }
        if let Some(name) = key.filter(|s| !s.is_empty()) {
            return fields.remove(name).map(|(_, value)| value);
        }
        let value = fields.into_iter().map(|(k, (_, v))| format!("{k}={v}"))
            .collect::<Vec<_>>().join("; ");
        (value.len() <= REQUEST_COOKIE_LIMIT).then_some(value)
    }

    fn change(&self, site: &str, change: Change<'_>) -> bool {
        let (Some(url), Some([page, script])) = (address(site), self.jars()) else { return false };
        // Always lock page first. Concurrent scripts must apply their edits
        // in the same order to both jars. Validate both before publishing.
        page.update(|store| {
            let changed = change.apply(store, &url)?;
            if changed { SessionJar::encode(store)?; }
            script.update(|other| change.apply(other, &url))?;
            Ok(changed)
        }).is_ok()
    }
}

impl Change<'_> {
    fn apply(&self, store: &mut CookieStore, url: &Url) -> io::Result<bool> {
        let fields = match self {
            Self::Set(values) | Self::Merge(values) => Some(values),
            Self::Remove(_) => None,
        };
        let secure = url.scheme() == "https";
        let mut remove = Vec::new();
        for cookie in store.iter_unexpired().filter(|c| c.domain.matches(url)) {
            let name = cookie.name();
            let replacing = fields.is_some_and(|values| values.contains_key(name));
            if cookie.http_only() == Some(true) || (!secure && cookie.secure() == Some(true)) {
                if replacing { return Err(io::Error::other("protected cookie")); }
                continue;
            }
            if !cookie.matches(url) { continue; }
            let selected = match self {
                Self::Set(_) => true,
                Self::Merge(_) => replacing,
                Self::Remove(key) => key.is_none_or(|key| key == name),
            };
            if selected {
                if let Some(domain) = cookie.domain.as_cow() {
                    remove.push((domain.into_owned(), cookie.path.to_string(), name.to_owned()));
                }
            }
        }
        for (domain, path, name) in &remove { store.remove(domain, path, name); }
        if let Some(fields) = fields {
            for (name, value) in fields {
                let suffix = if secure { "; Secure" } else { "" };
                store.parse(&format!("{name}={value}; Path=/{suffix}"), url)
                    .map_err(|_| io::Error::other("invalid script cookie"))?;
            }
        }
        Ok(!remove.is_empty() || fields.is_some_and(|v| !v.is_empty()))
    }
}

pub(crate) fn install<'js>(
    ctx: &Ctx<'js>, java: &Object<'js>, source: String, reuse: bool,
) -> rquickjs::Result<()> {
    let cookie = Object::new(ctx.clone())?;
    let scope = Rc::new(Scope { source, reuse, jars: OnceCell::new() });
    let reader = scope.clone();
    let get = Function::new(ctx.clone(), move |site: String, key: Opt<Option<String>>| {
        reader.get(&site, key.0.flatten().as_deref()).unwrap_or_default()
    })?;
    cookie.set("getCookie", get.clone())?;
    cookie.set("getKey", get.clone())?;
    java.set("getCookie", get)?;
    let writer = scope.clone();
    cookie.set("setCookie", Func::new(move |site: String, header: Option<String>, value: Opt<String>| {
        let header = header.unwrap_or_default();
        if let Some(value) = value.0 {
            return valid_pair(&header, &value)
                && writer.change(&site, Change::Merge(Pairs::from([(header.as_str(), value.as_str())])));
        }
        pairs(&header).is_some_and(|values| writer.change(&site, Change::Set(values)))
    }))?;
    let merger = scope.clone();
    cookie.set("replaceCookie", Func::new(move |site: String, header: String| {
        pairs(&header).is_some_and(|values| merger.change(&site, Change::Merge(values)))
    }))?;
    let remove = Function::new(ctx.clone(), move |site: String, key: Opt<Option<String>>| {
        scope.change(&site, Change::Remove(key.0.flatten().as_deref()));
        ""
    })?;
    cookie.set("removeCookie", remove.clone())?;
    java.set("removeCookie", remove)?;
    ctx.globals().set("cookie", cookie)
}
