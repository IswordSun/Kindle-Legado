use super::{epub, label, note_reference, Book, Metadata, Result};
use encoding_rs::{Encoding, WINDOWS_1252};
use std::collections::HashMap;
use std::fmt::Write as _;

const MAX_DEPTH: usize = 64;

#[derive(Clone, Copy)]
enum Token<'a> {
    Open,
    Close,
    Word(&'a [u8], Option<i32>),
    Text(&'a [u8]),
    Char(u8),
    Symbol(u8),
    Binary(&'a [u8]),
}

struct Lexer<'a> {
    input: &'a [u8],
    at: usize,
}

impl<'a> Lexer<'a> {
    fn next(&mut self) -> Result<Option<Token<'a>>> {
        while self.input.get(self.at).is_some_and(|ch| matches!(ch, b'\r' | b'\n')) { self.at += 1; }
        let Some(&ch) = self.input.get(self.at) else { return Ok(None); };
        self.at += 1;
        let token = match ch {
            b'{' => Token::Open,
            b'}' => Token::Close,
            b'\\' => {
                let &first = self.input.get(self.at).ok_or("incomplete RTF escape")?;
                let start = self.at;
                self.at += 1;
                if first == b'\'' {
                    let hex = self.input.get(self.at..self.at + 2).ok_or("incomplete RTF hex byte")?;
                    let byte = u8::from_str_radix(std::str::from_utf8(hex)?, 16)?;
                    self.at += 2;
                    Token::Char(byte)
                } else if first.is_ascii_alphabetic() {
                    while self.input.get(self.at).is_some_and(u8::is_ascii_alphabetic) { self.at += 1; }
                    let word = &self.input[start..self.at];
                    let start = self.at;
                    if self.input.get(self.at) == Some(&b'-') &&
                        self.input.get(self.at + 1).is_some_and(u8::is_ascii_digit) { self.at += 1; }
                    while self.input.get(self.at).is_some_and(u8::is_ascii_digit) { self.at += 1; }
                    let number = if start < self.at {
                        Some(std::str::from_utf8(&self.input[start..self.at])?.parse::<i32>()?)
                    } else { None };
                    if self.input.get(self.at) == Some(&b' ') { self.at += 1; }
                    if word == b"bin" {
                        let count = number.and_then(|n| usize::try_from(n).ok()).ok_or("invalid RTF binary length")?;
                        let bytes = self.input.get(self.at..self.at + count).ok_or("truncated RTF binary payload")?;
                        self.at += count;
                        Token::Binary(bytes)
                    } else { Token::Word(word, number) }
                } else if matches!(first, b'{' | b'}' | b'\\') {
                    Token::Char(first)
                } else { Token::Symbol(first) }
            }
            _ => {
                let start = self.at - 1;
                while self.input.get(self.at).is_some_and(|ch| !matches!(ch, b'{' | b'}' | b'\\' | b'\n' | b'\r')) {
                    self.at += 1;
                }
                Token::Text(&self.input[start..self.at])
            }
        };
        Ok(Some(token))
    }

    fn required(&mut self) -> Result<Token<'a>> { self.next()?.ok_or_else(|| "unclosed RTF group".into()) }

    fn skip_group(&mut self) -> Result<()> {
        let mut depth = 1;
        while depth != 0 {
            match self.required()? {
                Token::Open => depth += 1,
                Token::Close => depth -= 1,
                _ => (),
            }
            if depth > MAX_DEPTH { return Err("RTF is nested too deeply".into()); }
        }
        Ok(())
    }
}

fn codepage(number: i32) -> Option<&'static Encoding> {
    let name = match number {
        932 => "shift_jis", 936 | 54936 => "gb18030", 949 => "euc-kr", 950 => "big5",
        874 => "windows-874", 10000 => "macintosh", 65001 => "utf-8",
        1250..=1258 => return Encoding::for_label(format!("windows-{number}").as_bytes()),
        _ => return None,
    };
    Encoding::for_label(name.as_bytes())
}

fn charset(number: i32) -> Option<&'static Encoding> {
    codepage(match number {
        77 => 10000, 128 => 932, 129 => 949, 134 => 936, 136 => 950, 161 => 1253, 162 => 1254,
        163 => 1258, 177 => 1255, 178 => 1256, 186 => 1257, 204 => 1251, 222 => 874, 238 => 1250,
        _ => return None,
    })
}

