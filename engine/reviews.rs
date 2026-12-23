use encoding_rs::GB18030;
use futures::{stream, StreamExt};
use reqwest::{Client, Url};
use scraper::{ElementRef, Html, Selector};
use serde::Serialize;
use serde_json::{json, Value};
use std::collections::{BTreeMap, BTreeSet};
use std::error::Error;
use std::fs;
use std::path::Path;
use std::sync::LazyLock;
use std::time::Duration;

const ORIGIN: &str = "https://www.jjwxc.net";
const MAX_BODY: usize = 2 * 1024 * 1024;
const PER_PAGE: u32 = 20; // Matches KL_COMMENT_BATCH_SIZE in native/reviews.c.
const REPLIES_PER_PAGE: u32 = 10; // Matches KL_REPLY_BATCH_SIZE in native/reviews.c.
const EMOJI_FILE_LIMIT: usize = 64 * 1024;
const EMOJI_EDGE_LIMIT: u32 = 128;

pub(crate) struct ChapterLink {
    novel: u32,
    chapter: Option<u32>,
}

impl ChapterLink {
    pub(crate) fn book_id(&self) -> Option<u32> {
        self.chapter.is_none().then_some(self.novel)
    }

    pub(crate) fn parse(raw: &str) -> Result<Self, Box<dyn Error>> {
        let url = Url::parse(raw)?;
        if !matches!(url.scheme(), "http" | "https") || !url.username().is_empty() ||
            url.password().is_some() || url.port().is_some() {
            return Err("invalid Jinjiang URL".into());
        }
        let parse = |value: &str| value.parse::<u32>().ok().filter(|&id| id > 0);
        let (novel, chapter) = match (url.host_str(), url.path()) {
            (Some("m.jjwxc.net"), path) => {
                let mut parts = path.trim_end_matches('/').split('/');
                if parts.next() != Some("") || parts.next() != Some("book2") {
                    return Err("invalid Jinjiang book path".into());
                }
                let novel = parts.next().and_then(parse);
                let chapter = match parts.next() {
                    Some(value) => Some(parse(value).ok_or("invalid Jinjiang chapter")?),
                    None => None,
                };
                if parts.next().is_some() { return Err("invalid Jinjiang chapter path".into()); }
                (novel, chapter)
            }
            (Some("www.jjwxc.net"), "/onebook.php") => {
                let mut novel = None;
                let mut chapter = None;
                for (key, value) in url.query_pairs() {
                    match key.as_ref() {
                        "novelid" => novel = parse(&value),
                        "chapterid" => chapter = Some(parse(&value).ok_or("invalid Jinjiang chapter")?),
                        _ => (),
                    }
                }
                (novel, chapter)
            }
            _ => return Err("comments unavailable for this source".into()),
        };
        Ok(Self { novel: novel.ok_or("invalid Jinjiang book")?, chapter })
    }

    fn referer(&self) -> String {
        let mut url = format!("{ORIGIN}/onebook.php?novelid={}", self.novel);
        if let Some(chapter) = self.chapter { url.push_str(&format!("&chapterid={chapter}")); }
        url
    }
}

pub(super) fn client() -> Result<Client, reqwest::Error> {
    Client::builder().user_agent("Mozilla/5.0").connect_timeout(Duration::from_secs(5))
        .timeout(Duration::from_secs(10)).redirect(reqwest::redirect::Policy::none()).build()
}

pub(super) async fn read(client: &Client, url: &str, referer: &str) -> Result<Vec<u8>, Box<dyn Error>> {
    read_limited(client, url, referer, MAX_BODY).await
}

async fn read_limited(client: &Client, url: &str, referer: &str, limit: usize) -> Result<Vec<u8>, Box<dyn Error>> {
    let mut response = client.get(url).header("Referer", referer).send().await?.error_for_status()?;
    if !response.status().is_success() {
        return Err("redirected comment request".into());
    }
    let mut body = Vec::new();
    while let Some(chunk) = response.chunk().await? {
        if chunk.len() > limit - body.len() { return Err("comment response too large".into()); }
        body.extend_from_slice(&chunk);
    }
    Ok(body)
}

pub(super) fn number(value: &Value) -> Option<u32> {
    value.as_str().and_then(|s| s.parse().ok()).or_else(|| value.as_u64()?.try_into().ok())
}

