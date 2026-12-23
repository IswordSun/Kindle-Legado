use serde::{Deserialize, Serialize};
use std::borrow::Cow;
use std::collections::HashMap;
use std::ops::Range;
use std::sync::OnceLock;

#[derive(Clone, Copy, Default, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Conversion {
    #[default]
    Off,
    TraditionalToSimplified,
    SimplifiedToTraditional,
}

struct Dictionary {
    terms: HashMap<&'static str, &'static str>,
    lookahead: HashMap<char, usize>,
}

impl Dictionary {
    fn load(data: &'static str, exclusions: &'static str) -> Self {
        let mut terms: HashMap<_, _> = data.lines().filter(|line| !line.starts_with('#'))
            .filter_map(|line| line.split_once('=')).filter(|(term, _)| !term.is_empty()).collect();
        let longest = terms.keys().map(|term| term.encode_utf16().count()).max().unwrap_or(2);
        for term in exclusions.lines().filter(|term| !term.is_empty()) {
            let units = term.encode_utf16().count();
            if units == 1 {
                terms.remove(term);
            } else if units <= longest {
                // Android protects an excluded phrase by matching it before any constituent characters.
                terms.insert(term, term);
            }
        }
        let mut lookahead: HashMap<char, usize> = HashMap::new();
        for term in terms.keys() {
            let first = term.chars().next().expect("nonempty dictionary key");
            let longest = lookahead.entry(first).or_default();
            *longest = (*longest).max(term.encode_utf16().count());
        }
        Self { terms, lookahead }
    }

    fn longest_match(&self, tail: &str, first: char) -> Option<(usize, &'static str)> {
        let maximum = *self.lookahead.get(&first)?;
        let mut units = 0;
        let mut matched = None;
        for (offset, character) in tail.char_indices() {
            units += character.len_utf16();
            if units > maximum { break; }
            let end = offset + character.len_utf8();
            if let Some(&text) = self.terms.get(&tail[..end]) { matched = Some((end, text)); }
            if units == maximum { break; }
        }
        matched
    }
}

impl Conversion {
    fn dictionary(self) -> Option<&'static Dictionary> {
        static T2S: OnceLock<Dictionary> = OnceLock::new();
        static S2T: OnceLock<Dictionary> = OnceLock::new();
        match self {
            Self::Off => None,
            Self::TraditionalToSimplified => Some(T2S.get_or_init(|| Dictionary::load(
                include_str!("data/android-t2s.txt"), include_str!("data/android-t2s-exclude.txt")))),
            Self::SimplifiedToTraditional => Some(S2T.get_or_init(|| Dictionary::load(
                include_str!("data/android-s2t.txt"), ""))),
        }
    }

    pub fn substitutions(self, input: &str) -> impl Iterator<Item = (Range<usize>, &'static str)> + '_ {
        let mut offset = 0;
        let dictionary = self.dictionary();
        std::iter::from_fn(move || {
            let dictionary = dictionary?;
            while let Some(first) = input[offset..].chars().next() {
                let tail = &input[offset..];
                let start = offset;
                if let Some((length, text)) = dictionary.longest_match(tail, first) {
                    offset += length;
                    if &tail[..length] != text { return Some((start..offset, text)); }
                } else {
                    offset += first.len_utf8();
                }
            }
            None
        })
    }

    pub fn text(self, input: &str) -> Cow<'_, str> {
        let mut changes = self.substitutions(input).peekable();
        if changes.peek().is_none() { return Cow::Borrowed(input); }
        let mut converted = String::with_capacity(input.len());
        let mut offset = 0;
        for (span, text) in changes {
            converted.push_str(&input[offset..span.start]);
            converted.push_str(text);
            offset = span.end;
        }
        converted.push_str(&input[offset..]);
        Cow::Owned(converted)
    }
}
