//! Optional illustrations selected by a text source's chapter rule.
//! The plain text owns the byte offsets. Only the matching chapter revision
//! stores the corresponding artwork. Never serialize request URLs or headers.
use crate::kindle_footnotes::Span;
use crate::model::book_source::BookSource;
use crate::service::book_service::BookService;
use crate::storage::cache::file_cache::{MAX_CHAPTER_TITLE_IMAGE_BYTES, MAX_TITLE_IMAGE_URL};
use crate::util::hash::md5_hex;
use scraper::node::Element;
use serde::{Deserialize, Serialize};
use tokio::time::{Duration, Instant};
use url::Url;

pub(crate) const MAX_PICTURES: usize = 8;
pub(crate) const MAX_ENCODED: usize = 512 * 1024;
pub(crate) const LABEL: &str = "〔插图〕";

#[derive(Clone)]
pub(crate) struct Pending {
    pub span: Span,
    address: String,
    page: String,
    join: Option<String>,
}

#[derive(Clone, Deserialize, Serialize)]
pub(crate) struct Illustration {
    #[serde(flatten)]
    pub span: Span,
    key: String,
    pub base64: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    join: Option<String>,
}

pub(crate) type ChapterPage = (String, Option<String>, Vec<Pending>);

// Splitting an inline picture onto its own row trims both sides. Keep the
// original whitespace so a text-only device sees exactly the same passage.
// None means a paragraph break, Some("") means two adjacent words.
const MAX_JOIN: usize = 48;

#[derive(Default)]
pub(crate) struct Prose {
    trailing: Option<String>,
}

impl Prose {
    pub(crate) fn append(&mut self, text: &mut String, images: &mut [Pending], fragment: &str) {
        let leading = &fragment[..fragment.len() - fragment.trim_start().len()];
        let mut gap = self.trailing.take().filter(|s| {
            s.len() + leading.len() <= MAX_JOIN && !leading.contains('\n')
        });
        if let Some(s) = &mut gap { s.push_str(leading); }
        if leading.len() == fragment.len() {
            self.trailing = gap;
            return;
        }
        if let Some(last) = images.last_mut() { last.join = gap; }
        for line in fragment.lines().map(str::trim).filter(|s| !s.is_empty()) {
            if !text.is_empty() { text.push('\n'); }
            text.push_str(line);
        }
        let trailing = &fragment[fragment.trim_end().len()..];
        self.trailing = (trailing.len() <= MAX_JOIN && !trailing.contains('\n'))
            .then(|| trailing.to_owned());
    }
}

/// A reversible map from the chapter's displayed byte offsets to the text
/// used for progress and annotations. Never search for literal labels.
pub(crate) fn anchor_edits(body: &str, pictures: &[Illustration]) -> Vec<serde_json::Value> {
    let mut edits = Vec::new();
    let mut it = pictures.iter().take(MAX_PICTURES).peekable();
    while let Some(first) = it.next() {
        let mut last = first;
        while let Some(next) = it.next_if(|next| {
            body.get(last.span.end..next.span.start) == Some("\n")
        }) {
            last = next;
        }
        let start = first.span.start.saturating_sub(1);
        let end = last.span.end.saturating_add(1).min(body.len());
        let Some(block) = body.get(start..end) else { continue; };
        if (start != 0 && !block.starts_with('\n')) || (end != body.len() && !block.ends_with('\n')) ||
           !block.trim_matches('\n').split('\n').all(|line| line == LABEL) { continue; }
        let join = if start == 0 || end == body.len() { "" } else {
            last.join.as_deref().filter(|s| s.len() <= MAX_JOIN &&
                s.chars().all(|c| c.is_whitespace() && c != '\n')).unwrap_or("\n")
        };
        edits.push(serde_json::json!({"first":start, "last":end, "join":join}));
    }
    edits
}

/// A challenge or an ad can leave a text page with nothing but an image.
/// Ignore only markers inserted by the parser, never a literal label in prose.
pub(crate) fn has_prose(text: &str, images: &[Pending]) -> bool {
    let mut offset = 0;
    for image in images {
        let span = image.span;
        if text.get(span.start..span.end) != Some(LABEL) || span.start < offset { continue; }
        if !text[offset..span.start].trim().is_empty() { return true; }
        offset = span.end;
    }
    !text[offset..].trim().is_empty()
}

// Count placements, not unique requests. A literal label written by an author
// has no matching metadata and must never turn into a download request.
pub(crate) fn missing(body: &str, images: &[Illustration]) -> usize {
    images.iter().take(MAX_PICTURES).filter(|im| {
        im.base64.is_none() && body.get(im.span.start..im.span.end) == Some(LABEL)
    }).count()
}

