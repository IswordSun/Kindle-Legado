//! Refresh a catalog under its original shelf key, even if the source moves the book.
use super::{AppError, Book, BookService, BookSource, FetchResponse};
use crate::parser::js::{bind_reading_context, reading_identity, with_catalog, with_reading_context};
use crate::parser::rule_engine::variables::{revision, script_put, CatalogRoute};
use std::cell::RefCell;
use std::collections::BTreeMap;
use std::sync::Arc;
use tokio::sync::{mpsc, oneshot};

#[derive(Clone, Copy, PartialEq)]
pub(crate) enum Lookup {
    Detail,
    Search,
}

struct Resolved {
    route: Arc<CatalogRoute>,
    fields: BTreeMap<String, String>,
}

type Request = (Lookup, oneshot::Sender<Resolved>);

pub(crate) struct UpdateScript {
    send: mpsc::Sender<Request>,
    previous: RefCell<Option<(Lookup, Arc<CatalogRoute>)>>,
}

impl UpdateScript {
    // Only the blocking JS task waits. At most two lookups can suspend the
    // script deadline: one detail request and one search (which includes detail).
    pub(crate) fn lookup(&self, op: Lookup) -> Option<Arc<CatalogRoute>> {
        let mut previous = self.previous.borrow_mut();
        if let Some((last, route)) = &*previous {
            if *last == Lookup::Search || op == Lookup::Detail {
                return Some(route.clone());
            }
        }
        let (send, receive) = oneshot::channel();
        self.send.blocking_send((op, send)).ok()?;
        let found = crate::parser::js::wait_for_catalog(|| receive.blocking_recv()).ok()?;
        for (key, value) in found.fields {
            script_put(&key, &value);
        }
        *previous = Some((op, found.route.clone()));
        Some(found.route)
    }
}

impl BookService {
    async fn rediscover_book(
        &self, user: &str, source: &BookSource, name: &str, author: &str,
    ) -> Result<(Book, FetchResponse), AppError> {
        if name.trim().is_empty() {
            return Err(AppError::BadRequest("missing title for reGetBook".into()));
        }
        let (results, detail) = with_reading_context(None, None, None, Default::default(),
            self.search_page(user, source, name, 1)).await?;
        let hit = results.into_iter().find(|row| row.name == name && row.author == author
            && !row.book_url.trim().is_empty())
            .ok_or_else(|| AppError::BadRequest("no matching book for reGetBook".into()))?;
        let (book, response) = match detail {
            Some(pair) => pair,
            None => self.book_info_page(user, source, &hit.book_url).await?,
        };
        // Detail rules may omit a field, but must not contradict the search hit.
        if (!book.name.is_empty() && book.name != name)
            || (!book.author.is_empty() && book.author != author) {
            return Err(AppError::BadRequest("book detail does not match reGetBook".into()));
        }
        Ok((book, response))
    }

    pub(crate) async fn refresh_catalog_url(
        &self, user: &str, source: &BookSource, book_url: Option<&str>, toc_url: &str,
    ) -> Result<(Option<String>, Option<FetchResponse>), AppError> {
        let Some(rule) = source.rule_toc.as_ref() else { return Ok((None, None)) };
        if rule.pre_update_js.as_deref().unwrap_or_default().trim().is_empty() {
            return Ok((None, None));
        }
        let (name, author) = reading_identity();
        let (send, mut receive) = mpsc::channel::<Request>(1);
        let service = self.clone();
        let spec = source.clone();
        let original = toc_url.to_owned();
        let mut task = tokio::task::spawn_blocking(bind_reading_context(move || {
            service.checked_page_js(&spec, || {
                service.parser.pre_update_toc(&spec, &original, UpdateScript { send, previous: RefCell::new(None) })
            })?
        }));

        let mut resolved = None;
        let mut shared_page = None;
        let url = loop {
            tokio::select! {
                result = &mut task => break result.map_err(|e| AppError::Internal(e.into()))??,
                Some((op, reply)) = receive.recv() => {
                    let original = book_url.filter(|u| !u.trim().is_empty())
                        .ok_or_else(|| AppError::BadRequest("missing book URL for catalog update".into()))?;
                    let (book, page) = match op {
                        Lookup::Detail => self.book_info_page(user, source, original).await?,
                        Lookup::Search => self.rediscover_book(user, source, &name, &author).await?,
                    };
                    let fields = crate::kindle_script_cache::read_fields(
                        &source.book_source_url, &book.book_url, &revision(source),
                    );
                    let toc = book.toc_url.unwrap_or_else(|| book.book_url.clone());
                    shared_page = (toc == book.book_url || toc == page.url).then_some(page);
                    let route = Arc::new(CatalogRoute { book: book.book_url, toc });
                    resolved = Some(route.clone());
                    let _ = reply.send(Resolved { route, fields });
                }
            }
        };
        if url.trim().is_empty() {
            return Err(AppError::BadRequest("empty refreshed catalog URL".into()));
        }
        if let Some(original) = book_url {
            let book = resolved.as_ref().map_or(original, |route| route.book.as_str());
            if book != original || url != toc_url {
                with_catalog(|vars| vars.stage_route(book, &url));
            }
        }
        // The hook may have added a signature after the lookup. In that case
        // the previously fetched detail is no longer the requested page.
        let first = shared_page.filter(|_| resolved.is_some_and(|route| route.toc == url));
        Ok(((url != toc_url).then_some(url), first))
    }
}
