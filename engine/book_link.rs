use super::{binding_toc, covers, json, json_source_name, plain_intro, read_shelf, BookBinding,
            Deserialize, Error, Path, ReaderCore, Value, SEARCH_CONCURRENCY};
use futures::{stream, StreamExt};
use regex::{Regex, RegexBuilder};
use reqwest::Url;
use std::cmp::Reverse;
use std::sync::LazyLock;
use tokio::time::{timeout, timeout_at, Duration, Instant};

const LINK_LIMIT: usize = 4095;
static WEB_START: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"(?i)https?://").unwrap());

fn web_url(text: &str) -> Option<Url> {
    let mut url = Url::parse(text).ok()?;
    if !matches!(url.scheme(), "http" | "https") || !url.has_host() ||
        !url.username().is_empty() || url.password().is_some() {
        return None;
    }
    url.set_fragment(None);
    (url.as_str().len() <= LINK_LIMIT).then_some(url)
}

fn pasted_url(text: &str) -> Option<Url> {
    if text.len() > LINK_LIMIT { return None; }
    WEB_START.find_iter(text).find_map(|start| {
        let rest = &text[start.start()..];
        let end = rest.find(|ch: char| ch.is_whitespace() ||
            matches!(ch, '<' | '>' | '"' | '“' | '”' | '《' | '》' | '「' | '」' | '【' | '】' | '，' | '。' | '；'))
            .unwrap_or(rest.len());
        let mut candidate = &rest[..end];
        if text[..start.start()].ends_with('(') {
            candidate = candidate.strip_suffix(')').unwrap_or(candidate);
        }
        web_url(candidate)
    })
}

fn site_host(host: &str) -> &str {
    ["www.", "m.", "mobile."].into_iter().find_map(|prefix| host.strip_prefix(prefix)).unwrap_or(host)
}

fn affinity(a: &Url, b: &Url) -> u8 {
    if a.port() != b.port() { return 0; }
    match (a.host_str(), b.host_str()) {
        (Some(a), Some(b)) if a == b => 2,
        (Some(a), Some(b)) if site_host(a) == site_host(b) => 1,
        _ => 0,
    }
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct LinkRule {
    book_url_pattern: Option<String>,
}

async fn link_score(core: &ReaderCore, file: &str, urls: &[String], url: &Url) -> u8 {
    let site = urls.iter().filter_map(|candidate| web_url(candidate))
        .map(|candidate| affinity(url, &candidate)).max().unwrap_or(0);
    let pattern = core.read_source(file, None).await.ok()
        .and_then(|rule| serde_json::from_str::<LinkRule>(&rule).ok())
        .and_then(|rule| rule.book_url_pattern)
        .filter(|pattern| !pattern.is_empty() && pattern.len() <= LINK_LIMIT)
        .and_then(|pattern| RegexBuilder::new(&format!(r"\A(?:{pattern})\z")).size_limit(512 * 1024).build().ok());
    match pattern {
        // Share links can carry an extra query string after a valid book path.
        Some(pattern) if pattern.is_match(url.as_str()) ||
            url.as_str().split_once('?').is_some_and(|(base, _)| pattern.is_match(base)) => 3 + site,
        Some(_) => 0,
        None => site,
    }
}

pub(super) async fn preview(core: &ReaderCore, state: &Path, text: &str) -> Result<Value, Box<dyn Error>> {
    let Some(url) = pasted_url(text) else { return Ok(json!({"status":"invalid"})); };
    let deadline = Instant::now() + Duration::from_secs(21);
    let books = read_shelf(state)?;
    let available = core.list_sources().await?;
    let jobs = stream::iter(available.into_iter().filter(|item| item.enabled &&
        json_source_name(&item.file_name).is_ok())).map(|source| {
        let (url, books) = (&url, &books);
        async move {
            let existing = books.iter().any(|book| std::iter::once(&book.binding).chain(&book.previous_bindings)
                .any(|row| row.source == source.file_name && web_url(&row.book_url).as_ref() == Some(url)));
            let score = if existing { 6 } else { link_score(core, &source.file_name, &source.urls, url).await };
            (score, source)
        }
    }).buffer_unordered(SEARCH_CONCURRENCY);
    let mut ranked = Vec::new();
    let mut jobs = std::pin::pin!(jobs);
    while let Ok(Some((score, source))) = timeout_at(deadline, jobs.next()).await {
        if score != 0 { ranked.push((score, source)); }
    }
    if ranked.is_empty() { return Ok(json!({"status":"unmatched"})); }
    ranked.sort_by(|(a, first), (b, second)| Reverse(a).cmp(&Reverse(b))
        .then_with(|| first.name.cmp(&second.name)).then_with(|| first.file_name.cmp(&second.file_name)));
    let probes = stream::iter(ranked).map(|(_, source)| {
        let url = &url;
        async move {
            timeout(Duration::from_secs(8), async {
                let detail = core.book_info(&source.file_name, url.as_str(), None).await.ok()?;
                let name = detail.name.trim();
                if name.is_empty() || name.contains('\0') { return None; }
                let toc_url = detail.toc_url.as_deref().filter(|toc| !toc.trim().is_empty()).unwrap_or(url.as_str());
                let binding = BookBinding { source: source.file_name, book_url: url.to_string(), toc_url: toc_url.to_owned() };
                binding.validate().ok()?;
                let chapters = binding_toc(core, state, &binding, super::reading_info(name, &detail.author)).await.ok()?;
                Some((source.name, binding, detail, chapters.len()))
            }).await.ok().flatten()
        }
    }).buffered(SEARCH_CONCURRENCY);
    let mut probes = std::pin::pin!(probes);
    while let Ok(Some(result)) = timeout_at(deadline, probes.next()).await {
        let Some((source_name, binding, detail, chapters)) = result else { continue; };
        let current = read_shelf(state)?;
        let owned = current.iter().any(|book| book.owns(&binding) ||
            std::iter::once(&book.binding).chain(&book.previous_bindings).any(|row|
                row.source == binding.source && web_url(&row.book_url).as_ref() == Some(&url)));
        let label = |value: &str| {
            let value = value.trim();
            value[..value.floor_char_boundary(255)].replace('\0', "")
        };
        let mut result = json!({
            "status":"matched", "source":binding.source, "sourceName":label(&source_name),
            "bookUrl":binding.book_url, "tocUrl":binding.toc_url, "name":label(&detail.name),
            "author":label(&detail.author), "intro":detail.intro.as_deref().and_then(plain_intro),
            "chapters":chapters, "onShelf":owned,
        });
        if let Some(cover) = detail.cover_url {
            if let Ok(Some(file)) = timeout(Duration::from_secs(2), covers::download(core, url.as_str(), &cover)).await {
                result["coverFile"] = file.into();
            }
        }
        return Ok(result);
    }
    Ok(json!({"status":"unavailable"}))
}