fn json_data(raw: &[u8]) -> Result<Value, Box<dyn Error>> {
    let mut reply: Value = serde_json::from_slice(raw)?;
    if number(&reply["code"]) != Some(200) { return Err("Jinjiang comments unavailable".into()); }
    Ok(reply["data"].take())
}

fn whitespace(c: char) -> bool { c.is_whitespace() || matches!(c, '\u{200b}' | '\u{feff}') }

fn paragraph_offsets(body: &str, desktop: &Html) -> Option<Vec<usize>> {
    let selector = Selector::parse("#paragraph_comment_content").unwrap();
    let content = desktop.select(&selector).next()?;
    let mut web = Vec::new();
    let mut current = String::new();
    for node in content.children() {
        if let Some(text) = node.value().as_text() {
            current.extend(text.chars().filter(|&c| !whitespace(c)));
        } else if let Some(element) = ElementRef::wrap(node) {
            if element.value().name() == "br" {
                if !current.is_empty() { web.push(std::mem::take(&mut current)); }
            } else {
                for text in element.text() { current.extend(text.chars().filter(|&c| !whitespace(c))); }
            }
        }
    }
    if !current.is_empty() { web.push(current); }
    let mut starts = 0;
    let mut offsets = Vec::new();
    for line in body.split_inclusive('\n') {
        let end = line.trim_end_matches(whitespace).len();
        if end != 0 {
            if !line.chars().filter(|&c| !whitespace(c)).eq(web.get(offsets.len())?.chars()) { return None; }
            offsets.push(starts + end);
        }
        starts += line.len();
    }
    (offsets.len() == web.len()).then_some(offsets)
}

pub(super) fn document_hash(body: &str) -> String {
    let hash = body.bytes().fold(14695981039346656037u64, |hash, byte| {
        (hash ^ u64::from(byte)).wrapping_mul(1099511628211)
    });
    format!("{hash:016x}")
}

pub(crate) async fn marks(link: ChapterLink, body: &str) -> Result<Value, Box<dyn Error>> {
    let chapter = link.chapter.ok_or("chapter required for paragraph comments")?;
    let client = client()?;
    let referer = link.referer();
    let url = format!("{ORIGIN}/app.jjwxc/Pc/comment/getNovelParagraphCommentNum?novelid={}&chapterid={chapter}", link.novel);
    let data = json_data(&read(&client, &url, &referer).await?)?;
    let rows = data.as_array().ok_or("invalid Jinjiang paragraph counts")?;
    let counts: BTreeMap<_, _> = rows.iter().filter_map(|row| {
        let id = number(&row["paragraph_id"])?;
        let count = number(&row["comment_total"])?;
        (id > 0 && count > 0).then_some((id, count))
    }).collect();
    let hash = document_hash(body);
    if counts.is_empty() { return Ok(json!({"document": hash, "marks": []})); }
    let bytes = read(&client, &referer, &referer).await?;
    let (text, _, _) = GB18030.decode(&bytes);
    let offsets = paragraph_offsets(body, &Html::parse_document(&text));
    let marks: Vec<_> = counts.into_iter().filter_map(|(id, count)| {
        let end = offsets.as_ref()?.get(id as usize - 1)?;
        Some(json!({"id": id, "end": end, "count": count}))
    }).collect();
    Ok(json!({"document": hash, "marks": marks}))
}

#[derive(Serialize)]
struct Comment {
    #[serde(skip_serializing_if = "Option::is_none")]
    id: Option<u32>,
    author: String,
    body: String,
    time: String,
    replies: u32,
    #[serde(rename = "bodyTruncated")]
    body_truncated: bool,
}

fn cache_emoji_file(path: &Path, bytes: &[u8]) -> std::io::Result<()> {
    let temp = path.with_extension(format!("tmp-{}", std::process::id()));
    let result = fs::write(&temp, bytes).and_then(|_| fs::rename(&temp, path));
    if result.is_err() { let _ = fs::remove_file(temp); }
    result
}

fn valid_emoji_png(bytes: &[u8]) -> bool {
    bytes.len() <= EMOJI_FILE_LIMIT && bytes.starts_with(b"\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR") &&
        bytes.get(16..24).is_some_and(|dimensions| {
            dimensions.chunks_exact(4).all(|size| (1..=EMOJI_EDGE_LIMIT).contains(&u32::from_be_bytes(size.try_into().unwrap())))
        }) && bytes.ends_with(b"\x00\x00\x00\x00IEND\xae\x42\x60\x82")
}

