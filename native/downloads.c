#define _POSIX_C_SOURCE 200809L
#include "downloads.h"
#include "protocol/json_util.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

enum { DOWNLOAD_TIMEOUT = 30, WINDOW_LIMIT = 100 };

/* Use wall time like the worker so that sleep counts toward Retry-After.
   Ignore a stale deadline if the device clock was set back. */
static int waiting(time_t until, time_t now) {
    return now != (time_t)-1 && until > now && until - now <= KL_SOURCE_WAIT_MAX + 1;
}

/* A shelf refresh or an open book can be rate-limited even with an empty
   download queue. Keep only live deadlines, keyed by the stable source file. */
struct kl_source_wait {
    struct kl_source_wait *next;
    time_t until;
    char source[];
};

static struct kl_source_wait *source_wait(kl_downloads *queue, const char *source, time_t now) {
    if (!queue || !source) return NULL;
    struct kl_source_wait **link = &queue->waits;
    while (*link) {
        struct kl_source_wait *entry = *link;
        if (!waiting(entry->until, now)) {
            *link = entry->next;
            free(entry);
        } else if (!strcmp(entry->source, source)) return entry;
        else link = &entry->next;
    }
    return NULL;
}

time_t kl_download_source_retry(kl_downloads *queue, const char *source, time_t now) {
    struct kl_source_wait *entry = source_wait(queue, source, now);
    return entry ? entry->until : 0;
}

void kl_download_defer_source(kl_downloads *queue, const char *source, time_t until) {
    time_t now = time(NULL);
    if (!queue || !source || !waiting(until, now)) return;
    struct kl_source_wait *entry = source_wait(queue, source, now);
    if (entry) {
        if (entry->until > until) until = entry->until;
        entry->until = until;
    } else {
        entry = malloc(sizeof(*entry) + strlen(source) + 1);
        if (entry) {
            entry->next = queue->waits;
            entry->until = until;
            strcpy(entry->source, source);
            queue->waits = entry;
        }
    }
    for (size_t i = 0; i < queue->count; ++i) {
        kl_download_task *task = &queue->tasks[i];
        if ((task->state == KL_DOWNLOAD_QUEUED || task->state == KL_DOWNLOAD_ACTIVE) &&
            task->retry_at < until && !strcmp(task->source, source))
            task->retry_at = until;
    }
}

static int paths(const kl_downloads *queue, const char *id, const char *binding,
                 char position[1024], char status[1024]) {
    if (kl_book_position_path(position, 1024, queue->progress, id, binding)) return -1;
    int length = snprintf(status, 1024, "%s.download-task", position);
    return length < 0 || length >= 1024 ? -1 : 0;
}

static int save_status(const kl_downloads *queue, const kl_download_task *task, const char *status) {
    char position[1024], path[1024], record[KL_URL_CAP + 160];
    if (paths(queue, task->id, task->binding, position, path)) return -1;
    /* Never advance the full-book .download checkpoint past an earlier gap.
       A window has its own atomic status and length-delimited anchor URL. */
    if (task->window) {
        int n = snprintf(record, sizeof(record), "window-%s %zu %s %jd %zu %zu %zu %zu\n%s",
                         status, task->total, task->error[0] ? task->error : "-", (intmax_t)task->retry_at,
                         task->window, task->first, task->done, strlen(task->anchor), task->anchor);
        if (n < 0 || (size_t)n >= sizeof(record)) return -1;
        return kl_storage_replace_text(path, record);
    }
    /* A queued recheck still has the previous, complete .download file.
       Keep that file intact until the new catalog checkpoint is durable. */
    const char *prefix = task->verify ? "check-" : "";
    if (task->retry_at)
        snprintf(record, sizeof(record), "%s%s %zu %s %jd\n", prefix, status, task->total,
                 task->error[0] ? task->error : "-", (intmax_t)task->retry_at);
    else
        snprintf(record, sizeof(record), "%s%s %zu %s\n", prefix, status, task->total, task->error);
    return kl_storage_replace_text(path, record);
}