pub(crate) fn same_layout(a: &[Illustration], b: &[Illustration]) -> bool {
    a.len() == b.len() && a.iter().zip(b).all(|(left, right)| {
        left.span.start == right.span.start && left.span.end == right.span.end &&
            left.key == right.key && left.join == right.join
    })
}

// Resolve addresses from the source again. Check all placements before
// requesting any bytes, even when two different images share the same label.
pub(crate) fn repair_requests(
    body: &str, images: &[Illustration], pending: Vec<Pending>,
) -> Option<Vec<Pending>> {
    let mut requests = pending.into_iter()
        .filter(|p| body.get(p.span.start..p.span.end) == Some(LABEL));
    let mut gaps = Vec::new();
    for image in images {
        let p = requests.next()?;
        if p.span.start != image.span.start || p.span.end != image.span.end ||
            p.join != image.join || md5_hex(&p.address) != image.key { return None; }
        if image.base64.is_none() { gaps.push(p); }
    }
    requests.next().is_none().then_some(gaps)
}

impl Pending {
    pub(crate) fn from_tag(tag: &Element, page: &str) -> Option<Self> {
        if tag.attr("hidden").is_some() || tag.attr("aria-hidden") == Some("true") ||
            ["width", "height"].iter().any(|attr| {
                tag.attr(attr).and_then(|n| n.trim().trim_end_matches("px").parse::<u32>().ok())
                    .is_some_and(|n| n < 24)
            })
        {
            return None;
        }
        let src = ["data-src", "data-original", "src"].into_iter()
            .filter_map(|name| tag.attr(name)).map(str::trim)
            .find(|s| !s.is_empty() && !s.starts_with('#'))?;
        let address = if src.starts_with("data:image/") {
            let (_, payload) = src.split_once(";base64,")?;
            if payload.len() > MAX_CHAPTER_TITLE_IMAGE_BYTES.div_ceil(3) * 4 { return None; }
            src.to_owned()
        } else {
            // An HTML page can embed third-party trackers. Only request an
            // illustration from the origin the reader already visited.
            if src.len() > MAX_TITLE_IMAGE_URL || page.len() > MAX_TITLE_IMAGE_URL { return None; }
            let base = Url::parse(page).ok()?;
            let mut url = base.join(src).ok()?;
            url.set_fragment(None);
            if !matches!(url.scheme(), "http" | "https") || url.origin() != base.origin() ||
                !url.username().is_empty() || url.password().is_some() || url.as_str().len() > MAX_TITLE_IMAGE_URL {
                return None;
            }
            url.into()
        };
        Some(Self { span: Span { start: 0, end: 0 }, address, page: page.to_owned(), join: None })
    }
}

impl BookService {
    pub(crate) async fn fetch_illustrations(
        &self, user: &str, source: &BookSource, body: &str, pending: Vec<Pending>,
    ) -> Vec<Illustration> {
        let mut images: Vec<Illustration> = Vec::new();
        let mut remaining = MAX_ENCODED;
        let deadline = Instant::now() + Duration::from_secs(3);
        for Pending { span, address, page, join } in pending {
            // A cleanup rule must not turn a span of actual prose into a picture.
            if body.get(span.start..span.end) != Some(LABEL) { continue; }
            let key = md5_hex(&address);
            let data = if let Some(seen) = images.iter().find(|image| image.key == key) {
                seen.base64.clone()
            } else if remaining > 0 && (address.starts_with("data:") || Instant::now() < deadline) {
                self.fetch_chapter_title_image(user, source, &address, &page).await
            } else { None };
            let base64 = data.filter(|s| s.len() <= remaining);
            if let Some(data) = &base64 { remaining -= data.len(); }
            images.push(Illustration { span, key, base64, join });
        }
        images
    }
}

pub(crate) fn restore_illustrations(images: &mut [Illustration], saved: &[Illustration]) {
    let mut remaining = MAX_ENCODED.saturating_sub(
        images.iter().filter_map(|im| im.base64.as_ref()).map(String::len).sum());
    for image in images.iter_mut().filter(|im| im.base64.is_none()) {
        if let Some(data) = saved.iter().filter(|old| old.key == image.key)
            .find_map(|old| old.base64.as_ref()).filter(|s| s.len() <= remaining)
        {
            remaining -= data.len();
            image.base64 = Some(data.clone());
        }
    }
}
