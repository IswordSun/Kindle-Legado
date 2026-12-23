use crate::kindle_illustrations::{Pending, MAX_PICTURES};
use scraper::{ElementRef, Html, Selector};
use serde::{Deserialize, Serialize};
use std::collections::HashMap;

const MAX_REFERENCES: usize = 512;
// Rejected candidates also cost a context walk and potentially a full body scan.
const MAX_CANDIDATES: usize = MAX_REFERENCES * 2;
const MAX_NOTE_BYTES: usize = 2048;
const MAX_TOTAL_BYTES: usize = 64 * 1024;

#[derive(Clone, Copy, Deserialize, Serialize)]
pub(crate) struct Span {
    pub start: usize,
    pub end: usize,
}

#[derive(Clone, Deserialize, Serialize)]
pub(crate) struct Reference {
    #[serde(flatten)]
    pub span: Span,
    pub text: String,
    #[serde(skip)]
    definition: Option<Span>,
}

#[derive(Clone, Default, Deserialize, Serialize)]
pub(crate) struct Footnotes {
    references: Vec<Reference>,
    hidden: Vec<Span>,
    // Images and notes must follow exactly the same text rewrites. Requests
    // are consumed after cleanup and never written to the footnote JSON.
    #[serde(skip)]
    pub images: Vec<Pending>,
}

impl Footnotes {
    pub(crate) fn is_empty(&self) -> bool {
        self.references.is_empty() && self.images.is_empty()
    }

    pub(crate) fn append(&mut self, page: Self, offset: usize) {
        let room = MAX_PICTURES.saturating_sub(self.images.len());
        self.images.extend(page.images.into_iter().take(room).map(|mut image| {
            image.span.start += offset;
            image.span.end += offset;
            image
        }));
        let added = page.references.iter().map(|note| note.text.len()).sum::<usize>();
        let current = self.references.iter().map(|note| note.text.len()).sum::<usize>();
        if self.references.len() + page.references.len() > MAX_REFERENCES || current + added > MAX_TOTAL_BYTES {
            return;
        }
        self.references.extend(page.references.into_iter().map(|mut note| {
            note.span.start += offset;
            note.span.end += offset;
            if let Some(definition) = &mut note.definition {
                definition.start += offset;
                definition.end += offset;
            }
            note
        }));
        self.hidden.extend(page.hidden.into_iter().map(|span| Span {
            start: span.start + offset, end: span.end + offset,
        }));
    }

    /// Keep only spans the rewrite copied verbatim, at their new byte offsets.
    pub(crate) fn rewrite(
        &mut self, edit: impl FnOnce(&mut dyn FnMut(Span, usize)) -> String,
    ) -> String {
        self.try_rewrite(|keep| Some(edit(keep))).expect("infallible footnote rewrite")
    }

    pub(crate) fn try_rewrite(
        &mut self, edit: impl FnOnce(&mut dyn FnMut(Span, usize)) -> Option<String>,
    ) -> Option<String> {
        let mut spans = Vec::new();
        for (index, note) in self.references.iter().enumerate() {
            spans.push((note.span, index, false));
            if let Some(definition) = note.definition {
                spans.push((definition, index, true));
            }
        }
        for (index, image) in self.images.iter().enumerate() {
            spans.push((image.span, self.references.len() + index, false));
        }
        spans.sort_unstable_by_key(|(span, _, _)| span.start);
        let mut spans = spans.into_iter().peekable();
        let mut mapped = vec![(None, None); self.references.len() + self.images.len()];
        let mut record = |input: Span, output: usize| {
            while let Some(&(span, index, definition)) = spans.peek() {
                if span.start >= input.end {
                    break;
                }
                if span.start >= input.start && span.end <= input.end {
                    let shifted = Some(Span {
                        start: output + (span.start - input.start),
                        end: output + (span.end - input.start),
                    });
                    if definition {
                        mapped[index].1 = shifted;
                    } else {
                        mapped[index].0 = shifted;
                    }
                }
                spans.next();
            }
        };
        let mut pending: Option<(Span, usize)> = None;
        let output = edit(&mut |span, at| {
            if span.start == span.end {
                return;
            }
            if let Some((previous, previous_at)) = &mut pending {
                if previous.end == span.start && *previous_at + (previous.end - previous.start) == at {
                    previous.end = span.end;
                    return;
                }
                record(*previous, *previous_at);
            }
            pending = Some((span, at));
        })?;
        if let Some((span, at)) = pending {
            record(span, at);
        }
        let mut mapped = mapped.into_iter();
        self.references.retain_mut(|note| {
            let (span, definition) = mapped.next().expect("mapping per reference");
            let Some(span) = span else { return false };
            note.span = span;
            note.definition = definition;
            true
        });
        self.images.retain_mut(|image| {
            let Some(span) = mapped.next().expect("mapping per image").0 else { return false };
            image.span = span;
            true
        });
        self.rebuild_hidden();
        Some(output)
    }