static int load_window(FILE *file, kl_download_task *task, const char *status, size_t total) {
    size_t window, first, done, length;
    char anchor[KL_URL_CAP];
    if (fscanf(file, " %3zu %5zu %3zu %4zu", &window, &first, &done, &length) != 4 ||
        !window || window > WINDOW_LIMIT || first >= 16384 || total > window || done > total ||
        first + total > 16384 || length >= sizeof(anchor) || (!length && (first || total)) ||
        fgetc(file) != '\n' || fread(anchor, 1, length, file) != length || memchr(anchor, 0, length) ||
        fgetc(file) != EOF || ferror(file)) return -1;
    anchor[length] = '\0';
    if ((!strcmp(status, "complete") || !strcmp(status, "full")) && total && done == total) {
        task->state = KL_DOWNLOAD_COMPLETE;
        task->window_covers_book = !strcmp(status, "full");
    }
    else if (!strcmp(status, "failed")) task->state = KL_DOWNLOAD_FAILED;
    else if (!strcmp(status, "cancelled")) task->state = KL_DOWNLOAD_CANCELLED;
    else if (!strcmp(status, "paused")) task->state = KL_DOWNLOAD_PAUSED;
    else return -1;
    task->anchor = strdup(anchor);
    if (!task->anchor) return -1;
    task->window = window;
    task->first = first;
    task->total = total;
    task->done = done;
    return 0;
}

static void free_task(kl_download_task *task) {
    free(task->anchor);
    free(task->title);
    free(task->author);
    free(task->source);
    free(task->url);
    free(task->toc);
}

int kl_download_saved(const kl_download_task *task) {
    return task && task->state == KL_DOWNLOAD_COMPLETE && (!task->window || task->window_covers_book);
}

/* The chapter files can change independently of the download checkpoint.
   Keep the old checkpoint until a new verification actually starts. */
void kl_download_confirm_coverage(kl_downloads *queue, kl_download_task *task, int complete) {
    if (!task || task->state != KL_DOWNLOAD_COMPLETE) return;
    if (!task->window) {
        if (!complete) {
            task->verify = 1;
            kl_download_reset_progress(queue, task, 0);
        }
        return;
    }
    if (task->window_covers_book == !!complete) return;
    task->window_covers_book = !!complete;
    (void)save_status(queue, task, complete ? "full" : "complete");
}

kl_download_task *kl_download_find(kl_downloads *queue, const char *id, const char *binding) {
    if (!queue) return NULL;
    for (size_t i = 0; i < queue->count; ++i) {
        kl_download_task *task = &queue->tasks[i];
        if (!strcmp(id, task->id) && !strcmp(binding, task->binding)) return task;
    }
    return NULL;
}