fn emoji_filename(url: &Url) -> Option<&str> {
    if url.scheme() != "https" || url.host_str() != Some("i9-static.jjwxc.net") || url.port().is_some() ||
        !url.username().is_empty() || url.password().is_some() { return None; }
    let name = url.path().strip_prefix("/tmp/emoji/")?;
    let stem = name.strip_suffix(".png")?;
    (!stem.is_empty() && name.len() <= 63 && stem.bytes().all(|c| c.is_ascii_alphanumeric() || matches!(c, b'_' | b'-'))).then_some(name)
}

async fn emoji_catalog(client: &Client, cache: &Path) -> Option<Value> {
    let path = cache.join("catalog.json");
    let cached = fs::read(&path).ok().filter(|bytes| bytes.len() <= MAX_BODY);
    let fresh = fs::metadata(&path).ok().and_then(|meta| meta.modified().ok())
        .and_then(|modified| modified.elapsed().ok()).is_some_and(|age| age < Duration::from_secs(24 * 3600));
    if fresh {
        if let Some(data) = cached.as_deref().and_then(|raw| json_data(raw).ok()) { return Some(data); }
    }
    let url = format!("{ORIGIN}/app.jjwxc/Pc/Emoji/getList");
    if let Ok(Ok(raw)) = tokio::time::timeout(Duration::from_secs(2), read(client, &url, ORIGIN)).await {
        if let Ok(data) = json_data(&raw) {
            if data.is_array() {
                let _ = cache_emoji_file(&path, &raw);
                return Some(data);
            }
        }
    }
    cached.as_deref().and_then(|raw| json_data(raw).ok())
}

async fn comment_emoji(client: &Client, state: &Path, items: &[Comment], referer: &str) -> Vec<Value> {
    if !items.iter().any(|item| item.body.contains('[')) { return Vec::new(); }
    let shortcode = regex::Regex::new(r"\[([^\[\]\r\n]{1,20})\]").unwrap();
    let tags: BTreeSet<_> = items.iter().flat_map(|item| shortcode.captures_iter(&item.body))
        .filter_map(|tag| tag.get(1).map(|name| name.as_str())).collect();
    if tags.is_empty() { return Vec::new(); }
    let cache = state.join("review-emoji");
    if fs::create_dir_all(&cache).is_err() { return Vec::new(); }
    let Some(data) = emoji_catalog(client, &cache).await else { return Vec::new(); };
    let Some(groups) = data.as_array() else { return Vec::new(); };
    let catalog: BTreeMap<_, _> = groups.iter().filter_map(|group| group["emoji_list"].as_array())
        .flatten().filter_map(|entry| Some((entry["emoji_name"].as_str()?, entry["emoji_url"].as_str()?))).collect();
    let downloads = stream::iter(tags.into_iter().filter_map(|name| {
        let url = Url::parse(catalog.get(name)?).ok()?;
        Some((name, url))
    }).take(128)).map(|(name, url)| {
        let cache = &cache;
        async move {
            let filename = emoji_filename(&url)?;
            let path = cache.join(filename);
            if !fs::read(&path).ok().is_some_and(|bytes| valid_emoji_png(&bytes)) {
                let bytes = read_limited(client, url.as_str(), referer, EMOJI_FILE_LIMIT).await.ok()?;
                if !valid_emoji_png(&bytes) { return None; }
                cache_emoji_file(&path, &bytes).ok()?;
            }
            Some(json!({"tag": format!("[{name}]"), "file": filename}))
        }
    }).buffer_unordered(6);
    futures::pin_mut!(downloads);
    let deadline = tokio::time::Instant::now() + Duration::from_secs(3);
    let mut icons = Vec::new();
    while let Ok(Some(icon)) = tokio::time::timeout_at(deadline, downloads.next()).await {
        icons.extend(icon);
    }
    icons
}

fn tidy(text: &str, limit: usize) -> String {
    text.split_whitespace().collect::<Vec<_>>().join(" ").chars().take(limit).collect()
}

fn field(element: ElementRef<'_>, rule: &Selector, limit: usize) -> String {
    element.select(rule).next().map_or_else(String::new, |child| tidy(&child.text().collect::<String>(), limit))
}

