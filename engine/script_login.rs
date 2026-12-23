//! Login checks receive the actual page. A script may explicitly repeat the
//! original request or replace the page with another HTTP response.
use super::{script_http, BodyFormat, ScriptAction};
use crate::crawler::fetcher::{FetchResponse, HttpMethod, RequestSpec};
use rquickjs::{function::Func, promise::MaybePromise, Ctx, Exception, Object, Value};

pub(super) fn install<'js>(
    ctx: &Ctx<'js>, java: &Object<'js>, response: &FetchResponse, spec: RequestSpec,
) -> rquickjs::Result<()> {
    let headers = response.headers.iter().map(|(k, v)| (k.as_str(), v.as_str()));
    let page = script_http::metadata(ctx.clone(), &response.url, response.status, headers)?;
    // Share the original JS string, particularly for large chapters.
    page.set("body", ctx.globals().get::<_, Value>("input")?)?;
    java.set("__loginPage", page)?;
    java.set("__retryPage", Func::new(move |ctx: Ctx<'js>| {
        repeat(&spec)
            .map_err(|_| Exception::throw_message(&ctx, "source request failed"))?
            .into_js(ctx)
    }))
}

fn repeat(spec: &RequestSpec) -> anyhow::Result<script_http::Reply> {
    // Repeat the original page request, including the page's own cookie jar.
    // Never send the original headers directly to a redirect target.
    let client = super::js_client("page", spec.has_login_headers);
    let mut req = match spec.method {
        HttpMethod::GET => client.get(&spec.url),
        HttpMethod::POST => client.post(&spec.url),
    };
    for (name, value) in &spec.headers {
        if !spec.retry_defaults.iter().any(|(key, _)| key.eq_ignore_ascii_case(name)) {
            req = req.header(name, value);
        }
    }
    if let Some(body) = &spec.body {
        req = req.body(body.clone());
    }
    super::js_http_wait_for_rate(&spec.url);
    super::send_scoped_response(req, None, BodyFormat {
        charset: spec.charset.clone(),
        binary: spec.response_type.as_deref().is_some_and(|value| !value.trim().is_empty()),
    }, Some(spec))
}

// Called after the request's own overrides and current login fields are set.
pub(super) fn apply_defaults(
    request: &mut reqwest::blocking::Request, spec: &RequestSpec,
) -> anyhow::Result<()> {
    use reqwest::header::{HeaderName, HeaderValue, CONTENT_TYPE};
    let headers = request.headers_mut();
    for (name, value) in &spec.retry_defaults {
        if let Some(value) = value {
            let name = HeaderName::from_bytes(name.as_bytes())?;
            if !headers.contains_key(&name) {
                headers.insert(name, HeaderValue::from_str(value)?);
            }
        }
    }
    if matches!(spec.method, HttpMethod::POST) && spec.body.is_some() {
        headers.entry(CONTENT_TYPE).or_insert(HeaderValue::from_static("application/x-www-form-urlencoded"));
    }
    Ok(())
}

pub(crate) fn check(
    script: &str, res: FetchResponse, spec: RequestSpec,
) -> anyhow::Result<FetchResponse> {
    super::eval_js_with_output(
        script, Some(&res.body), None, Some(&res.url), None, None, None, None,
        Some(ScriptAction::LoginCheck(&res, Box::new(spec))),
        |ctx, value| {
            // Resolve before converting boxed strings. The response's own
            // status and final URL must survive a return from java.connect().
            let value = MaybePromise::from_value(value).finish::<Value>()?;
            if let Some(object) = value.as_object() {
                let reply = object.get::<_, Option<Object>>("reply")?;
                let page = reply.as_ref().unwrap_or(object);
                let status: u16 = page.get("code")?;
                let url: String = page.get("url")?;
                anyhow::ensure!(!url.is_empty() && status != 0, "invalid login response");
                let headers = match ctx.json_stringify(page.get::<_, Value>("headers")?)? {
                    Some(text) => serde_json::from_str::<Vec<(String, String)>>(&text.to_string()?)?,
                    None => Vec::new(),
                };
                let content_type = headers.iter().find(|(k, _)| k.eq_ignore_ascii_case("content-type"))
                    .map(|(_, v)| v.clone());
                return Ok(FetchResponse {
                    url, status, body: page.get("body")?, headers, content_type,
                    is_successful: (200..300).contains(&status),
                });
            }
            // Some older Kindle rules return body text. A JSON string here is
            // page content, not a default-initialized response with status 0.
            let body = value.get::<String>()?;
            anyhow::ensure!(!body.trim().is_empty(), "empty login response");
            Ok(FetchResponse {
                body, status: res.status, url: res.url.clone(), headers: res.headers.clone(),
                content_type: res.content_type.clone(), is_successful: res.is_successful,
            })
        },
    )
}
