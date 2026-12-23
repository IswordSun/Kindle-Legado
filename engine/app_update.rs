// Only the authenticated release digest decides which bytes may become executable.
// Mirrors deliver untrusted bytes. They never select a URL, program or file path.
use super::{Error, File, Path, Read, Value, Write, android_books::DownloadProgress, fs, io, json};
use reqwest::{Client, Url};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::{
    collections::BTreeSet,
    os::unix::{ffi::OsStrExt, fs::PermissionsExt},
    time::Duration,
};

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const API: &str = "https://api.github.com/repos/IswordSun/Kindle-Legado/releases/latest";
const RELEASES: &str = "https://github.com/IswordSun/Kindle-Legado/releases/";
const MIRRORS: [&str; 2] = ["https://ghfile.geekertao.top/", "https://gh-proxy.com/"];
const MAX_PACKAGE: u64 = 256 << 20;
const MAX_EXPANDED: u64 = 512 << 20;
const KEY: &str = include_str!("update-key.hex");

fn version(s: &str) -> Option<[u32; 3]> {
    let mut parts = s.split('.');
    let mut out = [0; 3];
    for n in &mut out {
        let p = parts.next()?;
        if p.len() > 6
            || !p.bytes().all(|b| b.is_ascii_digit())
            || (p.starts_with('0') && p.len() > 1)
        {
            return None;
        }
        *n = p.parse().ok()?;
    }
    parts.next().is_none().then_some(out)
}

#[derive(Serialize, Deserialize)]
struct Release {
    version: String,
    bytes: u64,
    sha256: String,
}

impl Release {
    fn filename(&self) -> String {
        format!("kindle-legado-{}-install.zip", self.version)
    }
    fn validate(self) -> Option<Self> {
        version(&self.version)?;
        if !(1..=MAX_PACKAGE).contains(&self.bytes)
            || self.sha256.len() != 64
            || !self
                .sha256
                .bytes()
                .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
        {
            return None;
        }
        Some(self)
    }

    fn github(raw: &[u8]) -> Option<Self> {
        let v: Value = serde_json::from_slice(raw).ok()?;
        if v["draft"] != false || v["prerelease"] != false {
            return None;
        }
        let version = v["tag_name"].as_str()?.strip_prefix('v')?.to_owned();
        let filename = format!("kindle-legado-{version}-install.zip");
        let a = v["assets"]
            .as_array()?
            .iter()
            .find(|a| a["name"] == filename && a["state"] == "uploaded")?;
        Self {
            version,
            bytes: a["size"].as_u64()?,
            sha256: a["digest"].as_str()?.strip_prefix("sha256:")?.into(),
        }
        .validate()
    }

    fn signed(raw: &[u8], key: &str) -> Option<Self> {
        use ring::signature::{ED25519, UnparsedPublicKey};
        let v: Value = serde_json::from_slice(raw).ok()?;
        let sig = hex::decode(v["signature"].as_str()?).ok()?;
        let r = serde_json::from_value::<Self>(v).ok()?.validate()?;
        let message = format!(
            "Kindle-Legado/update/1\n{}\n{}\n{}\n",
            r.version, r.bytes, r.sha256
        );
        UnparsedPublicKey::new(&ED25519, hex::decode(key.trim()).ok()?)
            .verify(message.as_bytes(), &sig)
            .ok()?;
        Some(r)
    }
}

fn custom_mirror(root: &Path) -> Option<String> {
    let raw = read_small(&root.join("inbox/update-mirror.txt"), 1024).ok()?;
    let url = Url::parse(std::str::from_utf8(&raw).ok()?.trim()).ok()?;
    if url.scheme() != "https"
        || !url.username().is_empty()
        || url.password().is_some()
        || url.query().is_some()
        || url.fragment().is_some()
        || url.host_str().is_none()
    {
        return None;
    }
    Some(format!("{}/", url.as_str().trim_end_matches('/')))
}

