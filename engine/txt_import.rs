// Two bounded passes. Detect the encoding while hashing, then write normalized
// text and its byte offsets together. Never buffer a whole file or a whole line.
use super::super::{ResponseSize, MAX_RESULT};
use super::{chapter_heading, Chapter, Format, TxtContentError, MAX_CHAPTER, MAX_CHAPTERS, MAX_TXT};
use encoding_rs::{DecoderResult, Encoding, GB18030, UTF_16BE, UTF_16LE, UTF_8};
use sha2::{Digest, Sha256};
use std::error::Error;
use std::fs::File;
use std::io::{BufWriter, Read, Seek, Write};
use std::path::Path;

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const BLOCK: usize = 64 * 1024;

pub(super) struct TextInfo {
    pub hash: String,
    encoding: &'static Encoding,
    bom: usize,
    preserve: bool,
}

fn blocks(
    file: &mut File,
    cancelled: &dyn Fn() -> bool,
    mut process: impl FnMut(&[u8], bool, bool) -> Result<()>,
) -> Result<String> {
    let length = file.metadata()?.len();
    if length > MAX_TXT {
        return Err("local book exceeds the format size limit".into());
    }
    if length == 0 {
        return Err(TxtContentError("TXT 没有可导入的正文").into());
    }
    file.rewind()?;
    let mut hash = Sha256::new();
    let mut buf = vec![0; BLOCK];
    let mut remaining = length as usize;
    while remaining > 0 {
        if cancelled() {
            return Err("TXT import cancelled".into());
        }
        // Even-size blocks keep UTF-16 pairs aligned despite short reads.
        let bytes = &mut buf[..remaining.min(BLOCK)];
        file.read_exact(bytes)?;
        hash.update(&*bytes);
        process(bytes, remaining == length as usize, remaining == bytes.len())?;
        remaining -= bytes.len();
    }
    if file.metadata()?.len() != length {
        return Err("local book changed during import".into());
    }
    Ok(hex::encode(hash.finalize()))
}

pub(super) fn inspect(file: &mut File, cancelled: &dyn Fn() -> bool) -> Result<TextInfo> {
    let mut marked = None;
    let mut utf8 = UTF_8.new_decoder_without_bom_handling();
    let mut scratch = vec![0; BLOCK];
    let (mut valid_utf8, mut rewrite) = (true, false);
    let (mut little, mut big) = (0, 0);
    let mut even = true;
    let hash = blocks(file, cancelled, |bytes, first, last| {
        if first {
            marked = Encoding::for_bom(bytes);
        }
        if marked.is_some() {
            return Ok(());
        }
        if valid_utf8 {
            // Completing a character from the previous block can fill the
            // output buffer before the end of a perfectly valid UTF-8 block.
            let mut input = bytes;
            loop {
                let (status, used, _) =
                    utf8.decode_to_utf8_without_replacement(input, &mut scratch, last);
                match status {
                    DecoderResult::OutputFull => input = &input[used..],
                    DecoderResult::InputEmpty => break,
                    DecoderResult::Malformed(..) => {
                        valid_utf8 = false;
                        break;
                    }
                }
            }
        }
        rewrite |= bytes.contains(&b'\r') || bytes.contains(&0x0c);
        if last {
            even = bytes.len().is_multiple_of(2);
        }
        if bytes.contains(&0) {
            for pair in bytes.chunks_exact(2) {
                match pair {
                    [b'\r' | b'\n', 0] => little += 1,
                    [0, b'\r' | b'\n'] => big += 1,
                    _ => (),
                }
            }
        }
        Ok(())
    })?;
    // As before, unmarked UTF-16 requires repeated, unambiguous line breaks.
    let (encoding, bom) = marked.unwrap_or_else(|| match (even, little, big) {
        (true, 2.., 0) => (UTF_16LE, 0),
        (true, 0, 2..) => (UTF_16BE, 0),
        _ if valid_utf8 => (UTF_8, 0),
        _ => (GB18030, 0),
    });
    Ok(TextInfo {
        hash,
        encoding,
        bom,
        preserve: bom != 0 || encoding != UTF_8 || rewrite,
    })
}

#[derive(Default)]
struct Index {
    chapters: Vec<Chapter>,
    pending: String,
    offset: usize,
    mid_line: bool,
    title: Option<String>,
    section: usize,
}

