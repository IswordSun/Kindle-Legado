// Imports are local. Only a small sorted index is kept in memory while building
// a dictionary. Native lookup reads individual entries without spawning a worker.
use super::{fs, json, state_lock, sync, Deserialize, Error, File, Path, PathBuf, Serialize, Value};
use flate2::read::MultiGzDecoder;
use std::hash::{DefaultHasher, Hash, Hasher};
use std::io::{self, BufRead, BufReader, BufWriter, Read, Seek, Write};
use std::os::unix::fs::FileExt;

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const MAX_ENTRIES: usize = 500_000;
const MAX_BYTES: u64 = 512 * 1024 * 1024;
const MAX_LINE: usize = 256 * 1024;

#[derive(Debug, thiserror::Error)]
pub(super) enum ImportError {
    #[error("StarDict .syn file missing or unreadable")]
    MissingSynonyms,
    #[error("invalid StarDict synonym index")]
    InvalidSynonyms,
    #[error("dictionary exceeds {MAX_ENTRIES} entries")]
    EntryLimit,
    #[error("dictionary index verification failed")]
    Integrity,
}

impl ImportError {
    pub(super) fn code(&self) -> &'static str {
        match self {
            Self::MissingSynonyms => "DICTIONARY_SYN_MISSING",
            Self::InvalidSynonyms => "DICTIONARY_SYN_INVALID",
            Self::EntryLimit => "DICTIONARY_ENTRY_LIMIT",
            Self::Integrity => "DICTIONARY_INTEGRITY",
        }
    }
}

#[derive(Serialize, Deserialize)]
struct Dictionary {
    id: String,
    file: String,
    name: String,
    count: usize,
    enabled: bool,
}
#[derive(Serialize, Deserialize, Default)]
struct Catalog {
    installed: Vec<Dictionary>,
    manual: bool,
}

fn directory(path: &Path) -> Result<()> {
    if !path.exists() { fs::create_dir(path)?; }
    if !path.symlink_metadata()?.is_dir() { return Err("expected dictionary directory".into()); }
    Ok(())
}

fn open(path: &Path) -> Result<File> {
    let meta = path.symlink_metadata()?;
    if !meta.is_file() || meta.len() > MAX_BYTES { return Err("invalid dictionary file".into()); }
    Ok(File::open(path)?)
}

// KLD1, data-end and record count (u32 LE), followed by UTF-8 word<TAB>definition
// records, then sorted (FNV-1a u64, offset u32, length u32) tuples. The reader
// compares the full key after the hash search, including for duplicate senses.
type Entry = (u64, u32, u32);

struct Builder<'a> {
    writer: BufWriter<&'a mut File>,
    offsets: Vec<Entry>,
    index_sum: u64,
    end: u32,
    skipped: usize,
}

// Accumulate the entries before sorting, preserving multiplicity but ignoring
// order. This checksum is local to the import and never becomes part of KLD1.
fn fingerprint(entry: Entry) -> u64 {
    let mut h = DefaultHasher::new();
    entry.hash(&mut h);
    h.finish()
}

fn verify_index(file: &mut File, end: u32, count: u32, expected: u64) -> Result<()> {
    file.rewind()?;
    let mut header = [0; 12];
    file.read_exact(&mut header)?;
    if &header[..4] != b"KLD1" || header[4..8] != end.to_le_bytes()
        || header[8..] != count.to_le_bytes()
        || file.metadata()?.len() != u64::from(end) + 16 * u64::from(count) {
        return Err(ImportError::Integrity.into());
    }
    // Only re-read the index, even for dictionaries with large definitions.
    file.seek(io::SeekFrom::Start(u64::from(end)))?;
    let mut src = BufReader::with_capacity(64 * 1024, file);
    let mut previous = None;
    let mut sum = 0u64;
    for _ in 0..count {
        let mut bytes = [0; 16];
        src.read_exact(&mut bytes)?;
        let hash = u64::from_le_bytes(bytes[..8].try_into()?);
        let offset = u32::from_le_bytes(bytes[8..12].try_into()?);
        let len = u32::from_le_bytes(bytes[12..].try_into()?);
        let entry = (hash, offset, len);
        if previous.is_some_and(|prev| prev > entry) || offset < 12 || offset >= end
            || len == 0 || len > end - offset {
            return Err(ImportError::Integrity.into());
        }
        sum = sum.wrapping_add(fingerprint(entry));
        previous = Some(entry);
    }
    if sum != expected { return Err(ImportError::Integrity.into()); }
    Ok(())
}

