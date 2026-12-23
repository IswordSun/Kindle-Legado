//! Byte-preserving adapters for Legado book-source rules. The scripts choose
//! their wire format. All block modes and padding use the existing RustCrypto crates.
use aes::cipher::{
    block_padding::{NoPadding, Padding, Pkcs7, ZeroPadding},
    consts::U16, BlockCipher, BlockDecryptMut, BlockEncryptMut, BlockSizeUser, InnerIvInit, KeyInit,
};
use base64::{engine::general_purpose as b64, Engine};
use rquickjs::{function::Func, ArrayBuffer, Ctx, Exception, Function, Object, Result, TypedArray};

type Bytes<'js> = TypedArray<'js, i8>;

fn bytes<'a>(view: &'a Bytes<'_>) -> Result<&'a [u8]> {
    view.as_bytes().ok_or_else(|| Exception::throw_type(view.ctx(), "invalid byte array"))
}

// Copy into the JS heap so the script memory limit also covers retained buffers.
fn buffer<'js>(ctx: Ctx<'js>, data: &[u8]) -> Result<ArrayBuffer<'js>> {
    ArrayBuffer::new_copy(ctx, data)
}

fn decode(ctx: Ctx<'_>, text: String, format: String) -> Result<ArrayBuffer<'_>> {
    match format.as_str() {
        "base64" => {
            let data = super::decode_base64_bytes(&text)
                .ok_or_else(|| Exception::throw_type(&ctx, "invalid base64"))?;
            buffer(ctx, &data)
        }
        "hex" => {
            let text = text.trim();
            let raw = text.strip_prefix("0x").or_else(|| text.strip_prefix("0X")).unwrap_or(text);
            let data = hex::decode(raw).map_err(|_| Exception::throw_type(&ctx, "invalid hex"))?;
            buffer(ctx, &data)
        }
        "utf-8" => buffer(ctx, text.as_bytes()),
        "iso-8859-1" => {
            let data: Vec<_> = text.chars().map(|ch| u8::try_from(ch as u32).unwrap_or(b'?')).collect();
            buffer(ctx, &data)
        }
        _ => {
            let encoding = encoding_rs::Encoding::for_label(format.as_bytes())
                .ok_or_else(|| Exception::throw_type(&ctx, "unknown character encoding"))?;
            let (data, _, invalid) = encoding.encode(&text);
            if invalid { return Err(Exception::throw_type(&ctx, "unrepresentable text")); }
            buffer(ctx, &data)
        }
    }
}

fn encode(view: Bytes<'_>, format: String) -> Result<String> {
    let data = bytes(&view)?;
    Ok(match format.as_str() {
        "base64" => b64::STANDARD.encode(data),
        "base64url" => b64::URL_SAFE.encode(data),
        "hex" => hex::encode(data),
        "utf-8" => String::from_utf8_lossy(data).into_owned(),
        "iso-8859-1" => data.iter().copied().map(char::from).collect(),
        _ => {
            let encoding = encoding_rs::Encoding::for_label(format.as_bytes())
                .ok_or_else(|| Exception::throw_type(view.ctx(), "unknown character encoding"))?;
            encoding.decode_without_bom_handling(data).0.into_owned()
        }
    })
}

fn transform<'a, C, P>(
    key: &[u8], iv: Option<&[u8]>, data: &'a mut [u8], len: usize, decrypt: bool,
) -> Option<&'a [u8]>
where
    C: KeyInit + BlockCipher + BlockSizeUser<BlockSize = U16> + BlockEncryptMut + BlockDecryptMut,
    P: Padding<U16>,
{
    let cipher = C::new_from_slice(key).ok()?;
    match (iv, decrypt) {
        (Some(iv), true) => cbc::Decryptor::inner_iv_slice_init(cipher, iv).ok()?
            .decrypt_padded_mut::<P>(data).ok(),
        (Some(iv), false) => cbc::Encryptor::inner_iv_slice_init(cipher, iv).ok()?
            .encrypt_padded_mut::<P>(data, len).ok(),
        (None, true) => cipher.decrypt_padded_mut::<P>(data).ok(),
        (None, false) => cipher.encrypt_padded_mut::<P>(data, len).ok(),
    }
}

fn crypt<'js>(
    ctx: Ctx<'js>, key: Bytes<'js>, iv: Option<Bytes<'js>>, input: Bytes<'js>,
    padding: String, decrypt: bool,
) -> Result<ArrayBuffer<'js>> {
    let key = bytes(&key)?;
    let iv = iv.as_ref().map(bytes).transpose()?;
    let input = bytes(&input)?;
    let len = input.len();
    let mut data = Vec::with_capacity(len + 16);
    data.extend_from_slice(input);
    if !decrypt { data.resize(len + 16, 0); }
    macro_rules! aes {
        ($cipher:ty) => {
            match padding.as_str() {
                "pkcs5padding" | "pkcs7padding" =>
                    transform::<$cipher, Pkcs7>(key, iv, &mut data, len, decrypt),
                "zeropadding" => transform::<$cipher, ZeroPadding>(key, iv, &mut data, len, decrypt),
                "nopadding" => transform::<$cipher, NoPadding>(key, iv, &mut data, len, decrypt),
                _ => None,
            }
        };
    }
    let output = match key.len() {
        16 => aes!(aes::Aes128),
        24 => aes!(aes::Aes192),
        32 => aes!(aes::Aes256),
        _ => None,
    }.ok_or_else(|| Exception::throw_type(&ctx, "invalid AES parameters or data"))?;
    buffer(ctx, output)
}

fn random_key(ctx: Ctx<'_>) -> Result<ArrayBuffer<'_>> {
    use rand::RngCore;
    let mut key = [0u8; 16];
    rand::rngs::OsRng.try_fill_bytes(&mut key)
        .map_err(|_| Exception::throw_message(&ctx, "random key unavailable"))?;
    buffer(ctx, &key)
}

pub(super) fn install<'js>(ctx: Ctx<'js>, java: Object<'js>) -> Result<()> {
    let init: Function = ctx.eval(include_str!("kindle_script_aes.js"))?;
    init.call((java, Func::new(decode), Func::new(encode), Func::new(crypt), Func::new(random_key)))
}
