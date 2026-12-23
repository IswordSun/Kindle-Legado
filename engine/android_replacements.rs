use super::{android_chinese::Conversion, Deserialize, Error, File, Path, Read, Value};
use fancy_regex::{Captures, Regex};
use reader_core::kindle_java_regex::{self, Piece};
use std::collections::BTreeMap;
use std::ops::Range;

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const MAX_RULES: usize = 2048;
const MAX_JSON: usize = 4 * 1024 * 1024;
const MAX_BODY: usize = 2 * 1024 * 1024;
const MAX_EDITS: usize = 8192;
const MAX_STAGES: usize = 128;
const REGEX_MATCH_LIMIT: usize = 16384;

#[derive(Debug)]
pub(super) struct RuleLimit;

impl std::fmt::Display for RuleLimit {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        formatter.write_str("Android progress replacement exceeded its processing limits")
    }
}

impl Error for RuleLimit {}

#[derive(Deserialize)]
#[serde(default, rename_all = "camelCase")]
struct Rule<'a> {
    pattern: &'a str,
    replacement: &'a str,
    scope: Option<&'a str>,
    exclude_scope: Option<&'a str>,
    order: i32,
    is_enabled: bool,
    is_regex: bool,
    scope_content: bool,
    scope_title: bool,
}

impl Default for Rule<'_> {
    fn default() -> Self {
        Self { pattern: "", replacement: "", scope: None, exclude_scope: None, order: i32::MIN,
            is_enabled: true, is_regex: true, scope_content: true, scope_title: false }
    }
}

fn parse_rule(value: &Value) -> Option<Rule<'_>> {
    let rule = Rule::deserialize(value).ok()?;
    if rule.pattern.is_empty() || rule.pattern.len() > 4096 || rule.replacement.len() > 16384 ||
        rule.pattern.contains('\0') || rule.replacement.contains('\0') {
        return None;
    }
    Some(rule)
}

fn bounded_json(mut file: File) -> Result<Vec<u8>> {
    if file.metadata()?.len() > MAX_JSON as u64 { return Err("replacement file too large".into()); }
    let mut data = Vec::new();
    (&mut file).take((MAX_JSON + 1) as u64).read_to_end(&mut data)?;
    if data.len() > MAX_JSON { return Err("replacement file too large".into()); }
    Ok(data)
}

fn decode_rules(data: &[u8]) -> Result<(BTreeMap<i64, Value>, usize)> {
    let values: Vec<Value> = serde_json::from_slice(data.strip_prefix(b"\xef\xbb\xbf").unwrap_or(data))?;
    if values.len() > MAX_RULES { return Err("too many replacement rules".into()); }
    let mut rules = BTreeMap::new();
    let mut skipped = 0;
    for value in values {
        let id = value.get("id").and_then(Value::as_i64);
        if let Some(id) = id.filter(|id| *id != 0 && !rules.contains_key(id)) {
            if parse_rule(&value).is_some() {
                rules.insert(id, value);
                continue;
            }
        }
        skipped += 1;
    }
    Ok((rules, skipped))
}

/* Match the Android DAO's LIKE predicate against the book title or origin.
 * SQLite LIKE ignores case for ASCII and supports % and _ in the query text. */
fn matches_scope(scope: &str, candidate: &str) -> bool {
    if candidate.is_empty() { return false; }
    if !candidate.contains(['%', '_']) {
        return scope.to_ascii_lowercase().contains(&candidate.to_ascii_lowercase());
    }
    // Keep Unicode code points for underscore, with ASCII-only folding for literals.
    let mut pattern = String::from("(?s:.*");
    for ch in candidate.chars() {
        match ch {
            '%' => pattern.push_str(".*"),
            '_' => pattern.push('.'),
            ch if ch.is_ascii_alphabetic() => {
                pattern.push('[');
                pattern.push(ch.to_ascii_lowercase());
                pattern.push(ch.to_ascii_uppercase());
                pattern.push(']');
            }
            ch => pattern.push_str(&regex::escape(&ch.to_string())),
        }
    }
    pattern.push_str(".*)");
    regex::Regex::new(&pattern).is_ok_and(|regex| regex.is_match(scope))
}

