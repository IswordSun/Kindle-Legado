// Declarative, read-only subset of ruleReview. The source picker and the
// chapter loader deliberately use the same checks. Never evaluate source JS
// or fetch a review endpoint while listing installed sources.
use serde_json::Value;
use url::Url;

pub const PARAGRAPH: u8 = 1;
pub const CHAPTER: u8 = 2;

pub fn field<'a>(rule: &'a Value, name: &str) -> &'a str {
    rule.get(name).and_then(Value::as_str).unwrap_or("").trim()
}

pub fn chapter_url(rule: &Value) -> &str {
    match field(rule, "chapterReviewUrl") {
        "" => field(rule, "reviewUrl"),
        url => url,
    }
}

pub fn detail_url(rule: &Value) -> &str {
    match field(rule, "reviewDetailUrl") {
        "" => field(rule, "paragraphReviewUrl"),
        url => url,
    }
}

fn http(url: &Url) -> bool {
    matches!(url.scheme(), "https" | "http") && url.username().is_empty() && url.password().is_none()
}

pub fn resolve(base: &str, template: &str, vars: &[(&str, String)]) -> Option<Url> {
    if template.is_empty()
        || template.len() > 4096
        || template.contains(",{")
        || template.contains("<js>")
        || template.starts_with('@')
        || template.chars().any(char::is_control)
    {
        return None;
    }
    let mut rendered = template.to_owned();
    for (name, value) in vars {
        if rendered.contains(name) {
            rendered = rendered.replace(name, value);
        }
    }
    if rendered.contains(['{', '}']) || rendered.len() > 8192 {
        return None;
    }
    let url = Url::parse(&rendered)
        .or_else(|_| Url::parse(base)?.join(&rendered))
        .ok()?;
    http(&url).then_some(url)
}

fn example_url(base: &str, url: &str, paragraph: bool) -> Option<Url> {
    let mut vars = vec![
        ("{{chapterUrl}}", "https://example.org/1".to_string()),
        ("{{chapter.url}}", "https://example.org/1".to_string()),
        ("{{bookUrl}}", "1".into()),
        ("{{bookId}}", "1".into()),
        ("{{chapterId}}", "1".into()),
        ("{{page}}", "1".into()),
    ];
    if paragraph {
        vars.extend([
            ("{{paraIndex}}", "1".into()),
            ("{{paraData}}", "1".into()),
            ("{{paragraphId}}", "1".into()),
        ]);
    }
    resolve(base, url, &vars)
}

fn endpoint(base: &str, url: &str, paragraph: bool) -> bool {
    example_url(base, url, paragraph).is_some()
}

pub fn selector(value: &str, html: bool, list: bool) -> bool {
    if value.is_empty() || value.len() > 1024 {
        return false;
    }
    if !html {
        return value.starts_with('$') && jsonpath_lib::Compiled::compile(value).is_ok();
    }
    let Some(raw) = value.strip_prefix("@css:") else {
        return false;
    };
    let selector = match raw.rsplit_once('@') {
        Some((_, _)) if list => return false,
        Some((css, attr))
            if !attr.is_empty() && attr.chars().all(|c| c.is_ascii_alphanumeric() || c == '-') =>
        {
            css
        }
        _ => raw,
    };
    scraper::Selector::parse(selector).is_ok()
}

// Replies are optional. An unsupported selector must not hide a usable
// top-level discussion, including rules that mix HTML and JSON endpoints.
pub fn reply_selectors(rule: &Value, html: bool) -> bool {
    selector(field(rule, "replyListRule"), html, true)
        && ["replyNameRule", "replyContentRule", "replyTimeRule"]
            .iter()
            .all(|key| field(rule, key).is_empty() || selector(field(rule, key), html, false))
}

// A comment can supply an opaque identifier, never an endpoint or host.
pub fn reply_url(base: &str, template: &str, paragraph: bool, encoded_id: &str) -> Option<String> {
    if template.is_empty() || template.contains('#') || template.len() > 4096 {
        return None;
    }
    let render = |id: &str| template.replace("{{commentId}}", id).replace("{{reviewId}}", id);
    let sample = render("1");
    let other = render("2");
    if sample == other {
        return None;
    }
    let other = other.replace("{{paraData}}", "2").replace("{{paragraphId}}", "2");
    if example_url(base, &sample, paragraph)?.origin() != example_url(base, &other, paragraph)?.origin() {
        return None;
    }
    Some(render(encoded_id))
}

pub fn flags(base: &str, rule: &Value) -> u8 {
    if !rule.is_object() || rule["enabled"] == false || field(rule, "enabled") == "false" {
        return 0;
    }
    let optional = |k, html| field(rule, k).is_empty() || selector(field(rule, k), html, false);
    let mut flags = 0;
    let list = field(rule, "reviewList");
    let html = list.starts_with("@css:");
    if selector(field(rule, "contentRule"), html, false)
        && (list.is_empty() || selector(list, html, true))
        && optional("reviewLinkRule", true)
        && optional("authorRule", html)
        && optional("postTimeRule", html)
        && endpoint(base, chapter_url(rule), false)
        && (chapter_url(rule).contains("{{chapter") || !field(rule, "chapterReviewUrl").is_empty())
    {
        flags |= CHAPTER;
    }
    let detail = detail_url(rule);
    let html = field(rule, "detailListRule").starts_with("@css:");
    if endpoint(base, field(rule, "reviewSummaryUrl"), false)
        && endpoint(base, detail, true)
        && selector(field(rule, "summaryListRule"), false, true)
        && selector(field(rule, "detailContentRule"), html, false)
        && optional("detailNameRule", html)
        && optional("detailTimeRule", html)
        && optional("summaryParagraphsRule", false)
        && optional("summaryParagraphDataRule", false)
        && (rule["summaryMap"] == true
            || (selector(field(rule, "summaryParagraphIndexRule"), false, false)
                && selector(field(rule, "summaryCountRule"), false, false)))
        && (detail.contains("{{paraIndex}}")
            || detail.contains("{{paraData}}")
            || detail.contains("{{paragraphId}}")
            || rule["detailMap"] == true)
        && !(html && rule["detailMap"] == true)
        && selector(field(rule, "detailListRule"), html, true)
    {
        flags |= PARAGRAPH;
    }
    flags
}

pub fn add_capabilities(base: &str, raw: Option<&Value>, out: &mut Vec<String>) {
    let parsed;
    let rule = match raw {
        Some(Value::String(s)) => {
            parsed = serde_json::from_str(s).unwrap_or(Value::Null);
            &parsed
        }
        _ => raw.unwrap_or(&Value::Null),
    };
    let jj = Url::parse(base).ok().is_some_and(|u| {
        http(&u) && u.port().is_none() && matches!(u.host_str(), Some("m.jjwxc.net" | "www.jjwxc.net"))
    });
    let supported = if jj {
        PARAGRAPH | CHAPTER
    } else {
        flags(base, rule)
    };
    if supported & PARAGRAPH != 0 {
        out.push("paragraphReview".into());
    }
    if supported & CHAPTER != 0 {
        out.push("chapterReview".into());
    }
}