impl Index {
    fn push(&mut self, text: &str, last: bool) -> Result<()> {
        self.pending.push_str(text);
        let mut consumed = 0;
        // Look one section ahead so a short heading straddling two blocks
        // is recognized before choosing the previous section's end.
        while consumed < self.pending.len() && (last || self.pending.len() - consumed > 2 * MAX_CHAPTER) {
            let rest = &self.pending[consumed..];
            let mut end = 0;
            for line in rest.split_inclusive('\n') {
                if end >= MAX_CHAPTER {
                    break;
                }
                if end > 0 || !self.mid_line {
                    if let Some(heading) = chapter_heading(line) {
                        if end > 0 {
                            break;
                        }
                        self.title = Some(heading.to_owned());
                        self.section = 0;
                    }
                }
                end += line.len();
            }
            if end > MAX_CHAPTER {
                end = rest.floor_char_boundary(MAX_CHAPTER);
                if let Some(at) = rest[..end].rfind('\n').filter(|at| *at >= MAX_CHAPTER / 2) {
                    end = at + 1;
                }
            }
            if !rest[..end].trim().is_empty() {
                if self.chapters.len() >= MAX_CHAPTERS {
                    return Err(TxtContentError("TXT 分段超过 16384 节，请分卷后导入").into());
                }
                let name = match &self.title {
                    Some(title) if self.section == 0 => title.clone(),
                    Some(title) => format!("{title}（续 {}）", self.section),
                    None => format!("正文 {}", self.chapters.len() + 1),
                };
                self.chapters.push(Chapter {
                    name,
                    start: self.offset,
                    end: self.offset + end,
                });
                self.section += 1;
            }
            self.mid_line = !rest[..end].ends_with('\n');
            consumed += end;
            self.offset += end;
        }
        self.pending.drain(..consumed);
        Ok(())
    }
}

pub(super) fn write_book(
    mut source: File,
    stage: &Path,
    info: &TextInfo,
    cancelled: &dyn Fn() -> bool,
) -> Result<()> {
    let mut original = info
        .preserve
        .then(|| File::create(stage.join(Format::Txt.original_name())))
        .transpose()?;
    let mut body = File::create(stage.join("body.txt"))?;
    let mut index = Index::default();
    let mut decoder = info.encoding.new_decoder_without_bom_handling();
    let mut decoded = String::with_capacity(2 * BLOCK + 8);
    let mut cr = false;
    let hash = blocks(&mut source, cancelled, |bytes, first, last| {
        if let Some(raw) = &mut original {
            raw.write_all(bytes)?;
        }
        let mut input = if first {
            bytes.get(info.bom..).ok_or("TXT changed during import")?
        } else {
            bytes
        };
        loop {
            decoded.clear();
            let (status, used) = decoder.decode_to_string_without_replacement(input, &mut decoded, last);
            if matches!(status, DecoderResult::Malformed(..)) {
                return Err(TxtContentError("无法识别 TXT 编码，请另存为 UTF-8 后重试").into());
            }
            if decoded
                .chars()
                .any(|c| c.is_control() && !matches!(c, '\n' | '\r' | '\t' | '\u{c}'))
            {
                return Err(TxtContentError("TXT 含有无效控制字符，请检查文件内容").into());
            }
            let mut text = decoded.as_str();
            if cr {
                text = text.strip_prefix('\n').unwrap_or(text);
            }
            if !decoded.is_empty() {
                cr = decoded.ends_with('\r');
            }
            let normalized;
            if text.contains(['\r', '\u{c}']) {
                normalized = text.replace("\r\n", "\n").replace(['\r', '\u{c}'], "\n");
                text = &normalized;
            }
            body.write_all(text.as_bytes())?;
            let done = status == DecoderResult::InputEmpty;
            index.push(text, last && done)?;
            if done {
                break;
            }
            input = &input[used..];
        }
        Ok(())
    })?;
    if hash != info.hash {
        return Err("local book changed during import".into());
    }
    if index.chapters.is_empty() {
        return Err(TxtContentError("TXT 没有可导入的正文").into());
    }
    // Validate the actual escaped TOC before publishing. Count one entry at
    // a time instead of building a second copy of a large chapter list.
    let url = format!("{}{}", super::URL_PREFIX, info.hash);
    let mut size = ResponseSize(index.chapters.len() + 1); // brackets and commas
    for (i, chapter) in index.chapters.iter().enumerate() {
        serde_json::to_writer(&mut size, &super::text_toc_entry(&url, i, chapter))?;
        if size.0 > MAX_RESULT {
            return Err(TxtContentError("TXT 目录过长，请分卷后导入").into());
        }
    }
    if let Some(raw) = original {
        raw.sync_all()?;
    }
    body.sync_all()?;
    let mut out = BufWriter::new(File::create(stage.join("index.json"))?);
    serde_json::to_writer(&mut out, &index.chapters)?;
    out.flush()?;
    out.get_ref().sync_all()?;
    if cancelled() {
        return Err("TXT import cancelled".into());
    }
    Ok(())
}
