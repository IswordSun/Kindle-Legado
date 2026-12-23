use fancy_regex::{Regex, RegexBuilder};

const REGEX_BACKTRACK_LIMIT: usize = 2_000_000;

#[derive(Clone)]
pub enum Piece { Text(String), Group(usize) }

/// Compile Java/Android patterns with the same limits for both rule pipelines.
pub fn compile(pattern: &str) -> Option<Regex> {
    RegexBuilder::new(&java_pattern(pattern)?)
        .max_prog_size(4096).delegate_size_limit(512 * 1024)
        .delegate_dfa_size_limit(128 * 1024).backtrack_limit(REGEX_BACKTRACK_LIMIT)
        .build().ok()
}

pub fn replacement_pieces(regex: &Regex, replacement: &str) -> Option<Vec<Piece>> {
    let mut pieces = Vec::new();
    let mut text = String::new();
    let mut chars = replacement.chars().peekable();
    while let Some(ch) = chars.next() {
        match ch {
            '\\' => text.push(chars.next()?),
            '$' => {
                if !text.is_empty() { pieces.push(Piece::Text(std::mem::take(&mut text))); }
                let index = if chars.peek() == Some(&'{') {
                    chars.next();
                    let mut name = String::new();
                    loop {
                        let next = chars.next()?;
                        if next == '}' { break; }
                        name.push(next);
                    }
                    regex.capture_names().position(|group| group == Some(&name))?
                } else {
                    let mut index = chars.next()?.to_digit(10)? as usize;
                    if index >= regex.captures_len() { return None; }
                    while let Some(digit) = chars.peek().and_then(|ch| ch.to_digit(10)) {
                        let next = index * 10 + digit as usize;
                        if next >= regex.captures_len() { break; }
                        chars.next();
                        index = next;
                    }
                    index
                };
                pieces.push(Piece::Group(index));
            }
            ch => text.push(ch),
        }
    }
    if !text.is_empty() { pieces.push(Piece::Text(text)); }
    Some(pieces)
}

#[derive(Clone, Copy, Default)]
struct LineMode {
    dotall: bool,
    multiline: bool,
    unix: bool,
}

impl LineMode {
    fn set(&mut self, flags: &str) {
        let mut enabled = true;
        for flag in flags.chars() {
            match flag {
                '-' => enabled = false,
                's' => self.dotall = enabled,
                'm' => self.multiline = enabled,
                'd' => self.unix = enabled,
                _ => (),
            }
        }
    }

    fn line_start(self) -> &'static str {
        match (self.multiline, self.unix) {
            (false, _) => r"\A",
            (true, true) => r"(?:\A|(?<=\n)(?!\z))",
            (true, false) => r"(?:\A|(?<=[\n\x0B\f\x{85}\u2028\u2029])(?!\z)|(?<=\r)(?!\n|\z))",
        }
    }

    fn line_end(self) -> &'static str {
        match (self.multiline, self.unix) {
            (false, true) => r"(?=\n?\z)",
            (true, true) => r"(?=\n|\z)",
            (true, false) => r"(?=(?:\r|(?<!\r)\n|[\x0B\f\x{85}\u2028\u2029])|\z)",
            (false, false) => r"(?=(?:\r\n?|(?<!\r)\n|[\x0B\f\x{85}\u2028\u2029])?\z)",
        }
    }
}

fn java_pattern(pattern: &str) -> Option<String> {
    let mut converted = String::with_capacity(pattern.len());
    let mut chars = pattern.chars();
    let mut classes = 0usize;
    let mut groups = Vec::new();
    let mut mode = LineMode::default();
    while let Some(ch) = chars.next() {
        if ch == '\\' {
            let escaped = chars.next()?;
            match escaped {
                'Q' => {
                    let tail = chars.as_str();
                    let (literal, tail) = tail.split_once(r"\E").unwrap_or((tail, ""));
                    converted.push_str(&regex::escape(literal));
                    chars = tail.chars();
                }
                // Android uses ICU's Unicode classes. The Rust defaults for
                // \d, \s and \w use the same Unicode categories.
                'h' => converted.push_str(r"[\t\p{Zs}]"),
                'H' => converted.push_str(r"[^\t\p{Zs}]"),
                'v' => converted.push_str(r"[\n\x0B\f\r\x85\u2028\u2029]"),
                'V' => converted.push_str(r"[^\n\x0B\f\r\x85\u2028\u2029]"),
                'Z' if classes == 0 => converted.push_str(LineMode { multiline: false, ..mode }.line_end()),
                'p' | 'P' if chars.as_str().starts_with("{Is") => {
                    let (property, tail) = chars.as_str().strip_prefix("{Is")?.split_once('}')?;
                    converted.push('\\');
                    converted.push(escaped);
                    converted.push('{');
                    converted.push_str(property);
                    converted.push('}');
                    chars = tail.chars();
                }
                '<' | '>' => converted.push(escaped),
                'a' | 'e' | 'b' | 'B' | 'A' | 'z' | 'R' |
                'd' | 'D' | 's' | 'S' | 'w' | 'W' | 'n' | 'r' | 't' | 'f' |
                'x' | 'u' | 'p' | 'P' | 'k' | '1'..='9' => {
                    converted.push('\\');
                    converted.push(escaped);
                }
                ch if !ch.is_ascii_alphanumeric() => converted.push_str(&regex::escape(&ch.to_string())),
                _ => return None,
            }
            continue;
        }
        if ch == '[' { classes += 1; }
        if classes != 0 {
            if ch == ']' { classes -= 1; }
            converted.push(ch);
            continue;
        }
        match ch {
            '(' => {
                let outer = mode;
                if let Some(rest) = chars.as_str().strip_prefix('?').filter(|rest| !rest.starts_with(['=', '!', '<', ':', '>'])) {
                    let end = rest.find([':', ')'])?;
                    let (flags, tail) = rest.split_at(end);
                    if flags.is_empty() || flags.chars().any(|flag| !matches!(flag, '-' | 'i' | 'm' | 's' | 'd')) {
                        return None;
                    }
                    let terminator = tail.as_bytes()[0] as char;
                    mode.set(flags);
                    let case_flags: String = flags.trim_end_matches('-').chars().filter(|&flag| flag == 'i' || flag == '-').collect();
                    let case_flags = case_flags.trim_end_matches('-');
                    if !case_flags.is_empty() || terminator == ':' {
                        converted.push_str("(?");
                        converted.push_str(case_flags);
                        converted.push(terminator);
                    }
                    chars = tail[1..].chars();
                    if terminator == ')' { continue; }
                } else {
                    converted.push(ch);
                }
                groups.push(outer);
            }
            ')' => {
                mode = groups.pop()?;
                converted.push(ch);
            }
            '.' if !mode.dotall && !mode.unix => converted.push_str(r"[^\r\n\x0B\f\x{85}\u2028\u2029]"),
            '.' if mode.dotall => converted.push_str("(?s:.)"),
            '^' => converted.push_str(mode.line_start()),
            '$' => converted.push_str(mode.line_end()),
            _ => converted.push(ch),
        }
    }
    (groups.is_empty() && classes == 0).then_some(converted)
}
