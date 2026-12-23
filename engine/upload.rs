use super::{local_books, state_lock};
use axum::extract::{Query, Request, State};
use axum::http::{header, HeaderMap, StatusCode};
use axum::response::{Html, IntoResponse};
use axum::routing::{get, post};
use axum::{Json, Router};
use futures::StreamExt;
use rand::{rngs::OsRng, Rng};
use serde::Deserialize;
use serde_json::{json, Value};
use std::error::Error;
use std::fs;
use std::io::{self, Write};
use std::net::Ipv4Addr;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Arc;
use tokio::io::AsyncWriteExt;
use tokio::net::TcpListener;
use tokio::signal::unix::{signal, SignalKind};
use tokio::sync::{watch, Mutex};
use tokio::time::{sleep, timeout, Duration};

const SESSION_LIMIT: Duration = Duration::from_secs(15 * 60);
const BODY_IDLE_LIMIT: Duration = Duration::from_secs(30);
type UploadError = (StatusCode, &'static str);

struct Transfer {
    code: String,
    state: PathBuf,
    incoming: PathBuf,
    closed: watch::Sender<bool>,
    transferring: Arc<Mutex<()>>,
    added: AtomicUsize,
    sources: AtomicUsize,
}

struct Firewall(PathBuf);

impl Firewall {
    fn open(script: PathBuf, address: Ipv4Addr, mask: Ipv4Addr, port: u16) -> io::Result<Self> {
        let mask = u32::from(mask);
        let prefix = mask.leading_ones();
        if prefix == 0 || mask != u32::MAX << (32 - prefix) {
            return Err(io::Error::other("invalid Wi-Fi subnet mask"));
        }
        let network = Ipv4Addr::from(u32::from(address) & mask);
        if !Command::new("/bin/sh").arg(&script)
            .args(["open", &format!("{network}/{prefix}"), &address.to_string(), &port.to_string()])
            .status()?.success() {
            return Err(io::Error::other("cannot open the local transfer port"));
        }
        Ok(Self(script))
    }
}

impl Drop for Firewall {
    fn drop(&mut self) {
        let _ = Command::new("/bin/sh").arg(&self.0).arg("close").status();
    }
}

impl Transfer {
    fn authorize(&self, headers: &HeaderMap) -> Result<(), UploadError> {
        if *self.closed.borrow() {
            return Err((StatusCode::GONE, "传书已结束"));
        }
        (headers.get("x-kindle-code").and_then(|code| code.to_str().ok()) == Some(self.code.as_str()))
            .then_some(()).ok_or((StatusCode::FORBIDDEN, "访问码不正确"))
    }
}

fn page() -> impl IntoResponse {
    ([(header::CACHE_CONTROL, "no-store"),
      (header::CONTENT_SECURITY_POLICY, "default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'")],
     Html(include_str!("upload.html")))
}

#[derive(Deserialize)]
struct Filename {
    name: String,
}

async fn receive(State(transfer): State<Arc<Transfer>>, Query(Filename { name }): Query<Filename>,
                 request: Request) -> Result<Json<Value>, UploadError> {
    transfer.authorize(request.headers())?;
    let slot = transfer.transferring.clone().try_lock_owned()
        .map_err(|_| (StatusCode::CONFLICT, "已有文件正在传输"))?;
    let filename = Path::new(&name);
    if filename.file_name().and_then(|name| name.to_str()) != Some(name.as_str()) ||
        name.starts_with('.') || name.len() > 255 ||
        name.chars().any(|ch| ch.is_control() || ch == '\\') {
        return Err((StatusCode::BAD_REQUEST, "文件名无效"));
    }
    let sources = filename.extension().is_some_and(|ext| ext.eq_ignore_ascii_case("json"));
    let limit = if sources { Some(super::MAX_SOURCE_IMPORT_BYTES as u64) }
        else { local_books::file_limit(filename) }
        .ok_or((StatusCode::UNSUPPORTED_MEDIA_TYPE, "支持 TXT、EPUB、FB2、MOBI、AZW3、PDF、CBZ、HTML、DOCX、RTF 和书源 JSON"))?;
    let length = request.headers().get(header::CONTENT_LENGTH).and_then(|value| value.to_str().ok())
        .and_then(|value| value.parse::<u64>().ok()).ok_or((StatusCode::LENGTH_REQUIRED, "缺少文件大小"))?;
    if length == 0 { return Err((StatusCode::BAD_REQUEST, "文件为空")); }
    if length > limit { return Err((StatusCode::PAYLOAD_TOO_LARGE, "文件超过格式大小限制")); }
    let storage_error = (StatusCode::INSUFFICIENT_STORAGE, "无法写入文件，请检查 Kindle 剩余空间");
    let budget = local_books::transfer_budget(&transfer.incoming, filename, 0).map_err(|_| storage_error)?;
    if length > budget { return Err(storage_error); }

    let temporary = tempfile::NamedTempFile::new_in(&transfer.incoming).map_err(|_| storage_error)?;
    let (file, temporary) = temporary.into_parts();
    let mut file = tokio::fs::File::from_std(file);
    let mut body = request.into_body().into_data_stream();
    let mut closed = transfer.closed.subscribe();
    let disconnected = (StatusCode::BAD_REQUEST, "传输中断，请重试");
    let mut written = 0;
    loop {
        let next = tokio::select! {
            _ = closed.wait_for(|closed| *closed) => return Err((StatusCode::GONE, "传书已结束")),
            next = timeout(BODY_IDLE_LIMIT, body.next()) => next.map_err(|_| disconnected)?
        };
        let Some(bytes) = next else { break; };
        let bytes = bytes.map_err(|_| disconnected)?;
        if bytes.len() as u64 > length - written { return Err((StatusCode::PAYLOAD_TOO_LARGE, "文件大小有误")); }
        file.write_all(&bytes).await.map_err(|_| storage_error)?;
        written += bytes.len() as u64;
    }
    if written != length { return Err(disconnected); }
    file.flush().await.map_err(|_| storage_error)?;
    drop(file);
    if *closed.borrow() {
        return Err((StatusCode::GONE, "传书已结束"));
    }
    // Keep the uploaded file and transfer slot alive until the import finishes,
    // even if the browser drops its connection while waiting for the response.
    tokio::task::spawn_blocking(move || {
        let _slot = slot;
        if sources {
            // Import from the private temporary file. Never overwrite inbox/sources.json.
            let payload = fs::read(&temporary).map_err(|_| storage_error)?;
            let sources = super::parse_source_import(&payload)
                .map_err(|_| (StatusCode::UNPROCESSABLE_ENTITY, "书源 JSON 解析失败"))?;
            let result = tokio::runtime::Handle::current().block_on(async {
                let core = super::init_core(&transfer.state).await?;
                super::import_sources(&core, &transfer.state, sources).await
            }).map_err(|_| (StatusCode::UNPROCESSABLE_ENTITY, "导入失败，请检查书源规则和存储空间"))?;
            let count = result["imported"].as_u64().unwrap_or_default();
            transfer.sources.fetch_add(count as usize, Ordering::Relaxed);
            return Ok(Json(json!({"sources":count,"added":result["added"],"updated":result["updated"],
                                  "unchanged":result["unchanged"],"skipped":result["skipped"]})));
        }
        let added = match local_books::import_upload(&transfer.state, &temporary, Path::new(&name),
                                                    || *transfer.closed.borrow()) {
            Ok(Some(added)) => added,
            Ok(None) => return Err((StatusCode::GONE, "传书已结束")),
            Err(error) if error.downcast_ref::<io::Error>().is_some_and(|e| e.kind() == io::ErrorKind::StorageFull) => {
                return Err(storage_error);
            }
            Err(error) => {
                eprintln!("Wi-Fi book import failed: {error}");
                let message = error.downcast_ref::<local_books::TxtContentError>()
                    .map_or("导入失败，请检查文件格式", |error| error.0);
                return Err((StatusCode::UNPROCESSABLE_ENTITY, message));
            }
        };
        if added { transfer.added.fetch_add(1, Ordering::Relaxed); }
        Ok(Json(json!({"added": added})))
    }).await.map_err(|error| {
        eprintln!("Wi-Fi book import task failed: {error}");
        (StatusCode::INTERNAL_SERVER_ERROR, "导入失败")
    })?
}

async fn finish(State(transfer): State<Arc<Transfer>>, headers: HeaderMap) -> Result<StatusCode, UploadError> {
    transfer.authorize(&headers)?;
    transfer.closed.send_replace(true);
    Ok(StatusCode::NO_CONTENT)
}

pub(super) async fn serve(state: &Path, address: Ipv4Addr, netmask: Option<Ipv4Addr>) -> Result<Value, Box<dyn Error>> {
    if address.is_unspecified() || address.is_broadcast() || address.is_multicast() {
        return Err("expected one local interface address".into());
    }
    let _lock = state_lock(state, "wifi-upload.lock")?;
    let incoming = local_books::library(state).join(".wifi-upload");
    match fs::remove_dir_all(&incoming) {
        Ok(()) => (),
        Err(error) if error.kind() == io::ErrorKind::NotFound => (),
        Err(error) => return Err(error.into()),
    }
    let listener = TcpListener::bind((address, 0)).await?;
    let endpoint = listener.local_addr()?;
    let mut signal = signal(SignalKind::terminate())?;
    let firewall = if let Some(script) = std::env::var_os("KL_UPLOAD_FIREWALL") {
        Some(Firewall::open(script.into(), address, netmask.ok_or("missing Wi-Fi subnet mask")?, endpoint.port())?)
    } else { None };
    fs::create_dir_all(&incoming)?;
    let code = format!("{:08}", OsRng.gen_range(0..100_000_000_u32));
    let (closed, mut stopped) = watch::channel(false);
    let transfer = Arc::new(Transfer {
        code, state: state.to_owned(), incoming, closed, transferring: Arc::new(Mutex::new(())), added: AtomicUsize::new(0), sources: AtomicUsize::new(0),
    });
    let router = Router::new().route("/", get(|| async { page() })).route("/upload", post(receive))
        .route("/finish", post(finish)).with_state(transfer.clone());
    println!("{}", json!({"address": format!("http://{endpoint}"), "code": transfer.code}));
    io::stdout().flush()?;
    let closed = transfer.closed.clone();
    let result = axum::serve(listener, router).with_graceful_shutdown(async move {
        tokio::select! {
            _ = stopped.wait_for(|closed| *closed) => {}
            _ = signal.recv() => {}
            _ = sleep(SESSION_LIMIT) => {}
        }
        closed.send_replace(true);
        drop(firewall);
    }).await;
    let _ = fs::remove_dir(&transfer.incoming);
    result?;
    let mut reply = json!({"added": transfer.added.load(Ordering::Relaxed)});
    let sources = transfer.sources.load(Ordering::Relaxed);
    if sources > 0 { reply["sources"] = json!(sources); }
    Ok(reply)
}