fn read_small(path: &Path, max: u64) -> io::Result<Vec<u8>> {
    let meta = path.symlink_metadata()?;
    if !meta.is_file() || meta.len() > max {
        return Err(io::Error::other("unexpected update file"));
    }
    fs::read(path)
}

fn client(redirect: bool) -> Result<Client> {
    use reqwest::redirect::Policy;
    Ok(Client::builder()
        .no_proxy()
        .http1_only()
        .https_only(true)
        .user_agent("Kindle-Legado-Updater")
        .no_gzip()
        .no_brotli()
        .no_deflate()
        .redirect(if redirect {
            Policy::limited(5)
        } else {
            Policy::none()
        })
        .connect_timeout(Duration::from_secs(6))
        .read_timeout(Duration::from_secs(22))
        .build()?)
}

async fn small_get(client: &Client, url: &str) -> Option<Vec<u8>> {
    let mut res = client
        .get(url)
        .timeout(Duration::from_secs(10))
        .send()
        .await
        .ok()?;
    if res.status() != 200 {
        return None;
    }
    let mut out = Vec::new();
    while let Some(chunk) = res.chunk().await.ok()? {
        if out.len() + chunk.len() > 128 * 1024 {
            return None;
        }
        out.extend_from_slice(&chunk);
    }
    Some(out)
}

// A check and its confirmation run in separate worker processes. Keep the
// verified digest on private storage, never in the request or USB inbox.
fn checked_offer(private: &Path, wanted: &str) -> Option<(Release, &'static str)> {
    let path = private.join("update.offer");
    let elapsed = path.metadata().ok()?.modified().ok()?.elapsed().ok()?;
    if elapsed > Duration::from_secs(1800) {
        return None;
    }
    let raw = read_small(&path, 1024).ok()?;
    let (release, route): (Release, String) = serde_json::from_slice(&raw).ok()?;
    if release.version != wanted {
        return None;
    }
    let route = match route.as_str() {
        "github" => "github",
        "mirror" => "mirror",
        "custom" => "custom",
        _ => return None,
    };
    Some((release.validate()?, route))
}

fn save_offer(private: &Path, release: &Release, route: &str) -> Result<()> {
    let mut temp = tempfile::NamedTempFile::new_in(private)?;
    serde_json::to_writer(&mut temp, &(release, route))?;
    temp.persist(private.join("update.offer"))?;
    Ok(())
}

async fn latest(custom: Option<&str>) -> Result<(Release, &'static str)> {
    let cdn = client(true)?;
    let mut rejected = false;
    let mut feeds = Vec::new();
    if let Some(base) = custom {
        feeds.push((base.to_owned(), "custom"));
    }
    feeds.push((String::new(), "github"));
    for proxy in MIRRORS {
        feeds.push((format!("{proxy}{RELEASES}latest/download/"), "mirror"));
    }
    // Retry the official endpoint once after the fallback paths.
    feeds.push((String::new(), "github"));
    for (base, route) in feeds {
        let release = if route == "github" {
            // No redirects or proxy-provided metadata on this trust path.
            let Some(raw) = small_get(&client(false)?, API).await else {
                continue;
            };
            Release::github(&raw)
        } else {
            let Some(raw) = small_get(&cdn, &format!("{base}kindle-legado-update.json")).await
            else {
                continue;
            };
            Release::signed(&raw, KEY)
        };
        if let Some(r) = release {
            return Ok((r, route));
        }
        rejected = true;
    }
    Err(if rejected { "invalid" } else { "network" }.into())
}

fn space(root: &Path, need: u64) -> Result<()> {
    let path = std::ffi::CString::new(root.as_os_str().as_bytes())?;
    let mut s = std::mem::MaybeUninit::<libc::statvfs>::uninit();
    if unsafe { libc::statvfs(path.as_ptr(), s.as_mut_ptr()) } != 0 {
        return Err(io::Error::last_os_error().into());
    }
    let s = unsafe { s.assume_init() };
    if (s.f_bavail as u64).saturating_mul(s.f_frsize as u64) < need + (16 << 20) {
        return Err("space".into());
    }
    Ok(())
}