    fn rebuild_hidden(&mut self) {
        self.hidden = self.references.iter().filter_map(|note| note.definition).collect();
        self.hidden.sort_by_key(|span| span.start);
        let mut end = 0;
        self.hidden.retain(|span| {
            if span.start < end ||
                self.references.iter().any(|note| note.span.start < span.end && note.span.end > span.start) {
                return false;
            }
            end = span.end;
            true
        });
    }
}

fn visible(c: char) -> bool {
    !c.is_whitespace() && !matches!(c, '\u{200b}' | '\u{ad}')
}

fn normalized(text: &str) -> String {
    text.chars().filter(|c| visible(*c)).collect()
}

fn number(label: &str) -> Option<&str> {
    let digits = [("[", "]"), ("(", ")"), ("［", "］"), ("〔", "〕")].into_iter()
        .find_map(|(start, end)| label.strip_prefix(start)?.strip_suffix(end))
        .unwrap_or(label);
    (!digits.is_empty() && digits.len() <= 5 && digits.bytes().all(|c| c.is_ascii_digit())).then_some(digits)
}

fn kind(element: ElementRef<'_>, role: &str, epub: &str) -> bool {
    let has_token = |attribute, token| element.attr(attribute)
        .is_some_and(|value| value.split_ascii_whitespace().any(|word| word == token));
    has_token("role", role) || has_token("epub:type", epub)
}

fn is_data(element: ElementRef<'_>) -> bool {
    matches!(element.value().name(),
        "iframe" | "noembed" | "noframes" | "noscript" | "script" | "style" | "template" | "xmp")
}

fn unique(haystack: &str, needle: &str) -> Option<usize> {
    let mut hits = haystack.match_indices(needle);
    let first = hits.next()?.0;
    hits.next().is_none().then_some(first)
}

/// Match the enclosing HTML text exactly after removing layout whitespace.
/// A rule may omit or rewrite a paragraph. Ambiguous references are skipped.
fn context(link: ElementRef<'_>, label: &str) -> Option<(String, usize)> {
    let block = link.ancestors().filter_map(ElementRef::wrap).find(|element| {
        matches!(element.value().name(), "p" | "div" | "dd" | "li" | "section" | "article")
    })?;
    let mut text = String::new();
    let mut start = None;
    for node in block.descendants() {
        if let Some(value) = node.value().as_text() {
            if node.ancestors().filter_map(ElementRef::wrap).any(is_data) {
                continue;
            }
            if start.is_none() && value.chars().any(visible) && node.ancestors().any(|parent| parent.id() == link.id()) {
                start = Some(text.len());
            }
            text.extend(value.chars().filter(|c| visible(*c)));
            if text.len() > 8192 {
                return None;
            }
        }
    }
    let start = start?;
    (text.len() > label.len() && text[start..].starts_with(label)).then_some((text, start))
}

fn lookup_note<'a>(
    link: ElementRef<'a>, ids: &HashMap<&str, Option<ElementRef<'a>>>, anchors: &Selector,
) -> Option<(ElementRef<'a>, Option<&'a str>)> {
    let target = ids.get(link.attr("href")?.strip_prefix('#')?)?.as_ref().copied()?;
    let reference = link.parent().and_then(ElementRef::wrap);
    let reference_id = link.attr("id").or_else(|| reference.and_then(|node| node.attr("id")));
    let is_sup = reference.is_some_and(|node| node.value().name() == "sup");
    let wiki = is_sup && reference.is_some_and(|node| node.value().classes().any(|class| class == "reference"));
    let semantic = kind(link, "doc-noteref", "noteref") && kind(target, "doc-footnote", "footnote");
    let paired = target.value().classes().any(|class| class == "note" || class == "footnote");
    if semantic { return Some((target, reference_id)); }
    if !wiki && !paired { return None; }
    let reciprocal = reference_id.is_some_and(|id| target.select(anchors)
        .any(|back| back.attr("href").and_then(|href| href.strip_prefix('#')) == Some(id)));
    reciprocal.then_some((target, reference_id))
}

