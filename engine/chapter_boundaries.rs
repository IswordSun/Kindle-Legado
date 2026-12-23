//! Distinguish a chapter's continuation links from the other chapters in its pager.
use super::{page_key, read_verified_cache, BookService};
use crate::dto::ChapterItem;
use sha2::{Digest, Sha256};
use std::path::Path;

pub(crate) enum Catalog<'a> {
    Live(&'a [ChapterItem]),
    Cached(String),
    Unknown,
}

type Key = [u8; 16];

fn key(page: &str) -> Key {
    let digest = Sha256::digest(page.as_bytes());
    digest[..16].try_into().unwrap()
}

#[derive(Default)]
pub(super) struct Boundaries(Vec<Key>);

impl Boundaries {
    // Only consult the catalog on the first page with real outgoing links.
    // Source tests have an unpublished catalog and must not use a stale copy.
    pub(super) async fn load(
        service: &BookService,
        user: &str,
        catalog: &Catalog<'_>,
        current: &str,
    ) -> Self {
        let keys = match catalog {
            Catalog::Unknown => return Self::default(),
            Catalog::Live(items) => Self::new(items.iter().map(|item| item.url.as_str())),
            Catalog::Cached(name) => {
                let path = service.chapter_list_cache_path(user, name);
                Self::cached(&service.storage_dir, &path)
                    .await
                    .unwrap_or_default()
            }
        };
        if keys.contains(&page_key(current)) {
            keys
        } else {
            Self::default()
        }
    }

    fn new<'a>(urls: impl Iterator<Item = &'a str>) -> Self {
        let mut keys: Vec<_> = urls.map(|url| key(&page_key(url))).collect();
        keys.sort_unstable();
        Self(keys)
    }

    pub(super) fn contains(&self, page: &str) -> bool {
        !self.0.is_empty() && self.0.binary_search(&key(page)).is_ok()
    }

    async fn cached(root: &Path, path: &Path) -> Option<Self> {
        #[derive(serde::Deserialize)]
        struct Row<'a> {
            #[serde(borrow)]
            url: std::borrow::Cow<'a, str>,
        }
        #[cfg(unix)]
        let index = session::Index::open(path);
        #[cfg(unix)]
        if let Some(keys) = index.as_ref().and_then(session::Index::read) {
            return Some(keys);
        }
        // Existing installs and sessions without a writable private directory
        // can always reconstruct the index from the verified catalog.
        let data = read_verified_cache(root, path, None).await.ok()??;
        let rows: Vec<Row> = serde_json::from_str(&data).ok()?;
        let keys = Self::new(rows.iter().map(|row| row.url.as_ref()));
        #[cfg(unix)]
        if let Some(index) = index.filter(|_| (64..=16_384).contains(&keys.0.len())) {
            index.save(path, &keys);
        }
        Some(keys)
    }
}

// A download can launch a separate worker for each chapter. Keep one bounded,
// disposable index in private session storage, never in the offline book.
#[cfg(unix)]
mod session {
    use super::*;
    use crate::kindle_source_session::SourceFile;
    use std::io::Read;
    use std::os::unix::fs::MetadataExt;

    pub(super) struct Index {
        file: SourceFile,
        stamp: [u8; 32],
    }

    impl Index {
        fn stamp(path: &Path) -> Option<[u8; 32]> {
            let mut hash = Sha256::new();
            hash.update(path.as_os_str().as_encoded_bytes());
            let m = path.metadata().ok()?;
            for n in [
                m.dev(),
                m.ino(),
                m.len(),
                m.mtime() as u64,
                m.mtime_nsec() as u64,
            ] {
                hash.update(n.to_le_bytes());
            }
            // FAT timestamps can coincide on same-size catalog updates. The
            // small provenance file also records the actual content revision.
            let mut revision = Vec::new();
            std::fs::File::open(path.with_extension("provenance"))
                .ok()?
                .take(1025)
                .read_to_end(&mut revision)
                .ok()?;
            if revision.is_empty() || revision.len() > 1024 {
                return None;
            }
            hash.update(revision);
            Some(hash.finalize().into())
        }

        pub(super) fn open(path: &Path) -> Option<Self> {
            Some(Self {
                file: SourceFile::open("KL_SOURCE_SESSION", "chapter-pages", "v1")?,
                stamp: Self::stamp(path)?,
            })
        }

        pub(super) fn read(&self) -> Option<Boundaries> {
            let data = self.file.read(64 + 16384 * 16).ok()?;
            let keys = data.get(64..)?;
            if data[..32] != self.stamp
                || keys.len() % 16 != 0
                || data[32..64] != Sha256::digest(keys)[..]
            {
                return None;
            }
            Some(Boundaries(
                keys.chunks_exact(16)
                    .map(|chunk| chunk.try_into().unwrap())
                    .collect(),
            ))
        }

        pub(super) fn save(&self, path: &Path, keys: &Boundaries) {
            let bytes = keys.0.as_flattened();
            let mut data = Vec::with_capacity(64 + bytes.len());
            data.extend_from_slice(&self.stamp);
            data.extend_from_slice(&Sha256::digest(bytes));
            data.extend_from_slice(bytes);
            if let Ok(_lock) = self.file.lock() {
                if Self::stamp(path) == Some(self.stamp) {
                    let _ = self.file.publish(&data);
                }
            }
        }
    }
}