kl_download_task *kl_download_track(kl_downloads *queue, kl_download_ref book, int create) {
    kl_download_task *known = kl_download_find(queue, book.id, book.binding);
    if (known) return known;
    char position[1024], path[1024];
    if (paths(queue, book.id, book.binding, position, path)) return NULL;
    kl_download_task task = {0};
    int checkpoint = !kl_book_download_progress(book.source, book.toc, position, &task.done, &task.total);
    FILE *file = fopen(path, "r");
    if (!checkpoint && !file && !create) return NULL;
    if (task.total && task.done == task.total) task.state = KL_DOWNLOAD_COMPLETE;
    if (file) {
        char token[24] = "";
        size_t total = 0;
        intmax_t retry = 0;
        int fields = fscanf(file, "%23s %5zu %47s %12jd", token, &total, task.error, &retry);
        int invalid = !strncmp(token, "window-", 7) &&
                      (fields != 4 || load_window(file, &task, token + 7, total));
        fclose(file);
        if (invalid) {
            if (!create) return NULL;
            task = (kl_download_task){0};
            fields = 0;
            token[0] = '\0';
        }
        if (fields == 4 && retry > 0 && (intmax_t)(time_t)retry == retry && waiting((time_t)retry, time(NULL))) {
            task.retry_at = (time_t)retry;
            kl_download_defer_source(queue, book.source, task.retry_at);
        }
        if (!strcmp(task.error, "-")) task.error[0] = '\0';
        if (!task.window) {
            task.verify = !strncmp(token, "check-", 6);
            const char *status = task.verify ? token + 6 : token;
            if (task.verify) task.state = KL_DOWNLOAD_PAUSED;
            if (!strcmp(status, "failed")) task.state = KL_DOWNLOAD_FAILED;
            else if (!strcmp(status, "cancelled")) task.state = KL_DOWNLOAD_CANCELLED;
            else if (!strcmp(status, "changed")) {
                task.state = KL_DOWNLOAD_PAUSED;
                if (total && total <= 16384) {
                    task.total = total;
                    if (task.done > total) task.done = total;
                }
            }
            /* Older cancellations and failures could also leave a full checkpoint. */
            if (task.state != KL_DOWNLOAD_COMPLETE && task.total && task.done == task.total)
                task.verify = 1;
            if (task.verify) task.done = 0;
        }
    }
    if (queue->count == queue->capacity) {
        size_t capacity = queue->capacity ? queue->capacity * 2 : 8;
        kl_download_task *tasks = realloc(queue->tasks, capacity * sizeof(*tasks));
        if (!tasks) { free_task(&task); return NULL; }
        queue->tasks = tasks;
        queue->capacity = capacity;
    }
    strcpy(task.id, book.id);
    strcpy(task.binding, book.binding);
    task.title = strdup(book.title);
    task.author = strdup(book.author ? book.author : "");
    task.source = strdup(book.source);
    task.url = strdup(book.url);
    task.toc = strdup(book.toc);
    if (!task.title || !task.author || !task.source || !task.url || !task.toc) {
        free_task(&task);
        return NULL;
    }
    queue->tasks[queue->count] = task;
    return &queue->tasks[queue->count++];
}

static void release_work(kl_downloads *queue) {
    kl_worker_close(&queue->worker);
    kl_book_close(&queue->book);
    queue->active = 0;
}

static void fail(kl_downloads *queue, kl_download_task *task, const char *code) {
    task->state = KL_DOWNLOAD_FAILED;
    /* Protocol error codes can be persisted as a single token. */
    size_t n = strspn(code, "ABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789");
    snprintf(task->error, sizeof(task->error), "%s", n && !code[n] ? code : "READ_FAILED");
    (void)save_status(queue, task, "failed");
    printf("download_task=failed id=%s done=%zu total=%zu code=%s\n", task->id, task->done, task->total, task->error);
    release_work(queue);
}

int kl_download_start(kl_downloads *queue, kl_download_task *task) {
    if (task->state == KL_DOWNLOAD_ACTIVE || task->state == KL_DOWNLOAD_QUEUED) return 0;
    /* A new book or an explicit retry joins the same source's waiting queue. */
    time_t now = time(NULL);
    time_t until = kl_download_source_retry(queue, task->source, now);
    if (!waiting(task->retry_at, now) || task->retry_at < until) task->retry_at = until;
    if (task->state == KL_DOWNLOAD_COMPLETE && !task->window) task->verify = 1;
    task->window_covers_book = 0;
    if (task->verify) task->done = 0;
    task->error[0] = '\0';
    /* A process restart keeps the task and checkpoint, and waits for an explicit resume. */
    if (save_status(queue, task, "paused")) {
        task->state = KL_DOWNLOAD_FAILED;
        strcpy(task->error, "CHECKPOINT_FAILED");
        return -1;
    }
    task->order = ++queue->next_order;
    task->state = KL_DOWNLOAD_QUEUED;
    printf("download_task=queued id=%s done=%zu total=%zu\n", task->id, task->done, task->total);
    return 0;
}