fn note_text(target: ElementRef<'_>, reference_id: Option<&str>, wiki_text: &Selector) -> String {
    let definition = target.select(wiki_text).next().unwrap_or(target);
    let text = definition.descendants().filter_map(|node| {
        let text = node.value().as_text()?;
        let backlink = node.ancestors().filter_map(ElementRef::wrap).any(|node| {
            is_data(node) || kind(node, "doc-backlink", "backlink")
                || node.value().classes().any(|class| class == "mw-cite-backlink")
                || (reference_id.is_some() && node.attr("href").and_then(|href| href.strip_prefix('#')) == reference_id)
        });
        (!backlink).then_some(&text.text[..])
    }).collect::<String>();
    text.split_whitespace().collect::<Vec<_>>().join(" ")
}

fn note_ids<'a>(document: &'a Html, definitions: &Selector) -> HashMap<&'a str, Option<ElementRef<'a>>> {
    let mut ids = HashMap::new();
    for node in document.select(definitions) {
        if let Some(id) = node.attr("id") {
            ids.entry(id).and_modify(|value| *value = None).or_insert(Some(node));
        }
    }
    ids
}

pub(crate) fn extract(html: &str, markup: Option<&str>, body: &str, images: &[Pending]) -> Footnotes {
    let selected = markup.unwrap_or(html);
    if !selected.contains("href") || !selected.contains('#') || !selected.contains("note") {
        return Footnotes::default();
    }
    let document = Html::parse_document(selected);
    let original = markup.map(|_| Html::parse_document(html));
    let anchors = Selector::parse("a[href^='#']").expect("local link selector");
    let definitions = Selector::parse("[id]").expect("id selector");
    let wiki_text = Selector::parse(".reference-text").expect("citation text selector");
    let mut ids = note_ids(&document, &definitions);
    // The rule may have selected just the paragraphs, leaving note definitions outside them.
    if let Some(original) = &original {
        for (id, node) in note_ids(original, &definitions) {
            ids.entry(id).or_insert(node);
        }
    }

    let mut normalized_body = String::new();
    let mut offsets = Vec::new();
    let mut result = Footnotes::default();
    let mut bytes = 0;
    let mut candidates = 0;
    for link in document.select(&anchors) {
        if candidates == MAX_CANDIDATES || result.references.len() == MAX_REFERENCES { break; }
        let Some((target, reference_id)) = lookup_note(link, &ids, &anchors) else { continue };
        let label = normalized(&link.text().collect::<String>());
        let Some(digits) = number(&label) else { continue };
        candidates += 1;
        let text = note_text(target, reference_id, &wiki_text);
        if text.is_empty() {
            continue;
        }
        let text = format!("[{digits}] {text}");
        if text.len() > MAX_NOTE_BYTES {
            continue;
        }
        let Some((context, within)) = context(link, &label) else { continue };
        if normalized_body.is_empty() {
            let mut pictures = images.iter().peekable();
            for (at, c) in body.char_indices().filter(|(_, c)| visible(*c)) {
                while pictures.peek().is_some_and(|im| im.span.end <= at) { pictures.next(); }
                if pictures.peek().is_some_and(|im| im.span.start <= at) { continue; }
                normalized_body.push(c);
                offsets.extend((at..at + c.len_utf8()).map(|byte| byte as u32));
            }
        }
        let Some(position) = unique(&normalized_body, &context) else { continue };
        if bytes + text.len() > MAX_TOTAL_BYTES {
            break;
        }
        let span = |at: usize, end: usize| Span { start: offsets[at] as usize, end: offsets[end - 1] as usize + 1 };
        let span_ref = span(position + within, position + within + label.len());
        // Only hide a unique copy that also contains the definition's backlink.
        let mut definition_span = None;
        if reference_id.is_some() {
            let definition = normalized(&target.text().collect::<String>());
            if definition.len() > normalized(text.split_once(' ').unwrap().1).len() {
                if let Some(at) = unique(&normalized_body, &definition) {
                    if at > position + within {
                        definition_span = Some(span(at, at + definition.len()));
                    }
                }
            }
        }
        bytes += text.len();
        result.references.push(Reference { span: span_ref, text, definition: definition_span });
    }
    result.references.sort_by_key(|note| note.span.start);
    let mut end = 0;
    result.references.retain(|note| {
        if note.span.start < end {
            return false;
        }
        end = note.span.end;
        true
    });
    result.rebuild_hidden();
    result
}
