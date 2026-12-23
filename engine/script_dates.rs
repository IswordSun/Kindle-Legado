// Legado's timeFormatUTC constructs a SimpleTimeZone with a raw offset in
// milliseconds. In particular, 8 and 28_800_000 are different offsets.
use chrono::{DateTime, Datelike, Local, Timelike, Utc};
use rquickjs::function::{Func, Opt};
use rquickjs::{Coerced, Object, Result};
use std::fmt::Write;

pub(super) fn install(java: &Object<'_>) -> Result<()> {
    java.set("timeFormat", Func::new(|time: Coerced<f64>| {
        instant(time.0, 0)
            .map(|dt| dt.with_timezone(&Local).format("%Y/%m/%d %H:%M").to_string())
            .unwrap_or_default()
    }))?;
    java.set("timeFormatUTC", Func::new(
        |time: Coerced<f64>, pattern: Opt<String>, offset: Opt<Coerced<i32>>| {
            let offset = offset.0.map_or(0, |v| v.0);
            let pattern = pattern.0.as_deref().unwrap_or("yyyy-MM-dd'T'HH:mm:ss");
            instant(time.0, offset)
                .and_then(|dt| format_date(dt, pattern, offset))
                .unwrap_or_default()
        },
    ))
}

fn instant(millis: f64, offset: i32) -> Option<DateTime<Utc>> {
    if !millis.is_finite() {
        return None;
    }
    let dt = DateTime::from_timestamp_millis((millis as i64).checked_add(i64::from(offset))?)?;
    (1..=9999).contains(&dt.year()).then_some(dt)
}

// Parse Java date fields and quoted literals directly. Never use a source's
// input as a strftime pattern: '%' is literal text in SimpleDateFormat.
fn format_date(dt: DateTime<Utc>, pattern: &str, offset: i32) -> Option<String> {
    if pattern.len() > 1024 {
        return None;
    }
    let mut out = String::with_capacity(pattern.len());
    let mut chars = pattern.chars().peekable();
    let mut quoted = false;
    while let Some(ch) = chars.next() {
        if ch == '\'' {
            if chars.next_if_eq(&ch).is_some() {
                out.push(ch);
            } else {
                quoted = !quoted;
            }
            continue;
        }
        if quoted || !ch.is_ascii_alphabetic() {
            out.push(ch);
            continue;
        }
        let mut width = 1;
        while chars.next_if_eq(&ch).is_some() {
            width += 1;
        }
        let number = match ch {
            'y' if width == 2 => dt.year().rem_euclid(100) as u32,
            'y' => dt.year() as u32,
            'M' | 'L' if width == 4 => {
                const MONTHS: [&str; 12] = [
                    "一月", "二月", "三月", "四月", "五月", "六月",
                    "七月", "八月", "九月", "十月", "十一月", "十二月",
                ];
                out.push_str(MONTHS[dt.month0() as usize]);
                continue;
            }
            'M' | 'L' if width >= 3 => {
                write!(out, "{}月", dt.month()).ok()?;
                continue;
            }
            'M' | 'L' => dt.month(),
            'd' => dt.day(),
            'D' => dt.ordinal(),
            'H' => dt.hour(),
            'k' => if dt.hour() == 0 { 24 } else { dt.hour() },
            'h' => dt.hour12().1,
            'K' => dt.hour() % 12,
            'm' => dt.minute(),
            's' => dt.second(),
            'S' => {
                // Android truncates fractional seconds on the right and
                // pads precision beyond milliseconds with trailing zeros.
                let digits = format!("{:03}", dt.timestamp_subsec_millis());
                out.push_str(&digits[..width.min(3)]);
                out.extend(std::iter::repeat_n('0', width.saturating_sub(3)));
                continue;
            }
            'u' => dt.weekday().number_from_monday(),
            'E' => {
                let day = dt.weekday().num_days_from_monday() as usize;
                out.push_str(if width >= 4 { "星期" } else { "周" });
                out.push_str(["一", "二", "三", "四", "五", "六", "日"][day]);
                continue;
            }
            'a' => {
                out.push_str(if dt.hour() < 12 { "上午" } else { "下午" });
                continue;
            }
            'X' | 'Z' => {
                let minutes = offset.unsigned_abs() / 60_000;
                if ch == 'X' && offset == 0 {
                    out.push('Z');
                    continue;
                }
                if ch == 'Z' && width == 4 {
                    out.push_str("GMT");
                }
                out.push(if offset < 0 { '-' } else { '+' });
                write!(out, "{:02}", minutes / 60).ok()?;
                if ch == 'Z' || width > 1 {
                    if (ch == 'X' && width == 3) || (ch == 'Z' && width >= 4) {
                        out.push(':');
                    }
                    write!(out, "{:02}", minutes % 60).ok()?;
                }
                continue;
            }
            _ => return None,
        };
        write!(out, "{number:0width$}").ok()?;
    }
    (!quoted).then_some(out)
}
