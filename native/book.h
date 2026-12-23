#ifndef KINDLE_LEGADO_BOOK_H
#define KINDLE_LEGADO_BOOK_H

#include "chapter/document.h"
#include "reader/reader.h"
#include "worker.h"
#include <time.h>

#define KL_LOCAL_SOURCE "local-book"

enum { KL_CHAPTER_LIMIT = 2 * 1024 * 1024, KL_URL_CAP = 4096, KL_POSITION_CONTEXT = 96 };

typedef struct {
    char *url;
    char *name;
    char *display_name;
    char *volume_title;
    char *display_volume_title;
    char *opening_url;
    size_t reading_bytes;
    size_t linear_before;
    unsigned orientation;
    int fixed_page, is_vip, offline_ready, new_chapter;
} kl_chapter;

typedef struct {
    char *name;
    char *display_name;
    char *fragment;
    size_t chapter;
    size_t chapter_number, offset;
    size_t subtree_end;
    unsigned depth;
    unsigned char collapsed, manual_fold;
} kl_toc_entry;

static inline const char *kl_chapter_label(const kl_chapter *chapter) {
    return chapter->display_name ? chapter->display_name : chapter->name;
}

static inline const char *kl_toc_label(const kl_toc_entry *entry) {
    return entry->display_name ? entry->display_name : entry->name;
}

typedef struct {
    char source[256];
    char reading_name[256], reading_author[256];
    char book_url[KL_URL_CAP];
    char toc_url[KL_URL_CAP];
    kl_chapter *chapters;
    size_t count;
    size_t new_count;
    size_t linear_count;
    size_t capacity;
    kl_toc_entry *navigation;
    size_t navigation_count;
    size_t navigation_chapter_count;
    size_t navigation_visible;
    int navigation_tree, grouped_volumes;
    uint64_t toc_hash;
    int fixed_layout, comic_layout;
    int fixed_epub, fixed_rtl;
} kl_book;

/* Only valid while the reader remains at the verified destination. */
typedef struct {
    char document[17], at_document[17];
    size_t anchor, at_anchor;
} kl_relocation;

typedef struct {
    char chapter[KL_URL_CAP];
    char finished_chapter[KL_URL_CAP];
    char document[17];
    char context[KL_POSITION_CONTEXT + 1];
    size_t anchor;
    unsigned px;
    kl_relocation relocated;
} kl_position;

typedef struct {
    kl_core_reader_footnote *references;
    kl_core_layout_marker *markers;
    size_t reference_count, marker_count;
} kl_book_notes;

char *kl_read_text(const char *path, size_t limit, size_t *length);
int kl_book_open(kl_book *book, const char *path);
void kl_book_close(kl_book *book);
/* JSON fields for source scripts, including original (unconverted) labels. */
enum {
    KL_WORK_FIELDS_CAP = 2 * (6 * 256 + 3) + 48,
    KL_BOOK_FIELDS_CAP = KL_WORK_FIELDS_CAP + 6 * 256 + 6 * KL_URL_CAP + 128
};
int kl_book_script_fields(const kl_book *book, size_t index, char fields[KL_BOOK_FIELDS_CAP]);
int kl_book_request_toc(const kl_book *book, int refresh, int background, kl_worker *worker,
                        const char *program, const char *state);
int kl_book_request_updates(const kl_book *book, kl_worker *worker, const char *program, const char *state);
enum { KL_OFFLINE_BATCH = 100, KL_DIRECTORY_BATCH = 2048 };
typedef enum { KL_BATCH_SEARCH, KL_BATCH_VERIFY, KL_BATCH_UPDATES } kl_batch_mode;
/* Returns the number of URLs sent, possibly fewer than the limit for long
   URLs. Search receives chapter frames, the download queue only ready flags. */
int kl_book_request_batch(const kl_book *book, kl_batch_mode mode, size_t first, kl_worker *worker,
                          const char *program, const char *state);
int kl_book_take_checked(kl_book *book, const kl_worker *worker, size_t first, size_t count, int updates);
/* The list worker may stop early. Its return count advances the directory
   cursor only over the verified prefix, never over the full request. */