fn clip(text: &str, bytes: usize) -> &str {
    &text[..text.floor_char_boundary(bytes.min(text.len()))]
}

fn star_word<'a>(src: &mut impl BufRead, term: &'a mut Vec<u8>) -> Result<&'a str> {
    term.clear();
    src.take(1025).read_until(0, term)?;
    if term.pop() != Some(0) { return Err("invalid StarDict word index".into()); }
    Ok(std::str::from_utf8(term)?)
}

fn star_number(src: &mut impl Read) -> io::Result<u32> {
    let mut bytes = [0; 4];
    src.read_exact(&mut bytes)?;
    Ok(u32::from_be_bytes(bytes))
}

impl Builder<'_> {
    fn add(&mut self, word: &str, meaning: &str) -> Result<()> {
        let word = word.trim();
        let meaning = meaning.trim();
        if word.is_empty() || word.len() > 80 || word.chars().any(char::is_control) ||
            meaning.is_empty() || meaning.contains('\0') {
            self.skipped += 1;
            return Ok(());
        }
        let word = word.to_ascii_lowercase();
        let meaning = clip(meaning, 3800);
        let length = (word.len() + 1 + meaning.len()) as u32;
        if self.offsets.len() >= MAX_ENTRIES { return Err(ImportError::EntryLimit.into()); }
        if u64::from(self.end + length) > MAX_BYTES {
            return Err("dictionary exceeds limit".into());
        }
        let hash = word.bytes().fold(14695981039346656037u64, |h, b| (h ^ u64::from(b)).wrapping_mul(1099511628211));
        let entry = (hash, self.end, length);
        self.index_sum = self.index_sum.wrapping_add(fingerprint(entry));
        self.offsets.push(entry);
        self.writer.write_all(word.as_bytes())?;
        self.writer.write_all(b"\t")?;
        self.writer.write_all(meaning.as_bytes())?;
        self.end += length;
        Ok(())
    }

    fn finish(mut self) -> Result<(usize,usize)> {
        if self.offsets.is_empty() { return Err("no usable entries".into()); }
        self.offsets.sort_unstable();
        for (hash, offset, len) in &self.offsets {
            self.writer.write_all(&hash.to_le_bytes())?;
            self.writer.write_all(&offset.to_le_bytes())?;
            self.writer.write_all(&len.to_le_bytes())?;
        }
        let count = self.offsets.len();
        drop(self.offsets);
        self.writer.rewind()?;
        self.writer.write_all(b"KLD1")?;
        self.writer.write_all(&self.end.to_le_bytes())?;
        self.writer.write_all(&(count as u32).to_le_bytes())?;
        self.writer.flush()?;
        self.writer.get_ref().sync_all()?;
        verify_index(self.writer.get_mut(), self.end, count as u32, self.index_sum)?;
        Ok((count,self.skipped))
    }

    fn text(&mut self, path: &Path) -> Result<()> {
        let mut src = BufReader::new(open(path)?);
        let mut line = String::new();
        loop {
            line.clear();
            let n = src.by_ref().take(MAX_LINE as u64 + 1).read_line(&mut line)?;
            if n == 0 { break; }
            if n > MAX_LINE { return Err("entry too large".into()); }
            let row = line.trim_start_matches('\u{feff}').trim_end();
            if row.is_empty() || row.starts_with('#') { continue; }
            if let Some((key, value)) = row.split_once('\t') {
                self.add(key, &value.replace("\\n","\n").replace('\t'," "))?;
            } else if let Some((forms, definition)) = row.split_once(" [") {
                // CC-CEDICT: traditional simplified [pronunciation] /sense/...
                if let Some((trad, simp)) = forms.split_once(' ') {
                    if definition.contains("] /") && definition.ends_with('/') {
                        let meaning = format!("[{}",definition.trim_end_matches('/').replace("] /","]\n").replace('/'," · "));
                        self.add(simp, &meaning)?;
                        if trad != simp { self.add(trad, &meaning)?; }
                        continue;
                    }
                }
                self.skipped += 1;
            } else { self.skipped += 1; }
        }
        Ok(())
    }

    fn stardict(&mut self, path: &Path, dest: &Path) -> Result<String> {
        let mut info = String::new();
        open(path)?.take(65537).read_to_string(&mut info)?;
        if info.len() > 65536 || !info.trim_start_matches('\u{feff}').starts_with("StarDict's dict ifo file") {
            return Err("bad StarDict header".into());
        }
        let field = |name: &str| info.lines().find_map(|s| s.strip_prefix(name)).unwrap_or("").trim();
        let types = field("sametypesequence=");
        let wide = match field("idxoffsetbits=") {
            "" | "32" => false,
            "64" => true,
            _ => return Err("unsupported StarDict offset width".into()),
        };
        if types.len() > 64 { return Err("unsupported StarDict".into()); }
        let expected: usize = field("wordcount=").parse()?;
        let synonyms = match field("synwordcount=") {
            "" => 0,
            count => count.parse::<usize>().map_err(|_| ImportError::InvalidSynonyms)?,
        };
        if expected == 0 { return Err("invalid word count".into()); }
        if expected > MAX_ENTRIES || synonyms > MAX_ENTRIES - expected {
            return Err(ImportError::EntryLimit.into());
        }
        let syn = if synonyms > 0 {
            let file = open(&path.with_extension("syn")).map_err(|_| ImportError::MissingSynonyms)?;
            Some(BufReader::new(file))
        } else { None };
        self.offsets.try_reserve_exact(expected + synonyms)?;
        let idx = path.with_extension("idx");
        let source: Box<dyn Read> = if idx.exists() { Box::new(open(&idx)?) }
            else { Box::new(MultiGzDecoder::new(open(&path.with_extension("idx.gz"))?)) };
        let mut index = BufReader::new(source);
        let raw = path.with_extension("dict");
        // Kindle FSP cannot reliably seek in an unlinked temporary file.
        // Keep the name until the final definition has been read.
        let mut inflated;
        let mut plain;
        let data = if raw.exists() {
            plain = open(&raw)?;
            &mut plain
        } else {
            let gzip = MultiGzDecoder::new(open(&path.with_extension("dict.dz"))?);
            inflated = tempfile::NamedTempFile::new_in(dest)?;
            let dest = inflated.as_file_mut();
            if io::copy(&mut gzip.take(MAX_BYTES+1), &mut *dest)? > MAX_BYTES {
                return Err("StarDict data too large".into());
            }
            dest
        };
        let size = data.metadata()?.len();
        data.rewind()?;
        let mut data = BufReader::new(data);
        let mut cursor = 0u64;
        let mut term = Vec::new();
        let mut body = Vec::new();
        let mut raw_size = 0u64;
        for ordinal in 0..expected {
            let word = star_word(&mut index, &mut term)?;
            let high = if wide { u64::from(star_number(&mut index)?) << 32 } else { 0 };
            let start = high | u64::from(star_number(&mut index)?);
            let len = star_number(&mut index)? as usize;
            raw_size += len as u64;
            if start > size || len as u64 > size - start || raw_size > MAX_BYTES {
                return Err("invalid definition bounds".into());
            }
            if len > MAX_LINE {
                self.skipped += 1;
            } else {
                // Most .idx entries refer to adjacent definitions. Do not
                // invalidate the read buffer for each word on Kindle FSP.
                if start != cursor { data.seek_relative(start as i64 - cursor as i64)?; }
                body.resize(len, 0);
                data.read_exact(&mut body)?;
                cursor = start + len as u64;
                self.add(word, &star_text(&body, types.as_bytes())?)?;
            }
            // .syn numbers refer to the original .idx order, including
            // skipped words. Keep their slots until all aliases are resolved.
            if syn.is_some() && self.offsets.len() == ordinal {
                self.offsets.push((0, 0, 0));
            }
        }
        if !index.fill_buf()?.is_empty() { return Err("mismatched word count".into()); }
        if let Some(syn) = syn { self.star_aliases(syn, synonyms)?; }
        Ok(field("bookname=").to_owned())
    }

    // Reuse the decoded, clipped definitions in the staging file.
    // Positional reads keep the append cursor and KLD1 format intact.
    fn star_aliases(&mut self, mut syn: impl BufRead, count: usize) -> Result<()> {
        let originals = self.offsets.len();
        let mut term = Vec::new();
        let mut body = Vec::new();
        self.writer.flush()?;
        for _ in 0..count {
            let alias = star_word(&mut syn, &mut term).map_err(|_| ImportError::InvalidSynonyms)?;
            let target = star_number(&mut syn).map_err(|_| ImportError::InvalidSynonyms)? as usize;
            if target >= originals { return Err(ImportError::InvalidSynonyms.into()); }
            let (_, offset, len) = self.offsets[target];
            if len == 0 { self.skipped += 1; continue; }
            if len > MAX_LINE as u32 { return Err(ImportError::Integrity.into()); }
            body.resize(len as usize, 0);
            self.writer.get_ref().read_exact_at(&mut body, u64::from(offset))?;
            let (original, meaning) = std::str::from_utf8(&body)?.split_once('\t')
                .ok_or("invalid staged dictionary entry")?;
            if !original.eq_ignore_ascii_case(alias.trim()) {
                self.add(alias, meaning)?;
            }
        }
        if !syn.fill_buf()?.is_empty() { return Err(ImportError::InvalidSynonyms.into()); }
        self.offsets.retain(|&(_, _, len)| len != 0);
        Ok(())
    }
}

