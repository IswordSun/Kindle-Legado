// A snapshot covers the Kindle data tree as one unit. Credentials, the
// executable, incoming files and the backup itself all live outside that tree.
use super::{fs, io, json, Error, File, Path, PathBuf, Read, Value, Write};
use sha2::{Digest, Sha256};
use std::os::unix::ffi::OsStrExt;

type Result<T> = std::result::Result<T, Box<dyn Error>>;

fn directory(path: &Path) -> io::Result<bool> {
    match path.symlink_metadata() {
        Ok(m) if m.is_dir() => Ok(true),
        Ok(_) => Err(io::Error::other("not a regular directory")),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(false),
        Err(e) => Err(e),
    }
}

fn size(path: &Path) -> io::Result<u64> {
    if !directory(path)? { return Ok(0); }
    let mut bytes = 0;
    for entry in fs::read_dir(path)? {
        let entry = entry?;
        let kind = entry.file_type()?;
        if kind.is_dir() { bytes += size(&entry.path())?; }
        else if kind.is_file() { bytes += entry.metadata()?.len(); }
    }
    Ok(bytes)
}

fn copy_tree(src: &Path, dest: Option<&Path>, hash: &mut Sha256, depth: usize) -> Result<()> {
    if depth > 64 || !directory(src)? { return Err("invalid snapshot directory".into()); }
    if let Some(dir) = dest { fs::create_dir(dir)?; }
    let mut names = fs::read_dir(src)?.map(|e| e.map(|e| e.file_name())).collect::<io::Result<Vec<_>>>()?;
    names.sort();
    for name in names {
        let path = src.join(&name);
        let out = dest.map(|d| d.join(&name));
        let meta = path.symlink_metadata()?;
        hash.update((name.as_bytes().len() as u64).to_le_bytes());
        hash.update(name.as_bytes());
        if meta.is_dir() {
            hash.update(b"D");
            copy_tree(&path, out.as_deref(), hash, depth + 1)?;
        } else if meta.is_file() {
            hash.update(b"F");
            hash.update(meta.len().to_le_bytes());
            let mut file = File::open(path)?;
            let mut output = out.map(File::create_new).transpose()?;
            let mut buf = vec![0; 65536];
            let mut total = 0;
            loop {
                let n = file.read(&mut buf)?;
                if n == 0 { break; }
                total += n as u64;
                hash.update(&buf[..n]);
                if let Some(f) = &mut output { f.write_all(&buf[..n])?; }
            }
            if total != meta.len() { return Err("file changed during copy".into()); }
            if let Some(f) = output { f.sync_all()?; }
        } else { return Err("non-regular file in snapshot".into()); }
    }
    hash.update(b"E");
    if let Some(dir) = dest { File::open(dir)?.sync_all()?; }
    Ok(())
}

fn digest_tree(src: &Path, dest: Option<&Path>) -> Result<String> {
    let mut hash = Sha256::new();
    copy_tree(src, dest, &mut hash, 0)?;
    Ok(hex::encode(hash.finalize()))
}

fn snapshot(data: &Path, backups: &Path, restore: bool) -> Result<()> {
    let latest = backups.join("latest");
    let old = backups.join("previous");
    if !directory(&latest)? && directory(&old)? { fs::rename(&old,&latest)?; }
    let stage = tempfile::Builder::new().prefix(".snapshot-").tempdir_in(backups)?;
    let copy = stage.path().join("data");
    let checksum = "kindle-legado-v1.sha256";
    if restore {
        if !directory(&latest)? || !directory(&latest.join("data"))? ||
            !directory(&latest.join("data/source-state"))? { return Err("missing snapshot".into()); }
        let sum = latest.join(checksum);
        let meta = sum.symlink_metadata()?;
        if !meta.is_file() || meta.len() != 64 { return Err("invalid backup".into()); }
        let expected = fs::read_to_string(sum)?;
        if digest_tree(&latest.join("data"), Some(&copy))? != expected ||
            digest_tree(&copy,None)? != expected { return Err("backup checksum mismatch".into()); }
        // Both renames are on the user volume. start.sh also recovers the
        // original tree if power is lost between them.
        let fallback = backups.join("before-restore");
        if directory(&fallback)? {
            fs::rename(&fallback,backups.join(format!("before-{}",uuid::Uuid::new_v4())))?;
        }
        let marker = backups.join(".restore-pending");
        super::sync::save_bytes(&marker, b"v1")?;
        fs::rename(data, &fallback)?;
        if let Err(e) = fs::rename(&copy,data) {
            fs::rename(&fallback,data)?;
            fs::remove_file(marker)?;
            return Err(e.into());
        }
        File::open(data.parent().unwrap())?.sync_all()?;
        File::open(backups)?.sync_all()?;
        fs::remove_file(marker)?;
    } else {
        let hash = digest_tree(data, Some(&copy))?;
        if digest_tree(&copy,None)? != hash { return Err("copy failed verification".into()); }
        super::sync::save_bytes(&stage.path().join(checksum), hash.as_bytes())?;
        if directory(&latest)? {
            // Never retire directories that were not created by this feature.
            if !latest.join(checksum).is_file() { return Err("backup location occupied".into()); }
            if directory(&old)? {
                if !old.join(checksum).is_file() { return Err("backup location occupied".into()); }
                fs::remove_dir_all(&old)?;
            }
            fs::rename(&latest,&old)?;
        }
        if let Err(e) = fs::rename(stage.path(), &latest) {
            if old.exists() { fs::rename(old,latest)?; }
            return Err(e.into());
        }
    }
    File::open(backups)?.sync_all()?;
    Ok(())
}

