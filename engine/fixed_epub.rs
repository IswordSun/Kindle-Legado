use super::epub::{self, text_member};
use quick_xml::{events::Event, Reader};
use scraper::{Html, Selector};
use serde::{Deserialize, Serialize};
use std::error::Error;
use std::io::{Read, Seek};
use sxd_document::parser;
use zip::ZipArchive;

#[derive(Clone, Copy, Serialize, Deserialize)]
pub(super) enum Media { Html, Svg, Image }

impl Media {
    pub fn from_type(media: &str) -> Option<Self> {
        match media {
            "application/xhtml+xml" => Some(Self::Html),
            "image/svg+xml" => Some(Self::Svg),
            "image/png" | "image/jpeg" | "image/gif" => Some(Self::Image),
            _ => None,
        }
    }

    fn command(self) -> &'static str {
        match self { Self::Html => "html", Self::Svg => "svg", Self::Image => "image" }
    }
}

#[derive(Clone, Copy, PartialEq, Serialize, Deserialize)]
pub(super) enum Spread { Auto, None, Landscape, Both }

impl Spread {
    pub fn from_value(value: &str) -> Option<Self> {
        match value {
            "auto" => Some(Self::Auto), "none" => Some(Self::None), "landscape" => Some(Self::Landscape),
            "both" | "portrait" => Some(Self::Both), _ => None,
        }
    }

    fn enabled(self, landscape: bool) -> bool {
        match self { Self::None => false, Self::Both => true, Self::Auto | Self::Landscape => landscape }
    }
}

#[derive(Clone, Copy, PartialEq, Serialize, Deserialize)]
pub(super) enum Orientation { Auto, Portrait, Landscape }

impl Orientation {
    pub fn from_value(value: &str) -> Option<Self> {
        match value {
            "auto" => Some(Self::Auto), "portrait" => Some(Self::Portrait), "landscape" => Some(Self::Landscape),
            _ => None,
        }
    }

    pub fn code(self) -> u8 {
        match self { Self::Auto => 0, Self::Portrait => 1, Self::Landscape => 2 }
    }

    pub fn for_spine(self, properties: &str) -> Self {
        properties.split_ascii_whitespace().find_map(|word|
            word.strip_prefix("rendition:orientation-").and_then(Self::from_value))
            .unwrap_or(self)
    }
}

#[derive(Clone, Copy, PartialEq, Serialize, Deserialize)]
enum Side { Auto, Left, Right, Center }

#[derive(Serialize, Deserialize)]
pub(super) struct Page {
    path: String,
    media: Media,
    width: f32,
    height: f32,
    spread: Spread,
    pub orientation: Orientation,
    side: Side,
}

#[derive(Serialize, Deserialize)]
pub(super) struct Index {
    pub rtl: bool,
    pub pages: Vec<Option<Page>>,
    // Missing in indexes written before the comic layout was recorded.
    #[serde(default)]
    pub comic: Option<bool>,
    // Older indexes could replace a linked XHTML wrapper with its raster image.
    #[serde(default)]
    pub linked_wrappers: bool,
}

impl Index {
    pub fn image_book(&self) -> bool {
        self.pages.iter().all(|page| page.as_ref().is_some_and(|page|
            self.comic == Some(true) || matches!(page.media, Media::Image | Media::Svg)))
    }
}

pub(super) struct View<'a> {
    pub first: usize,
    pub last: usize,
    left: Option<&'a Page>,
    right: Option<&'a Page>,
    spread: bool,
}