async fn fetch(
    client: &Client,
    url: &str,
    r: &Release,
    dir: &Path,
    progress: &mut DownloadProgress,
) -> Result<File> {
    let mut res = client
        .get(url)
        .timeout(Duration::from_secs(240))
        .send()
        .await
        .map_err(|_| "network")?;
    if res.status() != 200 {
        return Err("network".into());
    }
    if res.content_length().is_some_and(|n| n != r.bytes) {
        return Err("invalid".into());
    }
    let mut file = tempfile::tempfile_in(dir)?;
    let mut digest = Sha256::new();
    let mut bytes = 0;
    while let Some(chunk) = res.chunk().await.map_err(|_| "network")? {
        bytes += chunk.len() as u64;
        if bytes > r.bytes {
            return Err("invalid".into());
        }
        file.write_all(&chunk)?;
        digest.update(&chunk);
        progress.report((bytes * 99 / r.bytes) as u8);
    }
    if bytes != r.bytes || hex::encode(digest.finalize()) != r.sha256 {
        return Err("invalid".into());
    }
    progress.report(100);
    Ok(file)
}

async fn download(
    r: &Release,
    custom: Option<&str>,
    dir: &Path,
    route: &str,
) -> Result<(File, &'static str)> {
    space(dir, r.bytes)?;
    let mut progress = DownloadProgress::new(true);
    let client = client(true)?;
    let official = format!("{RELEASES}download/v{}/{}", r.version, r.filename());
    let mut urls = Vec::new();
    if let Some(base) = custom {
        urls.push((format!("{base}{}", r.filename()), "custom"));
    }
    if route != "mirror" {
        urls.push((official.clone(), "github"));
    }
    for proxy in MIRRORS {
        urls.push((format!("{proxy}{official}"), "mirror"));
    }
    if route == "mirror" {
        urls.push((official, "github"));
    }
    let mut error = "network";
    for (url, label) in urls {
        progress.report(0);
        match fetch(&client, &url, r, dir, &mut progress).await {
            Ok(file) => return Ok((file, label)),
            Err(e) if e.to_string() == "invalid" => error = "invalid",
            Err(e) if e.to_string() == "network" => (),
            Err(e) => return Err(e),
        }
    }
    Err(error.into())
}

const BINARIES: &[&str] = &[
    "kindle-legado",
    "kindle-worker",
    "kindle-pages",
    "kindle-mobi",
    "device-info",
    "fb-session",
    "framework-session",
    "fsr-session",
    "screen-refresh",
];
const SCRIPTS: &[&str] = &[
    "kindle-session.sh",
    "portable-session.sh",
    "power-ready.lua",
    "usb-state.sh",
    "open-reader.sh",
    "wifi-upload-firewall.sh",
    "power-session.sh",
    "power-guard.sh",
    "portable-power-session.sh",
    "platform.sh",
];

fn component(path: &str) -> bool {
    (matches!(path, "start.sh" | "preflight.sh" | "VERSION")
        || path.starts_with("bin/")
        || path.starts_with("assets/")
        || path.starts_with("licenses/"))
        && path.split('/').all(|part| {
            !part.is_empty()
                && !part.starts_with('.')
                && part
                    .bytes()
                    .all(|b| b.is_ascii_alphanumeric() || b"._-".contains(&b))
        })
}