int kl_book_request_cached_page(const kl_book *book, size_t first, size_t hits, kl_worker *worker,
                                const char *program, const char *state);
int kl_book_take_cached_page(kl_book *book, const kl_worker *worker, size_t first, size_t requested);
int kl_book_request_window(const kl_book *book, const char *anchor, size_t count, kl_worker *worker,
                           const char *program, const char *state);
typedef enum {
    KL_CONTENT_READ, KL_CONTENT_CACHE, KL_CONTENT_REFRESH,
    KL_CONTENT_CACHED_READ, /* passive layout probe */
    KL_CONTENT_OFFLINE_OPEN /* explicit, cache-only user open */
} kl_content_mode;
/* A cache-only chapter request returns an acknowledgement. */
int kl_book_request(const kl_book *book, size_t index, kl_content_mode mode, kl_worker *worker,
                    const char *program, const char *state, int accept_body_base64);
int kl_book_take_toc(kl_book *book, const kl_worker *worker);
size_t kl_toc_count(const kl_book *book);
size_t kl_toc_at(const kl_book *book, size_t row);
size_t kl_toc_next(const kl_book *book, size_t entry);
/* A hidden entry maps to its visible, collapsed ancestor. */
size_t kl_toc_visible_row(const kl_book *book, size_t entry);
int kl_toc_has_children(const kl_book *book, size_t entry);
/* Fold other branches, keeping manual choices, and locate the current entry. */
size_t kl_toc_focus(kl_book *book, size_t entry);
void kl_toc_toggle(kl_book *book, size_t entry);
int kl_book_is_fixed(const kl_book *book, size_t index);
size_t kl_book_adjacent_chapter(const kl_book *book, size_t index, int direction);
int kl_decode_base64(char *buffer, size_t limit, size_t *length);
char *kl_book_take_content(const kl_worker *worker, size_t *length);
void kl_book_take_footnotes(const kl_worker *worker, const char *body, size_t length, kl_book_notes *notes);
void kl_book_take_epub_notes(const kl_worker *worker, const kl_core_document *document, kl_book_notes *notes);
void kl_book_notes_close(kl_book_notes *notes);
int kl_book_notes_project(kl_book_notes *notes, const kl_core_reader *view);
int kl_book_cached(const kl_worker *worker);
enum { KL_SOURCE_WAIT_MAX = 24 * 60 * 60, KL_RETRY_STAMP = 24 };
time_t kl_book_retry_at(const kl_worker *worker, time_t now);
int kl_book_retry_stamp(time_t now, time_t retry, char stamp[KL_RETRY_STAMP]);
const char *kl_book_rule_problem(const char *code);
size_t kl_book_find_chapter(const kl_book *book, const char *url);
int kl_book_position_path(char *path, size_t capacity, const char *progress, const char *id, const char *binding);
int kl_book_read_position(const char *path, const char *source, const char *toc_url, kl_position *position);
/* A valid bookmark with an absent chapter returns SIZE_MAX. */
size_t kl_book_position(const kl_book *book, const char *path, kl_position *position);
int kl_book_save(const kl_book *book, size_t index, const kl_core_reader *reader, const char *path,
                 const char *finished_chapter, kl_relocation *relocated);
int kl_shelf_columns_load(const char *state);
int kl_shelf_columns_save(const char *state, int columns);
int kl_storage_replace_text(const char *path, const char *text);
int kl_storage_repair_text(const char *path, const char *original, const char *replacement);
enum { KL_SHELF_MIN_COLUMNS = 3, KL_SHELF_MAX_COLUMNS = 5 };
int kl_review_marks_hidden(const char *path);
int kl_review_marks_save(const char *path, int hidden);
int kl_plain_save(const kl_core_reader *reader, const char *path);
int kl_book_restore(const kl_position *position, kl_core_reader *reader, kl_relocation *relocated);
int kl_book_relocate(const kl_core_reader *previous, kl_core_reader *reader, kl_relocation *relocated);
int kl_book_download_load(const kl_book *book, const char *position, size_t *next);
int kl_book_download_save(const kl_book *book, const char *position, size_t next);
int kl_book_download_progress(const char *source, const char *toc, const char *position,
                              size_t *next, size_t *total);

#endif