fn star_text(mut bytes: &[u8], types: &[u8]) -> Result<String> {
    let mut parts = Vec::new();
    let mut i = 0;
    while !bytes.is_empty() {
        let kind = if types.is_empty() {
            let kind = bytes[0];
            bytes = &bytes[1..];
            kind
        } else { types[i] };
        i += 1;
        if i > 64 || !kind.is_ascii_alphabetic() { return Err("invalid StarDict type".into()); }
        let value;
        if i == types.len() {
            value = bytes;
            bytes = &[];
        } else if kind.is_ascii_uppercase() {
            let count = u32::from_be_bytes(bytes.get(..4).ok_or("short field")?.try_into()?) as usize;
            bytes = bytes[4..].get(count..).ok_or("bad binary field")?;
            continue;
        } else {
            let end = bytes.iter().position(|&b| b == 0).ok_or("missing terminator")?;
            value = &bytes[..end];
            bytes = &bytes[end+1..];
        }
        if !matches!(kind,b'm'|b'l'|b't'|b'h'|b'g'|b'x'|b'k'|b'y'|b'w') { continue; }
        let part = std::str::from_utf8(value)?.trim_end_matches('\0').trim();
        if part.is_empty() { continue; }
        if matches!(kind,b'h'|b'g'|b'x'|b'k') {
            parts.push(scraper::Html::parse_fragment(part).root_element().text().collect::<Vec<_>>().join(" "));
        } else { parts.push(part.to_owned()); }
    }
    Ok(parts.join("\n"))
}