fn unpack(file: File, stage: &Path, expected: &str) -> Result<Vec<u8>> {
    let mut zip = zip::ZipArchive::new(file)?;
    if zip.len() > 1024 {
        return Err("invalid".into());
    }
    let manifest: Value = {
        let f = zip.by_name("MANIFEST.json")?;
        if f.size() > (512 << 10) {
            return Err("invalid".into());
        }
        serde_json::from_reader(io::BufReader::new(f.take(512 << 10)))?
    };
    let m = &manifest;
    if m["kind"] != "install"
        || m["channel"] != "release"
        || m["version"] != expected
        || m["targetABIs"]["kindlepw2"] != "armv7-unknown-linux-musleabi"
        || m["targetABIs"]["kindlehf"] != "armv7-unknown-linux-musleabihf"
    {
        return Err("invalid".into());
    }
    let files = m["files"].as_object().ok_or("invalid")?;
    let mut total = 0u64;
    let mut needed = BTreeSet::new();
    for (name, entry) in files {
        let Some(path) = name.strip_prefix("kindle-legado/") else {
            continue;
        };
        if path == "inbox/" {
            continue;
        }
        if !component(path) || !needed.insert(path) {
            return Err("invalid".into());
        }
        total = total
            .checked_add(entry["bytes"].as_u64().ok_or("invalid")?)
            .ok_or("invalid")?;
    }
    if total > MAX_EXPANDED {
        return Err("invalid".into());
    }
    for path in [
        "VERSION",
        "preflight.sh",
        "start.sh",
        "assets/launch-icon.png",
        "licenses/AGPL-3.0.txt",
    ] {
        if !needed.contains(path) {
            return Err("invalid".into());
        }
    }
    for script in SCRIPTS {
        if !needed.contains(format!("bin/{script}").as_str()) {
            return Err("invalid".into());
        }
    }
    for abi in ["kindlepw2", "kindlehf"] {
        for name in BINARIES {
            if !needed.contains(format!("bin/{abi}/{name}").as_str()) {
                return Err("invalid".into());
            }
        }
    }
    space(stage, total)?;
    let mut checks = Vec::new();
    let mut buf = vec![0u8; 64 * 1024];
    for i in 0..zip.len() {
        let mut f = zip.by_index(i)?;
        let name = f.name()?.into_owned();
        let Some(path) = name.strip_prefix("kindle-legado/") else {
            continue;
        };
        if path == "inbox/" && f.is_dir() {
            continue;
        }
        let entry = files.get(&name).ok_or("invalid")?;
        if !needed.remove(path)
            || !f.is_file()
            || f.is_symlink()
            || f.size() == 0
            || entry["bytes"].as_u64() != Some(f.size())
        {
            return Err("invalid".into());
        }
        let dest = stage.join(path);
        fs::create_dir_all(dest.parent().ok_or("invalid")?)?;
        let mut out = File::create_new(&dest)?;
        let mut digest = Sha256::new();
        let mut written = 0;
        loop {
            let n = f.read(&mut buf)?;
            if n == 0 {
                break;
            }
            written += n as u64;
            if written > f.size() {
                return Err("invalid".into());
            }
            digest.update(&buf[..n]);
            out.write_all(&buf[..n])?;
        }
        let hash = hex::encode(digest.finalize());
        if written != f.size() || entry["sha256"] != hash {
            return Err("invalid".into());
        }
        if entry["mode"] == "0755" && !stage.starts_with("/mnt/us") {
            out.set_permissions(fs::Permissions::from_mode(0o755))?;
        }
        writeln!(checks, "{hash}  {path}")?;
    }
    if !needed.is_empty()
        || read_small(&stage.join("VERSION"), 32)? != format!("{expected}\n").as_bytes()
    {
        return Err("invalid".into());
    }
    Ok(checks)
}

fn publish(dir: &Path, private: &Path, current: &[u8], file: File, expected: &str) -> Result<()> {
    let stage = dir.join("ready");
    fs::create_dir(&stage)?;
    let result = (|| -> Result<()> {
        let checks = unpack(file, &stage, expected)?;
        // The receipt is kept outside USB storage. Bind it to this exact old
        // version so a later manual installation supersedes a pending update.
        let mut receipt = tempfile::NamedTempFile::new_in(private)?;
        writeln!(
            receipt,
            "{}  ../../VERSION",
            hex::encode(Sha256::digest(current))
        )?;
        receipt.write_all(&checks)?;
        receipt.as_file().sync_all()?;
        if dir.starts_with("/mnt/us")
            && !std::process::Command::new("/bin/sync").status()?.success()
        {
            return Err("storage".into());
        }
        receipt.persist(private.join("update.ready"))?;
        Ok(())
    })();
    if result.is_err() {
        let _ = fs::remove_dir_all(&stage);
    }
    result
}