#[derive(Clone, Copy)]
struct Style {
    base: &'static Encoding,
    encoding: &'static Encoding,
    unicode_fallback: usize,
    bold: bool,
    italic: bool,
    strike: bool,
    script: &'static str,
    heading: Option<u8>,
}

impl Default for Style {
    fn default() -> Self {
        Self { base: WINDOWS_1252, encoding: WINDOWS_1252, unicode_fallback: 1,
            bold: false, italic: false, strike: false, script: "", heading: None }
    }
}

#[derive(Default)]
struct Flow {
    body: String,
    plain: String,
    captured: String,
    metadata: String,
    capture: bool,
    heading: Option<u8>,
    table: bool,
}

impl Flow {
    fn text(&mut self, text: &str, style: Style) -> Result<()> {
        if self.body.len() + text.len() > epub::MAX_MARKUP { return Err("oversized RTF paragraph".into()); }
        self.heading = self.heading.or(style.heading);
        self.plain.push_str(text);
        let flags = [(style.bold, "strong"), (style.italic, "em"), (style.strike, "s"), (!style.script.is_empty(), style.script)];
        for &(_, tag) in flags.iter().filter(|(active, _)| *active) { write!(self.body, "<{tag}>")?; }
        self.body.push_str(&epub::escape(text));
        for &(_, tag) in flags.iter().rev().filter(|(active, _)| *active) { write!(self.body, "</{tag}>")?; }
        Ok(())
    }

    fn paragraph(&mut self, book: &mut Book) -> Result<()> {
        let body = self.body.trim_end_matches("　｜　").trim();
        if !body.is_empty() {
            if self.capture {
                write!(self.captured, "<p>{body}</p>")?;
                self.metadata.push_str(&self.plain);
                self.metadata.push(' ');
                if self.captured.len() > 256 * 1024 { return Err("oversized RTF note or metadata".into()); }
            } else if let Some(level) = self.heading.filter(|_| !self.plain.trim().is_empty())
                .or_else(|| (!self.table && super::inferred_heading(&self.plain)).then_some(2)) {
                book.block(body, Some((level, &self.plain)))?;
            } else {
                book.block(&format!("<p>{body}</p>"), None)?;
            }
        }
        self.body.clear();
        self.plain.clear();
        self.heading = None;
        Ok(())
    }
}

#[derive(Default)]
struct Text {
    bytes: Vec<u8>,
    unicode: Vec<u16>,
    skip: usize,
}

impl Text {
    fn emit(&mut self, flow: &mut Flow, style: Style) -> Result<()> {
        if !self.unicode.is_empty() {
            flow.text(&String::from_utf16_lossy(&self.unicode), style)?;
            self.unicode.clear();
        }
        if !self.bytes.is_empty() {
            let (text, _) = style.encoding.decode_without_bom_handling(&self.bytes);
            flow.text(&text, style)?;
            self.bytes.clear();
        }
        Ok(())
    }

    fn bytes(&mut self, bytes: &[u8], flow: &mut Flow, style: Style) -> Result<()> {
        let skip = bytes.len().min(self.skip);
        self.skip -= skip;
        if skip == bytes.len() { return Ok(()); }
        if !self.unicode.is_empty() { self.emit(flow, style)?; }
        self.bytes.extend_from_slice(&bytes[skip..]);
        if self.bytes.len() > epub::MAX_MARKUP { return Err("oversized RTF text run".into()); }
        Ok(())
    }
}

struct Importer<'a, 'b> {
    lexer: Lexer<'a>,
    book: &'b mut Book,
    fonts: HashMap<i32, &'static Encoding>,
    headings: HashMap<i32, u8>,
    metadata: Metadata,
}