int kl_download_prepare(kl_downloads *queue, kl_download_task *task, size_t chapters) {
    if (!task || task->state == KL_DOWNLOAD_ACTIVE || task->state == KL_DOWNLOAD_QUEUED ||
        chapters > WINDOW_LIMIT) return -1;
    if (!chapters && !task->window) return kl_download_start(queue, task);

    char *anchor = NULL;
    if (chapters) {
        char path[1024];
        kl_position position;
        if (kl_book_position_path(path, sizeof(path), queue->progress, task->id, task->binding)) return -1;
        if (kl_book_read_position(path, task->source, task->toc, &position)) {
            struct stat st;
            if (!stat(path, &st) || errno != ENOENT) return -1;
            position.chapter[0] = '\0';
        }
        anchor = strdup(position.chapter);
        if (!anchor) return -1;
    }
    kl_download_task next = *task;
    next.anchor = anchor;
    next.window = chapters;
    next.first = next.total = next.done = 0;
    next.verify = !chapters;
    next.state = KL_DOWNLOAD_PAUSED;
    if (kl_download_start(queue, &next)) {
        free(anchor);
        return -1;
    }
    free(task->anchor);
    *task = next;
    return 0;
}

void kl_download_cancel(kl_downloads *queue, kl_download_task *task) {
    if (task->state != KL_DOWNLOAD_ACTIVE && task->state != KL_DOWNLOAD_QUEUED) return;
    if (task->state == KL_DOWNLOAD_ACTIVE) release_work(queue);
    task->state = KL_DOWNLOAD_CANCELLED;
    task->error[0] = '\0';
    (void)save_status(queue, task, "cancelled");
    printf("download_task=cancelled id=%s done=%zu total=%zu\n", task->id, task->done, task->total);
}

void kl_download_forget(kl_downloads *queue, size_t index) {
    kl_download_task *task = &queue->tasks[index];
    kl_download_cancel(queue, task);
    free_task(task);
    memmove(task, task + 1, (queue->count - index - 1) * sizeof(*task));
    queue->count--;
    if (queue->active > index + 1) queue->active--;
}

void kl_download_suspend(kl_downloads *queue) {
    if (!queue || !queue->active) return;
    queue->tasks[queue->active - 1].state = KL_DOWNLOAD_QUEUED;
    release_work(queue);
}

void kl_download_yield_chapter(kl_downloads *queue, const char *id, const char *binding, const char *url) {
    if (!queue || !queue->active || !queue->worker.pid || !id || !url) return;
    const kl_download_task *task = &queue->tasks[queue->active - 1];
    size_t index = task->first + task->done;
    if (index < queue->book.linear_count && !strcmp(task->id, id) && !strcmp(task->binding, binding) &&
        !strcmp(queue->book.chapters[index].url, url)) kl_download_suspend(queue);
}

void kl_download_reset_all(kl_downloads *queue) {
    if (!queue) return;
    release_work(queue);
    for (size_t i = 0; i < queue->count; ++i) free_task(&queue->tasks[i]);
    while (queue->waits) {
        struct kl_source_wait *entry = queue->waits;
        queue->waits = entry->next;
        free(entry);
    }
    queue->count = queue->next_order = 0;
}

void kl_download_close(kl_downloads *queue) {
    kl_download_reset_all(queue);
    free(queue->tasks);
}

void kl_download_catalog_changed(kl_downloads *queue, kl_download_task *task, size_t total) {
    if (!task) return;
    /* Re-resolve the pinned chapter on the next dispatch. */
    task->total = task->window ? 0 : total;
    task->window_covers_book = 0;
    if (task->window) task->first = task->done = 0;
    if (task->done > total) task->done = total;
    if (task->state == KL_DOWNLOAD_ACTIVE) kl_download_suspend(queue);
    if (task->state == KL_DOWNLOAD_COMPLETE) {
        task->state = KL_DOWNLOAD_PAUSED;
        (void)save_status(queue, task, task->window ? "paused" : "changed");
    }
}