fn applies(rule: &Rule<'_>, name: &str, origin: &str) -> bool {
    let matches = |scope| matches_scope(scope, name) || matches_scope(scope, origin);
    rule.is_enabled &&
        rule.scope.is_none_or(|scope| scope.is_empty() || matches(scope)) &&
        !rule.exclude_scope.is_some_and(matches)
}

#[derive(Clone)]
enum Matcher<'a> {
    Plain(&'a str, &'a str),
    Pattern(Regex, Vec<Piece>),
}

impl<'a> Matcher<'a> {
    fn compile(rule: &Rule<'a>) -> Option<Self> {
        if !rule.is_regex { return Some(Self::Plain(rule.pattern, rule.replacement)); }
        if rule.replacement.starts_with("@js:") { return None; }
        let regex = kindle_java_regex::compile(rule.pattern)?;
        let pieces = kindle_java_regex::replacement_pieces(&regex, rule.replacement)?;
        Some(Self::Pattern(regex, pieces))
    }
}

struct Edit {
    start: usize,
    end: usize,
    first: usize,
    last: usize,
}

struct Stage { edits: Vec<Edit> }

pub(super) struct Presentation {
    body: String,
    steps: Vec<Stage>,
}

pub(super) fn phone_body(input: &str, conversion: Conversion, rules: Option<&BookRules<'_>>)
    -> Result<Option<Presentation>>
{
    let rules = rules.filter(|rules| !rules.content.is_empty());
    if conversion == Conversion::Off && rules.is_none() { return Ok(None); }
    if input.len() > MAX_BODY || rules.is_some_and(|rules|
        rules.content.len().saturating_mul(input.len()) > 64 * 1024 * 1024) {
        return Err("Android presentation exceeds the chapter size limit".into());
    }
    let mut steps = Vec::new();
    let mut converted = String::new();
    let mut old = 0;
    let mut conversion_edits = Vec::new();
    for (span, text) in conversion.substitutions(input) {
        if converted.len() + span.start - old + text.len() > MAX_BODY {
            return Err("Android Chinese conversion exceeds the chapter size limit".into());
        }
        converted.push_str(&input[old..span.start]);
        // Equal byte boundaries map directly, even when the displayed words differ.
        if !input[span.clone()].chars().map(char::len_utf8).eq(text.chars().map(char::len_utf8)) {
            if conversion_edits.len() == MAX_EDITS { return Err("too many Chinese conversion offsets".into()); }
            conversion_edits.push(Edit { start: span.start, end: span.end, first: converted.len(),
                last: converted.len() + text.len() });
        }
        converted.push_str(text);
        old = span.end;
    }
    let mut edits = conversion_edits.len();
    if edits != 0 { steps.push(Stage { edits: conversion_edits }); }
    let mut body = if old == 0 { None } else {
        if converted.len() + input.len() - old > MAX_BODY {
            return Err("Android Chinese conversion exceeds the chapter size limit".into());
        }
        converted.push_str(&input[old..]);
        Some(converted)
    };
    if let Some(rules) = rules {
        // Android converts first, then trims each input line before its replacement rules.
        let trim = Matcher::Pattern(Regex::new(r"(?m)^[^\S\n]+|[^\S\n]+$")?, Vec::new());
        for matcher in std::iter::once(&trim).chain(&rules.content) {
            let (next, changes) = replace(matcher, body.as_deref().unwrap_or(input), &[], MAX_EDITS - edits)
                .ok_or(RuleLimit)?;
            if changes.is_empty() { continue; }
            edits += changes.len();
            if edits > MAX_EDITS || steps.len() == MAX_STAGES {
                return Err("too many Android progress replacement edits".into());
            }
            body = Some(next);
            steps.push(Stage { edits: changes });
        }
    }
    Ok(body.map(|body| Presentation { body, steps }))
}

fn overlaps_protected(protected: &[(usize, usize)], start: usize, end: usize) -> bool {
    let index = protected.partition_point(|&(_, right)| right <= start);
    protected.get(index).is_some_and(|&(left, _)| left < end)
}

fn emit(output: &mut String, input: &str, edits: &mut Vec<Edit>, start: usize, end: usize,
        replacement: &str, protected: &[(usize, usize)]) -> Option<()> {
    if &input[start..end] == replacement || overlaps_protected(protected, start, end) {
        return Some(());
    }
    let before = edits.last().map_or(0, |edit| edit.end);
    if output.len() + start - before + replacement.len() > MAX_BODY || edits.len() == MAX_EDITS { return None; }
    output.push_str(&input[before..start]);
    let first = output.len();
    output.push_str(replacement);
    edits.push(Edit { start, end, first, last: output.len() });
    Some(())
}

struct CopiedText {
    original: Range<usize>,
    display_start: usize,
}

fn expand(pieces: &[Piece], captures: &Captures<'_, str>, matched: &Range<usize>, keep_offsets: bool)
    -> Option<(String, Vec<CopiedText>)>
{
    let mut output = String::new();
    let mut copied: Vec<CopiedText> = Vec::new();
    let mut ordered = keep_offsets;
    for piece in pieces {
        let text = match piece {
            Piece::Text(text) => text.as_str(),
            Piece::Group(index) => {
                let Some(group) = captures.get(*index) else { continue; };
                let original = group.start()..group.end();
                if ordered && !original.is_empty() && original.start >= matched.start && original.end <= matched.end {
                    if copied.last().is_some_and(|last| last.original.end > original.start) {
                        // Visible ranges must stay monotone. Reordered or repeated
                        // captures keep the whole-match mapping.
                        copied.clear();
                        ordered = false;
                    } else {
                        copied.push(CopiedText { original, display_start: output.len() });
                    }
                }
                group.as_str()
            }
        };
        if output.len() + text.len() > MAX_BODY { return None; }
        output.push_str(text);
    }
    Some((output, copied))
}

fn emit_captures(output: &mut String, input: &str, edits: &mut Vec<Edit>, matched: Range<usize>,
                 captures: &Captures<'_, str>, pieces: &[Piece], protected: &[(usize, usize)],
                 keep_offsets: bool) -> Option<()> {
    // If a match touches a footnote or an image, keep the entire match intact.
    if overlaps_protected(protected, matched.start, matched.end) { return Some(()); }
    let (replacement, copied) = expand(pieces, captures, &matched, keep_offsets)?;
    if input[matched.clone()] == replacement { return Some(()); }
    if copied.is_empty() {
        return emit(output, input, edits, matched.start, matched.end, &replacement, &[]);
    }
    // Keep captures as unchanged spans so their byte boundaries map back to the original.
    let (mut original, mut display) = (matched.start, 0);
    for part in copied {
        emit(output, input, edits, original, part.original.start,
             &replacement[display..part.display_start], &[])?;
        display = part.display_start + part.original.len();
        original = part.original.end;
    }
    emit(output, input, edits, original, matched.end, &replacement[display..], &[])
}

fn replace(matcher: &Matcher<'_>, input: &str, protected: &[(usize, usize)], limit: usize)
    -> Option<(String, Vec<Edit>)>
{
    let mut body = String::new();
    let mut changes = Vec::new();
    match matcher {
        Matcher::Plain(pattern, replacement) => {
            for (offset, found) in input.match_indices(*pattern) {
                emit(&mut body, input, &mut changes, offset, offset + found.len(), replacement, protected)?;
                if changes.len() > limit { return None; }
            }
        }
        Matcher::Pattern(regex, pieces) => {
            let mut keep_offsets = pieces.iter().any(|piece| matches!(piece, Piece::Group(_)));
            'project: loop {
                let mut cursor = 0;
                let mut matches = 0;
                while let Some(captures) = regex.captures_from_pos(input, cursor).ok()? {
                    matches += 1;
                    if matches > REGEX_MATCH_LIMIT { return None; }
                    let found = captures.get(0)?;
                    let emitted = emit_captures(&mut body, input, &mut changes, found.start()..found.end(),
                                                &captures, pieces, protected, keep_offsets);
                    if changes.len() > limit || (emitted.is_none() && changes.len() == MAX_EDITS) {
                        if !keep_offsets { return None; }
                        // Extra offsets should never prevent an otherwise usable rule.
                        keep_offsets = false;
                        body.clear();
                        changes.clear();
                        continue 'project;
                    }
                    emitted?;
                    cursor = found.end();
                    if found.start() == found.end() {
                        // Matcher.find includes a zero-width match at the end of
                        // the preceding match. Advance only after that insertion.
                        let Some(next) = input[cursor..].chars().next() else { break; };
                        cursor += next.len_utf8();
                    }
                }
                break;
            }
        }
    }
    if let Some(last) = changes.last() {
        if body.len() + input.len() - last.end > MAX_BODY { return None; }
        body.push_str(&input[last.end..]);
    }
    Some((body, changes))
}

fn translate_boundaries(offset: usize, edits: &[Edit]) -> usize {
    let past = edits.partition_point(|edit| edit.end <= offset);
    if let Some(edit) = edits.get(past).filter(|edit| edit.start <= offset) { return edit.first; }
    edits.get(past.wrapping_sub(1)).map_or(offset, |edit| edit.last + offset - edit.end)
}

pub(super) struct ActiveRules(BTreeMap<i64, Value>);

pub(super) fn phone_rules(directory: &Path) -> Result<ActiveRules> {
    let data = bounded_json(File::open(directory.join("android-progress-rules.json"))?)?;
    let (rules, skipped) = decode_rules(&data)?;
    if skipped > 0 { return Err("invalid Android progress replacement rules".into()); }
    Ok(ActiveRules(rules))
}

impl ActiveRules {
    pub(super) fn for_phone(&self, name: &str, origin: &str) -> Result<BookRules<'_>> {
        let mut rules: Vec<_> = self.0.values().filter_map(parse_rule)
            .filter(|rule| (rule.scope_content || rule.scope_title) && applies(rule, name, origin)).collect();
        rules.sort_by_key(|rule| rule.order);
        let mut plan = BookRules::default();
        for rule in &rules {
            let Some(matcher) = Matcher::compile(rule) else {
                return Err("unsupported Android progress replacement rule".into());
            };
            match (rule.scope_content, rule.scope_title) {
                (true, true) => {
                    plan.title.push(matcher.clone());
                    plan.content.push(matcher);
                }
                (true, false) => plan.content.push(matcher),
                (false, true) => plan.title.push(matcher),
                (false, false) => (),
            }
        }
        Ok(plan)
    }
}

#[derive(Default)]
pub(super) struct BookRules<'a> {
    content: Vec<Matcher<'a>>,
    title: Vec<Matcher<'a>>,
}