fn failure(e: &(dyn Error + 'static)) -> &'static str {
    if let Some(io) = e.downcast_ref::<io::Error>() {
        return if io.raw_os_error() == Some(libc::ENOSPC) {
            "space"
        } else {
            "storage"
        };
    }
    match e.to_string().as_str() {
        "network" => "network",
        "space" => "space",
        "storage" => "storage",
        _ => "invalid",
    }
}

pub(super) async fn run(state: &Path, install: Option<&str>) -> Result<Value> {
    if !state.ends_with("data/source-state") {
        return Err("invalid update root".into());
    }
    let root = state.parent().unwrap().parent().unwrap();
    let Ok(raw) = read_small(&root.join("VERSION"), 32) else {
        return Ok(json!({"status":"unknown"}));
    };
    let current = std::str::from_utf8(&raw)?.trim();
    let Some(installed) = version(current) else {
        return Ok(json!({"status":"unknown"}));
    };
    let private = std::env::var_os("KL_CORE_PRIVATE_DIR")
        .map(std::path::PathBuf::from)
        .filter(|p| p.is_absolute() && p.is_dir());
    let dir = root.join(".app-update");
    if let Some(private) = &private {
        if private.join("update.ready").is_file() {
            let target = read_small(&dir.join("ready/VERSION"), 32).unwrap_or_default();
            let v = std::str::from_utf8(&target).unwrap_or("").trim();
            if version(v).is_some_and(|n| n > installed) {
                return Ok(json!({"current":current,"status":"ready","version":v}));
            }
            fs::remove_file(private.join("update.ready"))?;
        }
    }
    let mirror = custom_mirror(root);
    let cached = install.and_then(|v| checked_offer(private.as_deref()?, v));
    let cached_hit = cached.is_some();
    let (r, route) = if let Some(offer) = cached {
        offer
    } else {
        let (r, route) = match latest(mirror.as_deref()).await {
            Ok(r) => r,
            Err(e) => return Ok(json!({"current":current,"status":failure(&*e)})),
        };
        if version(&r.version).unwrap() > installed {
            if let Some(p) = &private {
                if save_offer(p, &r, route).is_err() {
                    return Ok(json!({"current":current,"status":"storage"}));
                }
            } else if install.is_some() {
                return Ok(json!({"current":current,"status":"storage"}));
            }
        }
        (r, route)
    };
    let mut reply = json!({"current":current,"version":r.version,"bytes":r.bytes,"route":route,"status":"available"});
    if version(&r.version).unwrap() <= installed {
        reply["status"] = json!("current");
    } else if cached_hit {
        let Some(private) = private else {
            return Err("no private storage".into());
        };
        let _lock = super::state_lock(&private, "update.lock")?;
        if private.join("update.ready").exists()
            || private.join("update.testing").exists()
            || private.join("update.applying").exists()
        {
            return Err("update in progress".into());
        }
        if !dir.try_exists()? {
            fs::create_dir(&dir)?;
        }
        if !dir.symlink_metadata()?.is_dir() {
            return Err("invalid staging area".into());
        }
        let stage = dir.join("ready");
        if stage.try_exists()? {
            fs::remove_dir_all(&stage)?;
        }
        match download(&r, mirror.as_deref(), &dir, route).await {
            Ok((file, via)) => {
                reply["route"] = json!(via);
                reply["status"] = json!(match publish(&dir, &private, &raw, file, &r.version) {
                    Ok(()) => "ready",
                    Err(e) => failure(&*e),
                });
            }
            Err(e) => reply["status"] = json!(failure(&*e)),
        }
    }
    Ok(reply)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_exact_stable_install_assets() {
        assert!(version("0.10.0") > version("0.9.99"));
        for v in [
            "../1.2.3",
            "1.02.3",
            "1.2.3-beta",
            "1.2",
            "1.2.3.4",
            "+1.2.3",
            "",
        ] {
            assert_eq!(version(v), None);
        }
        let hash = "ab".repeat(32);
        let mut info = json!({"tag_name":"v0.7.1","draft":false,"prerelease":false,
            "assets":[{"name":"kindle-legado-0.7.1-install.zip","state":"uploaded",
                       "digest":format!("sha256:{hash}"),"size":123}]});
        let parse = |v: &Value| Release::github(&serde_json::to_vec(v).unwrap());
        let release = parse(&info).unwrap();
        let tmp = tempfile::tempdir().unwrap();
        save_offer(tmp.path(), &release, "github").unwrap();
        assert_eq!(checked_offer(tmp.path(), "0.7.1").unwrap().0.sha256, hash);
        assert!(checked_offer(tmp.path(), "0.7.2").is_none());
        info["prerelease"] = json!(true);
        assert!(parse(&info).is_none());
        info["prerelease"] = json!(false);
        info["assets"][0]["name"] = json!("kindle-legado-0.7.1-source.zip");
        assert!(parse(&info).is_none());
        for path in [
            "bin/../VERSION",
            "data/notes",
            "inbox/a",
            "/bin/b",
            "bin/a\\b",
            "bin/.hidden",
            "assets/../../data",
        ] {
            assert!(!component(path));
        }
    }

    #[test]
    fn signed_feed_binds_version_size_and_content() {
        use ring::signature::{Ed25519KeyPair, KeyPair};
        let pair = Ed25519KeyPair::from_seed_unchecked(&[13; 32]).unwrap();
        let key = hex::encode(pair.public_key());
        let hash = "de".repeat(32);
        let sig = pair.sign(format!("Kindle-Legado/update/1\n1.0.0\n42\n{hash}\n").as_bytes());
        let data = json!({"version":"1.0.0","bytes":42,"sha256":hash,"signature":hex::encode(sig)});
        let raw = serde_json::to_vec(&data).unwrap();
        assert!(Release::signed(&raw, &key).is_some());
        assert!(Release::signed(&raw, KEY).is_none());
        for (name, value) in [
            ("version", json!("1.0.1")),
            ("bytes", json!(43)),
            ("sha256", json!("00".repeat(32))),
        ] {
            let mut changed = data.clone();
            changed[name] = value;
            assert!(Release::signed(&serde_json::to_vec(&changed).unwrap(), &key).is_none());
        }
    }

    #[test]
    fn check_actual_signed_release_if_supplied() {
        let Some(folder) = std::env::var_os("KL_TEST_SIGNED_RELEASE") else {
            return;
        };
        let folder = Path::new(&folder);
        let feed = fs::read(folder.join("kindle-legado-update.json")).unwrap();
        let release = Release::signed(&feed, KEY).unwrap();
        let mut file = File::open(folder.join(release.filename())).unwrap();
        let mut hash = Sha256::new();
        assert_eq!(io::copy(&mut file, &mut hash).unwrap(), release.bytes);
        assert_eq!(hex::encode(hash.finalize()), release.sha256);
        let tmp = tempfile::tempdir().unwrap();
        publish(tmp.path(), tmp.path(), b"0.0.1\n", file, &release.version).unwrap();
        assert!(tmp.path().join("update.ready").is_file());
        assert!(!tmp.path().join("ready/inbox").exists());
        assert!(!tmp.path().join("ready/fonts").exists());
        for abi in ["kindlehf", "kindlepw2"] {
            assert!(
                tmp.path()
                    .join(format!("ready/bin/{abi}/kindle-worker"))
                    .is_file()
            );
        }
    }
}
