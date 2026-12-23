//! Pure request-building helpers for book-source rules. No network or session access.
use base64::{engine::general_purpose::STANDARD, Engine};
use hmac::{Mac, SimpleHmac};
use rquickjs::{function::Func, Ctx, Exception, Function, Object, Result};
use sha2::{digest::core_api::BlockSizeUser, Digest};
use url::Url;

fn parse(ctx: Ctx<'_>, address: String, base: String) -> Result<Object<'_>> {
    let url = if base.is_empty() {
        Url::parse(&address)
    } else {
        Url::parse(&base).and_then(|url| url.join(&address))
    }
    .map_err(|_| Exception::throw_type(&ctx, "invalid source URL"))?;
    let host = url.host_str().ok_or_else(|| Exception::throw_type(&ctx, "missing URL host"))?;
    let result = Object::new(ctx)?;
    result.set("origin", url.origin().ascii_serialization())?;
    result.set("host", host)?;
    result.set("pathname", url.path())?;
    result.set("query", url.query())?;
    Ok(result)
}

fn compute<D: Digest + BlockSizeUser>(text: &[u8], key: Option<&str>) -> Vec<u8> {
    match key {
        None => D::digest(text).to_vec(),
        Some(key) => {
            // HMAC accepts keys of any length, including keys longer than a block.
            let mut mac = SimpleHmac::<D>::new_from_slice(key.as_bytes()).expect("HMAC key");
            mac.update(text);
            mac.finalize().into_bytes().to_vec()
        }
    }
}

fn digest(ctx: Ctx<'_>, text: String, algorithm: String, key: Option<String>, base64: bool) -> Result<String> {
    let normalized = algorithm.to_ascii_lowercase().replace('-', "");
    let name = if key.is_some() {
        normalized.strip_prefix("hmac").unwrap_or("")
    } else {
        &normalized
    };
    let data = text.as_bytes();
    let key = key.as_deref();
    let bytes = match name {
        "md5" => compute::<md5::Md5>(data, key),
        "sha1" => compute::<sha1::Sha1>(data, key),
        "sha224" => compute::<sha2::Sha224>(data, key),
        "sha256" => compute::<sha2::Sha256>(data, key),
        "sha384" => compute::<sha2::Sha384>(data, key),
        "sha512" => compute::<sha2::Sha512>(data, key),
        _ => return Err(Exception::throw_type(&ctx, "unsupported digest or HMAC algorithm")),
    };
    Ok(if base64 { STANDARD.encode(bytes) } else { hex::encode(bytes) })
}

pub(super) fn install<'js>(ctx: Ctx<'js>, java: Object<'js>) -> Result<()> {
    let init: Function = ctx.eval(include_str!("kindle_script_request.js"))?;
    init.call((java, Func::new(parse), Func::new(digest)))
}