impl BookRules<'_> {
    pub(super) fn phone_title(&self, raw: &str) -> Result<Option<String>> {
        if raw.is_empty() { return Ok(None); }
        let mut title = None;
        for matcher in &self.title {
            let text = title.as_deref().unwrap_or(raw);
            let Some((next, changes)) = replace(matcher, text, &[], MAX_EDITS) else {
                return Err(RuleLimit.into());
            };
            if changes.is_empty() { continue; }
            if next.len() >= 1024 || next.trim().is_empty() || next.chars().any(char::is_control) {
                return Err(RuleLimit.into());
            }
            title = Some(next);
        }
        Ok(title)
    }
}

impl Presentation {
    pub(super) fn text(&self) -> &str { &self.body }

    pub(super) fn to_original(&self, mut point: usize) -> usize {
        for stage in self.steps.iter().rev() {
            let past = stage.edits.partition_point(|edit| edit.last <= point);
            if let Some(edit) = stage.edits.get(past).filter(|edit| edit.first <= point) {
                point = edit.start;
            } else if let Some(edit) = stage.edits.get(past.wrapping_sub(1)) {
                point = edit.end + point - edit.last;
            }
        }
        point
    }

    pub(super) fn to_display(&self, point: usize) -> usize {
        self.steps.iter().fold(point, |byte, stage| translate_boundaries(byte, &stage.edits))
    }
}