void kl_download_reset_progress(kl_downloads *queue, kl_download_task *task, size_t done) {
    if (!task) return;
    if (task->state == KL_DOWNLOAD_ACTIVE) release_work(queue);
    task->state = KL_DOWNLOAD_PAUSED;
    task->done = task->window ? 0 : done;
    task->window_covers_book = 0;
    task->error[0] = '\0';
    (void)save_status(queue, task, "paused");
}

const char *kl_download_problem(const kl_download_task *task, char notice[KL_DOWNLOAD_NOTICE]) {
    if (!task) return NULL;
    if (task->retry_at && (task->state == KL_DOWNLOAD_QUEUED ||
        (task->state == KL_DOWNLOAD_FAILED && !strcmp(task->error, "RATE_LIMITED")))) {
        time_t now = time(NULL);
        char stamp[KL_RETRY_STAMP];
        if (waiting(task->retry_at, now) && kl_book_retry_stamp(now, task->retry_at, stamp)) {
            snprintf(notice, KL_DOWNLOAD_NOTICE, task->state == KL_DOWNLOAD_QUEUED ?
                     "%s 后继续" : "限流至 %s", stamp);
            return notice;
        }
    }
    if (task->state != KL_DOWNLOAD_FAILED) return NULL;
    const char *code = task->error;
    const char *rule = kl_book_rule_problem(code);
    if (rule) return rule;
    if (!strcmp(code, "NETWORK_FAILED")) return "连接失败";
    if (!strcmp(code, "RATE_LIMITED")) return "书源限流";
    if (!strcmp(code, "STORAGE_FULL") || !strcmp(code, "CHECKPOINT_FAILED")) return "无法写入缓存或进度";
    if (!strcmp(code, "TIMEOUT")) return "请求超时";
    if (!strcmp(code, "TOC_FAILED")) return "目录读取失败";
    if (!strcmp(code, "ANCHOR_MISSING")) return "起点已变，请重新选章";
    if (!strcmp(code, "SOURCE_HTTP_FAILED")) return "书源无法访问";
    return "下载失败";
}