fn candidates(root: &Path) -> Result<Vec<(String,String,PathBuf)>> {
    let inbox = root.join("inbox");
    directory(&inbox)?;
    let dir = inbox.join("dictionaries");
    directory(&dir)?;
    let mut all = Vec::new();
    for entry in fs::read_dir(dir)? {
        let entry = entry?;
        let Ok(name) = entry.file_name().into_string() else { continue; };
        if name.starts_with('.') || !entry.file_type()?.is_file() || name.chars().any(char::is_control) { continue; }
        let path = entry.path();
        let ext = path.extension().and_then(|v| v.to_str()).unwrap_or("").to_ascii_lowercase();
        if matches!(ext.as_str(),"ifo"|"tsv"|"tab"|"txt"|"u8") {
            all.push((name.clone(),sync::digest(name.as_bytes()),path));
        }
    }
    all.sort();
    Ok(all)
}

pub(super) fn run(state: &Path, action: &str, id: Option<String>) -> Result<Value> {
    if !state.ends_with("data/source-state") { return Err("expected Kindle state".into()); }
    let root = state.parent().unwrap().parent().unwrap();
    directory(state)?;
    let _guard = state_lock(state, "dictionaries.lock")?;
    let dir = state.join("dictionaries");
    directory(&dir)?;
    let settings = dir.join("index.json");
    let mut catalog: Catalog = sync::load(&settings, 65536)?.unwrap_or_default();
    if catalog.installed.len() > 16 || catalog.installed.iter().any(|d|
        d.file.len()!=32 || !d.file.bytes().all(|b| b.is_ascii_hexdigit())) {
        return Err("invalid catalog".into());
    }
    let mut skipped = 0;
    let id = id.unwrap_or_default();
    let mut retired = None;
    match action {
        "list" => (),
        "browse" => {
            let rows: Vec<_> = candidates(root)?.into_iter().map(|(name,key,_)|
                json!({"name":name,"id":key,"count":0,"enabled":catalog.installed.iter().any(|d| d.id==key)})).collect();
            return Ok(json!({"items":rows}));
        }
        "auto" => catalog.manual = !catalog.manual,
        "import" => {
            let (name,_,path) = candidates(root)?.into_iter().find(|row| row.1==id).ok_or("missing dictionary")?;
            if catalog.installed.len() >= 16 && !catalog.installed.iter().any(|d| d.id==id) {
                return Err("dictionary limit".into());
            }
            let mut staged = tempfile::NamedTempFile::new_in(&dir)?;
            staged.write_all(&[0;12])?;
            let mut builder = Builder {
                writer: BufWriter::with_capacity(64 * 1024, staged.as_file_mut()),
                offsets: vec![], index_sum: 0, end: 12, skipped: 0,
            };
            let title = if name.to_ascii_lowercase().ends_with(".ifo") {
                builder.stardict(&path,&dir)?
            } else { builder.text(&path)?; String::new() };
            let count;
            (count,skipped) = builder.finish()?;
            let file = uuid::Uuid::new_v4().simple().to_string();
            staged.persist(dir.join(&file))?;
            let title = if title.is_empty() { path.file_stem().unwrap().to_str().unwrap() } else { &title };
            let entry = Dictionary {id:id.clone(),file,name:clip(title,120).replace(char::is_control," "),count,enabled:true};
            if let Some(item) = catalog.installed.iter_mut().find(|d| d.id==id) {
                retired = Some(std::mem::replace(item,entry).file);
            } else { catalog.installed.insert(0,entry); }
        }
        "enable" | "prefer" | "remove" => {
            let i = catalog.installed.iter().position(|d| d.id==id).ok_or("unknown dictionary")?;
            let mut item = catalog.installed.remove(i);
            match action {
                "remove" => retired = Some(item.file),
                "prefer" => { item.enabled=true; catalog.installed.insert(0,item); }
                _ => { item.enabled = !item.enabled; catalog.installed.insert(i,item); }
            }
        }
        _ => return Err("unknown dictionary operation".into()),
    }
    if action != "list" {
        sync::save(&settings,&catalog)?;
        if let Some(file) = retired { fs::remove_file(dir.join(file))?; }
    }
    Ok(json!({"items":catalog.installed,"manual":catalog.manual,"skipped":skipped}))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejects_damaged_staged_indexes() -> Result<()> {
        let mut file = tempfile::tempfile()?;
        let first = (1u64, 12u32, 3u32);
        let second = (2u64, 15u32, 3u32);
        let sum = fingerprint(first).wrapping_add(fingerprint(second));
        file.write_all(b"KLD1\x12\0\0\0\x02\0\0\0a\txb\ty")?;
        for (hash, offset, len) in [first, second] {
            file.write_all(&hash.to_le_bytes())?;
            file.write_all(&offset.to_le_bytes())?;
            file.write_all(&len.to_le_bytes())?;
        }
        verify_index(&mut file, 18, 2, sum)?;
        // A lost hash still leaves this table sorted and both offsets valid.
        file.write_all_at(&0u64.to_le_bytes(), 18)?;
        assert!(verify_index(&mut file, 18, 2, sum).is_err());
        file.write_all_at(&1u64.to_le_bytes(), 18)?;
        let mut rows = [0; 32];
        file.read_exact_at(&mut rows, 18)?;
        rows.rotate_left(16);
        file.write_all_at(&rows, 18)?;
        assert!(verify_index(&mut file, 18, 2, sum).is_err());
        rows.rotate_left(16);
        file.write_all_at(&rows, 18)?;
        file.set_len(49)?;
        assert!(verify_index(&mut file, 18, 2, sum).is_err());
        Ok(())
    }
}