impl Importer<'_, '_> {
    fn definitions(&mut self, fonts: bool, base: &'static Encoding) -> Result<()> {
        let mut id = None;
        let mut font = None;
        let mut heading = None;
        let mut name = Vec::new();
        let mut depth = 1;
        while depth > 0 {
            match self.lexer.required()? {
                Token::Open => depth += 1,
                Token::Close => depth -= 1,
                Token::Word(b"f", value) if fonts => id = value,
                Token::Word(b"fcharset", value) if fonts => font = font.or(value.and_then(charset)),
                Token::Word(b"cpg", value) if fonts => font = value.and_then(codepage).or(font),
                Token::Word(b"s", value) if !fonts => id = value,
                Token::Word(b"outlinelevel", value) if !fonts => {
                    heading = value.filter(|n| (0..=5).contains(n)).map(|n| n as u8 + 1);
                }
                Token::Text(bytes) => {
                    name.extend_from_slice(&bytes[..bytes.len().min(256_usize.saturating_sub(name.len()))]);
                    if !bytes.contains(&b';') { continue; }
                    if let Some(id) = id.take() {
                        if fonts { self.fonts.insert(id, font.take().unwrap_or(base)); }
                        else {
                            let (decoded, _) = base.decode_without_bom_handling(&name);
                            let name = decoded.trim().trim_end_matches(';').to_ascii_lowercase();
                            let level = if matches!(name.as_str(), "title" | "标题") { Some(1) } else {
                                name.strip_prefix("heading").or_else(|| name.strip_prefix("标题"))
                                    .and_then(|n| n.trim().parse::<u8>().ok()).filter(|n| (1..=6).contains(n))
                            };
                            if let Some(level) = heading.take().or(level) { self.headings.insert(id, level); }
                        }
                    }
                    name.clear();
                }
                _ => (),
            }
            if depth > MAX_DEPTH { return Err("RTF definitions are nested too deeply".into()); }
        }
        Ok(())
    }

    fn info(&mut self, style: Style, depth: usize) -> Result<()> {
        if depth > MAX_DEPTH { return Err("RTF metadata is nested too deeply".into()); }
        loop {
            match self.lexer.required()? {
                Token::Open => {
                    let mut sink = Flow { capture: true, ..Flow::default() };
                    let mut field = self.lexer.required()?;
                    if matches!(field, Token::Symbol(b'*')) { field = self.lexer.required()?; }
                    match field {
                        Token::Word(b"upr", _) => {
                            if !matches!(self.lexer.required()?, Token::Open) {
                                return Err("invalid RTF metadata alternatives".into());
                            }
                            self.lexer.skip_group()?;
                            self.info(style, depth + 1)?;
                        }
                        Token::Word(b"ud", _) => self.info(style, depth + 1)?,
                        Token::Word(field @ (b"title" | b"author" | b"subject"), _) => {
                            self.content(None, style, &mut sink, depth + 1)?;
                            sink.paragraph(self.book)?;
                            let text = label(&sink.metadata, if field == b"subject" { 2000 } else { 255 });
                            match field {
                                b"title" => self.metadata.title = text,
                                b"author" => self.metadata.author = text,
                                _ => self.metadata.description = text,
                            }
                        }
                        Token::Close => (),
                        Token::Open => { self.lexer.skip_group()?; self.lexer.skip_group()?; }
                        _ => self.lexer.skip_group()?,
                    }
                }
                Token::Close => return Ok(()),
                _ => (),
            }
        }
    }

    fn picture(&mut self, flow: &mut Flow) -> Result<()> {
        let mut raster = false;
        let mut hex = Vec::new();
        let mut binary = None;
        loop {
            match self.lexer.required()? {
                Token::Close => break,
                Token::Open => self.lexer.skip_group()?,
                Token::Word(b"pngblip" | b"jpegblip", _) => raster = true,
                Token::Binary(bytes) if raster => binary = Some(bytes),
                Token::Text(bytes) if raster => {
                    hex.extend(bytes.iter().copied().filter(|byte| !byte.is_ascii_whitespace())
                        .take((epub::MAX_IMAGE * 2 + 1).saturating_sub(hex.len())));
                }
                _ => (),
            }
        }
        if !raster { return Ok(()); }
        let decoded;
        let bytes = if let Some(binary) = binary { binary } else {
            let Ok(data) = hex::decode(hex) else { return Ok(()); };
            decoded = data;
            &decoded
        };
        if let Some(asset) = self.book.image(bytes, false)? {
            write!(flow.body, "<img src=\"{asset}\" alt=\"\"/>")?;
        }
        Ok(())
    }