// Only delete resumable-download checkpoints. Reading positions, annotations
// and unrelated files share this directory and must survive a cache clear.
fn reset_downloads(progress: &Path) -> io::Result<()> {
    if !directory(progress)? { return Ok(()); }
    for entry in fs::read_dir(progress)? {
        let entry = entry?;
        let name = entry.file_name();
        let Some(ids) = name.to_str().and_then(|s| s.strip_suffix(".json.download")
            .or_else(|| s.strip_suffix(".json.download-task"))) else { continue };
        let valid = |id: &str| id.len() == 32 && id.bytes().all(|b| b.is_ascii_hexdigit() && !b.is_ascii_uppercase());
        if (valid(ids) || ids.split_once('.').is_some_and(|(a,b)| valid(a) && valid(b))) && entry.file_type()?.is_file() {
            fs::remove_file(entry.path())?;
        }
    }
    File::open(progress)?.sync_all()
}

// No arbitrary path is accepted from the UI. Clearing cached chapters is
// explicit, since it also removes intentionally downloaded online chapters.
pub(super) fn run(state: &Path, action: &str) -> Result<Value> {
    let data = state.parent().ok_or("invalid data path")?;
    if !state.ends_with("data/source-state") || !directory(data)? || !directory(state)? {
        return Err("expected Kindle data/source-state".into());
    }
    let backups = data.with_file_name("backups");
    if !directory(&backups)? { fs::create_dir(&backups)?; }
    if matches!(action, "backup" | "restore") {
        // Also exclude readers started before the shared maintenance lock
        // was introduced. The worker already holds the outer exclusive lock.
        let _lease = if action == "restore" && state.join("kindle-reading.lock").try_exists()? {
            let lease = super::open_state_lock(state, "kindle-reading.lock")?;
            lease.try_lock()?;
            Some(lease)
        } else { None };
        snapshot(data, &backups, action == "restore")?;
        if action == "backup" { return Ok(json!({"status":action, "backups":size(&backups)?})); }
        return Ok(json!({"status":action}));
    }
    let dirs = ["reader/cache/chapters","reader/data/local/chapters","reader/cache/intros",
                "reader/data/local/book_sources","reader/cache/covers"];
    let mut paths = Vec::<PathBuf>::new();
    for dir in dirs {
        let mut path = state.to_owned();
        for component in dir.split('/') {
            path.push(component);
            directory(&path)?;
        }
        paths.push(path);
    }
    let selected = match action {
        "info" => 0..0,
        "clear_metadata" => 1..4,
        "clear_cache" => {
            reset_downloads(&data.join("progress"))?;
            0..4
        },
        _ => return Err("unknown storage action".into()),
    };
    for i in selected {
        if directory(&paths[i])? { fs::remove_dir_all(&paths[i])?; }
    }
    let saved = backups.join("latest");
    let previous = backups.join("previous");
    let ready = if directory(&saved)? { saved.join("kindle-legado-v1.sha256").is_file() }
        else { directory(&previous)? && previous.join("kindle-legado-v1.sha256").is_file() };
    Ok(json!({"books":size(&data.join("books"))? + size(&state.join("books"))?, "chapters":size(&paths[0])?,
          "metadata":size(&paths[1])? + size(&paths[2])? + size(&paths[3])?,
          "covers":size(&paths[4])? + size(&state.join("covers"))?, "backups":size(&backups)?, "ready":ready}))
}