int kl_download_poll(kl_downloads *queue, int may_start) {
    if (!queue) return 0;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return 0;
    if (!queue->active) {
        if (!may_start) return 0;
        kl_download_task *next = NULL;
        time_t wall = 0;
        for (size_t i = 0; i < queue->count; ++i) {
            kl_download_task *task = &queue->tasks[i];
            if (task->state != KL_DOWNLOAD_QUEUED || (next && task->order >= next->order)) continue;
            if (task->retry_at) {
                if (!wall) wall = time(NULL);
                if (waiting(task->retry_at, wall)) continue;
            }
            next = task;
        }
        if (!next) return 0;
        queue->active = (size_t)(next - queue->tasks) + 1;
        next->retry_at = 0;
        next->state = KL_DOWNLOAD_ACTIVE;
        snprintf(queue->book.reading_name, sizeof(queue->book.reading_name), "%s", next->title);
        snprintf(queue->book.reading_author, sizeof(queue->book.reading_author), "%s", next->author);
        snprintf(queue->book.source, sizeof(queue->book.source), "%s", next->source);
        snprintf(queue->book.book_url, sizeof(queue->book.book_url), "%s", next->url);
        snprintf(queue->book.toc_url, sizeof(queue->book.toc_url), "%s", next->toc);
        int failed = next->window ?
            kl_book_request_window(&queue->book, next->anchor, next->window, &queue->worker, queue->program, queue->state) :
            kl_book_request_toc(&queue->book, 0, 1, &queue->worker, queue->program, queue->state);
        if (failed)
            fail(queue, next, "TOC_FAILED");
        queue->deadline = now.tv_sec + DOWNLOAD_TIMEOUT;
        return 1;
    }

    kl_download_task *task = &queue->tasks[queue->active - 1];
    if (!queue->worker.pid) {
        /* A foreground read may have reported a limit between chapters.
           Finish any in-flight chapter before yielding to the next book. */
        if (task->retry_at && waiting(task->retry_at, time(NULL))) {
            kl_download_suspend(queue);
            return 1;
        }
        if (!may_start) return 0;
        if (!kl_book_request(&queue->book, task->first + task->done, KL_CONTENT_CACHE,
                             &queue->worker, queue->program, queue->state, 1)) {
            queue->deadline = now.tv_sec + DOWNLOAD_TIMEOUT;
            return 0;
        }
        fail(queue, task, "READ_FAILED");
        return 1;
    }

    int receipt = kl_worker_poll(&queue->worker);
    if (!receipt && now.tv_sec < queue->deadline) return 0;
    int catalog = !queue->book.count;
    int ok = receipt == 1 && (catalog ? !kl_book_take_toc(&queue->book, &queue->worker) : kl_book_cached(&queue->worker));
    char code[48] = "";
    if (!ok && receipt == 1)
        (void)kl_core_json_str(queue->worker.reply, queue->worker.length, "errorCode", code, sizeof(code));
    if (!strcmp(code, "RATE_LIMITED"))
        kl_download_defer_source(queue, task->source, kl_book_retry_at(&queue->worker, time(NULL)));
    kl_worker_close(&queue->worker);
    if (!ok) {
        fail(queue, task, code[0] ? code : !receipt ? "TIMEOUT" : catalog ? "TOC_FAILED" : "READ_FAILED");
        return 1;
    }

    char position[1024];
    size_t checked = task->done + 1;
    int invalid = kl_book_position_path(position, sizeof(position), queue->progress, task->id, task->binding);
    if (task->window) {
        /* Recheck the actual files on every resume, including after power
           loss. A previously downloaded chapter may since have been cleared. */
        if (catalog) {
            size_t first = *task->anchor ? kl_book_find_chapter(&queue->book, task->anchor) : 0;
            if (first >= queue->book.linear_count) {
                task->first = task->done = task->total = 0;
                fail(queue, task, "ANCHOR_MISSING");
                return 1;
            }
            if (!*task->anchor) {
                char *anchor = strdup(queue->book.chapters[first].url);
                if (!anchor) { fail(queue, task, "CHECKPOINT_FAILED"); return 1; }
                free(task->anchor);
                task->anchor = anchor;
            }
            task->first = first;
            task->total = queue->book.linear_count - first;
            if (task->total > task->window) task->total = task->window;
            checked = 0;
        }
        while (checked < task->total && queue->book.chapters[task->first + checked].offline_ready) ++checked;
        task->done = checked;
        task->window_covers_book = checked == queue->book.linear_count;
        if (save_status(queue, task, task->window_covers_book ? "full" : checked == task->total ? "complete" : "paused")) {
            fail(queue, task, "CHECKPOINT_FAILED");
            return 1;
        }
    } else if (catalog && !invalid) {
        checked = 0;
        if (!task->verify) (void)kl_book_download_load(&queue->book, position, &checked);
        task->total = queue->book.linear_count;
    }
    if (invalid || (!task->window && kl_book_download_save(&queue->book, position, checked))) {
        fail(queue, task, "CHECKPOINT_FAILED");
        return 1;
    }
    if (task->verify) {
        /* The new zero checkpoint supersedes the old completion. A later
           pause can now resume at the last successfully checked chapter. */
        task->verify = 0;
        if (save_status(queue, task, "paused")) {
            fail(queue, task, "CHECKPOINT_FAILED");
            return 1;
        }
    }
    task->done = checked;
    if (checked == task->total) {
        task->state = KL_DOWNLOAD_COMPLETE;
        release_work(queue);
    }
    printf("download_task=%s id=%s done=%zu total=%zu\n", task->state == KL_DOWNLOAD_COMPLETE ? "complete" : "progress",
           task->id, task->done, task->total);
    return 1;
}