pub(super) fn comment_body(element: ElementRef<'_>, escaped_breaks: bool) -> (String, bool) {
    let mut raw = String::new();
    for node in element.descendants().skip(1) {
        if let Some(text) = node.value().as_text() {
            if !node.parent().and_then(ElementRef::wrap).is_some_and(|parent| {
                matches!(parent.value().name(), "script" | "style")
            }) {
                raw.extend(text.chars().filter(|c| !c.is_control() || c.is_whitespace()));
            }
        } else if node.value().as_element().is_some_and(|tag| {
            matches!(tag.name(), "br" | "p" | "div" | "li" | "blockquote")
        }) {
            raw.push('\n');
        }
    }
    // In JSON comments and replies, Jinjiang also sends HTML-escaped <br> tags.
    static ESCAPED_BREAK: LazyLock<regex::Regex> =
        LazyLock::new(|| regex::Regex::new(r"(?i)<br[ \t]*/?[ \t]*>").unwrap());
    let text = if escaped_breaks { ESCAPED_BREAK.replace_all(&raw, "\n") } else { raw.into() };
    let body = text.lines().map(|line| tidy(line, usize::MAX))
        .filter(|line| !line.is_empty()).collect::<Vec<_>>().join("\n");
    (body, false)
}

async fn paragraph_comments(client: &Client, state: &Path, link: &ChapterLink, paragraph: u32, page: u32)
    -> Result<Value, Box<dyn Error>> {
    let chapter = link.chapter.ok_or("chapter required for paragraph comments")?;
    let offset = (page - 1).checked_mul(PER_PAGE).ok_or("invalid comments offset")?;
    let url = format!("{ORIGIN}/app.jjwxc/Pc/comment/getCommentList?novelId={}&chapterId={chapter}&paragraph_id={paragraph}&offset={offset}&limit={PER_PAGE}", link.novel);
    let data = json_data(&read(client, &url, &link.referer()).await?)?;
    let rows = data["commentList"].as_array().ok_or("invalid Jinjiang comments")?;
    let items: Vec<_> = rows.iter().take(PER_PAGE as usize).filter_map(|row| {
        if number(&row["paragraph_id"]) != Some(paragraph) { return None; }
        let html = Html::parse_fragment(row["commentBody"].as_str()?);
        let (body, body_truncated) = comment_body(html.root_element(), true);
        (!body.is_empty()).then(|| Comment {
            id: number(&row["commentId"]).filter(|id| *id > 0),
            body, body_truncated, author: tidy(row["commentAuthor"].as_str().unwrap_or(""), 48),
            time: tidy(row["commentDate"].as_str().unwrap_or(""), 32),
            replies: number(&row["replyTotal"]).unwrap_or(0),
        })
    }).collect();
    let total = number(&data["commentTotal"]);
    let more = offset.saturating_add(rows.len() as u32) < total.unwrap_or(0);
    let emoji = comment_emoji(client, state, &items, &link.referer()).await;
    Ok(json!({"items": items, "more": more, "total": total, "emoji": emoji}))
}

pub(crate) async fn replies(state: &Path, link: ChapterLink, comment: u32, page: u32) -> Result<Value, Box<dyn Error>> {
    let chapter = link.chapter.ok_or("chapter required for paragraph replies")?;
    if comment == 0 { return Err("invalid comment ID".into()); }
    let offset = page.checked_sub(1).and_then(|page| page.checked_mul(REPLIES_PER_PAGE))
        .ok_or("invalid replies page")?;
    let url = format!("{ORIGIN}/app.jjwxc/Pc/comment/getReplyList?novelid={}&chapterid={chapter}&commentid={comment}&offset={offset}&limit={REPLIES_PER_PAGE}&formatter=app", link.novel);
    let client = client()?;
    let data = json_data(&read(&client, &url, &link.referer()).await?)?;
    let rows = data.as_array().or_else(|| data["replyList"].as_array()).ok_or("invalid Jinjiang replies")?;
    let items: Vec<_> = rows.iter().take(REPLIES_PER_PAGE as usize).map(|row| {
        let html = Html::parse_fragment(row["replyBody"].as_str().unwrap_or(""));
        let (body, body_truncated) = comment_body(html.root_element(), true);
        Comment {
            id: None,
            body: if body.is_empty() { "（这条回复没有可显示的文字）".into() } else { body },
            body_truncated,
            author: tidy(row["replyAuthor"].as_str().unwrap_or(""), 48),
            time: tidy(row["replyDate"].as_str().unwrap_or(""), 32),
            replies: 0,
        }
    }).collect();
    let emoji = comment_emoji(&client, state, &items, &link.referer()).await;
    Ok(json!({"items": items, "more": rows.len() >= REPLIES_PER_PAGE as usize, "emoji": emoji}))
}

