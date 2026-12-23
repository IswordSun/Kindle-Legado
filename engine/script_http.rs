//! Response metadata for Legado's HTTP helpers. All requests go through the
//! same worker pool, deadline and backoff checks as java.ajax.
use reqwest::{header::HeaderMap, StatusCode};
use rquickjs::{Ctx, Object, Value};
use std::time::{Duration, Instant};

#[derive(Default)]
pub(super) struct BodyFormat {
    pub charset: Option<String>,
    pub binary: bool,
}

impl BodyFormat {
    pub fn decode(&self, bytes: &[u8], content_type: Option<&str>) -> String {
        if self.binary {
            hex::encode(bytes)
        } else {
            crate::crawler::fetcher::decode_body(bytes, self.charset.as_deref(), content_type)
        }
    }
}

#[derive(Default)]
pub(super) struct Reply {
    pub body: String,
    pub url: String,
    pub code: u16,
    pub headers: HeaderMap,
    pub elapsed_ms: u64,
}

impl Reply {
    pub fn data(url: &str, body: String) -> Self {
        Self { url: url.to_owned(), body, code: 200, ..Self::default() }
    }

    pub(super) fn into_js(self, ctx: Ctx<'_>) -> rquickjs::Result<Object<'_>> {
        let headers = self.headers.iter().filter_map(|(name, value)| {
            Some((name.as_str(), value.to_str().ok()?))
        });
        let result = metadata(ctx, &self.url, self.code, headers)?;
        result.set("ms", self.elapsed_ms)?;
        result.set("body", self.body)?;
        Ok(result)
    }
}

pub(super) fn metadata<'js, 'a>(
    ctx: Ctx<'js>, url: &str, code: u16, fields: impl Iterator<Item = (&'a str, &'a str)>,
) -> rquickjs::Result<Object<'js>> {
    let result = Object::new(ctx.clone())?;
    let status = StatusCode::from_u16(code).ok();
    result.set("code", code)?;
    result.set("message", status.and_then(|s| s.canonical_reason()).unwrap_or(""))?;
    let secure = url.starts_with("https://");
    result.set("url", url)?;

    // Keep repeated headers in wire order. Do not expose a protected
    // cookie through the raw response when cookie.getKey cannot read it.
    let mut headers = Vec::new();
    let mut cookies = Vec::new();
    for (name, text) in fields {
        if name.eq_ignore_ascii_case("set-cookie") {
            let Ok(cookie) = cookie_store::RawCookie::parse(text) else { continue };
            if cookie.http_only() == Some(true) || (cookie.secure() == Some(true) && !secure) {
                continue;
            }
            cookies.push((cookie.name().to_owned(), cookie.value().to_owned()));
        } else if name.eq_ignore_ascii_case("set-cookie2") {
            continue;
        }
        headers.push((name, text));
    }
    result.set("headers", ctx.json_parse(serde_json::to_vec(&headers).unwrap_or_default())?)?;
    result.set("cookies", ctx.json_parse(serde_json::to_vec(&cookies).unwrap_or_default())?)?;
    Ok(result)
}

pub(super) fn request<'js>(
    ctx: Ctx<'js>, method: String, url: String, body: Option<String>,
    headers: Value<'js>, timeout: Option<f64>,
) -> rquickjs::Result<Object<'js>> {
    let timeout = timeout.filter(|ms| ms.is_finite() && *ms > 0.0)
        .map(|ms| Duration::from_millis((ms as u64).clamp(1, 3000)));
    let started = Instant::now();
    let response = if method == "connect" {
        super::java_ajax_reply(&url, Some(headers), timeout)
    } else {
        let method = match method.as_str() {
            "get" => reqwest::Method::GET,
            "post" => reqwest::Method::POST,
            "head" => reqwest::Method::HEAD,
            _ => return Err(rquickjs::Exception::throw_message(&ctx, "invalid HTTP helper")),
        };
        let req = super::js_http_client().request(method, url.trim());
        let mut req = super::apply_header_js_value(req, Some(headers));
        if let Some(body) = body { req = req.body(body); }
        super::js_http_wait_for_rate(&url);
        super::send_response_blocking(req, timeout)
    };
    // A transport error is not a successful empty page. Keep the script's
    // response shape, but never put transport diagnostics into chapter text.
    response.unwrap_or_else(|_| Reply {
        url: super::split_ajax_spec(&url).0.to_owned(),
        elapsed_ms: started.elapsed().as_millis() as u64,
        ..Reply::default()
    }).into_js(ctx)
}

pub(super) fn loader(ctx: Ctx<'_>) -> rquickjs::Result<rquickjs::Function<'_>> {
    ctx.eval(include_str!("kindle_script_http.js"))
}