    fn shape(&mut self, flow: &mut Flow) -> Result<()> {
        let mut depth = 1;
        let mut first_in_group = false;
        while depth > 0 {
            let token = self.lexer.required()?;
            let first = first_in_group;
            first_in_group = false;
            match token {
                Token::Open => {
                    depth += 1;
                    first_in_group = true;
                }
                Token::Close => depth -= 1,
                Token::Word(b"pict", _) if first => { self.picture(flow)?; depth -= 1; }
                _ => (),
            }
            if depth > MAX_DEPTH { return Err("RTF shape is nested too deeply".into()); }
        }
        Ok(())
    }

    fn group(&mut self, style: Style, flow: &mut Flow, depth: usize) -> Result<()> {
        if depth > MAX_DEPTH { return Err("RTF is nested too deeply".into()); }
        let mut first = self.lexer.required()?;
        let starred = matches!(first, Token::Symbol(b'*'));
        if starred { first = self.lexer.required()?; }
        match first {
            Token::Word(b"info", _) if !flow.capture => self.info(style, depth),
            Token::Word(b"fonttbl", _) if !flow.capture => self.definitions(true, style.base),
            Token::Word(b"stylesheet", _) if !flow.capture => self.definitions(false, style.base),
            Token::Word(b"pict", _) => self.picture(flow),
            Token::Word(b"shp" | b"shpinst", _) => self.shape(flow),
            Token::Word(b"footnote", _) if !flow.capture => {
                let mut note = Flow { capture: true, ..Flow::default() };
                let style = Style { base: style.base, encoding: style.encoding,
                    unicode_fallback: style.unicode_fallback, ..Style::default() };
                self.content(None, style, &mut note, depth)?;
                note.paragraph(self.book)?;
                if !note.captured.is_empty() {
                    let target = self.book.note(&note.captured)?;
                    flow.body.push_str(&note_reference(&target, &self.book.note_count.to_string()));
                }
                Ok(())
            }
            Token::Word(b"upr", _) => {
                if !matches!(self.lexer.required()?, Token::Open) { return Err("invalid RTF Unicode alternatives".into()); }
                self.lexer.skip_group()?;
                self.content(None, style, flow, depth)
            }
            Token::Word(b"shppict" | b"ud" | b"fldrslt", _) => self.content(None, style, flow, depth),
            Token::Word(b"info" | b"fonttbl" | b"stylesheet" | b"footnote" | b"colortbl" | b"listtable" |
                b"listoverridetable" | b"listname" | b"revtbl" | b"rsidtbl" | b"generator" | b"header" | b"headerl" | b"headerr" |
                b"headerf" | b"footer" | b"footerl" | b"footerr" | b"footerf" | b"annotation" |
                b"objdata" | b"object" | b"datastore" | b"fldinst" | b"filetbl" | b"themedata" |
                b"ftnsep" | b"ftnsepc" | b"aftnsep" | b"aftnsepc" | b"nonshppict", _) => self.lexer.skip_group(),
            _ if starred && !matches!(first, Token::Close) => self.lexer.skip_group(),
            _ => self.content(Some(first), style, flow, depth),
        }
    }

