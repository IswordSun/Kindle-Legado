use super::{epub, fs, json, sync, Deserialize, Error, File, Path, Serialize, Value};
use std::io::{BufReader, Cursor};

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const INPUT: &str = "legado-typography.zip";
const OUTPUT: &str = "kindle-typography.zip";
const MEMBER: &str = "readConfig.json";

#[derive(Deserialize)]
#[serde(tag = "action", rename_all = "snake_case", deny_unknown_fields)]
pub(super) enum Exchange {
    Preview,
    Export { layout: Layout },
}

#[derive(Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub(super) struct Layout {
    text_size: i32,
    text_bold: i32,
    line_spacing_extra: i32,
    paragraph_spacing: i32,
}

impl Layout {
    fn check(&self) -> Result<()> {
        if !(1..=512).contains(&self.text_size) || !(0..=2).contains(&self.text_bold) ||
            !(-10..=40).contains(&self.line_spacing_extra) || !(0..=100).contains(&self.paragraph_spacing) {
            return Err("invalid Android typography values".into());
        }
        Ok(())
    }
}

pub(super) fn run(inbox: &Path, exchange: Exchange) -> Result<Value> {
    if !inbox.is_absolute() { return Err("invalid inbox".into()); }
    match exchange {
        Exchange::Preview => {
            let file = match File::open(inbox.join(INPUT)) {
                Ok(file) => file,
                Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
                    return Ok(json!({"status":"missing"}));
                }
                Err(error) => return Err(error.into()),
            };
            let mut archive = epub::archive(BufReader::new(file))?;
            if archive.file_names().filter(|entry| entry.as_deref().is_ok_and(|name| name == MEMBER)).take(2).count() != 1 {
                return Err("expected one Android reading profile".into());
            }
            let bytes = epub::member(&mut archive, MEMBER, 256 * 1024)?;
            let layout: Layout = serde_json::from_slice(bytes.strip_prefix(b"\xef\xbb\xbf").unwrap_or(&bytes))?;
            layout.check()?;
            Ok(json!({"status":"preview","layout":layout}))
        }
        Exchange::Export { layout } => {
            layout.check()?;
            let mut profile = serde_json::to_value(layout)?;
            profile["name"] = json!("Kindle 排版");
            fs::create_dir_all(inbox)?;
            let mut archive = zip::ZipWriter::new(Cursor::new(Vec::new()));
            epub::write_member(&mut archive, MEMBER, &serde_json::to_vec(&profile)?)?;
            sync::save_bytes(&inbox.join(OUTPUT), &archive.finish()?.into_inner())?;
            Ok(json!({"status":"exported"}))
        }
    }
}