pub(crate) async fn comments(state: &Path, link: ChapterLink, paragraph: u32, page: u32) -> Result<Value, Box<dyn Error>> {
    if page == 0 { return Err("invalid comments page".into()); }
    let client = client()?;
    if paragraph != 0 { return paragraph_comments(&client, state, &link, paragraph, page).await; }
    let mut url = format!("{ORIGIN}/comment.php?novelid={}", link.novel);
    if let Some(chapter) = link.chapter { url.push_str(&format!("&chapterid={chapter}")); }
    url.push_str(&format!("&page={page}"));
    let bytes = read(&client, &url, &link.referer()).await?;
    let (text, _, _) = GB18030.decode(&bytes);
    let doc = Html::parse_document(&text);
    let root = Selector::parse(&format!("#comments_{}", link.novel)).unwrap();
    let root = doc.select(&root).next().ok_or("Jinjiang comment list unavailable")?;
    let rows = Selector::parse(":scope > div[data-commentid]").unwrap();
    let body = Selector::parse(".readbody").unwrap();
    let author = Selector::parse(".redcommentreaderid").unwrap();
    let replies = Selector::parse(".reply_toggle[rel]").unwrap();
    let time = regex::Regex::new(r"\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}")?;
    let bar = Selector::parse(".tdtitle").unwrap();
    let items: Vec<_> = root.select(&rows).take(100).filter_map(|row| {
        let (body, body_truncated) = comment_body(row.select(&body).next()?, false);
        (!body.is_empty()).then(|| Comment {
            id: None,
            body, body_truncated, author: field(row, &author, 48),
            time: time.find(&field(row, &bar, 512)).map_or_else(String::new, |m| m.as_str().to_owned()),
            replies: row.select(&replies).next().and_then(|r| r.attr("rel")?.parse().ok()).unwrap_or(0),
        })
    }).collect();
    let links = Selector::parse("a[href*='page=']").unwrap();
    let current = Url::parse(&url)?;
    let more = doc.select(&links).filter_map(|a| current.join(a.attr("href")?).ok())
        .any(|u| u.host_str() == current.host_str() && u.path() == current.path() &&
             current.query_pairs().filter(|(key, _)| key != "page")
                 .all(|pair| u.query_pairs().any(|candidate| candidate == pair)) &&
             u.query_pairs().any(|(key, value)| key == "page" && value.parse::<u32>().ok() == page.checked_add(1)));
    let mut total = None;
    if link.chapter.is_some() {
        let counts = Selector::parse(".tab > span > .redtext").unwrap();
        total = doc.select(&counts).nth(1).and_then(|el| el.text().collect::<String>().trim().parse::<u32>().ok());
    } else if page == 1 && more {
        // The book-wide list exposes up to 100 recent reviews and reports only the last page number.
        let pager = Selector::parse("#pageNum[data-maxpage]").unwrap();
        let last = doc.select(&pager).next().and_then(|el| el.attr("data-maxpage")?.parse::<u32>().ok());
        if let Some(last) = last.filter(|last| (2..=5).contains(last)) {
            let mut end = current.clone();
            end.set_query(Some(&format!("novelid={}&page={last}", link.novel)));
            if let Ok(bytes) = read(&client, end.as_str(), &link.referer()).await {
                let (text, _, _) = GB18030.decode(&bytes);
                let doc = Html::parse_document(&text);
                let root = Selector::parse(&format!("#comments_{}", link.novel)).unwrap();
                total = doc.select(&root).next().map(|el| {
                    (last - 1) * PER_PAGE + el.select(&rows).filter(|row| row.select(&body).next().is_some()).count() as u32
                });
            }
        }
    }
    Ok(json!({"items": items, "more": more, "total": total}))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn jinjiang_json_preserves_real_and_escaped_line_breaks() {
        let markup = "第一行&lt;br&gt;第二行&lt;BR /&gt;第三行<br>😋[撒花]&lt;p&gt;<script>隐藏</script>";
        let fragment = Html::parse_fragment(markup);
        assert_eq!(comment_body(fragment.root_element(), true),
                   ("第一行\n第二行\n第三行\n😋[撒花]<p>".into(), false));
        assert_eq!(comment_body(fragment.root_element(), false),
                   ("第一行<br>第二行<BR />第三行\n😋[撒花]<p>".into(), false));
    }
}
