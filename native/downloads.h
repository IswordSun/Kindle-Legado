#ifndef KINDLE_LEGADO_DOWNLOADS_H
#define KINDLE_LEGADO_DOWNLOADS_H

#include "book.h"

typedef struct {
    const char *id, *binding, *title, *source, *url, *toc, *author;
} kl_download_ref;

typedef enum {
    KL_DOWNLOAD_PAUSED, KL_DOWNLOAD_QUEUED, KL_DOWNLOAD_ACTIVE,
    KL_DOWNLOAD_CANCELLED, KL_DOWNLOAD_FAILED, KL_DOWNLOAD_COMPLETE
} kl_download_state;

enum { KL_DOWNLOAD_NO_SPACE = -2 };
#define KL_DOWNLOAD_SPACE_NOTICE "空间不足，清理后重试"

typedef struct {
    char id[33], binding[33];
    char *title, *source, *url, *toc, *author;
    size_t done, total, order;
    /* With a window, done and total are relative to first. The URL,
       not the ordinal, identifies the start across catalogue changes. */
    char *anchor;
    size_t first, window;
    kl_download_state state;
    char error[48];
    time_t retry_at;
    int verify, updates, covers_book;
} kl_download_task;

static inline int kl_download_partial(const kl_download_task *task) {
    return task->window || task->updates;
}

typedef struct {
    const char *program, *state, *progress;
    kl_download_task *tasks;
    size_t count, capacity, active, next_order;
    size_t update_index; /* Actual chapter in a non-contiguous update run. */
    size_t inspected, checking; /* Count in this selection, never a TOC index. */
    kl_book book;
    kl_worker worker;
    struct kl_source_wait *waits;
    time_t deadline;
} kl_downloads;

kl_download_task *kl_download_find(kl_downloads *queue, const char *id, const char *binding);
kl_download_task *kl_download_track(kl_downloads *queue, kl_download_ref book, int create);
int kl_download_start(kl_downloads *queue, kl_download_task *task);
/* Explicit new request from details. Zero chapters selects the entire book. */
int kl_download_prepare(kl_downloads *queue, kl_download_task *task, size_t chapters);
int kl_download_updates(kl_downloads *queue, kl_download_task *task);
int kl_download_saved(const kl_download_task *task);
void kl_download_confirm_coverage(kl_downloads *queue, kl_download_task *task, int complete);
void kl_download_cancel(kl_downloads *queue, kl_download_task *task);
void kl_download_forget(kl_downloads *queue, size_t index);
void kl_download_suspend(kl_downloads *queue);
void kl_download_defer_source(kl_downloads *queue, const char *source, time_t until);
time_t kl_download_source_retry(kl_downloads *queue, const char *source, time_t now);
void kl_download_yield_chapter(kl_downloads *queue, const char *id, const char *binding, const char *url);
int kl_download_poll(kl_downloads *queue, int may_start);
void kl_download_reset_all(kl_downloads *queue);
void kl_download_close(kl_downloads *queue);
void kl_download_catalog_changed(kl_downloads *queue, kl_download_task *task, size_t total);
void kl_download_reset_progress(kl_downloads *queue, kl_download_task *task, size_t done);
enum { KL_DOWNLOAD_NOTICE = 80 };
const char *kl_download_problem(const kl_download_task *task, char notice[KL_DOWNLOAD_NOTICE]);

#endif