impl Page {
    pub fn read<R: Read + Seek>(zip: &mut ZipArchive<R>, path: &str, media: Media, properties: &str,
                                spread: Spread, orientation: Orientation)
        -> Result<Self, Box<dyn Error>>
    {
        let (width, height) = match media {
            Media::Html | Media::Svg => {
                let index = zip.index_for_name(path).ok_or("missing fixed EPUB page")?;
                if zip.by_index_data(index)?.size() > epub::MAX_MARKUP as u64 {
                    large_viewport(zip, path, media)?
                } else {
                    let markup = text_member(zip, path, epub::MAX_MARKUP)?;
                    if matches!(media, Media::Html) { html_size(&markup) } else { svg_size(&markup)? }
                }
            }
            Media::Image => (0., 0.),
        };
        let value = |prefix| properties.split_ascii_whitespace().find_map(|word| word.strip_prefix(prefix));
        let side = properties.split_ascii_whitespace().find_map(|word| {
            match word.strip_prefix("rendition:").unwrap_or(word) {
                "page-spread-left" => Some(Side::Left), "page-spread-right" => Some(Side::Right),
                "page-spread-center" => Some(Side::Center), _ => None,
            }
        }).unwrap_or(Side::Auto);
        Ok(Self { path: path.to_owned(), media, width, height, side,
            spread: value("rendition:spread-").and_then(Spread::from_value).unwrap_or(spread),
            orientation })
    }

    pub fn cover(path: &str, media: Media) -> Self {
        Self { path: path.to_owned(), media, width: 0., height: 0.,
            spread: Spread::None, orientation: Orientation::Auto, side: Side::Center }
    }
}

fn dimension(value: &str) -> Option<f32> {
    let length = value.trim().trim_end_matches("px").trim();
    length.parse::<f32>().ok().filter(|value| value.is_finite() && *value > 0. && *value <= 32768.)
}

fn html_size(text: &str) -> (f32, f32) {
    let html = Html::parse_document(text);
    let selector = Selector::parse("head meta[name]").expect("static selector");
    let Some(content) = html.select(&selector).find(|node|
        node.attr("name").is_some_and(|name| name.eq_ignore_ascii_case("viewport")))
        .and_then(|node| node.attr("content")) else { return (0., 0.); };
    viewport(content)
}

fn viewport(content: &str) -> (f32, f32) {
    let property = |wanted: &str| -> f32 {
        content.split([',', ';']).filter_map(|part| part.split_once('='))
            .find(|(name, _)| name.trim().eq_ignore_ascii_case(wanted))
            .and_then(|(_, value)| dimension(value)).unwrap_or(0.)
    };
    (property("width"), property("height"))
}

fn svg_size(text: &str) -> Result<(f32, f32), Box<dyn Error>> {
    let xml = parser::parse(text)?;
    let svg = epub::xml_root(&xml, "svg")?;
    svg_dimensions(svg.attribute_value("viewBox"), svg.attribute_value("width"), svg.attribute_value("height"))
}

fn svg_dimensions(view_box: Option<&str>, width: Option<&str>, height: Option<&str>)
    -> Result<(f32, f32), Box<dyn Error>>
{
    if let Some(raw) = view_box {
        let values: Vec<_> = raw.split(|ch: char| ch == ',' || ch.is_ascii_whitespace())
            .filter(|value| !value.is_empty()).take(5).collect();
        if let [x, y, width, height] = values.as_slice() {
            if x.parse::<f32>().is_ok_and(f32::is_finite) && y.parse::<f32>().is_ok_and(f32::is_finite) {
                if let (Some(w), Some(h)) = (dimension(width), dimension(height)) { return Ok((w, h)); }
            }
        }
    }
    if let (Some(w), Some(h)) = (width.and_then(dimension), height.and_then(dimension)) { return Ok((w, h)); }
    Err("missing EPUB SVG viewport".into())
}