    fn content(&mut self, mut first: Option<Token<'_>>, mut style: Style, flow: &mut Flow, depth: usize) -> Result<()> {
        let mut text = Text::default();
        loop {
            let token = if let Some(token) = first.take() { token } else { self.lexer.required()? };
            match token {
                Token::Open => {
                    text.emit(flow, style)?;
                    text.skip = 0;
                    self.group(style, flow, depth + 1)?;
                }
                Token::Close => return text.emit(flow, style),
                Token::Text(bytes) => text.bytes(bytes, flow, style)?,
                Token::Char(byte) => text.bytes(&[byte], flow, style)?,
                _ if text.skip > 0 => text.skip -= 1,
                Token::Word(b"u", Some(code)) if (-32768..=65535).contains(&code) => {
                    if !text.bytes.is_empty() { text.emit(flow, style)?; }
                    text.unicode.push(code as u16);
                    if text.unicode.len() > epub::MAX_MARKUP { return Err("oversized RTF Unicode text run".into()); }
                    text.skip = style.unicode_fallback;
                }
                Token::Word(b"uc", Some(count)) => style.unicode_fallback = count.clamp(0, 32) as usize,
                Token::Word(b"ansicpg", Some(page)) => {
                    text.emit(flow, style)?;
                    style.base = codepage(page).unwrap_or(style.base);
                    style.encoding = style.base;
                }
                Token::Word(b"f" | b"deff", Some(font)) => {
                    text.emit(flow, style)?;
                    style.encoding = self.fonts.get(&font).copied().unwrap_or(style.base);
                }
                Token::Word(word @ (b"b" | b"i" | b"strike" | b"super" | b"sub" | b"nosupersub" | b"plain" |
                    b"pard" | b"s" | b"outlinelevel"), number) => {
                    text.emit(flow, style)?;
                    let active = number != Some(0);
                    match word {
                        b"b" => style.bold = active,
                        b"i" => style.italic = active,
                        b"strike" => style.strike = active,
                        b"super" => style.script = "sup",
                        b"sub" => style.script = "sub",
                        b"nosupersub" => style.script = "",
                        b"plain" => { style.bold = false; style.italic = false; style.strike = false; style.script = ""; }
                        b"pard" => style.heading = None,
                        b"s" => style.heading = number.and_then(|id| self.headings.get(&id).copied()),
                        _ => style.heading = number.filter(|n| (0..=5).contains(n)).map(|n| n as u8 + 1),
                    }
                }
                Token::Word(word @ (b"par" | b"page" | b"sect" | b"row" | b"nestrow" | b"cell" | b"nestcell" |
                    b"line" | b"tab" | b"intbl" | b"trowd"), _) => {
                    text.emit(flow, style)?;
                    match word {
                        b"intbl" | b"trowd" => flow.table = true,
                        b"cell" | b"nestcell" => flow.body.push_str("　｜　"),
                        b"line" => flow.body.push_str("<br/>"),
                        b"tab" => flow.body.push('　'),
                        b"par" if flow.table => if !flow.body.is_empty() { flow.body.push_str("<br/>"); },
                        _ => {
                            flow.paragraph(self.book)?;
                            flow.table = false;
                            if !flow.capture && matches!(word, b"page" | b"sect") { self.book.save_chapter()?; }
                        }
                    }
                }
                Token::Word(b"emdash" | b"endash" | b"bullet" | b"lquote" | b"rquote" | b"ldblquote" |
                    b"rdblquote" | b"enspace" | b"emspace", _) |
                Token::Symbol(b'~' | b'-' | b'_' | b'\r' | b'\n') => {
                    text.emit(flow, style)?;
                    let symbol = match token {
                        Token::Word(b"emdash", _) => "—", Token::Word(b"endash", _) => "–",
                        Token::Word(b"bullet", _) => "•", Token::Word(b"lquote", _) => "‘",
                        Token::Word(b"rquote", _) => "’", Token::Word(b"ldblquote", _) => "“",
                        Token::Word(b"rdblquote", _) => "”", Token::Symbol(b'-') => "\u{ad}",
                        Token::Symbol(b'_') => "‑", Token::Symbol(b'\r' | b'\n') => "\n",
                        _ => "\u{a0}",
                    };
                    flow.text(symbol, style)?;
                }
                _ => (),
            }
            if flow.body.len() > epub::MAX_MARKUP { return Err("oversized RTF paragraph".into()); }
        }
    }
}

pub(super) fn import(bytes: &[u8], book: &mut Book) -> Result<Metadata> {
    let bytes = bytes.strip_prefix(b"\xef\xbb\xbf").unwrap_or(bytes).trim_ascii();
    let mut lexer = Lexer { input: bytes, at: 0 };
    if !matches!(lexer.next()?, Some(Token::Open)) ||
        !matches!(lexer.next()?, Some(Token::Word(b"rtf", Some(1)))) {
        return Err("expected an RTF document".into());
    }
    let mut importer = Importer { lexer, book, fonts: HashMap::new(), headings: HashMap::new(), metadata: Metadata::default() };
    let mut flow = Flow::default();
    importer.content(None, Style::default(), &mut flow, 0)?;
    flow.paragraph(importer.book)?;
    if importer.lexer.next()?.is_some() { return Err("unexpected content after RTF document".into()); }
    Ok(importer.metadata)
}