// During import only the root SVG attributes or the XHTML head are needed.
// Large inline illustrations and paths are decoded later by the page process.
fn large_viewport<R: Read + Seek>(zip: &mut ZipArchive<R>, path: &str, media: Media)
    -> Result<(f32, f32), Box<dyn Error>>
{
    let member = zip.by_name(path)?;
    if member.size() > epub::MAX_FIXED_MARKUP as u64 { return Err("oversized fixed EPUB page".into()); }
    let mut input = std::io::BufReader::new(member.take(epub::MAX_FIXED_MARKUP as u64));
    let prefix = std::io::BufRead::fill_buf(&mut input)?;
    let mut decoded;
    let source: &mut dyn std::io::BufRead = if prefix.starts_with(&[0xff, 0xfe]) || prefix.starts_with(&[0xfe, 0xff]) {
        drop(input);
        decoded = std::io::Cursor::new(text_member(zip, path, epub::MAX_FIXED_MARKUP)?);
        &mut decoded
    } else { &mut input };
    let mut reader = Reader::from_reader(source);
    reader.config_mut().check_end_names = false;
    let mut buf = Vec::new();
    loop {
        buf.clear();
        match reader.read_event_into(&mut buf)? {
            Event::Start(tag) | Event::Empty(tag) => {
                let name = tag.local_name();
                if matches!(media, Media::Svg) {
                    if name.as_ref() != b"svg" { return Err("invalid EPUB SVG root".into()); }
                    let attr = |key: &str| -> Result<Option<String>, Box<dyn Error>> {
                        Ok(tag.try_get_attribute(key)?.map(|a| a.unescape_value().map(|v| v.into_owned())).transpose()?)
                    };
                    return svg_dimensions(attr("viewBox")?.as_deref(), attr("width")?.as_deref(), attr("height")?.as_deref());
                }
                if name.as_ref().eq_ignore_ascii_case(b"body") { break; }
                if name.as_ref().eq_ignore_ascii_case(b"meta") &&
                    tag.try_get_attribute("name")?.is_some_and(|a| a.value.eq_ignore_ascii_case(b"viewport")) {
                    if let Some(value) = tag.try_get_attribute("content")? { return Ok(viewport(&value.unescape_value()?)); }
                }
            }
            Event::End(tag) if tag.local_name().as_ref().eq_ignore_ascii_case(b"head") => break,
            Event::Eof => break,
            _ => (),
        }
    }
    if matches!(media, Media::Svg) { return Err("missing EPUB SVG root".into()); }
    Ok((0., 0.))
}

impl Index {
    pub fn view(&self, index: usize, landscape: bool) -> Option<View<'_>> {
        self.pages.get(index)?.as_ref()?;
        let (leading, trailing) = if self.rtl { (Side::Right, Side::Left) } else { (Side::Left, Side::Right) };
        let mut first = 0;
        loop {
            let Some(page) = &self.pages[first] else {
                first += 1;
                continue;
            };
            if page.side == Side::Center || !page.spread.enabled(landscape) {
                if first == index { return Some(View::single(first, page)); }
                first += 1;
                continue;
            }
            let side = match page.side {
                Side::Auto if first == 0 => trailing,
                Side::Auto => leading,
                side => side,
            };
            let partner = self.pages.get(first + 1).and_then(Option::as_ref).filter(|next|
                side == leading && (next.side == Side::Auto || next.side == trailing))
                .filter(|next| next.spread.enabled(landscape) &&
                    (page.orientation == next.orientation || page.orientation == Orientation::Auto ||
                     next.orientation == Orientation::Auto));
            let last = first + usize::from(partner.is_some());
            if index <= last {
                let (left, right) = if side == Side::Left { (Some(page), partner) }
                    else { (partner, Some(page)) };
                return Some(View { first, last, left, right, spread: true });
            }
            first = last + 1;
        }
    }
}

impl<'a> View<'a> {
    pub fn single(index: usize, page: &'a Page) -> Self {
        Self { first: index, last: index, left: Some(page), right: None, spread: false }
    }

    pub fn arguments(&self, dimensions: [String; 6]) -> Vec<String> {
        let mut args = vec![if self.spread { "spread" } else { "single" }.into()];
        args.extend(dimensions);
        let slots = [self.left, self.right];
        for slot in &slots[..if self.spread { 2 } else { 1 }] {
            if let Some(page) = slot {
                args.extend([page.media.command().into(), page.path.clone(), page.width.to_string(), page.height.to_string()]);
            } else {
                args.extend(["-".into(), "".into(), "0".into(), "0".into()]);
            }
        }
        args
    }

    pub fn members(&self) -> [Option<String>; 2] {
        [self.left, self.right].map(|page| page.map(|page| page.path.clone()))
    }
}
