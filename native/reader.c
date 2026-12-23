#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "book.h"
#include "chapter_images.h"
#include "epub.h"
#include "fixed_pages.h"
#include "reader_chrome.h"
#include "protocol/json_util.h"
#include "text_projection.h"
#include "vendor/stb_image.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef KL_DEVICE
#include "annotations.h"
#include "dictionary.h"
#include "ui/text_keyboard.h"
#include "app_settings.h"
#include "cover.h"
#include "device/profile.h"
#include "display.h"
#include "eink/eink.h"
#include "input/input.h"
#include "library.h"
#include "reader_settings.h"
#include "reader/fontcatalog.h"
#include "reader_script.h"
#include "reader_controls.h"
#include "reader_find.h"
#include "reviews.h"
#include "runtime.h"
#include "ui/painter.h"
#include <fcntl.h>
#include <inttypes.h>
#include <linux/input.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

enum { CHAPTER_TIMEOUT_SECONDS = 30, DIRECTORY_REDRAW = 2, OPEN_DIRECTORY = 3, OPEN_FIXED_PAGE = 4 };
enum { EPUB_LINK_HISTORY = 8 };
static const char loading_text[] = "加载中";
typedef enum { READ_CHAPTER, CACHE_CHAPTER, DOWNLOAD_CHAPTER, REFRESH_TOC, REFRESH_CHAPTER } worker_job;

typedef struct {
    kl_core_reader reader;
    char *text;
    kl_text_projection *projection;
    kl_core_heading_style *txt_heading;
    kl_epub epub;
    kl_book_notes notes;
    char source_title[256];
    long review_flags;
    kl_core_layout_image title_image;
    int title_image_style;
} prepared_chapter;

#ifdef KL_DEVICE
typedef struct {
    kl_worker worker;
    prepared_chapter chapter;
    kl_core_reader_style style;
    const char *menu_font, *font;
    char title[256];
    int width, height;
    size_t index, revision;
    time_t deadline;
    pthread_t thread;
    atomic_int done;
    int threaded, ready, opening, retained, local_book, count_only;
} local_preload;

typedef struct {
    local_preload *pending;
    size_t *offsets;
    size_t measured, chapters, revision, download_checkpoint;
    uint64_t toc_hash, cache_key;
    int narrow, wide, landscape;
    int cached, waiting_for_cache;
    time_t retry_at;
    const char *notice;
} whole_pagination;

typedef struct {
    kl_worker worker;
    size_t checked, count, pending, previous_page;
    uint64_t deadline, redraw_after;
    int active, failed;
} cached_directory;

static void close_cached_directory(cached_directory *cache) {
    kl_worker_close(&cache->worker);
    *cache = (cached_directory){0};
}
#endif

typedef struct {
    const char *font;
    const char *menu_font;
    const char *style_path;
    unsigned ppi;
    int custom_style;
    const char *position;
    const char *program;
    const char *worker_state;
    const char *inbox;
    kl_book *book;
    kl_core_reader reader;
    char *content;
    kl_core_heading_style *txt_heading;
    kl_epub epub;
    kl_book_notes notes;
    char source_title[256];
    long review_flags;
    kl_worker worker;
    size_t current;
    size_t requested;
    kl_content_mode read_mode;
    int direction;
    const kl_toc_entry *requested_entry;
    int request_failed;
    int position_unsaved;
    int hold_position;
    int prefetch_attempted;
    worker_job job;
    size_t cache_index;
    int open_cached;
    size_t download_next;
    int download_running;
    const char *download_problem;
    const char *toc_notice;
    int only_new;
    time_t source_retry_at;
    size_t source_retry_target;
    char source_retry_notice[80];
    time_t deadline;
    kl_position resume;
    kl_relocation relocated;
#ifdef KL_DEVICE
    kl_find find;
    cached_directory cached;
    kl_find_hit search_jump;
    size_t highlight_start, highlight_end;
    char *link_fragment;
    struct { size_t chapter, anchor; kl_fixed_view fixed; } link_history[EPUB_LINK_HISTORY];
    size_t link_depth;
    int link_return;
    local_preload *local;
    whole_pagination whole;
    size_t layout_revision;
    int page_direction;
    const char *shelf_id;
    const char *shelf_title;
    const char *shelf_binding;
    kl_downloads *downloads;
    int cloud_book, reading_lease;
    int shelf_open_recorded;
    const char *wallpaper_cover;
    const char *review_pref;
    const char *script_pref;
    const char *dictionary;
    kl_worker shelf_open_worker;
    kl_worker opening_sync;
    uint64_t opening_deadline;
    kl_worker title_photo_worker;
    kl_core_layout_image title_photo;
    const char *title_photo_notice;
    uint64_t title_photo_deadline;
    kl_auto_sync *auto_sync;
    kl_settings_menu *settings;
    kl_core_eink *display;
    kl_core_input *input;
    unsigned preferred_rotation;
    int hide_review_marks;
    kl_review_marks review_marks;
    kl_comments comments;
    kl_annotations marks;
    size_t annotation_jump;
    char dictionary_title[96];
    kl_word word;
    kl_note_kind dictionary_kind;
    size_t note_index, note_page, note_pages;
    int panel_top;
    int animation_position_pending;
    time_t painted_minute;
    kl_core_device_status device_status;
    kl_core_status_task status_task;
    uint64_t next_status_check;
    int status_dirty, discard_status;
    time_t read_tick, read_next_save;
    kl_read_time_pending read_time;
    uint64_t checkpoint_position;
    unsigned checkpoint_marks;
    int checkpoint_confirmed;
    time_t checkpoint_failed;
#endif
} reading;

#ifdef KL_DEVICE
static void remember_link(reading *app, size_t chapter, size_t anchor, kl_fixed_view fixed);
static uint64_t animation_clock(void);
static int promote_local_preload(reading *app, size_t index);
static int finish_local_preload(reading *app);
static void close_local_preload(reading *app);
static void close_whole_pagination(whole_pagination *pages);
static void save_whole_pagination(reading *app);
static int poll_whole_pagination(reading *app, int width, int height);
static kl_page_progress whole_progress(const reading *app, size_t chapter, size_t first,
                                       size_t last, size_t local_pages);

static const char *prefer_shared_font(const char *shared, const char *fallback) {
    if (kl_core_font_catalog_preferred(shared, NULL) && kl_core_font_catalog_reading_font(NULL, shared, NULL)) return shared;
    return fallback;
}

static kl_download_task *reader_download(reading *app, int create) {
    if (!app->downloads || !app->shelf_id || !app->book || !strcmp(app->book->source, KL_LOCAL_SOURCE)) return NULL;
    kl_book *book = app->book;
    return kl_download_track(app->downloads, (kl_download_ref){app->shelf_id, app->shelf_binding,
                             app->shelf_title, book->source, book->book_url, book->toc_url, book->reading_author}, create);
}

static kl_offline_state reader_offline_state(const reading *app) {
    if (!app->shelf_id || !app->book) return KL_OFFLINE_NONE;
    if (!strcmp(app->book->source, KL_LOCAL_SOURCE))
        return app->cloud_book ? KL_OFFLINE_AVAILABLE : KL_OFFLINE_SAVED;
    kl_download_task *task = app->downloads ? kl_download_find(app->downloads, app->shelf_id, app->shelf_binding) : NULL;
    if (kl_download_saved(task)) return KL_OFFLINE_SAVED;
    if (task && (task->state == KL_DOWNLOAD_ACTIVE || task->state == KL_DOWNLOAD_QUEUED))
        return KL_OFFLINE_DOWNLOADING;
    return KL_OFFLINE_AVAILABLE;
}

static void prefer_shared_style_font(kl_core_reader_style *style) {
    static const char legacy[] = KL_CORE_APP_ROOT "/fonts/";
    if (strncmp(style->font, legacy, sizeof(legacy) - 1)) return;
    const char *name = style->font + sizeof(legacy) - 1;
    if (!*name || strchr(name, '/')) return;
    char shared[sizeof(style->font)];
    int size = snprintf(shared, sizeof(shared), "%s/%s", KL_CORE_SHARED_FONT_ROOT, name);
    if (size > 0 && (size_t)size < sizeof(shared) && prefer_shared_font(shared, NULL))
        memcpy(style->font, shared, (size_t)size + 1);
}
#endif

static void apply_menu_font(kl_core_reader *reader, const char *path, const char *fallback) {
    unsigned px = kl_core_reader_scale_pixels(32, reader->style.ppi);
    if (px < 12) px = 12;
    kl_core_font *font = path && *path ? kl_core_font_open(path, px) : NULL;
    if (!font && strcmp(reader->style.font, fallback)) font = kl_core_font_open(fallback, px);
    if (font) {
        kl_core_font_close(reader->chrome);
        reader->chrome = font;
    } else (void)kl_core_font_size(reader->chrome, px);
}

static void resolve_navigation(reading *app) {
    if (app->book->grouped_volumes) return;
    for (size_t i = 0; i < app->book->navigation_count; i++) {
        kl_toc_entry *entry = &app->book->navigation[i];
        if (entry->chapter != app->current) continue;
        entry->offset = 0;
        if (entry->fragment) {
            size_t original;
            entry->offset = kl_core_document_find_anchor(&app->epub.document, entry->fragment, &original)
                            ? SIZE_MAX : kl_text_to_display(&app->reader, original, KL_TEXT_START);
        }
    }
}

static size_t toc_selected(const reading *app, size_t chapter) {
    const kl_book *book = app->book;
    if (!book->navigation_count || chapter >= book->count) return chapter;
    size_t selected = SIZE_MAX, previous = SIZE_MAX;
    for (size_t i = 0; i < book->navigation_count; i++) {
        const kl_toc_entry *entry = &book->navigation[i];
        if (entry->chapter < chapter) {
            if (previous == SIZE_MAX || book->navigation[previous].chapter <= entry->chapter) previous = i;
        } else if (entry->chapter == chapter) {
            if (chapter != app->current) return i;
            if (entry->offset == SIZE_MAX || entry->offset > app->reader.anchor) continue;
            if (selected == SIZE_MAX || entry->offset > book->navigation[selected].offset ||
                (entry->offset == book->navigation[selected].offset && entry->chapter_number &&
                 !book->navigation[selected].chapter_number)) selected = i;
        }
    }
    return selected != SIZE_MAX ? selected : previous;
}

#ifdef KL_DEVICE
static int reading_match(const reading *app) {
    const kl_find *f = &app->find;
    return app->highlight_end && f->scan.current && f->scan.origin_saved && app->link_depth &&
           !app->search_jump.end && !app->request_failed && !app->position_unsaved &&
           app->book && f->scan.toc_hash == app->book->toc_hash && f->selected.chapter == app->current &&
           f->selected.hash == app->reader.document_hash;
}
#endif

static kl_reader_chrome reading_chrome(const reading *app, int from_shelf, int menu) {
    int chapter_open = app->book && app->current < app->book->count;
    kl_reader_chrome chrome = {
        .chapter = chapter_open ? kl_chapter_label(&app->book->chapters[app->current]) : NULL,
        .chapter_number = chapter_open && app->current < app->book->linear_count ? app->current + 1 : 0,
        .chapter_count = chapter_open ? app->book->linear_count : 0,
        .directory = app->book && app->book->count > 0,
        .supplemental = chapter_open && app->current >= app->book->linear_count,
        .from_shelf = from_shelf,
        .menu = menu,
        .position_unsaved = app->position_unsaved && !app->request_failed,
    };
    if (chapter_open && app->book->navigation_count && !app->book->grouped_volumes) {
        size_t row = toc_selected(app, app->current);
        const kl_toc_entry *entry = row < app->book->navigation_count ? &app->book->navigation[row] : NULL;
        if (chrome.supplemental && (!entry || entry->chapter != app->current)) {
            chrome.chapter = "附页";
            entry = NULL;
        }
        if (entry) chrome.chapter = kl_toc_label(entry);
        chrome.chapter_number = entry ? entry->chapter_number : 0;
        chrome.chapter_count = app->book->navigation_chapter_count;
    }
    if (chapter_open && app->source_title[0]) chrome.chapter = app->source_title;
#ifdef KL_DEVICE
    chrome.link_back = app->link_depth > 0;
    if (reading_match(app)) {
        chrome.match_index = app->find.scan.current;
        chrome.match_count = app->find.count;
        chrome.match_pending = app->find.scan.scanned < app->book->linear_count && !app->find.notice;
    }
    chrome.offline = reader_offline_state(app);
#endif
    return chrome;
}

static int is_cache_job(const reading *app) {
    return app->job == CACHE_CHAPTER || app->job == DOWNLOAD_CHAPTER;
}

static const char *remember_source_retry(reading *app) {
    time_t today = time(NULL);
    time_t retry = kl_book_retry_at(&app->worker, today);
    if (!retry) return NULL;
    app->source_retry_at = retry;
    /* A failed refresh can still have a readable cached copy. */
    app->source_retry_target = is_cache_job(app) ? app->cache_index :
                               app->job == READ_CHAPTER ? app->requested : SIZE_MAX;
#ifdef KL_DEVICE
    if (app->book) kl_download_defer_source(app->downloads, app->book->source, retry);
#endif
    char stamp[KL_RETRY_STAMP];
    if (kl_book_retry_stamp(today, retry, stamp))
        snprintf(app->source_retry_notice, sizeof(app->source_retry_notice), "限流 %s 后重试", stamp);
    else
        snprintf(app->source_retry_notice, sizeof(app->source_retry_notice), "书源限流，请稍后重试");
    printf("source_retry_after=%ld notice=%s\n", (long)(retry - today), app->source_retry_notice);
    return app->source_retry_notice;
}

#ifdef KL_DEVICE
static int source_retry_waiting(const reading *app) {
    time_t now = time(NULL);
    return now != (time_t)-1 && now < app->source_retry_at;
}

static int failed_read_waiting(const reading *app, size_t index) {
    return app->request_failed && index == app->requested &&
           index == app->source_retry_target && source_retry_waiting(app);
}
#endif

static void cancel_request(reading *app) {
#ifdef KL_DEVICE
    if (app->local) app->local->opening = 0;
#endif
    if (app->worker.pid && is_cache_job(app))
        printf("%s=cancelled chapter=%zu\n", app->job == CACHE_CHAPTER ? "prefetch" : "download",
               app->cache_index + 1);
    if (app->worker.pid && app->job == REFRESH_TOC) {
        app->toc_notice = "已取消更新";
        puts("toc_refresh=cancelled");
    }
    if (app->worker.pid && app->job == REFRESH_CHAPTER) {
        app->toc_notice = "已取消刷新本章";
        puts("chapter_refresh=cancelled");
    }
    kl_worker_close(&app->worker);
    app->job = READ_CHAPTER;
    app->open_cached = 0;
}

static int orient_flow_chapter(reading *app, size_t index) {
    if (!app->book->fixed_epub || index >= app->book->count) return 0;
    unsigned orientation = app->book->chapters[index].orientation;
#ifdef KL_DEVICE
    kl_core_eink *display = app->display;
    if (!display) return 0;
    unsigned rotation = app->preferred_rotation;
    if (orientation && rotation % 2 != orientation - 1) rotation = orientation - 1;
    unsigned prior = display->landscape;
    if (rotation != prior) {
        if (kl_core_eink_buffered(display) || kl_core_eink_landscape(display, rotation) < 0) return -1;
    }
    int width = (int)display->xres, height = (int)display->yres;
    if ((width != app->reader.width || height != app->reader.height) &&
        kl_core_reader_resize(&app->reader, width, height)) {
        if (prior != display->landscape) (void)kl_core_eink_landscape(display, prior);
        return -1;
    }
    if (prior != rotation) {
        app->input->landscape = rotation;
        kl_core_input_discard(app->input);
        printf("epub flow viewport=%dx%d chapter=%zu\n", width, height, index + 1);
    }
#else
    int width = app->reader.width, height = app->reader.height;
    if ((orientation == 2 && width < height) || (orientation == 1 && width > height))
        return kl_core_reader_resize(&app->reader, height, width);
#endif
    return 0;
}

#ifdef KL_DEVICE
static void clear_link_request(reading *app) {
    free(app->link_fragment);
    app->link_fragment = NULL;
    app->link_return = 0;
    app->search_jump.end = 0;
}

/* A deliberate move within the visible chapter abandons the old jump. Keep
   the source's retry deadline independent of the transient footer message. */
static void stay_in_chapter(reading *app) {
    if (app->request_failed && app->book && app->current < app->book->count && app->requested == app->current + 1 &&
        strcmp(app->book->source, KL_LOCAL_SOURCE)) app->prefetch_attempted = 1;
    app->requested = app->current;
    app->direction = 0;
    app->requested_entry = NULL;
    app->annotation_jump = 0;
    clear_link_request(app);
    app->request_failed = 0;
    app->reader.status_message = NULL;
}
#endif

static int request_chapter_as(reading *app, size_t index, int direction, kl_content_mode mode) {
    struct timespec now;
#ifdef KL_DEVICE
    if (index != app->requested) app->annotation_jump = 0;
    if (!direction) app->page_direction = 0;
#endif
    app->requested = index;
    app->read_mode = mode;
    app->direction = direction;
    app->request_failed = 0;
    app->reader.status_message = index == SIZE_MAX ? "正在读取目录" : "正在加载章节";
    if (mode == KL_CONTENT_READ && app->worker.pid && is_cache_job(app) && index == app->cache_index) {
        if (!app->open_cached && app->job == CACHE_CHAPTER) printf("prefetch=promoted chapter=%zu\n", index + 1);
        app->open_cached = 1;
        return 0;
    }
    cancel_request(app);
#ifdef KL_DEVICE
    if (mode == KL_CONTENT_READ && index == app->source_retry_target && source_retry_waiting(app)) {
        app->request_failed = 1;
        app->reader.status_message = app->source_retry_notice;
        return -1;
    }
#endif
    if (kl_book_is_fixed(app->book, index)) return 0;
    if (orient_flow_chapter(app, index)) {
        app->request_failed = 1;
        app->reader.status_message = "屏幕方向切换失败，点此重试";
        return -1;
    }
#ifdef KL_DEVICE
    if (promote_local_preload(app, index)) return 0;
    kl_download_yield_chapter(app->downloads, app->shelf_id, app->shelf_binding,
                              index < app->book->count ? app->book->chapters[index].url : NULL);
#endif
    if (clock_gettime(CLOCK_MONOTONIC, &now) ||
        (index == SIZE_MAX ? kl_book_request_toc(app->book, 0, 0, &app->worker, app->program, app->worker_state) :
                            kl_book_request(app->book, index, mode, &app->worker, app->program,
                                            app->worker_state, 0))) {
        app->request_failed = 1;
        app->reader.status_message = "无法启动书源读取，点此重试";
        return -1;
    }
    app->deadline = now.tv_sec + CHAPTER_TIMEOUT_SECONDS;
    return 0;
}

static int request_chapter(reading *app, size_t index, int direction) {
    return request_chapter_as(app, index, direction, KL_CONTENT_READ);
}

static int begin_chapter(reading *app, size_t index, int direction) {
    app->requested_entry = NULL;
#ifdef KL_DEVICE
    app->annotation_jump = 0;
    clear_link_request(app);
#endif
    return request_chapter(app, index, direction);
}

static void record_download(reading *app, int cached, const char *code) {
    if (cached) {
        size_t next = app->cache_index + 1;
        if (!kl_book_download_save(app->book, app->position, next)) {
            app->download_next = next;
            app->download_running = next < app->book->linear_count;
            printf("download=%s done=%zu total=%zu\n", app->download_running ? "progress" : "complete",
                   next, app->book->linear_count);
            return;
        }
    }
    app->download_running = 0;
    app->toc_notice = NULL;
    const char *rule_problem = kl_book_rule_problem(code);
    app->download_problem = cached ? "下载进度无法保存" : rule_problem ? rule_problem :
                            !strcmp(code, "NETWORK_FAILED") ? "连接失败，下载已暂停" :
                            !strcmp(code, "RATE_LIMITED") ? "书源限流，下载已暂停" :
                            !strcmp(code, "STORAGE_FULL") ? "空间不足，下载已暂停" : "下载失败，请重试";
    printf("download=failed chapter=%zu code=%s\n", app->cache_index + 1,
           cached ? "CHECKPOINT_FAILED" : code[0] ? code : "READ_FAILED");
}

static void record_cache_gap(reading *app, size_t index) {
#ifdef KL_DEVICE
    if (app->downloads) {
        kl_download_task *task = reader_download(app, 0);
        size_t checked;
        if (task && kl_download_partial(task)) {
            int included = task->updates
                ? index < app->book->count && app->book->chapters[index].new_chapter && task->state == KL_DOWNLOAD_COMPLETE
                : index >= task->first && index - task->first < task->done;
            if (included) {
                kl_download_reset_progress(app->downloads, task, 0);
                app->download_problem = "发现缺失章节，可继续补齐";
            } else if (task->covers_book) {
                kl_download_confirm_coverage(app->downloads, task, 0);
                app->download_problem = "发现缺失章节，可下载整本";
            }
            return;
        }
        if (!task || kl_book_download_load(app->book, app->position, &checked) || index >= checked) return;
        kl_download_reset_progress(app->downloads, task, index);
        app->download_problem = kl_book_download_save(app->book, app->position, index)
            ? "发现缺失章节，进度无法保存" : "发现缺失章节，可继续下载";
        return;
    }
#endif
    if (app->download_next == SIZE_MAX || index >= app->download_next) return;
    app->download_next = index;
    app->download_running = 0;
    app->toc_notice = NULL;
    int failed = kl_book_download_save(app->book, app->position, index);
    app->download_problem = failed ? "发现缺失章节，进度无法保存" : "发现缺失章节，可继续下载";
    printf("download=cache_gap chapter=%zu saved=%d\n", index + 1, !failed);
}

static int choose_chapter(reading *app) {
    app->requested = SIZE_MAX;
    app->request_failed = 0;
    app->reader.status_message = "原章节缺失，请从目录选章";
    return OPEN_DIRECTORY;
}

static void reconcile_download(reading *app, const kl_book *next) {
#ifdef KL_DEVICE
    if (app->downloads) {
        kl_download_task *task = reader_download(app, 0);
        if (task && next->toc_hash != app->book->toc_hash) {
            if (kl_download_partial(task)) {
                kl_download_catalog_changed(app->downloads, task, next->linear_count);
                return;
            }
            size_t prior = 0, checked = 0;
            (void)kl_book_download_load(app->book, app->position, &prior);
            while (checked < prior && checked < next->count &&
                   !strcmp(app->book->chapters[checked].url, next->chapters[checked].url)) checked++;
            kl_download_catalog_changed(app->downloads, task, next->count);
            if (!kl_book_download_save(next, app->position, checked)) task->done = checked;
        }
        return;
    }
#endif
    if (app->download_next == SIZE_MAX || next->toc_hash == app->book->toc_hash) return;
    /* Insertions and reorders can invalidate the checked prefix, including its first chapter. */
    size_t checked = 0;
    while (checked < app->download_next && checked < next->linear_count &&
           !strcmp(app->book->chapters[checked].url, next->chapters[checked].url)) checked++;
    app->download_next = checked;
    if (kl_book_download_save(next, app->position, checked)) {
        app->download_running = 0;
        app->toc_notice = NULL;
        app->download_problem = "下载进度无法保存";
        return;
    }
    app->download_running = app->download_running && checked < next->linear_count;
}

static int finish_refresh(reading *app, int status, const char *code, const char *retry_notice) {
    kl_book *book = app->book;
    kl_book next = {0};
    memcpy(next.source, book->source, sizeof(next.source));
    memcpy(next.reading_name, book->reading_name, sizeof(next.reading_name));
    memcpy(next.reading_author, book->reading_author, sizeof(next.reading_author));
    memcpy(next.book_url, book->book_url, sizeof(next.book_url));
    memcpy(next.toc_url, book->toc_url, sizeof(next.toc_url));
    if (status != 1 || kl_book_take_toc(&next, &app->worker)) {
        kl_worker_close(&app->worker);
        app->job = READ_CHAPTER;
        const char *rule_problem = kl_book_rule_problem(code);
        app->toc_notice = rule_problem ? rule_problem : retry_notice ? retry_notice :
                          !strcmp(code, "RATE_LIMITED") ? "书源限流，已保留目录" : "更新失败，已保留目录";
        printf("toc_refresh=failed code=%s\n", code[0] ? code : status ? "READ_FAILED" : "TIMEOUT");
        return DIRECTORY_REDRAW;
    }
    kl_worker_close(&app->worker);
    app->job = READ_CHAPTER;
    size_t old_current = app->current;
    size_t old_index = old_current == SIZE_MAX && !app->content ? app->requested : old_current;
    const char *url = old_index < book->count ? book->chapters[old_index].url : app->resume.chapter;
    size_t index = kl_book_find_chapter(&next, url);
    app->toc_notice = next.toc_hash == book->toc_hash ? "目录未变化" : "目录已更新";
    reconcile_download(app, &next);
#ifdef KL_DEVICE
    // Directory refresh can renumber chapter indices used by jump history.
    close_cached_directory(&app->cached);
    if (next.toc_hash != book->toc_hash) {
        app->link_depth = 0;
        app->marks.results_dirty = 1;
    }
#endif
    kl_book_close(book);
    *book = next;
    if (!book->new_count) app->only_new = 0;
    app->prefetch_attempted = 0;
    printf("toc_refresh=ready chapters=%zu current=%zu\n", book->count, index == SIZE_MAX ? 0 : index + 1);
    if (index == SIZE_MAX) {
        if (old_current != SIZE_MAX) (void)kl_book_position(book, app->position, &app->resume);
        app->current = SIZE_MAX;
        app->toc_notice = NULL;
        return choose_chapter(app);
    }
    if (!app->content) {
        begin_chapter(app, index, 0);
    } else {
        app->current = app->requested = index;
        app->request_failed = 0;
        app->reader.status_message = NULL;
        resolve_navigation(app);
    }
    (void)kl_toc_focus(book, toc_selected(app, index));
    return 1;
}

static void record_position_save(reading *app, int result) {
    int unsaved = result != 0;
    if (unsaved != app->position_unsaved) puts(unsaved ? "bookmark=unsaved" : "bookmark=saved");
    app->position_unsaved = unsaved;
}

static int mark_book_finished(reading *app) {
    const kl_book *book = app->book;
    const kl_core_reader *reader = &app->reader;
    if (!book || !app->content || app->request_failed || (app->hold_position && !reader->anchor) ||
        app->current >= book->count ||
        app->current + 1 != book->linear_count || !reader->layout.page_count ||
        reader->page + 1 != reader->layout.page_count) return 0;
    const char *last = book->chapters[app->current].url;
    if (!strcmp(app->resume.finished_chapter, last)) return app->position_unsaved;
    snprintf(app->resume.finished_chapter, sizeof(app->resume.finished_chapter), "%s", last);
    return 1;
}

static void record_book_finished(reading *app) {
    if (!mark_book_finished(app)) return;
    record_position_save(app, kl_book_save(app->book, app->current, &app->reader, app->position,
                                          app->resume.finished_chapter, &app->relocated));
}

static void release_chapter(reading *app) {
    kl_text_projection *projection = app->reader.projection;
    stbi_image_free(app->reader.opening_image.pixels);
    kl_core_reader_close(&app->reader);
    kl_text_projection_free(projection);
    free(app->txt_heading);
    app->txt_heading = NULL;
    kl_book_notes_close(&app->notes);
    if (!app->epub.document.text) free(app->content);
    kl_epub_close(&app->epub);
    app->content = NULL;
    app->source_title[0] = '\0';
}

static int seek_original(kl_core_reader *reader, size_t original) {
    size_t offset = kl_reader_restore_original_anchor(reader, original);
    if (offset == SIZE_MAX) return -1;
    reader->page = kl_core_layout_page_at(&reader->layout, offset);
    reader->anchor = offset;
    return 0;
}

static int seek_epub_fragment(kl_core_reader *reader, const kl_core_document *document, const char *fragment) {
    size_t offset = 0;
    if (fragment && *fragment && kl_core_document_find_anchor(document, fragment, &offset)) return -1;
    return seek_original(reader, offset);
}

static void go_to_epub_anchor(kl_core_reader *reader, const kl_core_document *document, const char *fragment) {
    if (seek_epub_fragment(reader, document, fragment)) (void)seek_original(reader, 0);
}

static void release_prepared(prepared_chapter *chapter) {
    kl_core_reader_close(&chapter->reader);
    stbi_image_free(chapter->title_image.pixels);
    kl_text_projection_free(chapter->projection);
    free(chapter->txt_heading);
    kl_book_notes_close(&chapter->notes);
    free(chapter->text);
    kl_epub_close(&chapter->epub);
}

static size_t txt_heading_end(const char *text, size_t length, const char *title) {
    if (!title || !strncmp(title, "正文 ", strlen("正文 "))) return 0;
    const char *newline = memchr(text, '\n', length);
    size_t line_end = newline ? (size_t)(newline - text) : length;
    size_t first = line_end, last = 0;
    for (size_t at = 0; at < line_end;) {
        size_t start = at;
        uint32_t cp;
        if (kl_core_utf8_next(text, line_end, &at, &cp)) return 0;
        if (kl_core_text_horizontal_space(cp)) continue;
        if (first == line_end) first = start;
        last = at;
    }
    return last > first && last - first == strlen(title) && !memcmp(text + first, title, last - first)
           ? last : 0;
}

static int prepare_text_reader(kl_core_reader *reader, const char *text, size_t length,
                               const kl_core_reader_style *style, int width, int height, const char *menu_font,
                               int local_book, const prepared_chapter *chapter, const char *opening_title) {
    if (kl_core_reader_prepare(reader, text, length, style, width, height)) return -1;
    if (chapter->epub.image_count &&
        kl_core_reader_set_images(reader, chapter->epub.images, chapter->epub.image_count)) return -1;
    reader->normalize_txt_indent = local_book;
    reader->opening_image = chapter->title_image;
    reader->opening_image_style = chapter->title_image_style;
    const kl_core_heading_style *heading = chapter->txt_heading;
    if (!heading && opening_title)
        snprintf(reader->opening_title, sizeof(reader->opening_title), "%s", opening_title);
    if (!heading && !reader->opening_title[0]) return 0;
    kl_core_reader_prefer_heading_font(reader, menu_font);
    return kl_core_reader_set_headings(reader, heading, heading ? 1 : 0);
}

static int prepare_chapter(prepared_chapter *chapter, const kl_worker *worker,
                           const kl_core_reader_style *style, int width, int height,
                           const char *menu_font, const char *font, const char *title, int local_book) {
    size_t length;
    char *text = kl_book_take_content(worker, &length);
    if (!text) return -1;
    chapter->text = text;
    if (!local_book) (void)kl_core_json_int(worker->reply, worker->length, "result.reviewFlags", &chapter->review_flags);
    kl_epub *epub = &chapter->epub;
    kl_book_notes *notes = &chapter->notes;
    kl_core_reader *next = &chapter->reader;
    char format[16];
    if (!kl_core_json_str(worker->reply, worker->length, "result.format", format, sizeof(format)) &&
        !strcmp(format, "epub")) {
        if (kl_epub_load(epub, worker, text, length, title)) return -1;
        free(text);
        chapter->text = NULL;
        kl_book_take_epub_notes(worker, &epub->document, notes);
    } else kl_book_take_footnotes(worker, text, length, notes);
    if (epub->document.text) {
        const char *display = epub->document.text;
        size_t display_length = epub->document.length;
        chapter->projection = kl_text_projection_load(worker, display, display_length, &display, &display_length);
        if (chapter->projection) {
            kl_core_reader view = {.text = display, .length = display_length, .projection = chapter->projection};
            if (kl_epub_project(epub, notes, &view)) {
                kl_text_projection_free(chapter->projection);
                chapter->projection = NULL;
            }
        }
        if (kl_epub_open(epub, notes, next, style, width, height, menu_font)) {
            kl_core_reader_close(next);
            if (!notes->reference_count) return -1;
            kl_book_notes_close(notes);
            if (kl_epub_open(epub, notes, next, style, width, height, menu_font)) return -1;
        }
    } else {
        char page_title[256], display_title[256];
        if (!local_book) chapter->title_image = kl_chapter_title_image(worker, &chapter->title_image_style);
        int has_page_title = !local_book &&
            !kl_core_json_str(worker->reply, worker->length, "result.chapterPageTitle", page_title, sizeof(page_title)) &&
            page_title[0];
        const char *original_title = has_page_title ? page_title : title;
        int has_display_title = !kl_core_json_str(worker->reply, worker->length, "result.chapterDisplayTitle",
                                               display_title, sizeof(display_title));
        const char *visible_title = has_display_title ? display_title : original_title;
        if (has_page_title && visible_title)
            snprintf(chapter->source_title, sizeof(chapter->source_title), "%s", visible_title);
        size_t title_end = txt_heading_end(text, length, original_title);
        const char *display = text;
        size_t display_length = length;
        chapter->projection = kl_text_projection_load(worker, text, length, &display, &display_length);
        if (chapter->projection) {
            kl_core_reader view = {.text = display, .length = display_length, .projection = chapter->projection};
            if (kl_book_notes_project(notes, &view)) {
                kl_text_projection_free(chapter->projection);
                chapter->projection = NULL;
                display = text;
                display_length = length;
            } else if (title_end) {
                title_end = kl_text_to_display(&view, title_end, KL_TEXT_END);
                if (title_end == SIZE_MAX) title_end = 0;
            }
        }
        if (title_end) {
            chapter->txt_heading = malloc(sizeof(*chapter->txt_heading));
            if (!chapter->txt_heading) return -1;
            *chapter->txt_heading = kl_core_chapter_opening_style;
            chapter->txt_heading->end = title_end;
        }
        if (!local_book) {
            kl_core_reader view = {.text = display, .length = display_length, .projection = chapter->projection};
            kl_chapter_illustrations(epub, worker, &view);
            kl_text_projection_illustrations(&chapter->projection, worker, text, length);
        }
        const char *opening_title = local_book || title_end ? NULL : visible_title;
        if (prepare_text_reader(next, display, display_length, style, width, height, menu_font,
                                local_book, chapter, opening_title)) return -1;
        if (notes->reference_count &&
            (kl_core_reader_set_markers(next, notes->markers, notes->marker_count) ||
             kl_core_reader_initial_layout(next))) {
            kl_core_reader_close(next);
            kl_book_notes_close(notes);
            if (prepare_text_reader(next, display, display_length, style, width, height, menu_font,
                                    local_book, chapter, opening_title)) return -1;
        }
        if (!notes->reference_count && kl_core_reader_initial_layout(next)) return -1;
        kl_text_projection_bind(next, chapter->projection);
    }
    if (next->opening_image.pixels)
        (void)kl_core_json_str(worker->reply, worker->length, "result.chapterTitleImageAction",
                          next->opening_image_action, sizeof(next->opening_image_action));
    apply_menu_font(next, menu_font, font);
    return 0;
}

/* Preserve the previous chapter until its successor can be rendered. */
static int adopt_chapter(reading *app, prepared_chapter *chapter, prepared_chapter *previous) {
    kl_core_reader next = chapter->reader;
    next.page = next.anchor = 0;
    kl_epub *epub = &chapter->epub;
    int start_over = 0;
    int missing_link = 0;
    kl_relocation relocated = {0};
#ifdef KL_DEVICE
    if (app->find.scan.current && !app->search_jump.end && !app->find.active) kl_find_clear_scan(&app->find);
    app->highlight_end = 0;
    if (app->link_return && app->link_depth) {
        start_over = seek_original(&next, app->link_history[--app->link_depth].anchor) != 0;
        printf("epub link=returned chapter=%zu offset=%zu\n", app->requested + 1, next.anchor);
    } else if (app->link_fragment) {
        missing_link = !epub->document.text || seek_epub_fragment(&next, &epub->document, app->link_fragment);
        printf("epub link=%s chapter=%zu offset=%zu\n", missing_link ? "chapter_start" : "opened",
               app->requested + 1, next.anchor);
    } else if (app->search_jump.end && app->requested == app->search_jump.chapter) {
        const kl_find_hit *hit = &app->search_jump;
        if (hit->hash == next.document_hash && hit->end <= next.length) {
            next.anchor = app->highlight_start = hit->start;
            app->highlight_end = hit->end;
            next.page = kl_core_layout_page_at(&next.layout, next.anchor);
        } else missing_link = 2;
    } else if (app->annotation_jump) {
        size_t anchor;
        if (app->current < app->book->count && app->content) {
            size_t origin = kl_reader_original_anchor(&app->reader);
            if (origin != SIZE_MAX) remember_link(app, app->current, origin, (kl_fixed_view){0});
        }
        size_t item = app->annotation_jump - 1;
        app->annotation_jump = 0;
        if (item < app->marks.count && !kl_annotation_resolve(&app->marks.entries[item], &next, &anchor)) {
            next.anchor = anchor;
            next.page = kl_core_layout_page_at(&next.layout, anchor);
        } else start_over = 1;
    } else
#endif
    if (epub->document.text && app->requested_entry) {
        go_to_epub_anchor(&next, &epub->document, app->requested_entry->fragment);
    } else if (app->job == REFRESH_CHAPTER && app->hold_position) {
        /* A retry must search for the saved passage, not the temporary page zero. */
        kl_position saved;
        start_over = kl_book_read_position(app->position, app->book->source, app->book->toc_url, &saved) ||
                     strcmp(saved.chapter, app->book->chapters[app->requested].url) ||
                     kl_book_restore(&saved, &next, &relocated);
    } else if (app->job == REFRESH_CHAPTER) {
        relocated = app->relocated;
        start_over = kl_book_relocate(&app->reader, &next, &relocated) != 0;
    } else if (app->current == SIZE_MAX && !strcmp(app->resume.chapter, app->book->chapters[app->requested].url)) {
        start_over = kl_book_restore(&app->resume, &next, &relocated) != 0;
    } else if (app->direction < 0) {
        next.page = next.layout.page_count - 1;
        next.anchor = next.layout.pages[next.page].start;
    }
    /* Opening a fallback page is not a reading action. Leave the last good
       position on disk for another device, a refresh, or a later reopen. */
    app->hold_position = start_over || missing_link;
    app->relocated = app->hold_position ? (kl_relocation){0} : relocated;
    if (!app->hold_position)
        record_position_save(app, kl_book_save(app->book, app->requested, &next, app->position,
                                              app->resume.finished_chapter, &app->relocated));
    if (previous) {
        *previous = (prepared_chapter){
            .reader = app->reader, .txt_heading = app->txt_heading, .epub = app->epub, .notes = app->notes,
            .review_flags = app->review_flags,
            .text = app->epub.document.text ? NULL : app->content,
            .projection = app->reader.projection,
            .title_image = app->reader.opening_image,
        };
    } else release_chapter(app);
    app->reader = next;
    app->review_flags = chapter->review_flags;
    app->txt_heading = chapter->txt_heading;
    app->epub = *epub;
    app->content = epub->document.text ? epub->document.text : chapter->text;
    app->notes = chapter->notes;
    memcpy(app->source_title, chapter->source_title, sizeof(app->source_title));
    app->current = app->requested;
    if (app->book->chapters[app->current].new_chapter) {
        app->book->chapters[app->current].new_chapter = 0;
        app->book->new_count--;
        if (!app->book->new_count) app->only_new = 0;
    }
#ifdef KL_DEVICE
    clear_link_request(app);
    if (app->job == REFRESH_CHAPTER) app->layout_revision++;
    kl_annotations_capture_anchors(&app->marks, &app->reader, app->book->chapters[app->current].url);
#endif
    resolve_navigation(app);
    app->requested_entry = NULL;
    app->prefetch_attempted = app->read_mode == KL_CONTENT_OFFLINE_OPEN;
    app->reader.status_message = missing_link == 2 ? "正文已更新，请重新查找" :
                                 missing_link ? "链接锚点缺失，已打开章首" :
                                 start_over ? "未找到原文，已保留上次进度" : NULL;
    printf("chapter=%zu page=%zu offset=%zu px=%u ppi=%u body_px=%u\n",
           app->current + 1, app->reader.page + 1, app->reader.anchor, app->reader.px,
           kl_core_reader_style_ppi(&app->reader.style), kl_core_reader_text_pixels(&app->reader));
    if (next.projection) printf("chapter_projection=applied original_offset=%zu\n", kl_reader_original_anchor(&next));
    if (epub->document.text)
        printf("epub headings=%zu images=%zu\n", epub->heading_count, epub->image_count);
    else if (next.image_count)
        printf("chapter images=%zu planes=%zu\n", next.image_count, app->epub.image_plane_count);
    if (app->notes.reference_count)
        printf("chapter footnotes=%zu page_lines=%zu\n", app->notes.reference_count,
               kl_core_footnotes_page_lines(&next.layout, next.page));
    *chapter = (prepared_chapter){0};
    return start_over;
}

static int finish_request(reading *app) {
    if (!app->worker.pid) {
        if (!app->request_failed && kl_book_is_fixed(app->book, app->requested)) return OPEN_FIXED_PAGE;
#ifdef KL_DEVICE
        return finish_local_preload(app);
#else
        return 0;
#endif
    }
    struct timespec now;
    int status = kl_worker_poll(&app->worker);
    if (!status && !clock_gettime(CLOCK_MONOTONIC, &now) && now.tv_sec < app->deadline) return 0;
    size_t index = app->requested;
    char code[64] = "";
    if (status == 1 && kl_core_json_str(app->worker.reply, app->worker.length, "errorCode", code, sizeof(code)))
        code[0] = '\0';
    const char *retry_notice = !strcmp(code, "RATE_LIMITED") ? remember_source_retry(app) : NULL;
    if (app->job == REFRESH_TOC) return finish_refresh(app, status, code, retry_notice);
    int refresh = app->job == REFRESH_CHAPTER;
    if (status == 1 && !strcmp(code, "CHAPTER_ENCODING_REQUIRED")) {
        int cache = is_cache_job(app);
        size_t chapter = cache ? app->cache_index : index;
        kl_worker_close(&app->worker);
        // The first request already saved the complete chapter, even during a refresh.
        if (!clock_gettime(CLOCK_MONOTONIC, &now) &&
            !kl_book_request(app->book, chapter, cache ? KL_CONTENT_CACHE : app->read_mode,
                             &app->worker, app->program, app->worker_state, 1)) {
            app->deadline = now.tv_sec + CHAPTER_TIMEOUT_SECONDS;
            return 0;
        }
        status = -1;
    }
    if (is_cache_job(app)) {
        worker_job job = app->job;
        int open = app->open_cached;
        int cached = status == 1 && kl_book_cached(&app->worker);
#ifdef KL_DEVICE
        if (cached && app->whole.waiting_for_cache && app->whole.measured == app->cache_index)
            app->whole.waiting_for_cache = 0;
#endif
        if (job == DOWNLOAD_CHAPTER) record_download(app, cached, code);
        else printf("prefetch=%s chapter=%zu\n", cached ? "ready" : "failed", app->cache_index + 1);
        kl_worker_close(&app->worker);
        app->job = READ_CHAPTER;
        app->open_cached = 0;
        if (!open) return job == DOWNLOAD_CHAPTER ? DIRECTORY_REDRAW : 0;
        if (cached) {
            request_chapter(app, index, app->direction);
            return 1;
        }
        status = -1;
    }
    if (status == 1 && index == SIZE_MAX && !kl_book_take_toc(app->book, &app->worker)) {
        kl_worker_close(&app->worker);
        index = kl_book_position(app->book, app->position, &app->resume);
        if (app->book->fixed_layout && index == SIZE_MAX && app->resume.chapter[0]) index = 0;
        if (kl_book_is_fixed(app->book, index)) {
            app->requested = index;
            return OPEN_FIXED_PAGE;
        }
#ifdef KL_DEVICE
        if (!app->downloads)
#endif
        if (!kl_book_download_load(app->book, app->position, &app->download_next))
            printf("download=restored done=%zu total=%zu\n", app->download_next, app->book->linear_count);
        if (index == SIZE_MAX) return choose_chapter(app);
        begin_chapter(app, index, 0);
        return 1;
    }
    int cache_lost = 0;
    if (index != SIZE_MAX && status == 1 && app->read_mode == KL_CONTENT_OFFLINE_OPEN)
        (void)kl_core_json_bool(app->worker.reply, app->worker.length, "result.missing", &cache_lost);
    if (index != SIZE_MAX && status == 1 && !cache_lost) {
        prepared_chapter chapter = {0};
        kl_core_reader_style style = app->reader.style;
        if (!app->content && !app->custom_style) {
            kl_core_reader_style_default(&style, app->font, app->resume.px);
            style.ppi = app->ppi;
        }
        int local_book = !strcmp(app->book->source, KL_LOCAL_SOURCE);
        int ready = !prepare_chapter(&chapter, &app->worker, &style, app->reader.width, app->reader.height,
                                     app->menu_font, app->font, app->book->chapters[index].name, local_book);
        kl_worker_close(&app->worker);
        if (ready) {
            int adopted = adopt_chapter(app, &chapter, NULL);
            if (!refresh) return 1;
            app->job = READ_CHAPTER;
            app->toc_notice = adopted ? app->reader.status_message : "本章已刷新";
            printf("chapter_refresh=ready chapter=%zu\n", index + 1);
            return DIRECTORY_REDRAW;
        }
        release_prepared(&chapter);
    }
    kl_worker_close(&app->worker);
    if (refresh) {
        app->job = READ_CHAPTER;
        const char *rule_problem = kl_book_rule_problem(code);
        app->toc_notice = rule_problem ? rule_problem : retry_notice ? retry_notice :
                          !strcmp(code, "NETWORK_FAILED") ? "联网后可重试刷新" :
                          !strcmp(code, "RATE_LIMITED") ? "书源限流，请稍后重试" :
                          !strcmp(code, "STORAGE_FULL") ? "存储空间不足" : "本章刷新失败";
        printf("chapter_refresh=failed code=%s\n", code[0] ? code : status ? "READ_FAILED" : "TIMEOUT");
        return DIRECTORY_REDRAW;
    }
    app->request_failed = 1;
    int network_error = !strcmp(code, "NETWORK_FAILED");
    // Ordinary reads only contact the source after the cache lookup misses.
    if (cache_lost || network_error || !strcmp(code, "SOURCE_HTTP_FAILED") || !strcmp(code, "RATE_LIMITED") ||
        !strcmp(code, "SOURCE_LOGIN_REQUIRED") || !strcmp(code, "SOURCE_PAGE_TOO_LARGE") ||
        !strcmp(code, "SOURCE_PAGE_INCOMPLETE"))
        record_cache_gap(app, index);
    const char *rule_problem = kl_book_rule_problem(code);
    if (cache_lost)
        app->reader.status_message = "缓存已失效，联网后点此重试";
    else if (!strcmp(code, "SCRIPT_TIMEOUT"))
        app->reader.status_message = "书源脚本超时，点此重试";
    else if (rule_problem)
        app->reader.status_message = rule_problem;
    else if (network_error)
        app->reader.status_message = index == SIZE_MAX ? "目录未缓存，联网后点此重试" : "章节未缓存，联网后点此重试";
    else if (!strcmp(code, "RATE_LIMITED"))
        app->reader.status_message = retry_notice ? retry_notice : "书源限流，请稍后点此重试";
    else if (!strcmp(code, "STORAGE_FULL"))
        app->reader.status_message = "存储空间不足，清理后点此重试";
    else
        app->reader.status_message = index == SIZE_MAX ? "目录读取失败，点此重试" : "章节读取失败，点此重试";
    printf("source_read_failed stage=%s network=%d code=%s\n",
           index == SIZE_MAX ? "toc" : "content", network_error, code[0] ? code : "READ_FAILED");
    return -1;
}

static int open_reader_layout(reading *app, const char *text, size_t length, kl_core_reader_style style,
                              int width, int height) {
    if (app->book) {
        text = loading_text;
        length = sizeof(loading_text) - 1;
    }
    if (kl_core_reader_open_style(&app->reader, text, length, &style, width, height)) {
        if (!strcmp(style.font, app->font)) return -1;
        snprintf(style.font, sizeof(style.font), "%s", app->font);
        if (kl_core_reader_open_style(&app->reader, text, length, &style, width, height)) return -1;
    }
    apply_menu_font(&app->reader, app->menu_font, app->font);
    return 0;
}

static int open_reading(reading *app, const char *text, size_t length, int width, int height) {
    app->current = SIZE_MAX;
    app->download_next = SIZE_MAX;
    kl_core_reader_style style;
    kl_core_reader_style_default(&style, app->font, 42);
    if (app->style_path && *app->style_path)
        app->custom_style = !kl_core_reader_style_load(app->style_path, &style);
    style.ppi = app->ppi;
#ifdef KL_DEVICE
    if (app->custom_style) prefer_shared_style_font(&style);
#endif
    if (open_reader_layout(app, text, length, style, width, height)) return -1;
    if (app->book) {
        begin_chapter(app, SIZE_MAX, 0);
    } else if (app->position) {
        (void)kl_core_reader_restore(&app->reader, app->position, !app->custom_style);
    }
    return 0;
}

static void close_reading(reading *app) {
    cancel_request(app);
#ifdef KL_DEVICE
    close_cached_directory(&app->cached);
    clear_link_request(app);
    app->link_depth = 0;
    close_local_preload(app);
    save_whole_pagination(app);
    close_whole_pagination(&app->whole);
#endif
    release_chapter(app);
}

static kl_fixed_book fixed_book(reading *app) {
    kl_fixed_book book = {.book = app->book, .program = app->program, .state = app->worker_state,
                         .position = app->position, .finished_chapter = app->resume.finished_chapter,
                         .page = app->requested};
#ifdef KL_DEVICE
    book.link_back = app->link_depth > 0;
#endif
    return book;
}

#ifndef KL_DEVICE
static int run_reader(reading *app, const char *text, size_t length, const char *output) {
    enum { WIDTH = 1072, HEIGHT = 1448 };
    if (open_reading(app, text, length, WIDTH, HEIGHT)) return -1;
    while (app->worker.pid) {
        int receipt = finish_request(app);
        if (receipt == OPEN_FIXED_PAGE) return kl_fixed_preview(fixed_book(app), output, WIDTH, HEIGHT);
        if (receipt < 0) return -1;
        if (app->worker.pid) nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    }
    if (app->book && app->current == SIZE_MAX) return -1;
    int width = app->reader.width, height = app->reader.height;
    size_t size = (size_t)width * height;
    unsigned char *canvas = malloc(size);
    int result = -1;
    if (canvas && !kl_core_reader_render_body(&app->reader, canvas, width) &&
        !kl_reader_draw_chrome(&app->reader, canvas, width, reading_chrome(app, 0, 0))) {
        FILE *file = fopen(output, "wb");
        if (file) {
            int failed = fprintf(file, "P5\n%d %d\n255\n", width, height) < 0 ||
                         fwrite(canvas, 1, size, file) != size;
            result = fclose(file) || failed ? -1 : 0;
        }
    }
    free(canvas);
    if (!result) record_book_finished(app);
    return result;
}
#else
static volatile sig_atomic_t stop;

static void terminate(int signal_number) {
    (void)signal_number;
    stop = 1;
}

static void start_refresh(reading *app, worker_job job) {
    int chapter = job == REFRESH_CHAPTER;
    if (app->job == REFRESH_TOC || app->job == REFRESH_CHAPTER ||
        (chapter && app->current == SIZE_MAX)) return;
    if (app->worker.pid && (app->job == READ_CHAPTER || app->open_cached)) {
        app->toc_notice = "章节加载中，请稍后更新";
        return;
    }
    if (source_retry_waiting(app)) {
        app->toc_notice = app->source_retry_notice;
        return;
    }
    cancel_request(app);
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) ||
        (chapter ? kl_book_request(app->book, app->current, KL_CONTENT_REFRESH,
                                   &app->worker, app->program, app->worker_state, 0) :
                   kl_book_request_toc(app->book, 1, 0, &app->worker, app->program, app->worker_state))) {
        app->toc_notice = chapter ? "无法刷新本章" : "无法启动目录更新";
        return;
    }
    app->job = job;
    app->deadline = now.tv_sec + CHAPTER_TIMEOUT_SECONDS;
    app->toc_notice = chapter ? "正在刷新本章…" : NULL;
    if (chapter) {
        app->read_mode = KL_CONTENT_READ;
        stay_in_chapter(app);
    }
    puts(chapter ? "chapter_refresh=started" : "toc_refresh=started");
}

static int start_cache(reading *app, size_t index, worker_job job) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) ||
        kl_book_request(app->book, index, KL_CONTENT_CACHE, &app->worker, app->program, app->worker_state, 0)) return -1;
    app->job = job;
    app->cache_index = index;
    app->deadline = now.tv_sec + CHAPTER_TIMEOUT_SECONDS;
    printf("%s=started chapter=%zu\n", job == CACHE_CHAPTER ? "prefetch" : "download", index + 1);
    return 0;
}

static int download_waiting(const reading *app) {
    return app->download_next < app->book->linear_count;
}

static void close_layout_job(local_preload *local) {
    if (!local) return;
    if (local->threaded) pthread_join(local->thread, NULL);
    kl_worker_close(&local->worker);
    release_prepared(&local->chapter);
    free(local);
}

static void close_local_preload(reading *app) {
    close_layout_job(app->local);
    app->local = NULL;
}

static void *layout_local_preload(void *context) {
    local_preload *local = context;
    if (local->count_only) (void)setpriority(PRIO_PROCESS, 0, 8);
    local->ready = !prepare_chapter(&local->chapter, &local->worker, &local->style,
                                    local->width, local->height, local->menu_font, local->font, local->title,
                                    local->local_book);
    atomic_store(&local->done, 1);
    return NULL;
}

static int local_preload_matches(const reading *app, size_t index) {
    const local_preload *local = app->local;
    return local && local->index == index && local->revision == app->layout_revision &&
           local->width == app->reader.width && local->height == app->reader.height;
}

static size_t local_preload_target(const reading *app) {
    size_t current = app->current;
    if (current == SIZE_MAX) return SIZE_MAX;
    const local_preload *local = app->local;
    const kl_core_reader *reader = &app->reader;
    size_t previous = kl_book_adjacent_chapter(app->book, current, -1);
    size_t next = kl_book_adjacent_chapter(app->book, current, 1);
    // Keep the departing chapter while the reader is still on the entry page.
    if (local && local->retained && local_preload_matches(app, local->index) &&
        ((local->index == previous && !reader->page) ||
         (local->index == next && reader->page + 1 == reader->layout.page_count)))
        return local->index;
    return previous != SIZE_MAX && (app->page_direction < 0 || next == SIZE_MAX) ? previous : next;
}

static int promote_local_preload(reading *app, size_t index) {
    if (!local_preload_matches(app, index)) return 0;
    app->local->opening = 1;
    printf("local_preload=promoted chapter=%zu\n", index + 1);
    return 1;
}

static int finish_local_preload(reading *app) {
    local_preload *local = app->local;
    if (!local) return 0;
    if (local->threaded) {
        if (!atomic_load(&local->done)) return 0;
        pthread_join(local->thread, NULL);
        local->threaded = 0;
        kl_worker_close(&local->worker);
        printf("local_preload=%s chapter=%zu\n", local->ready ? "ready" : "failed", local->index + 1);
    }
    if (!local->opening && !local_preload_matches(app, local_preload_target(app))) {
        close_local_preload(app);
        app->prefetch_attempted = 0;
        return 0;
    }
    if (local->worker.pid) {
        struct timespec now;
        int status = kl_worker_poll(&local->worker);
        if (!status && !clock_gettime(CLOCK_MONOTONIC, &now) && now.tv_sec < local->deadline) return 0;
        if (status == 1 && !pthread_create(&local->thread, NULL, layout_local_preload, local)) {
            local->threaded = 1;
            return 0;
        }
    }
    if (local->opening) {
        int ready = local->ready && local_preload_matches(app, app->requested);
        if (ready) {
            size_t previous_index = app->current;
            int keep = app->direction && previous_index != SIZE_MAX && app->content &&
                       local->chapter.reader.layout.page_count > 1;
            /* These device options do not affect pagination. Use their latest values. */
            local->chapter.reader.style.refresh_pages = app->reader.style.refresh_pages;
            local->chapter.reader.style.page_animation = app->reader.style.page_animation;
            prepared_chapter previous;
            (void)adopt_chapter(app, &local->chapter, keep ? &previous : NULL);
            if (keep) {
                local->chapter = previous;
                local->index = previous_index;
                local->ready = local->retained = 1;
                local->opening = 0;
            } else close_local_preload(app);
            return 1;
        }
        close_local_preload(app);
        (void)request_chapter(app, app->requested, app->direction);
        return app->request_failed ? -1 : 0;
    }
    if (!local->ready) close_local_preload(app);
    return 0;
}

static void prefetch_next(reading *app) {
    if (!app->book || app->current == SIZE_MAX || app->local || app->prefetch_attempted ||
        app->request_failed || download_waiting(app)) return;
    const kl_download_task *task = app->shelf_id
        ? kl_download_find(app->downloads, app->shelf_id, app->shelf_binding) : NULL;
    if (task && (task->state == KL_DOWNLOAD_QUEUED || task->state == KL_DOWNLOAD_ACTIVE)) return;
    app->prefetch_attempted = 1;
    int remote = strcmp(app->book->source, KL_LOCAL_SOURCE);
    size_t index = remote ? app->current + 1 : local_preload_target(app);
    if (index >= app->book->count) return;
    if (kl_book_is_fixed(app->book, index)) return;
    if (remote) {
        if (source_retry_waiting(app)) return;
        (void)start_cache(app, index, CACHE_CHAPTER);
        return;
    }
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return;
    local_preload *local = calloc(1, sizeof(*local));
    if (!local) return;
    if (kl_book_request(app->book, index, KL_CONTENT_READ, &local->worker, app->program, app->worker_state, 0)) {
        free(local);
        return;
    }
    atomic_init(&local->done, 0);
    local->index = index;
    local->deadline = now.tv_sec + CHAPTER_TIMEOUT_SECONDS;
    local->revision = app->layout_revision;
    local->style = app->reader.style;
    local->local_book = 1;
    local->width = app->reader.width;
    local->height = app->reader.height;
    local->menu_font = app->menu_font;
    local->font = app->font;
    snprintf(local->title, sizeof(local->title), "%s", app->book->chapters[index].name);
    app->local = local;
    printf("local_preload=started chapter=%zu\n", index + 1);
}

static void close_whole_pagination(whole_pagination *pages) {
    close_layout_job(pages->pending);
    free(pages->offsets);
    *pages = (whole_pagination){0};
}

static void suspend_layout_workers(reading *app) {
    kl_worker_close(&app->cached.worker);
    if (app->local && !app->local->opening && app->local->worker.pid) {
        close_local_preload(app);
        app->prefetch_attempted = 0;
    }
    local_preload *pending = app->whole.pending;
    if (pending && pending->worker.pid) {
        close_layout_job(pending);
        app->whole.pending = NULL;
    }
}

static int whole_layout_matches(const reading *app, int width, int height) {
    const whole_pagination *pages = &app->whole;
    return pages->offsets && pages->chapters == app->book->linear_count &&
           pages->toc_hash == app->book->toc_hash && pages->revision == app->layout_revision &&
           pages->narrow == (width < height ? width : height) &&
           pages->wide == (width < height ? height : width) &&
           pages->landscape == (int)(app->preferred_rotation % 2);
}

static int whole_cache_path(const reading *app, char path[1024]) {
    if (!app->position || !*app->position || strcmp(app->book->source, KL_LOCAL_SOURCE)) return -1;
    int length = snprintf(path, 1024, "%s.pages", app->position);
    return length > 0 && length < 1024 ? 0 : -1;
}

static uint64_t whole_cache_key(const reading *app) {
    const kl_core_reader_style *style = &app->reader.style;
    const whole_pagination *pages = &app->whole;
    struct stat font = {0};
    if (stat(style->font, &font)) return 0;
    const char *fallback = kl_core_font_fallback_identity();
    /* EPUB note layout may change the page count. */
    uint64_t version = app->epub.document.text || app->book->fixed_epub ? 2 : 1;
    const uint64_t fields[] = {
        version, app->book->toc_hash,
        kl_core_reader_text_hash(app->book->toc_url, strlen(app->book->toc_url)),
        pages->narrow, pages->wide, pages->landscape, kl_core_reader_style_ppi(style), kl_simplified(),
        style->px, style->weight, style->line_spacing, style->paragraph_spacing, style->margin,
        style->top_margin, style->bottom_margin, style->indent, style->paragraph_gap, style->skip_blank_lines,
        kl_core_reader_text_hash(style->font, strlen(style->font)), font.st_size, font.st_mtime, font.st_ino,
        fallback ? kl_core_reader_text_hash(fallback, strlen(fallback)) : 0, kl_core_reader_publisher_font_identity(),
    };
    return kl_core_reader_text_hash((const char *)fields, sizeof(fields));
}

static int restore_whole_pagination(reading *app) {
    char path[1024];
    whole_pagination *pages = &app->whole;
    if (whole_cache_path(app, path) || !(pages->cache_key = whole_cache_key(app))) return 0;
    size_t size;
    char *raw = kl_read_text(path, pages->chapters * 12 + 80, &size);
    if (!raw) return 0;
    uint64_t key;
    size_t chapters;
    int used = 0;
    int valid = sscanf(raw, "KLWP1 %" SCNx64 " %zu%n", &key, &chapters, &used) == 2 &&
        raw[used] == '\n' && key == pages->cache_key && chapters == pages->chapters;
    const char *at = raw + used;
    for (size_t i = 0; valid && i < chapters; ++i) {
        size_t count = 0;
        used = 0;
        ++at;
        valid = sscanf(at, "%zu%n", &count, &used) == 1 && at[used] == '\n' &&
            count && count <= KL_CHAPTER_LIMIT && count <= SIZE_MAX - pages->offsets[i] &&
            (!kl_book_is_fixed(app->book, i) || count == 1);
        if (valid && app->content && app->current == i && count != app->reader.layout.page_count) valid = 0;
        if (valid) pages->offsets[i + 1] = pages->offsets[i] + count;
        at += used;
    }
    valid = valid && at + 1 == raw + size;
    free(raw);
    if (!valid) return 0;
    pages->measured = chapters;
    pages->cached = 1;
    printf("whole_pages=ready total=%zu cached=1\n", pages->offsets[chapters]);
    return 1;
}

static void save_whole_pagination(reading *app) {
    whole_pagination *pages = &app->whole;
    char path[1024], *text = NULL;
    size_t size = 0;
    if (!pages->cache_key || pages->cached || pages->measured != pages->chapters ||
        !whole_layout_matches(app, app->reader.width, app->reader.height) || whole_cache_path(app, path)) return;
    FILE *file = open_memstream(&text, &size);
    if (!file) return;
    int ok = fprintf(file, "KLWP1 %016" PRIx64 " %zu\n", pages->cache_key, pages->chapters) > 0;
    for (size_t i = 0; ok && i < pages->chapters; ++i)
        ok = fprintf(file, "%zu\n", pages->offsets[i + 1] - pages->offsets[i]) > 0;
    if (!fclose(file) && ok && !kl_storage_replace_text(path, text)) pages->cached = 1;
    free(text);
}

static kl_page_progress whole_progress(const reading *app, size_t chapter, size_t first,
                                       size_t last, size_t local_pages) {
    const whole_pagination *pages = &app->whole;
    const kl_book *book = app->book;
    if (chapter >= book->linear_count) return (kl_page_progress){0};
    int matches = whole_layout_matches(app, app->reader.width, app->reader.height);
    size_t measured = matches ? pages->measured : 0;
    if (local_pages && chapter < measured && pages->offsets[chapter + 1] - pages->offsets[chapter] != local_pages)
        measured = 0;
    if (measured == book->linear_count) {
        size_t offset = pages->offsets[chapter];
        return (kl_page_progress){.first = offset + first, .last = offset + last, .total = pages->offsets[measured]};
    }
    // Known chapters keep their exact counts. Estimate missing chapters using the
    // observed pages per byte, or the mean chapter length when there are no size hints.
    uint64_t known_pages = 0, known_bytes = 0, sized_pages = 0;
    size_t samples = 0, total = 0, offset = 0;
    for (size_t i = 0; i < book->linear_count; ++i) {
        if (kl_book_is_fixed(book, i)) continue;
        size_t count = i == chapter ? local_pages : i < measured ? pages->offsets[i + 1] - pages->offsets[i] : 0;
        if (!count) continue;
        known_pages += count;
        samples++;
        if (book->chapters[i].reading_bytes) {
            known_bytes += book->chapters[i].reading_bytes;
            sized_pages += count;
        }
    }
    if (!samples) return (kl_page_progress){.notice = matches ? pages->notice : NULL};
    for (size_t i = 0; i < book->linear_count; ++i) {
        if (i == chapter) offset = total;
        uint64_t count;
        if (kl_book_is_fixed(book, i)) count = 1;
        else if (i == chapter) count = local_pages;
        else if (i < measured) count = pages->offsets[i + 1] - pages->offsets[i];
        else if (known_bytes && book->chapters[i].reading_bytes)
            count = (book->chapters[i].reading_bytes * sized_pages + known_bytes / 2) / known_bytes;
        else count = (known_pages + samples / 2) / samples;
        if (!count) count = 1;
        if (count > SIZE_MAX - total) return (kl_page_progress){0};
        total += (size_t)count;
    }
    return (kl_page_progress){.first = offset + first, .last = offset + last, .total = total, .estimated = 1};
}

static size_t pagination_download_count(const reading *app) {
    const kl_download_task *task = app->shelf_id ? kl_download_find(app->downloads, app->shelf_id, app->shelf_binding) : NULL;
    if (task) return task->updates ? 0 : task->first + task->done;
    return app->download_next == SIZE_MAX ? 0 : app->download_next;
}

static int pagination_cache_ready(const reading *app) {
    const whole_pagination *pages = &app->whole;
    if (!pages->waiting_for_cache || (app->current == pages->measured && app->content)) return 1;
    size_t downloaded = pagination_download_count(app);
    return downloaded > pages->download_checkpoint && downloaded > pages->measured;
}

/* Count only with the regular chapter layout so the numerator and denominator
   agree with the pages reachable by turning, including fixed EPUB sections. */
static int poll_whole_pagination(reading *app, int width, int height) {
    if (!kl_reader_whole_progress() || !app->book || !app->book->linear_count || app->book->fixed_layout) return 0;
    whole_pagination *pages = &app->whole;
    local_preload *job = pages->pending;
    int redraw = 0;
    size_t current = app->current;
    int live = app->content && current < pages->measured;
    if (!whole_layout_matches(app, width, height) ||
        (live && pages->offsets[current + 1] - pages->offsets[current] != app->reader.layout.page_count)) {
        if (job && job->threaded && !atomic_load(&job->done)) return 0;
        close_whole_pagination(pages);
        job = NULL;
        pages->offsets = calloc(app->book->linear_count + 1, sizeof(*pages->offsets));
        if (!pages->offsets) return 0;
        pages->chapters = app->book->linear_count;
        pages->toc_hash = app->book->toc_hash;
        pages->revision = app->layout_revision;
        pages->narrow = width < height ? width : height;
        pages->wide = width < height ? height : width;
        pages->landscape = app->preferred_rotation % 2;
        if (restore_whole_pagination(app)) return 1;
        redraw = 1;
    }
    if (pages->measured == pages->chapters || !pagination_cache_ready(app)) return redraw;
    pages->waiting_for_cache = 0;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) || now.tv_sec < pages->retry_at) return redraw;
    size_t index = pages->measured, count = 0;
    if (job) {
        if (job->threaded) {
            if (!atomic_load(&job->done)) return redraw;
            if (job->ready) count = job->chapter.reader.layout.page_count;
        } else {
            int status = kl_worker_poll(&job->worker), missing = 0;
            if (!status && now.tv_sec < job->deadline) return redraw;
            if (status == 1) {
                (void)kl_core_json_bool(job->worker.reply, job->worker.length, "result.missing", &missing);
                if (!missing && !pthread_create(&job->thread, NULL, layout_local_preload, job)) {
                    job->threaded = 1;
                    return redraw;
                }
            }
            const char *notice = missing ? "下载后显示全书页码" : "暂无法计算全书页码";
            redraw |= !pages->notice || strcmp(pages->notice, notice);
            pages->notice = notice;
            if (missing) {
                pages->waiting_for_cache = 1;
                pages->download_checkpoint = pagination_download_count(app);
                printf("whole_pages=waiting_for_cache chapter=%zu\n", index + 1);
            }
        }
        close_layout_job(job);
        pages->pending = NULL;
        if (!count) {
            if (!pages->notice) {
                pages->notice = "暂无法计算全书页码";
                redraw = 1;
            }
            pages->retry_at = pages->waiting_for_cache ? 0 : now.tv_sec + 60;
            return redraw;
        }
    } else if (kl_book_is_fixed(app->book, index)) {
        count = 1;
    } else {
        unsigned orientation = app->book->fixed_epub ? app->book->chapters[index].orientation : 0;
        int landscape = orientation ? orientation == 2 : pages->landscape;
        int chapter_width = landscape ? pages->wide : pages->narrow;
        int chapter_height = landscape ? pages->narrow : pages->wide;
        if (app->reader.width == chapter_width && app->reader.height == chapter_height) {
            if (index == app->current && app->content) count = app->reader.layout.page_count;
            else if (local_preload_matches(app, index) && !app->local->threaded && app->local->ready)
                count = app->local->chapter.reader.layout.page_count;
        }
        if (!count) {
            job = calloc(1, sizeof(*job));
            if (!job || kl_book_request(app->book, index, KL_CONTENT_CACHED_READ, &job->worker,
                                        app->program, app->worker_state, 1)) {
                free(job);
                const char *notice = "暂无法计算全书页码";
                redraw |= !pages->notice || strcmp(pages->notice, notice);
                pages->notice = notice;
                pages->retry_at = now.tv_sec + 60;
                return redraw;
            }
            job->deadline = now.tv_sec + CHAPTER_TIMEOUT_SECONDS;
            job->style = app->reader.style;
            job->width = chapter_width;
            job->height = chapter_height;
            job->menu_font = app->menu_font;
            job->font = app->font;
            job->local_book = !strcmp(app->book->source, KL_LOCAL_SOURCE);
            job->count_only = 1;
            snprintf(job->title, sizeof(job->title), "%s", app->book->chapters[index].name);
            atomic_init(&job->done, 0);
            pages->pending = job;
            return redraw;
        }
    }
    pages->offsets[index + 1] = pages->offsets[index] + count;
    pages->measured++;
    pages->notice = NULL;
    if (pages->measured == pages->chapters) {
        save_whole_pagination(app);
        printf("whole_pages=ready total=%zu\n", pages->offsets[pages->chapters]);
        return 1;
    }
    return redraw;
}

static int schedule_download(reading *app) {
    if (!app->download_running || app->worker.pid) return 0;
    if (!start_cache(app, app->download_next, DOWNLOAD_CHAPTER)) return 0;
    app->download_running = 0;
    app->download_problem = "无法启动下载";
    return 1;
}

static void toggle_download(reading *app, int updates) {
    app->download_problem = NULL;
    if (app->job != REFRESH_CHAPTER) app->toc_notice = NULL;
    if (app->downloads) {
        kl_download_task *task = reader_download(app, 1);
        if (!task) app->download_problem = "无法创建下载任务";
        else if (task->state == KL_DOWNLOAD_ACTIVE || task->state == KL_DOWNLOAD_QUEUED)
            kl_download_cancel(app->downloads, task);
        else {
            if (source_retry_waiting(app) && task->retry_at < app->source_retry_at)
                task->retry_at = app->source_retry_at;
            int failed;
            if (updates) failed = kl_download_updates(app->downloads, task);
            else if (task->updates || (task->window && task->state == KL_DOWNLOAD_COMPLETE))
                failed = kl_download_prepare(app->downloads, task, 0);
            else failed = kl_download_start(app->downloads, task);
            if (failed) app->download_problem = failed == KL_DOWNLOAD_NO_SPACE ?
                KL_DOWNLOAD_SPACE_NOTICE : "无法保存下载任务";
        }
        return;
    }
    if (updates) {
        app->download_problem = "请先将本书加入书架";
        return;
    }
    if (app->download_running) {
        app->download_running = 0;
        if (app->job == DOWNLOAD_CHAPTER) {
            int open = app->open_cached;
            cancel_request(app);
            if (open) request_chapter(app, app->requested, app->direction);
        }
        printf("download=paused next=%zu\n", app->download_next + 1);
        return;
    }
    if (!download_waiting(app)) {
        if (kl_book_download_save(app->book, app->position, 0)) {
            app->download_problem = "下载进度无法保存";
            return;
        }
        app->download_next = 0;
    }
    app->download_running = 1;
    if (app->job == CACHE_CHAPTER && !app->open_cached) cancel_request(app);
    printf("download=running next=%zu\n", app->download_next + 1);
}

static int save_cloud_copy(reading *app) {
    char request[160];
    int length = snprintf(request, sizeof(request),
        "{\"op\":\"keep_webdav_book\",\"id\":\"%s\",\"binding\":\"%s\"}", app->shelf_id, app->shelf_binding);
    kl_worker worker = {0};
    if (length < 0 || (size_t)length >= sizeof(request) ||
        kl_worker_start(&worker, app->program, app->worker_state, request, (size_t)length)) return -1;
    int ok = 0, ready = 0;
    for (unsigned i = 0; i < 80 && !(ready = kl_worker_poll(&worker)); ++i)
        nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    if (ready == 1) (void)kl_core_json_bool(worker.reply, worker.length, "ok", &ok);
    kl_worker_close(&worker);
    if (!ok) return -1;
    app->cloud_book = 0;
    if (app->auto_sync) app->auto_sync->refresh = 1;
    puts("reader download=offline");
    return 0;
}

static kl_offline_state reader_download_action(void *context) {
    reading *app = context;
    if (app->cloud_book) {
        if (save_cloud_copy(app)) app->reader.status_message = "无法保存离线副本，请重试";
    } else if (reader_offline_state(app) != KL_OFFLINE_SAVED) toggle_download(app, 0);
    return reader_offline_state(app);
}

typedef enum {
    READER_TEXT, READER_MENU, READER_SETTINGS, READER_DIRECTORY, READER_COMMENTS, READER_NOTE,
    READER_MARKS, READER_DICTIONARY, READER_TITLE_IMAGE, READER_FIND
} reader_view;
typedef enum {
    PAINT_PAGE, PAINT_PANEL, PAINT_CHROME, PAINT_SCENE, PAINT_CHAPTER_OPEN, PAINT_TURN, PAINT_MENU_CLOSE,
    PAINT_REGIONAL, PAINT_SELECTION_DRAG, PAINT_SELECTION_EDGE_TURN, PAINT_SELECTION_TURN, PAINT_MENU_OPEN
} reader_paint;

static void record_shelf_open(reading *app) {
    if (app->shelf_open_recorded || !app->shelf_id || (!app->content && !kl_book_is_fixed(app->book, app->current))) return;
    char id[6 * 32 + 3], binding[sizeof(id)];
    int quoted = kl_core_json_quote(app->shelf_id, id, sizeof(id)) >= 0 &&
                 kl_core_json_quote(app->shelf_binding, binding, sizeof(binding)) >= 0;
    app->shelf_open_recorded = 1;
    char request[sizeof(id) + sizeof(binding) + 64];
    int length = quoted ? snprintf(request, sizeof(request),
                                  "{\"op\":\"mark_book_opened\",\"id\":%s,\"binding\":%s}", id, binding) : -1;
    if (length < 0 || (size_t)length >= sizeof(request) ||
        kl_worker_start(&app->shelf_open_worker, app->program, app->worker_state, request, (size_t)length))
        puts("shelf_recency=failed");
}

static void finish_shelf_open(reading *app, int returning) {
    kl_worker *worker = &app->shelf_open_worker;
    if (!worker->pid) return;
    int status = kl_worker_poll(worker);
    if (returning) {
        // Give the write time to finish before the next shelf reads its order.
        for (int i = 0; !status && i < 60; i++) {
            nanosleep(&(struct timespec){.tv_nsec = 25000000}, NULL);
            status = kl_worker_poll(worker);
        }
    } else if (!status) return;
    int ok = 0;
    if (status == 1) (void)kl_core_json_bool(worker->reply, worker->length, "ok", &ok);
    puts(ok ? "shelf_recency=saved" : "shelf_recency=failed");
    kl_worker_close(worker);
}

static const char *review_chapter(const reading *app) {
    return app->book && app->current < app->book->count && app->content ? app->book->chapters[app->current].url : NULL;
}

static int chapter_review_available(const reading *app) {
    return !app->request_failed && app->reader.page + 1 == app->reader.layout.page_count &&
           review_chapter(app) && ((app->review_flags & 2) || kl_review_supported(review_chapter(app)));
}

static int book_loading(const reading *app) {
    return app->book && !app->content && !app->request_failed && app->worker.pid;
}

static int opening_failed(const reading *app) {
    return app->book && !app->content && app->current == SIZE_MAX && app->request_failed;
}

static int draw_open_failure(painter *p, const reading *app, int from_shelf);

static int restore_reader_menu(kl_core_reader *reader, kl_core_eink *display, int footer) {
    int header = kl_reader_menu_header_bottom(reader);
    if (header < reader->top) header = reader->top;
    return kl_eink_restore_reader_menu(display, header, footer);
}

static void close_title_photo(reading *app) {
    kl_worker_close(&app->title_photo_worker);
    stbi_image_free(app->title_photo.pixels);
    app->title_photo = (kl_core_layout_image){0};
    app->title_photo_notice = NULL;
}

static int paint_title_image(reading *app, kl_core_eink *display) {
    kl_core_reader *reader = &app->reader;
    const kl_core_layout_image *image = app->title_photo.pixels ? &app->title_photo : &reader->opening_image;
    uint8_t *pixels = kl_core_eink_draw_page(display);
    painter p = {pixels, reader->width, reader->height, (int)display->line_length, reader->chrome};
    int scale = p.w < p.h ? p.w : p.h;
    int inset = kl_core_ui_unit(scale, 46), height = kl_core_ui_unit(scale, 60);
    int header = height + 2 * inset;
    if (kl_core_reader_preview_opening_image(reader, image, pixels, p.s, header)) return -1;
    int button = kl_core_ui_unit(scale, 156);
    kl_core_ui_box close = {p.w - inset - button, inset, button, height};
    outline(&p, close, height / 2, 172);
    fill(&p, (kl_core_ui_box){inset, header - 1, p.w - 2 * inset, 1}, 212);
    unsigned original = kl_core_font_current_size(p.font);
    const char *title = app->title_photo_notice ? app->title_photo_notice : "章首图片";
    int failed = kl_core_font_size(p.font, kl_core_ui_text_size(scale, 36)) ||
                 label(&p, (kl_core_ui_box){inset, inset, close.x - 2 * inset, height}, title, 0, 22) ||
                 kl_core_font_size(p.font, kl_core_ui_text_size(scale, 30)) || label(&p, close, "返回正文", 1, 22);
    if (kl_core_font_size(p.font, original) || failed) return -1;
    return kl_core_eink_present(display, KL_CORE_EINK_SCENE_UI, 0);
}

static const kl_core_reader *find_body(const reading *app) {
    return (!app->book || (app->content && app->current < app->book->count)) && app->reader.layout.page_count
        ? &app->reader : NULL;
}

static int paint_input_strip(kl_core_reader *reader, kl_core_eink *display, const kl_core_text_input *input) {
    kl_core_font *font = reader->chrome;
    unsigned original = kl_core_font_current_size(font);
    memcpy(display->render_buffer, display->shown_buffer, (size_t)display->line_length * reader->height);
    int failed = kl_core_text_keyboard_render_input(input, font, display->render_buffer,
                                                   reader->width, reader->height, display->line_length);
    if (kl_core_font_size(font, original) || failed) return -1;
    return kl_core_eink_present(display, KL_CORE_EINK_UI | KL_CORE_EINK_TEXT_ENTRY, 0);
}

static int paint_find(reading *app, kl_core_eink *display, int scene) {
    painter p = {kl_core_eink_draw_page(display), app->reader.width, app->reader.height,
                 (int)display->line_length, app->reader.chrome};
    if (!p.c) return -1;
    unsigned original = kl_core_font_current_size(p.font);
    int failed = kl_find_draw(&app->find, &p, app->book, find_body(app));
    if (kl_core_font_size(p.font, original) || failed) return -1;
    int intent = KL_CORE_EINK_UI | (scene ? KL_CORE_EINK_SCENE_UI : app->find.keyboard ? KL_CORE_EINK_TEXT_ENTRY : 0);
    if (!app->find.keyboard) printf("reader find=%s matches=%zu page=%zu\n",
        app->find.text == KL_FIND_BOOK ? "book" : app->find.text ? "text" : "toc", app->find.count, app->find.page + 1);
    return kl_core_eink_present(display, intent, 0);
}

static int paint(reading *app, kl_core_eink *display, int from_shelf, reader_view view, reader_paint refresh) {
    kl_core_reader *reader = &app->reader;
    if (view == READER_FIND) return paint_find(app, display, refresh == PAINT_SCENE);
    if (view == READER_MARKS && app->marks.view != KL_MARKS_SELECT &&
        kl_annotations_panel_top(&app->marks, reader) == 0) {
        // A full-page notebook hides all text. Avoid laying out and painting the book per key.
        if (kl_annotations_draw(&app->marks, reader, display, app->book)) return -1;
        app->panel_top = 0;
        int input = app->marks.view == KL_MARKS_SEARCH || (app->marks.view == KL_MARKS_EDIT && app->marks.keyboard);
        return kl_core_eink_present(display, KL_CORE_EINK_UI | (input ? KL_CORE_EINK_TEXT_ENTRY : 0), 0);
    }
    if (view == READER_TITLE_IMAGE) return paint_title_image(app, display);
    int menu = view == READER_MENU;
    int body = view == READER_TEXT || view == READER_COMMENTS || view == READER_NOTE ||
               view == READER_MARKS || view == READER_DICTIONARY;
    kl_reader_chrome chrome = reading_chrome(app, from_shelf, menu);
    chrome.clock = time(NULL);
    if (view == READER_TEXT) {
        app->painted_minute = chrome.clock / 60;
        app->status_dirty = 0;
    }
    if (view == READER_TEXT && opening_failed(app)) {
        painter p = {kl_core_eink_draw_page(display), reader->width, reader->height, (int)display->line_length, reader->chrome};
        if (!p.c || draw_open_failure(&p, app, from_shelf)) return -1;
        return kl_core_eink_present(display, KL_CORE_EINK_UI, 0);
    }
    if (view == READER_TEXT && book_loading(app)) {
        painter p = {kl_core_eink_draw_page(display), reader->width, reader->height, (int)display->line_length, reader->chrome};
        if (kl_draw_loading(&p)) return -1;
        if (refresh == PAINT_MENU_CLOSE) {
            int footer = app->panel_top;
            app->panel_top = 0;
            return restore_reader_menu(reader, display, footer);
        }
        return kl_core_eink_present(display, KL_CORE_EINK_UI, 0);
    }
    chrome.chapter_reviews = body && chapter_review_available(app);
    chrome.hide_review_marks = app->hide_review_marks;
    const char *chapter = review_chapter(app);
    chrome.bookmarked = kl_annotations_bookmarked(&app->marks, reader, chapter);
    chrome.simplified = kl_simplified();
    if (app->book && app->current < app->book->count && kl_reader_whole_progress())
        chrome.whole_book = whole_progress(app, app->current, reader->page + 1, reader->page + 1,
                                           reader->layout.page_count);
    if (body && (app->device_status.battery >= 0 || app->device_status.wifi >= 0))
        chrome.status = &app->device_status;
    if (refresh == PAINT_CHROME) {
        if (!app->position_unsaved && display->have_dirty && display->render_buffer && display->shown_buffer &&
            !display->rgb_shown.width) {
            int bands = kl_reader_refresh_chrome(reader, kl_core_eink_draw_page(display), kl_core_eink_show_page(display),
                                                 (int)display->line_length, chrome);
            if (bands < 0) return -1;
            if (!bands) return kl_core_eink_present_area(display, 0, (uint32_t)reader->top,
                                                    (uint32_t)(reader->height - reader->bottom));
        }
        refresh = PAINT_PANEL;
    }
    // Reader controls cover the page edges. Composite the same marked page underneath
    // them so opening and closing a menu only damages the control bands.
    uint8_t *canvas = kl_core_eink_draw_page(display);
    int stride = (int)display->line_length;
    if (kl_core_reader_render_body(reader, canvas, stride)) return -1;
    if (app->highlight_end)
        (void)kl_core_reader_shade_range(reader, app->highlight_start, app->highlight_end, canvas, stride, 86);
    if (kl_annotations_draw_ink(&app->marks, reader, chapter, canvas, stride)) return -1;
    if (!app->hide_review_marks && kl_review_draw_marks(&app->review_marks, reader, display)) return -1;
    if (kl_reader_draw_chrome(reader, canvas, stride, chrome)) return -1;
    if (view == READER_COMMENTS) {
        int top = kl_comments_overlay_top(reader);
        app->panel_top = kl_reader_overlay_top(reader, top);
        int result = kl_comments_draw(&app->comments, reader->chrome, display, top, app->panel_top);
        unsigned size = kl_core_reader_scale_pixels(32, reader->style.ppi);
        return kl_core_font_size(reader->chrome, size < 12 ? 12 : size) ? -1 : result;
    }
    int panel = menu ? kl_reader_menu_top(reader) : 0;
    int dragging = refresh == PAINT_SELECTION_DRAG || refresh == PAINT_SELECTION_EDGE_TURN;
    if (dragging) {
        if (kl_core_selection_draw(reader, &app->marks.selection, kl_core_eink_draw_page(display),
                              (int)display->line_length)) return -1;
    } else if (view == READER_MARKS) {
        if (kl_annotations_draw(&app->marks, reader, display, app->book)) return -1;
        panel = kl_annotations_panel_top(&app->marks, reader);
    }
    if (view == READER_DICTIONARY) {
        if (kl_reader_note_draw(reader, kl_core_eink_draw_page(display), (int)display->line_length,
                                app->dictionary_title, app->word.meaning, app->dictionary_kind,
                                &app->note_page, &app->note_pages)) return -1;
        panel = kl_reader_note_top(reader, app->dictionary_kind);
    }
    if (view == READER_NOTE) {
        const kl_core_reader_footnote *note = &app->notes.references[app->note_index];
        size_t marker = kl_core_layout_marker_at(reader->markers, reader->marker_count, note->start);
        const char *label = marker == SIZE_MAX ? "" : reader->markers[marker].label;
        char title[48];
        if (*label && strspn(label, "0123456789") == strlen(label))
            snprintf(title, sizeof(title), "脚注 [%s]", label);
        else snprintf(title, sizeof(title), "脚注 %s", strcmp(label, "注") ? label : "");
        if (kl_reader_note_draw(reader, kl_core_eink_draw_page(display), (int)display->line_length,
                                title, note->text, KL_NOTE_FOOTNOTE, &app->note_page, &app->note_pages)) return -1;
        panel = kl_reader_note_top(reader, KL_NOTE_FOOTNOTE);
    }
    if (view == READER_SETTINGS) {
        if (kl_settings_draw(app->settings, reader, display)) return -1;
        panel = kl_settings_damage_top(app->settings, reader);
    }
    int footer = panel ? panel : reader->height - reader->bottom;
    if (app->panel_top && app->panel_top < footer) footer = app->panel_top;
    app->panel_top = panel;
    int result;
    if (refresh == PAINT_SCENE) result = kl_core_eink_present(display, KL_CORE_EINK_SCENE_UI, 0);
    else if (refresh == PAINT_CHAPTER_OPEN) result = kl_core_eink_present(display, KL_CORE_EINK_READER_TEXT, 0);
    else if (refresh == PAINT_REGIONAL) result = kl_core_eink_present_annotation(display);
    else if (refresh == PAINT_MENU_CLOSE) result = restore_reader_menu(reader, display, footer);
    else if (refresh == PAINT_MENU_OPEN) result = kl_core_eink_present(display, KL_CORE_EINK_UI | KL_CORE_EINK_DEFER_UI, 0);
    else if (view == READER_MARKS && app->marks.view == KL_MARKS_EDIT && app->marks.keyboard)
        result = kl_core_eink_present(display, KL_CORE_EINK_UI | KL_CORE_EINK_TEXT_ENTRY, 0);
    else if (view == READER_MARKS && app->marks.view == KL_MARKS_SELECT)
        result = kl_core_eink_present_selection(display, dragging,
            refresh == PAINT_SELECTION_EDGE_TURN || refresh == PAINT_SELECTION_TURN);
    else {
        int intent = refresh == PAINT_PANEL ? 0 : KL_CORE_EINK_READER_TEXT;
        if (refresh == PAINT_TURN) intent |= KL_CORE_EINK_PAGE_TURN;
        result = kl_core_eink_present_area(display, intent, (uint32_t)reader->top, (uint32_t)footer);
    }
    if (!result) {
        record_shelf_open(app);
        if (view == READER_TEXT) {
            if (display->animation.active) {
                (void)mark_book_finished(app);
                app->animation_position_pending = 1;
            } else record_book_finished(app);
        }
    }
    return result;
}

static int paint_settings_controls(reading *app, kl_core_eink *display, int from_shelf) {
    int top = kl_settings_damage_top(app->settings, &app->reader);
    if (top > app->panel_top || !display->render_buffer || !display->shown_buffer)
        return paint(app, display, from_shelf, READER_SETTINGS, PAINT_REGIONAL);
    /* Keep the already-rendered text above the panel while updating its controls. */
    memcpy(kl_core_eink_draw_page(display), kl_core_eink_show_page(display), (size_t)display->line_length * top);
    if (kl_settings_draw(app->settings, &app->reader, display)) return -1;
    app->panel_top = top;
    return kl_core_eink_present_annotation(display);
}

typedef struct {
    kl_core_ui_box title, total, cached, close, download, update, refresh, find, updates, offline;
    kl_core_ui_box rows, previous, page_number, next, notice;
    int scale, row_height;
    size_t row_count;
} toc_layout;

static toc_layout arrange_toc(const reading *app) {
    const kl_core_reader *reader = &app->reader;
    int w = reader->width, h = reader->height, scale = w < h ? w : h;
    int inset = kl_core_ui_unit(scale, 42), pad = kl_core_ui_unit(scale, 24);
    int button = kl_core_ui_unit(scale, 64), button_width = kl_core_ui_unit(scale, 180);
    int header = kl_core_ui_unit(scale, 96), meta = kl_core_ui_unit(scale, 40);
    int footer = h - inset / 2 - button, top = header + meta + pad / 2;
    int toolbar = top;
    int online = strcmp(app->book->source, KL_LOCAL_SOURCE) != 0;
    if (online) top += button + pad;
    int available = footer - meta - top;
    int rows = available / kl_core_ui_unit(scale, 76);
    if (rows < 1) rows = 1;
    int row = available / rows;
    int right = w - inset - button_width;
    toc_layout layout = {
        .title = {inset + pad, 0, w - 2 * inset - 2 * button_width - 3 * pad, header},
        .find = {right - button_width - pad, (header - button) / 2, button_width, button},
        .total = {inset + pad, header - pad / 2, w / 2 - inset - pad, meta},
        .cached = {w / 2, header - pad / 2, w / 2 - inset - pad, meta},
        .close = {right, (header - button) / 2, button_width, button},
        .rows = {inset, top, w - 2 * inset, row * rows},
        .previous = {inset, footer, button_width, button},
        .page_number = {inset + button_width, footer, w - 2 * (inset + button_width), button},
        .next = {right, footer, button_width, button},
        .notice = {inset + pad, footer - meta, w - 2 * (inset + pad), meta},
        .scale = scale,
        .row_height = row,
        .row_count = (size_t)rows,
    };
    if (online) {
        int offline = app->book->linear_count && app->book->book_url[0];
        int actions = 2 + (app->current != SIZE_MAX) + !!app->book->new_count + offline;
        int gap = pad / 2;
        int step = (w - 2 * inset + gap) / actions;
        button_width = step - gap;
        layout.download = (kl_core_ui_box){inset, toolbar, button_width, button};
        layout.update = (kl_core_ui_box){inset + step, toolbar, button_width, button};
        if (app->current != SIZE_MAX)
            layout.refresh = (kl_core_ui_box){inset + 2 * step, toolbar, button_width, button};
        if (app->book->new_count)
            layout.updates = (kl_core_ui_box){inset + (actions - offline - 1) * step, toolbar, button_width, button};
        if (offline)
            layout.offline = (kl_core_ui_box){inset + (actions - 1) * step, toolbar, button_width, button};
    }
    return layout;
}

static size_t directory_count(const reading *app) {
    if (app->cached.active) return app->cached.count;
    return app->only_new ? app->book->new_count : kl_toc_count(app->book);
}

static size_t toc_pages(const reading *app, size_t rows) {
    size_t count = directory_count(app);
    return count ? (count - 1) / rows + 1 : 1;
}

static size_t directory_chapter(const kl_book *book, size_t raw) {
    return book->navigation_count ? book->navigation[raw].chapter : raw;
}

static size_t directory_end(const kl_book *book) {
    return book->navigation_count ? book->navigation_count : book->linear_count;
}

// The filtered view walks raw entries, including chapters hidden inside
// collapsed volumes. Neither filtering nor paging changes the fold state.
static size_t next_filtered(const kl_book *book, size_t raw, size_t end, const cached_directory *cache) {
    for (; raw < end; ++raw) {
        size_t chapter = directory_chapter(book, raw);
        if (chapter >= book->count) continue;
        if (cache ? chapter < cache->checked && book->chapters[chapter].offline_ready :
                    book->chapters[chapter].new_chapter) return raw;
    }
    return SIZE_MAX;
}

static size_t directory_entry(const reading *app, size_t row) {
    const kl_book *book = app->book;
    const cached_directory *cache = app->cached.active ? &app->cached : NULL;
    if (!app->only_new && !cache) return kl_toc_at(book, row);
    if (row >= directory_count(app)) return SIZE_MAX;
    size_t end = directory_end(book);
    size_t raw = next_filtered(book, 0, end, cache);
    for (size_t i = 0; i < row && raw != SIZE_MAX; ++i) raw = next_filtered(book, raw + 1, end, cache);
    return raw;
}

static size_t toggle_updates(reading *app, size_t rows) {
    close_cached_directory(&app->cached);
    app->only_new = !app->only_new && app->book->new_count;
    if (app->only_new) return 0;
    size_t row = kl_toc_visible_row(app->book, toc_selected(app, app->current));
    return row == SIZE_MAX ? 0 : row / rows;
}

static size_t toggle_cached(reading *app, size_t page, size_t rows) {
    cached_directory *cache = &app->cached;
    if (cache->active) {
        size_t saved = cache->previous_page;
        close_cached_directory(cache);
        size_t pages = toc_pages(app, rows);
        return saved < pages ? saved : pages - 1;
    }
    cache->previous_page = app->only_new ? 0 : page;
    app->only_new = 0;
    cache->active = 1;
    return 0;
}

/* Verify only enough ordered rows to fill the page and offer a next page.
   An unchecked row is never a hit, even if a prior scan marked it ready. */
static int cached_directory_needs_more(const reading *app, size_t page, size_t rows) {
    const cached_directory *cache = &app->cached;
    return cache->active && !cache->failed && cache->checked < app->book->linear_count &&
           cache->count <= (page + 1) * rows;
}

static int poll_cached_directory(reading *app, size_t page, size_t rows) {
    cached_directory *cache = &app->cached;
    if (!cached_directory_needs_more(app, page, rows) && !cache->worker.pid) return 0;
    uint64_t now = animation_clock();
    int redraw = 0;
    if (cache->worker.pid) {
        int status = kl_worker_poll(&cache->worker);
        if (!status && now && now < cache->deadline) return 0;
        int checked = status == 1 ? kl_book_take_cached_page(app->book, &cache->worker,
                                                           cache->checked, cache->pending) : -1;
        kl_worker_close(&cache->worker);
        if (checked <= 0) {
            cache->failed = 1;
            return 1;
        }
        size_t end = cache->checked + (size_t)checked;
        size_t before = cache->count;
        while (cache->checked < end)
            cache->count += app->book->chapters[cache->checked++].offline_ready;
        if (!cached_directory_needs_more(app, page, rows)) return 1;
        redraw = before != cache->count || now >= cache->redraw_after;
    }
    size_t hits = (page + 1) * rows + 1 - cache->count;
    if (hits > KL_OFFLINE_BATCH) hits = KL_OFFLINE_BATCH;
    int count = kl_book_request_cached_page(app->book, cache->checked, hits, &cache->worker,
                                            app->program, app->worker_state);
    if (count <= 0) {
        cache->failed = 1;
        return 1;
    }
    cache->pending = (size_t)count;
    cache->deadline = now + CHAPTER_TIMEOUT_SECONDS * 1000;
    if (redraw || !cache->redraw_after) cache->redraw_after = now + 900;
    return redraw;
}

static int toc_contains(kl_core_ui_box box, int x, int y) {
    return x >= box.x && x < box.x + box.w && y >= box.y && y < box.y + box.h;
}

static int draw_toc_button(painter *p, kl_core_ui_box box, const char *text, int enabled, int primary) {
    if (primary && enabled) rounded(p, box, box.h / 2, 23);
    else outline(p, box, box.h / 2, enabled ? 175 : 219);
    return label(p, box, text, 1, primary && enabled ? 255 : 0);
}

typedef struct {
    kl_core_ui_box leave, title, reason, directory, retry;
    int scale;
} failure_layout;

static failure_layout arrange_failure(const reading *app) {
    int w = app->reader.width, h = app->reader.height, scale = w < h ? w : h;
    int inset = kl_core_ui_unit(scale, 48), pad = kl_core_ui_unit(scale, 26);
    int height = kl_core_ui_unit(scale, 84), width = kl_core_ui_unit(scale, 254);
    int left = (w - (app->book->count ? 2 * width + pad : width)) / 2;
    int top = (h - 3 * height - pad) / 2;
    failure_layout l = {
        .scale = scale,
        .leave = {inset, 0, kl_core_ui_unit(scale, 160), height},
        .title = {inset, top, w - 2 * inset, height},
        .reason = {inset, top + height, w - 2 * inset, height},
        .retry = {left, top + 2 * height + pad, width, height},
    };
    if (app->book->count) {
        l.directory = l.retry;
        l.retry.x += width + pad;
    }
    return l;
}

static int draw_open_failure(painter *p, const reading *app, int from_shelf) {
    failure_layout l = arrange_failure(app);
    const char *title = app->requested < app->book->count ?
                        kl_chapter_label(&app->book->chapters[app->requested]) : app->book->reading_name;
    const char *reason = app->reader.status_message;
    unsigned original = kl_core_font_current_size(p->font);
    fill(p, (kl_core_ui_box){0, 0, p->w, p->h}, 255);
    int failed = kl_core_font_size(p->font, kl_core_ui_text_size(l.scale, 32)) ||
                 kl_draw_reader_header(p, (kl_core_ui_box){0, 0, p->w, l.leave.h}, l.leave, from_shelf) ||
                 kl_ellipsized_label(p, l.reason, reason ? reason : "读取失败，请重试", 1, 0) ||
                 (l.directory.w && draw_toc_button(p, l.directory, "选择章节", 1, 0)) ||
                 draw_toc_button(p, l.retry, "重试", 1, 1) ||
                 kl_core_font_size(p->font, kl_core_ui_text_size(l.scale, 46)) ||
                 kl_ellipsized_label(p, l.title, title && *title ? title : "无法打开书籍", 1, 0);
    return kl_core_font_size(p->font, original) || failed;
}

typedef enum { OPEN_IGNORE, OPEN_LEAVE, OPEN_PICK, OPEN_RETRY } failure_action;

static failure_action failure_hit(const failure_layout *l, int x, int y) {
    if (toc_contains(l->leave, x, y)) return OPEN_LEAVE;
    if (toc_contains(l->directory, x, y)) return OPEN_PICK;
    if (toc_contains(l->retry, x, y) || toc_contains(l->reason, x, y)) return OPEN_RETRY;
    return OPEN_IGNORE;
}

static int draw_toc_rows(painter *p, const reading *app, const toc_layout *layout, size_t page) {
    const kl_book *book = app->book;
    size_t start = page * layout->row_count, count = directory_count(app);
    const cached_directory *cache = app->cached.active ? &app->cached : NULL;
    int filtered = app->only_new || cache;
    size_t selected = filtered ? SIZE_MAX : kl_toc_visible_row(book, toc_selected(app, app->current));
    if (start >= count) return 0;
    size_t shown = count - start < layout->row_count ? count - start : layout->row_count;
    int row = layout->row_height, scale = layout->scale, inset = kl_core_ui_unit(scale, 24);
    kl_core_ui_box rows = layout->rows;
    size_t index = directory_entry(app, start);
    const char *previous = NULL;
    for (size_t i = 0; i < shown; ++i) {
        if (i) index = filtered ? next_filtered(book, index + 1, directory_end(book), cache) : kl_toc_next(book, index);
        if (index == SIZE_MAX) break;
        int y = rows.y + (int)i * row;
        const kl_toc_entry *entry = book->navigation_count && !filtered ? &book->navigation[index] : NULL;
        size_t at = directory_chapter(book, index);
        int current = cache ? at == app->current : start + i == selected;
        const kl_chapter *chapter = entry ? NULL : &book->chapters[at];
        int updated = !app->only_new && book->new_count && (at < book->count ?
            book->chapters[at].new_chapter : entry && entry->collapsed &&
            next_filtered(book, index + 1, entry->subtree_end, NULL) != SIZE_MAX);
        int badge_width = kl_core_ui_unit(scale, 90), badge_height = kl_core_ui_unit(scale, 46);
        kl_core_ui_box title = {rows.x + inset, y, rows.w - 2 * inset, row};
        fill(p, (kl_core_ui_box){title.x, y, title.w, 1}, 219);
        if (current || updated) {
            kl_core_ui_box badge = {rows.x + rows.w - inset - badge_width, y + (row - badge_height) / 2,
                               badge_width, badge_height};
            if (kl_core_font_size(p->font, kl_core_ui_text_size(scale, 28)) ||
                draw_toc_button(p, badge, current ? "在读" : "新", 1, current)) return -1;
        }
        /* Align volume names even on rows without a reading or update badge. */
        if (current || updated || (cache && chapter && chapter->volume_title &&
                                   (app->current < book->count || book->new_count)))
            title.w -= badge_width + inset;
        int can_fold = kl_toc_has_children(book, index);
        if (entry) {
            int indent = (int)entry->depth * kl_core_ui_unit(scale, 26);
            title.x += indent;
            title.w -= indent;
            if (book->navigation_tree) {
                int width = kl_toc_disclosure_width(scale);
                if (can_fold)
                    kl_draw_toc_disclosure(p, (kl_core_ui_box){title.x, y, width, row}, scale, entry->collapsed);
                title.x += width;
                title.w -= width;
            }
        }
        const char *volume = chapter ? chapter->volume_title : NULL;
        if (volume && filtered) {
            const char *name = chapter->display_volume_title ? chapter->display_volume_title : volume;
            if (kl_core_font_size(p->font, kl_core_ui_text_size(scale, 27))) return -1;
            int limit = title.w * 2 / 5, width = kl_reader_text_width(p->font, name);
            if (width < 0 || width > limit) width = limit;
            kl_core_ui_box group = {title.x + title.w - width, y, width, row};
            if (kl_ellipsized_label(p, group, name, 0, 0)) return -1;
            title.w -= width + inset;
        } else if (volume && (!previous || strcmp(volume, previous))) {
            kl_core_ui_box group = title;
            group.h = row * 2 / 5;
            const char *display_volume = chapter->display_volume_title ? chapter->display_volume_title : volume;
            if (kl_core_font_size(p->font, kl_core_ui_text_size(scale, 28)) ||
                kl_ellipsized_label(p, group, display_volume, 0, 83)) return -1;
            title.y += group.h;
            title.h -= group.h;
        }
        previous = volume;
        if (kl_core_font_size(p->font, kl_core_ui_text_size(scale, 33)) ||
            kl_ellipsized_label(p, title, entry ? kl_toc_label(entry) : kl_chapter_label(chapter), 0,
                               entry && !can_fold && entry->chapter == SIZE_MAX ? 86 : 22)) return -1;
    }
    return 0;
}

static const char *toc_download_label(const kl_download_task *task, int only_new) {
    if (task->state == KL_DOWNLOAD_ACTIVE || task->state == KL_DOWNLOAD_QUEUED)
        return task->updates ? "取消新章" : only_new ? (task->window ? "取消补齐" : "取消整本") : "取消下载";
    if (only_new) {
        if (task->updates && task->state == KL_DOWNLOAD_FAILED) return "重试新章";
        if (task->updates && task->state == KL_DOWNLOAD_COMPLETE && task->total) return "检查缓存";
        return "下载新章";
    }
    if (task->updates || task->state == KL_DOWNLOAD_COMPLETE)
        return kl_download_saved(task) ? "检查缓存" : "下载整本";
    return task->state == KL_DOWNLOAD_FAILED ? "重试下载" : "继续下载";
}

static int draw_toc(painter *p, const reading *app, size_t page, const toc_layout *layout) {
    int scale = layout->scale;
    size_t pages = toc_pages(app, layout->row_count);
    char total[48], cached[64] = "", page_number[48];
    size_t visible = directory_count(app), all = app->book->navigation_count;
    if (app->only_new) snprintf(total, sizeof(total), "新章 · %zu 项", visible);
    else if (visible < all) snprintf(total, sizeof(total), "显示 %zu / %zu 项", visible, all);
    else snprintf(total, sizeof(total), "%zu 项", visible);
    snprintf(page_number, sizeof(page_number), "%zu / %zu 页", page + 1, pages);
    if (app->download_next != SIZE_MAX)
        snprintf(cached, sizeof(cached), "已缓存 %zu / %zu 章", app->download_next, app->book->linear_count);
    const char *download = app->download_running ? "暂停下载" : download_waiting(app) ? "继续下载" :
                           app->download_next == app->book->linear_count ? "检查缓存" : "下载整本";
    if (app->only_new) download = "下载新章";
    char task_notice[KL_DOWNLOAD_NOTICE];
    const char *notice = app->toc_notice ? app->toc_notice : app->download_problem;
    if (app->downloads && app->shelf_id) {
        const kl_download_task *task = kl_download_find(app->downloads, app->shelf_id, app->shelf_binding);
        if (task) {
            if (task->covers_book) snprintf(cached, sizeof(cached), "整本已缓存");
            else if (task->updates && task->state == KL_DOWNLOAD_COMPLETE) {
                if (task->done) snprintf(cached, sizeof(cached), "上次已存 %zu 个新章", task->done);
                else snprintf(cached, sizeof(cached), "暂无新章");
            }
            else if (task->updates && task->total) snprintf(cached, sizeof(cached), "新章已存 %zu / %zu", task->done, task->total);
            else if (task->window) snprintf(cached, sizeof(cached), "补齐 %zu / %zu 章", task->done,
                                       task->total ? task->total : task->window);
            else if (task->verify && task->total) snprintf(cached, sizeof(cached), "待检查 %zu 章", task->total);
            else if (task->total) snprintf(cached, sizeof(cached), "已缓存 %zu / %zu 章", task->done, task->total);
            else if (task->done) snprintf(cached, sizeof(cached), "已缓存 %zu 章", task->done);
            download = toc_download_label(task, app->only_new);
            if (!notice) notice = kl_download_problem(task, task_notice);
        }
    }
    if (!notice && app->current == SIZE_MAX && app->requested == SIZE_MAX)
        notice = app->reader.status_message;
    const char *empty = NULL;
    if (app->cached.active) {
        int partial = app->cached.checked < app->book->linear_count;
        cached[0] = 0;
        if (partial) {
            snprintf(total, sizeof(total), "已缓存 · 已找到 %zu 章", visible);
            snprintf(cached, sizeof(cached), "已检查 %zu / %zu 章", app->cached.checked, app->book->linear_count);
            snprintf(page_number, sizeof(page_number), "第 %zu 页", page + 1);
        } else snprintf(total, sizeof(total), "已缓存 %zu 章", visible);
        if (app->cached.failed) notice = "检查中断，点此重试";
        else if (cached_directory_needs_more(app, page, layout->row_count)) notice = "正在检查本机缓存…";
        if (!visible) {
            empty = app->cached.failed ? "未能检查本机缓存" :
                    partial ? "正在检查本机缓存…" : "暂无可离线阅读的章节";
            if (!app->cached.failed) notice = partial ? NULL : "可返回全部章节，或联网后下载";
            page_number[0] = 0;
        }
    }
    fill(p, (kl_core_ui_box){0, 0, p->w, p->h}, 255);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(scale, 46)) ||
        label(p, layout->title, "目录", 0, 22) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(scale, 30)) ||
        draw_toc_button(p, layout->find, "查找", 1, 0) ||
        draw_toc_button(p, layout->close, opening_failed(app) ? "‹ 返回" : "‹ 返回正文", 1, 0) ||
        label(p, layout->total, total, 0, 83) ||
        label(p, layout->cached, cached, 1, 83)) return -1;
    if (layout->download.w &&
        (draw_toc_button(p, layout->download, download, 1, !app->cached.active && !app->only_new) ||
         draw_toc_button(p, layout->update, app->job == REFRESH_TOC ? "更新中…" : "更新目录", 1, 0) ||
         (layout->updates.w &&
          draw_toc_button(p, layout->updates, app->only_new ? "取消筛选" : "只看新章", 1, app->only_new)) ||
         (layout->offline.w &&
          draw_toc_button(p, layout->offline, app->cached.active ? "取消筛选" : "已缓存", 1, app->cached.active)) ||
         (layout->refresh.w &&
          draw_toc_button(p, layout->refresh, app->job == REFRESH_CHAPTER ? "刷新中…" : "刷新本章", 1, 0))))
        return -1;
    if ((empty && label(p, layout->rows, empty, 1, 0)) ||
        draw_toc_rows(p, app, layout, page) || kl_core_font_size(p->font, kl_core_ui_text_size(scale, 30))) return -1;
    return (notice && kl_ellipsized_label(p, layout->notice, notice, 0, 83)) ||
           draw_toc_button(p, layout->previous, "‹ 上一页", page > 0, 0) ||
           label(p, layout->page_number, page_number, 1, 83) ||
           draw_toc_button(p, layout->next, "下一页 ›", page + 1 < pages, 0);
}

static int paint_toc(const reading *app, kl_core_eink *display, size_t page, int intent) {
    painter p = {kl_core_eink_draw_page(display), app->reader.width, app->reader.height,
                 (int)display->line_length, app->reader.chrome};
    if (!p.c) return -1;
    toc_layout layout = arrange_toc(app);
    unsigned original = kl_core_font_current_size(p.font);
    int result = draw_toc(&p, app, page, &layout);
    if (kl_core_font_size(p.font, original) || result || kl_core_eink_present(display, intent, 0)) return -1;
    printf("toc_page=%zu/%zu chapters=%zu visible=%zu\n", page + 1, toc_pages(app, layout.row_count),
           app->book->count, directory_count(app));
    return 0;
}

static int show_directory(reading *app, kl_core_eink *display, reader_view *view, size_t *page) {
    *view = READER_DIRECTORY;
    close_cached_directory(&app->cached);
    app->only_new = 0;
    size_t current = toc_selected(app, app->current == SIZE_MAX ? app->requested : app->current);
    size_t row = kl_toc_focus(app->book, current);
    *page = row == SIZE_MAX ? 0 : row / arrange_toc(app).row_count;
    return paint_toc(app, display, *page, KL_CORE_EINK_UI | KL_CORE_EINK_SCENE_UI);
}

static int save_position(reading *app) {
    app->animation_position_pending = 0;
    if (app->book && app->current == SIZE_MAX) return 0;
    if (app->hold_position && !app->reader.anchor) return 0;
    app->hold_position = 0;
    int result = app->book ? kl_book_save(app->book, app->current, &app->reader, app->position,
                                        app->resume.finished_chapter, &app->relocated) :
                             kl_plain_save(&app->reader, app->position);
    record_position_save(app, result);
    return result;
}

static int lock_reading(const char *state);

/* Scope deduplication to a single opening. Both reflowable and fixed pages
   persist their visible position before releasing the reading lease. */
static uint64_t position_stamp(const char *path) {
    size_t length = 0;
    char *text = kl_read_text(path, 64 * 1024, &length);
    if (!text) return 0;
    uint64_t stamp = kl_core_reader_text_hash(text, length);
    free(text);
    return stamp;
}

static void sync_sleep(void *context, const kl_power *power) {
    reading *app = context;
    kl_download_suspend(app->downloads);
    kl_auto_sync_suspend(app->auto_sync);
    if (!app->auto_sync || app->reading_lease < 0) return;
    uint64_t stamp = 0;
    if (app->checkpoint_confirmed || app->checkpoint_failed) {
        stamp = position_stamp(app->position);
        if (stamp && stamp == app->checkpoint_position && app->checkpoint_marks == app->marks.saved_revision) {
            if (app->checkpoint_confirmed) return;
            time_t now = time(NULL);
            if (now >= app->checkpoint_failed && now - app->checkpoint_failed < 15) return;
        }
    }
    close(app->reading_lease);
    int attempted = kl_auto_sync_checkpoint(app->auto_sync, power->system.opened ? power->system.fd : -1);
    app->reading_lease = lock_reading(app->worker_state);
    app->checkpoint_confirmed = attempted > 0;
    app->checkpoint_failed = attempted < 0 ? time(NULL) : 0;
    if (attempted && app->reading_lease >= 0) {
        app->checkpoint_position = stamp ? stamp : position_stamp(app->position);
        app->checkpoint_marks = app->marks.saved_revision;
        // Checkpoint only records outgoing annotation revisions. Preserve an open note editor.
        kl_annotations saved = {0};
        kl_annotations_load(&saved, app->position);
        if (saved.writable) {
            free(app->marks.webdav_observed);
            app->marks.webdav_observed = saved.webdav_observed;
            saved.webdav_observed = NULL;
        }
        kl_annotations_free(&saved);
    }
}

static int save_presented_position(reading *app, kl_core_eink *display, int from_shelf, reader_view view, int was_unsaved) {
    (void)save_position(app);
    if (view == READER_TEXT && was_unsaved != app->position_unsaved)
        return paint(app, display, from_shelf, view, PAINT_PANEL);
    return 0;
}

static int paint_page_and_save(reading *app, kl_core_eink *display, int from_shelf, reader_view view, int turn, int menu_closed) {
    int was_unsaved = app->position_unsaved;
    if (turn && !menu_closed && app->reader.style.page_animation) kl_core_eink_animation_request(display, turn);
    reader_paint refresh = menu_closed ? PAINT_MENU_CLOSE : turn ? PAINT_TURN : PAINT_PAGE;
    if (paint(app, display, from_shelf, view, refresh)) return -1;
    if (display->animation.active) return 0;
    return save_presented_position(app, display, from_shelf, view, was_unsaved);
}

static int jump_annotation(reading *app) {
    if (app->marks.item >= app->marks.count) return 0;
    const kl_annotation *entry = &app->marks.entries[app->marks.item];
    if (app->book) {
        size_t chapter = kl_book_find_chapter(app->book, entry->chapter);
        if (chapter == SIZE_MAX) return 0;
        if (chapter != app->current) {
            begin_chapter(app, chapter, 0);
            app->annotation_jump = app->marks.item + 1;
            return 1;
        }
    }
    size_t anchor;
    if (kl_annotation_resolve(entry, &app->reader, &anchor)) return 0;
    if (app->request_failed) stay_in_chapter(app);
    size_t page = kl_core_layout_page_at(&app->reader.layout, anchor);
    if (page != app->reader.page) {
        size_t origin = kl_reader_original_anchor(&app->reader);
        if (origin != SIZE_MAX) remember_link(app, app->current, origin, (kl_fixed_view){0});
    }
    app->highlight_end = 0;
    app->reader.anchor = anchor;
    app->reader.page = page;
    (void)save_position(app);
    return 1;
}

static int toggle_script(reading *app) {
    if (app->local && app->local->opening) return -1;
    app->highlight_end = 0;
    kl_find_clear_scan(&app->find);
    close_local_preload(app);
    app->prefetch_attempted = 0;
    app->layout_revision++;
    int old = kl_simplified();
    kl_set_simplified(!old);
    kl_core_reader *reader = &app->reader;
    if (kl_core_reader_set_markers(reader, reader->markers, reader->marker_count)) {
        kl_set_simplified(old);
        return -1;
    }
    if (app->script_pref && kl_storage_replace_text(app->script_pref, old ? "0\n" : "1\n")) {
        kl_set_simplified(old);
        (void)kl_core_reader_set_markers(reader, reader->markers, reader->marker_count);
        return -1;
    }
    printf("reader simplified=%d\n", !old);
    return 0;
}

static int turn_page(reading *app, int direction) {
    if (app->book && app->current == SIZE_MAX) {
        if (app->requested == SIZE_MAX && app->book->count)
            return kl_core_reader_turn(&app->reader, direction);
        if (failed_read_waiting(app, app->requested)) return 0;
        request_chapter(app, app->requested, 0);
        return 1;
    }
    int result = kl_core_reader_turn(&app->reader, direction);
    if (result > 0 && app->request_failed) stay_in_chapter(app);
    if (result > 0 && app->page_direction != direction) {
        app->page_direction = direction;
        if (app->book && !strcmp(app->book->source, KL_LOCAL_SOURCE)) app->prefetch_attempted = 0;
    }
    if (result || !app->book) return result;
    size_t index = kl_book_adjacent_chapter(app->book, app->current, direction);
    if (index == SIZE_MAX) return 0;
    if (failed_read_waiting(app, index)) return 0;
    app->page_direction = direction;
    begin_chapter(app, index, direction);
    if (!app->request_failed && !strcmp(app->book->source, KL_LOCAL_SOURCE)) {
        app->reader.status_message = NULL;
        return 0;
    }
    return 1;
}

static size_t note_hit(kl_core_reader *reader, int x, int y) {
    if (reader->page >= reader->layout.page_count) return 0;
    size_t exact = kl_core_reader_marker_hit(reader, x, y);
    if (exact) return exact;
    const kl_core_text_page *page = &reader->layout.pages[reader->page];
    int extra_x = (int)kl_core_reader_scale_pixels(20, reader->style.ppi);
    int extra_y = (int)kl_core_reader_scale_pixels(12, reader->style.ppi);
    int closest = extra_x * extra_x + extra_y * extra_y + 1;
    size_t hit = 0;
    for (size_t i = 0; i < reader->marker_count; i++) {
        const kl_core_layout_marker *marker = &reader->markers[i];
        if (marker->start >= page->next) break;
        if (marker->start < page->start || !marker->keep_with_previous || !strcmp(marker->label, "注")) continue;
        int left, top, width, height;
        if (kl_core_reader_marker_bounds(reader, i + 1, &left, &top, &width, &height)) continue;
        int right = left + width - 1, bottom = top + height - 1;
        int dx = x < left ? left - x : x > right ? x - right : 0;
        int dy = y < top ? top - y : y > bottom ? y - bottom : 0;
        if (dx > extra_x || dy > extra_y) continue;
        int distance = dx * dx + dy * dy;
        if (distance < closest) {
            hit = i + 1;
            closest = distance;
        }
    }
    return hit;
}

static int open_note(reading *app, int x, int y, int released_x, int released_y) {
    kl_core_reader *reader = &app->reader;
    if (!app->notes.reference_count) return 0;
    size_t marker = note_hit(reader, x, y);
    if (!marker || marker != note_hit(reader, released_x, released_y)) return 0;
    size_t start = reader->markers[marker - 1].start;
    for (size_t i = 0; i < app->notes.reference_count; i++) {
        if (app->notes.references[i].start != start) continue;
        app->note_index = i;
        app->note_page = app->note_pages = 0;
        printf("footnote=opened index=%zu\n", i + 1);
        return 1;
    }
    return 0;
}

static void remember_link(reading *app, size_t chapter, size_t anchor, kl_fixed_view fixed) {
    if (app->link_depth == EPUB_LINK_HISTORY) {
        memmove(app->link_history, app->link_history + 1,
                (EPUB_LINK_HISTORY - 1) * sizeof(*app->link_history));
        app->link_depth--;
    }
    app->link_history[app->link_depth].chapter = chapter;
    app->link_history[app->link_depth].anchor = anchor;
    app->link_history[app->link_depth++].fixed = fixed;
}

static int open_directory_entry(reading *app, size_t raw, int from_find) {
    kl_core_reader *reader = &app->reader;
    const kl_toc_entry *entry = app->book->navigation_count ? &app->book->navigation[raw] : NULL;
    size_t index = entry ? entry->chapter : raw;
    if (index == SIZE_MAX) return 0;
    if (from_find && app->current < app->book->count && app->content) {
        size_t anchor = kl_reader_original_anchor(reader);
        if (anchor != SIZE_MAX && (index != app->current || anchor))
            remember_link(app, app->current, anchor, (kl_fixed_view){0});
    }
    app->highlight_end = 0;
    if (app->book->grouped_volumes) entry = NULL;
    if (index == app->current) {
        if (app->job == READ_CHAPTER || app->job == REFRESH_CHAPTER || app->open_cached) cancel_request(app);
        stay_in_chapter(app);
        if (entry || from_find || app->hold_position) {
            go_to_epub_anchor(reader, &app->epub.document, entry ? entry->fragment : NULL);
            app->hold_position = 0;
            save_position(app);
        }
    } else if (app->cached.active && !from_find) {
        /* A file may disappear after verification. Never turn a tap on
           an offline row into an implicit request to the source. */
        app->requested_entry = NULL;
        app->annotation_jump = 0;
        clear_link_request(app);
        request_chapter_as(app, index, 0, KL_CONTENT_OFFLINE_OPEN);
    } else {
        begin_chapter(app, index, 0);
        app->requested_entry = entry;
    }
    close_cached_directory(&app->cached);
    return 1;
}

static void open_text_match(reading *app, size_t hit) {
    kl_core_reader *reader = &app->reader;
    kl_find *find = &app->find;
    int whole = find->text == KL_FIND_BOOK;
    if (whole && (!app->book || find->scan.toc_hash != app->book->toc_hash ||
                  find->selected.chapter >= app->book->linear_count ||
                  (find->selected.chapter == app->current && find->selected.hash != reader->document_hash))) {
        kl_find_clear_scan(find);
        app->highlight_end = 0;
        reader->status_message = "正文已更新，请重新查找";
        return;
    }
    // The entire sequence of results shares one return point, even across chapters.
    size_t origin = kl_reader_original_anchor(reader);
    if (origin != SIZE_MAX && (whole ? !find->scan.origin_saved : reader->anchor != hit)) {
        remember_link(app, app->current, origin, (kl_fixed_view){0});
        if (whole) find->scan.origin_saved = 1;
    }
    if (whole && find->selected.chapter != app->current) {
        app->highlight_end = 0;
        if (!begin_chapter(app, find->selected.chapter, 0)) app->search_jump = find->selected;
        return;
    }
    if (app->request_failed) stay_in_chapter(app);
    reader->anchor = app->highlight_start = hit;
    app->highlight_end = app->find.match_end;
    reader->page = kl_core_layout_page_at(&reader->layout, hit);
    (void)save_position(app);
    printf("reader find=opened page=%zu offset=%zu\n", reader->page + 1, hit);
}

static int open_epub_link(reading *app, int x, int y, int released_x, int released_y) {
    if (!app->book || app->current >= app->book->count) return 0;
    kl_core_reader *reader = &app->reader;
    const kl_epub_link *link = kl_epub_link_at(&app->epub, reader, x, y);
    if (!link || link != kl_epub_link_at(&app->epub, reader, released_x, released_y)) return 0;
    char url[KL_URL_CAP];
    int length = snprintf(url, sizeof(url), "%s/%zu", app->book->toc_url, link->spine);
    size_t target = length > 0 && (size_t)length < sizeof(url) ? kl_book_find_chapter(app->book, url) : SIZE_MAX;
    size_t anchor = kl_reader_original_anchor(reader);
    if (target == SIZE_MAX || anchor == SIZE_MAX) {
        reader->status_message = "书内链接目标不存在";
        return 1;
    }
    size_t origin = app->current;
    if (target == origin) {
        if (seek_epub_fragment(reader, &app->epub.document, link->fragment)) {
            reader->status_message = "书内链接目标不存在";
            return 1;
        }
        stay_in_chapter(app);
    } else {
        char *fragment = strdup(link->fragment);
        if (!fragment) return 0;
        (void)begin_chapter(app, target, 0);
        app->link_fragment = fragment;
    }
    remember_link(app, origin, anchor, (kl_fixed_view){0});
    if (target == origin) {
        (void)save_position(app);
        printf("epub link=opened chapter=%zu offset=%zu\n", target + 1, reader->anchor);
    }
    return 1;
}

static void return_epub_link(reading *app) {
    app->highlight_end = 0;
    kl_find_clear_scan(&app->find);
    size_t last = app->link_depth - 1;
    size_t chapter = app->link_history[last].chapter;
    if (app->book && (app->current != chapter || !app->content)) {
        (void)begin_chapter(app, chapter, 0);
        app->link_return = 1;
        return;
    }
    cancel_request(app);
    close_local_preload(app);
    clear_link_request(app);
    app->requested = chapter;
    app->requested_entry = NULL;
    app->request_failed = 0;
    app->link_depth = last;
    app->reader.status_message = seek_original(&app->reader, app->link_history[last].anchor) ?
                                 "未定位到跳转前的位置" : NULL;
    (void)save_position(app);
    printf("epub link=returned chapter=%zu offset=%zu\n", chapter + 1, app->reader.anchor);
}

static void reading_checkpoint(reading *app) {
    if (app->read_time.total) app->checkpoint_confirmed = 0;
    if (app->worker_state) (void)kl_read_time_save(app->worker_state, &app->read_time, app->shelf_id, app->shelf_title);
}

static void reading_tick(reading *app, int active) {
    struct timespec now;
    if (!active || clock_gettime(CLOCK_MONOTONIC, &now)) {
        app->read_tick = 0;
        return;
    }
    if (app->read_tick && now.tv_sec > app->read_tick && now.tv_sec - app->read_tick <= 3)
        kl_read_time_record(&app->read_time, time(NULL), (unsigned)(now.tv_sec - app->read_tick));
    app->read_tick = now.tv_sec;
    if (app->read_time.total >= 60 && now.tv_sec >= app->read_next_save) {
        app->read_next_save = now.tv_sec + 30;
        reading_checkpoint(app);
    }
}

static void fixed_reading_tick(void *context, int active, int checkpoint) {
    reading *app = context;
    reading_tick(app, active);
    if (checkpoint) {
        kl_download_suspend(app->downloads);
        suspend_layout_workers(app);
        reading_checkpoint(app);
    }
}

static int fixed_poll_whole_pages(void *context, int width, int height) {
    return poll_whole_pagination(context, width, height);
}

static kl_page_progress fixed_whole_progress(void *context, size_t first, size_t last) {
    /* A spread contains adjacent fixed pages. */
    return whole_progress(context, first, 1, last - first + 1, 1);
}

static uint64_t animation_clock(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return 0;
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

// The TOC worker and WebDAV start together. Take the reading lease and load
// marks exactly once, before the first TOC reply can choose a chapter or page.
enum { OPENING_SYNC_MS = 600 };

static int finish_opening_sync(reading *app, int interrupt) {
    kl_worker *worker = &app->opening_sync;
    int result = kl_worker_poll(worker);
    uint64_t now = animation_clock();
    if (!result && !interrupt && now && now < app->opening_deadline) return 0;
    int position = 0, marks = 0;
    char status[24] = "";
    if (result == 1) {
        (void)kl_core_json_str(worker->reply, worker->length, "result.status", status, sizeof(status));
        (void)kl_core_json_bool(worker->reply, worker->length, "result.position", &position);
        (void)kl_core_json_bool(worker->reply, worker->length, "result.annotations", &marks);
    }
    kl_worker_close(worker);
    app->reading_lease = lock_reading(app->worker_state);
    if (app->reading_lease < 0) app->auto_sync = NULL;
    else if (position || result != 1) app->auto_sync->refresh = 1;
    kl_annotations_load(&app->marks, app->position);
    printf("webdav_resume=%s position=%d annotations=%d elapsed_ms=%" PRIu64 "\n",
           status[0] ? status : interrupt ? "cancelled" : "fallback", position, marks,
           now ? now - (app->opening_deadline - OPENING_SYNC_MS) : 0);
    return 1;
}

typedef struct {
    kl_core_selection word;
    uint64_t edge_due;
    int handle, dx, dy, moved, edge, edge_turned, page_turned;
} selection_gesture;

static int selection_edge(const kl_core_reader *reader, int y) {
    if (y < reader->top) return -1;
    return y >= reader->height - reader->bottom;
}

static void update_device_status(reading *app, kl_core_device_status status) {
    status.bluetooth = -1;
    if (kl_core_device_status_equal(&app->device_status, &status)) return;
    app->device_status = status;
    app->status_dirty = 1;
    printf("reader status battery=%d charging=%d wifi=%d\n", status.battery, status.charging, status.wifi);
}

static void invalidate_status(reading *app) {
    /* A probe started before sleep or a switch can still hold the old state.
       A timeout in a current probe, in contrast, must count as a failed read. */
    app->discard_status = !kl_core_status_task_close(&app->status_task);
    app->next_status_check = 0;
}

static void update_wifi_status(reading *app) {
    invalidate_status(app);
    if (app->settings->wifi_known) {
        kl_core_device_status status = app->device_status;
        status.wifi = app->settings->wifi.status;
        update_device_status(app, status);
    }
}

static int poll_device_status(reading *app, int visible) {
    if (app->settings->wifi_task) return 0;
    uint64_t now = animation_clock();
    int changed = 0;
    if (app->status_task.pid) {
        kl_core_device_status status;
        int result = kl_core_status_task_poll(&app->status_task, &status);
        if (!result) return 0;
        if (app->discard_status) {
            app->discard_status = 0;
        } else {
            changed = kl_settings_wifi_sample(app->settings, result == 1 ? status.wifi : -1);
            unsigned retry = kl_settings_wifi_retry_ms(app->settings);
            app->next_status_check = now + (retry ? retry : 30000);
            if (result == 1) {
                // A failed property read is not evidence of a radio change.
                if (retry) status.wifi = app->device_status.wifi;
                update_device_status(app, status);
            }
        }
    }
    if (visible && now && now >= app->next_status_check &&
        kl_core_status_task_start(&app->status_task, "/proc/self/exe")) {
        changed |= kl_settings_wifi_sample(app->settings, -1);
        unsigned retry = kl_settings_wifi_retry_ms(app->settings);
        app->next_status_check = now + (retry ? retry : 30000);
    }
    return changed;
}

static int start_title_photo(reading *app) {
    const char *action = app->reader.opening_image_action;
    if (!action[0] || !app->book || app->current >= app->book->count) return 0;
    const kl_book *book = app->book;
    const kl_chapter *chapter = &book->chapters[app->current];
    char source[6 * sizeof(book->source) + 3], url[6 * KL_URL_CAP + 3], book_url[sizeof(url)], toc_url[sizeof(url)];
    char fields[KL_BOOK_FIELDS_CAP], token[6 * sizeof(app->reader.opening_image_action) + 3];
    if (kl_core_json_quote(book->source, source, sizeof(source)) < 0 ||
        kl_core_json_quote(chapter->url, url, sizeof(url)) < 0 ||
        kl_core_json_quote(book->book_url, book_url, sizeof(book_url)) < 0 ||
        kl_core_json_quote(book->toc_url, toc_url, sizeof(toc_url)) < 0 ||
        kl_book_script_fields(book, app->current, fields) ||
        kl_core_json_quote(action, token, sizeof(token)) < 0) return -1;
    char request[sizeof(source) + sizeof(url) + sizeof(book_url) + sizeof(toc_url) + sizeof(fields) + sizeof(token) + 160];
    int length = snprintf(request, sizeof(request),
                          "{\"op\":\"chapter_title_photo\",\"source\":%s,\"url\":%s,\"book_url\":%s,\"toc_url\":%s,"
                          "%s,\"action\":%s}",
                          source, url, book_url, toc_url, fields, token);
    if (length < 0 || (size_t)length >= sizeof(request) ||
        kl_worker_start(&app->title_photo_worker, app->program, app->worker_state, request, (size_t)length)) return -1;
    app->title_photo_deadline = animation_clock() + 9000;
    return 0;
}

static int poll_title_photo(reading *app) {
    kl_worker *worker = &app->title_photo_worker;
    if (!worker->pid) return 0;
    int status = kl_worker_poll(worker);
    if (!status && animation_clock() < app->title_photo_deadline) return 0;

    int ok;
    if (status == 1 && !kl_core_json_bool(worker->reply, worker->length, "ok", &ok) && ok) {
        if (!kl_core_json_has(worker->reply, worker->length, "result.chapterTitleImageBase64")) {
            kl_worker_close(worker);
            return 0;
        }
        app->title_photo = kl_chapter_title_image(worker, NULL);
    }
    if (!app->title_photo.pixels) {
        char code[40];
        int webview = status == 1 && !kl_core_json_str(worker->reply, worker->length, "errorCode", code, sizeof(code)) &&
                      !strcmp(code, "WEBVIEW_REQUIRED");
        app->title_photo_notice = webview ? "书源图片需要网页组件" : "书源图片加载失败";
    }
    kl_worker_close(worker);
    return 1;
}

static int read_pages_loop(reading *app, kl_core_eink *display, kl_core_input *input, int cover, int from_shelf, kl_power *power) {
    kl_core_reader *reader = &app->reader;
    reader_view view = READER_TEXT;
    if (kl_core_eink_reading_mode(display, 0, 0) ||
        kl_core_eink_clean_interval(display, kl_core_reader_refresh_pages(&reader->style)) ||
        paint(app, display, from_shelf, view, PAINT_SCENE)) return -1;
    if (!from_shelf) kl_confirm_app_update();
    enum { SELECT_HOLD_MS = 500, SELECT_EDGE_MS = 850 };
    int touched = 0;
    selection_gesture selection = {0};
    uint32_t x = 0, y = 0;
    uint64_t hold_deadline = 0;
    size_t toc_page = 0;
    reader_view find_parent = READER_MENU;
    unsigned pending_strip = 0;
    while (!stop) {
        if (!power->sleeping && !touched && view == READER_DIRECTORY && app->cached.active &&
            poll_cached_directory(app, toc_page, arrange_toc(app).row_count) &&
            paint_toc(app, display, toc_page, KL_CORE_EINK_UI)) return -1;
        if (pending_strip && !((view == READER_FIND && app->find.keyboard) ||
            (view == READER_MARKS && app->marks.keyboard))) pending_strip = 0;
        if (pending_strip && !kl_more_typing(input, &pending_strip)) {
            const kl_core_text_input *entry = view == READER_FIND ? &app->find.input : &app->marks.input;
            if (paint_input_strip(reader, display, entry)) return -1;
        }
        kl_core_event event;
        int background_layout = 0;
        if (!power->sleeping && !touched && !app->request_failed && view == READER_TEXT && app->book &&
            app->content && app->current < app->book->linear_count && !app->book->fixed_layout &&
            kl_reader_whole_progress() &&
            (!whole_layout_matches(app, reader->width, reader->height) ||
             (app->whole.measured < app->book->linear_count && pagination_cache_ready(app)))) {
            struct timespec now;
            background_layout = !app->whole.retry_at || (!clock_gettime(CLOCK_MONOTONIC, &now) &&
                                now.tv_sec >= app->whole.retry_at);
        }
        int active_work = app->worker.pid || app->cached.worker.pid || app->title_photo_worker.pid || app->shelf_open_worker.pid || app->status_task.pid ||
                          app->review_marks.worker.pid || app->comments.list.worker.pid || app->comments.thread.worker.pid ||
                          (app->auto_sync && app->auto_sync->worker.pid) ||
                          (app->downloads && app->downloads->active) || app->settings->wifi_task ||
                          app->settings->bluetooth_task || (app->local && (app->local->worker.pid || app->local->threaded)) ||
                          background_layout;
        int timeout = power->sleeping ? 5000 : active_work ? 100 : 1000;
        // The pipe can reach EOF just before waitpid observes the exit.
        // Do not pay a full polling interval between directory batches.
        if (!power->sleeping && !touched && view == READER_DIRECTORY &&
            app->cached.worker.pid && app->cached.worker.output < 0) timeout = 5;
        if (!power->sleeping && view == READER_FIND && app->find.scan.running && !touched)
            timeout = app->find.scan.worker.pid ? 80 : 0;
        if (!power->sleeping && display->animation.active) {
            uint64_t now = animation_clock(), due = display->animation.due_ms;
            if (!now) return -1;
            timeout = due > now ? (int)(due - now) : 0;
        } else if (!power->sleeping && app->local && app->local->opening &&
                   (app->local->threaded ? atomic_load(&app->local->done) : app->local->ready)) timeout = 0;
        uint64_t touch_due = hold_deadline ? hold_deadline : selection.edge_due;
        if (touch_due) {
            uint64_t now = animation_clock();
            uint64_t remaining = touch_due > now ? touch_due - now : 0;
            if (remaining < (uint64_t)timeout) timeout = (int)remaining;
        }
        int dragging = selection.handle || selection.word.active;
        int worker_fd = -1;
        if (!touched && !dragging && !display->animation.active) {
            if (view == READER_FIND && app->find.scan.worker.pid) worker_fd = app->find.scan.worker.output;
            else if (view == READER_DIRECTORY && app->cached.worker.pid) worker_fd = app->cached.worker.output;
            else if (app->worker.pid && !is_cache_job(app)) worker_fd = app->worker.output;
            else if (app->local && app->local->opening && app->local->worker.pid)
                worker_fd = app->local->worker.output;
        }
        if (app->opening_sync.pid) {
            uint64_t now = animation_clock();
            worker_fd = app->opening_sync.output;
            timeout = now && now < app->opening_deadline ? (int)(app->opening_deadline - now) : 0;
            // EOF can precede waitpid by a scheduler tick.
            if (worker_fd < 0 && timeout > 5) timeout = 5;
        }
        int rc = kl_power_wait(power, input, &event, pending_strip ? 0 : timeout, dragging, worker_fd);
        if (kl_cover_closed(cover)) stop = 1;
        if (stop) break;
        int power_event = kl_power_poll(power, rc, &event);
        if (power_event < 0) return -1;
        if (app->opening_sync.pid && !finish_opening_sync(app, rc || power_event)) continue;
        if (power_event) pending_strip = 0;
        if (power_event == 3) {
            (void)save_position(app);
            sync_sleep(app, power);
            stop = 1;
            break;
        }
        if (power_event || !display->animation.active)
            reading_tick(app, !power->sleeping && power_event != 2 && view == READER_TEXT &&
                              (!app->book || app->current != SIZE_MAX));
        if (power_event == 1) {
            touched = 0;
            hold_deadline = 0;
            selection = (selection_gesture){0};
            (void)save_position(app);
            reading_checkpoint(app);
            suspend_layout_workers(app);
            if (view == READER_FIND && app->find.scan.running) {
                kl_find_open(&app->find, KL_FIND_BOOK);
                app->find.notice = "休眠已暂停查找，按「查找」重新开始";
            }
            sync_sleep(app, power);
            kl_comments_suspend(&app->comments);
            kl_worker_close(&app->title_photo_worker);
            invalidate_status(app);
            if (app->review_marks.worker.pid) {
                kl_worker_close(&app->review_marks.worker);
                app->review_marks.attempted = 0;
            }
            if (app->job == CACHE_CHAPTER && app->worker.pid && !app->open_cached) {
                cancel_request(app);
                app->prefetch_attempted = 0;
            }
            int reading_page_visible = view == READER_TEXT && reader->layout.page_count &&
                                       (!app->book || app->current != SIZE_MAX) && !book_loading(app);
            if (kl_power_wallpaper(power, display, reader->chrome, app->wallpaper_cover,
                                   reading_page_visible ? KL_SLEEP_READING : KL_SLEEP_PLAIN)) return -1;
        }
        if (power->sleeping) continue;
        if (power_event == 2) {
            app->next_status_check = 0;
            app->settings->wifi_known = 0;
            app->settings->wifi_misses = 0;
            poll_device_status(app, view == READER_TEXT ||
                               (view == READER_SETTINGS && app->settings->page == KL_SETTINGS_DEVICE));
            touched = 0;
            kl_core_input_discard(input);
            kl_comments_resume(&app->comments, app->program);
            if (view == READER_DIRECTORY ? paint_toc(app, display, toc_page, KL_CORE_EINK_UI | KL_CORE_EINK_SCENE_UI) :
                paint(app, display, from_shelf, view, PAINT_SCENE)) return -1;
            continue;
        }
        if (rc < 0) {
            if (!input->sync_lost || kl_core_input_recover(input)) return -1;
            touched = 0;
            hold_deadline = 0;
            selection = (selection_gesture){0};
            if (view == READER_MARKS && (dragging || display->selection_fast) &&
                paint(app, display, from_shelf, view, PAINT_PANEL)) return -1;
            continue;
        }
        if (rc && event.type == KL_CORE_EV_ORIENTATION) {
            int rotated = kl_rotate_portrait(display, input, (unsigned)event.value);
            if (rotated < 0) return -1;
            if (rotated) {
                touched = 0;
                hold_deadline = 0;
                selection = (selection_gesture){0};
                int painted = view == READER_DIRECTORY ? paint_toc(app, display, toc_page, KL_CORE_EINK_UI | KL_CORE_EINK_SCENE_UI) :
                              paint(app, display, from_shelf, view, PAINT_SCENE);
                if (painted) return -1;
            }
            continue;
        }
        if (!rc && display->animation.active) {
            uint64_t now = animation_clock();
            if (!now || kl_core_eink_animation_tick(display, now) < 0) return -1;
        }
        /* Leave storage and background redraws out of sweeps and selection drags. */
        if (!display->animation.active && !dragging) {
            if (app->animation_position_pending &&
                save_presented_position(app, display, from_shelf, view, app->position_unsaved)) return -1;
            finish_shelf_open(app, 0);
            if (app->auto_sync && app->auto_sync->worker.pid) kl_auto_sync_poll(app->auto_sync, 0);
            int settings_changed = kl_settings_poll(app->settings);
            if (settings_changed & KL_SETTINGS_WIFI_CHANGED) update_wifi_status(app);
            if (settings_changed && view == READER_SETTINGS &&
                app->settings->page == KL_SETTINGS_DEVICE &&
                paint_settings_controls(app, display, from_shelf)) return -1;
            size_t previous_chapter = app->current;
            int opening_chapter = previous_chapter == SIZE_MAX;
            uint64_t document = reader->document_hash;
            uint64_t toc_hash = app->book ? app->book->toc_hash : 0;
            int filtering_cache = app->cached.active;
            int receipt = finish_request(app);
            if (filtering_cache && !app->cached.active) {
                touched = 0;
                toc_page = 0;
            }
            if (view == READER_FIND && receipt && (reader->document_hash != document ||
                previous_chapter != app->current || (app->book && app->book->toc_hash != toc_hash))) {
                // A pending refresh replaced the searched text. Never use offsets from the previous version.
                kl_find_open(&app->find, find_body(app) ? app->find.text : KL_FIND_TOC);
                app->find.notice = "内容已更新，请重新查找";
                touched = 0;
                if (receipt == DIRECTORY_REDRAW && paint_find(app, display, 1)) return -1;
            }
            if (view == READER_FIND && !rc && !touched &&
                kl_find_poll(&app->find, app->book, app->program, app->worker_state, animation_clock()) &&
                paint_find(app, display, 0)) return -1;
            kl_offline_state before_download = view == READER_MENU ? reader_offline_state(app) : KL_OFFLINE_NONE;
            if (app->downloads && !touched && kl_download_poll(app->downloads, !app->worker.pid && view != READER_COMMENTS) &&
                view == READER_DIRECTORY && !receipt && paint_toc(app, display, toc_page, KL_CORE_EINK_UI)) return -1;
            if (view == READER_MENU && before_download != reader_offline_state(app) &&
                paint(app, display, from_shelf, view, PAINT_REGIONAL)) return -1;
            if (receipt == OPEN_FIXED_PAGE) {
                close_title_photo(app);
                kl_fixed_book book = fixed_book(app);
                book.offline = reader_offline_state(app);
                book.download = reader_download_action;
                book.sync_sleep = sync_sleep;
                if (app->link_return && app->link_depth) {
                    book.link_view = app->link_history[--app->link_depth].fixed;
                    book.link_back = app->link_depth > 0;
                    printf("epub link=returned fixed=%zu\n", app->requested + 1);
                } else if (app->link_fragment) printf("epub link=opened fixed=%zu\n", app->requested + 1);
                clear_link_request(app);
                book.default_rotation = app->preferred_rotation;
                book.page_animation = reader->style.page_animation;
                if (!book.book->fixed_layout) {
                    book.progress_context = app;
                    book.poll_progress = fixed_poll_whole_pages;
                    book.whole_progress = fixed_whole_progress;
                }
                close_local_preload(app);
                if (app->content) {
                    kl_core_reader_style style = reader->style;
                    release_chapter(app);
                    if (open_reader_layout(app, NULL, 0, style, display->xres, display->yres)) return -1;
                }
                int result = kl_fixed_reader(&book, reader->chrome, display, input, power, app->auto_sync,
                    &stop, cover, from_shelf, app->wallpaper_cover, kl_core_reader_refresh_pages(&reader->style),
                    fixed_reading_tick, app);
                app->current = book.page;
                if (app->current != SIZE_MAX) record_shelf_open(app);
                if (result != KL_FIXED_OPEN_FLOW && result != KL_FIXED_RETURN_LINK && result != KL_FIXED_FOLLOW_LINK) {
                    free(book.link_fragment);
                    return result;
                }

                (void)kl_book_position(app->book, app->position, &app->resume);
                app->current = SIZE_MAX;
                app->prefetch_attempted = app->position_unsaved = 0;
                if (result == KL_FIXED_RETURN_LINK) return_epub_link(app);
                else if (result == KL_FIXED_FOLLOW_LINK) {
                    remember_link(app, book.page, 0, book.link_view);
                    (void)begin_chapter(app, book.next, 0);
                    app->link_fragment = book.link_fragment;
                    app->requested_entry = book.entry;
                }
                else {
                    (void)begin_chapter(app, book.next, book.direction);
                    app->requested_entry = book.entry;
                }
                view = READER_TEXT;
                touched = app->panel_top = 0;
                hold_deadline = 0;
                selection = (selection_gesture){0};
                kl_core_input_discard(input);
                if (kl_book_is_fixed(app->book, app->requested)) continue;
                if (reader->width != (int)display->xres || reader->height != (int)display->yres) return -1;
                if (kl_core_eink_reading_mode(display, 0, 0) ||
                    paint(app, display, from_shelf, view, PAINT_SCENE)) return -1;
                continue;
            }
            if (view == READER_NOTE && (reader->document_hash != document || app->note_index >= app->notes.reference_count))
                view = READER_TEXT;
            if ((view == READER_MARKS || view == READER_DICTIONARY) && reader->document_hash != document)
                view = READER_TEXT;
            if (view == READER_TITLE_IMAGE &&
                (app->current != previous_chapter || reader->document_hash != document || !reader->opening_image.pixels)) {
                close_title_photo(app);
                view = READER_TEXT;
            }
            const char *chapter_url = review_chapter(app);
            if (view == READER_COMMENTS && (!chapter_url || strcmp(chapter_url, app->comments.url) ||
                reader->document_hash != document)) {
                kl_comments_close(&app->comments);
                view = READER_TEXT;
            }
            int reveal_reviews = !app->hide_review_marks && kl_review_update(&app->review_marks, reader,
                                 (app->review_flags & 1) || kl_review_supported(chapter_url) ? chapter_url : NULL,
                                 app->program, app->worker_state, app->book, app->current,
                                 view == READER_TEXT && !rc && !touched && !app->worker.pid);
            if (receipt == OPEN_DIRECTORY) {
                view = READER_DIRECTORY;
                app->only_new = 0;
                toc_page = 0;
            } else if (receipt && view == READER_DIRECTORY) {
                size_t pages = toc_pages(app, arrange_toc(app).row_count);
                if (toc_page >= pages) toc_page = pages - 1;
            }
            if (receipt && view == READER_DIRECTORY &&
                paint_toc(app, display, toc_page, receipt == OPEN_DIRECTORY ? KL_CORE_EINK_UI | KL_CORE_EINK_SCENE_UI : KL_CORE_EINK_UI))
                return -1;
            if (receipt && receipt != DIRECTORY_REDRAW && view != READER_DIRECTORY) {
                /* Replace the loading page, including both chrome bands, in one MTK update. */
                int chapter_turn = !opening_chapter && app->direction && app->current != previous_chapter;
                if (chapter_turn && view == READER_TEXT && reader->style.page_animation)
                    kl_core_eink_animation_request(display, app->direction);
                reader_paint refresh = chapter_turn ? PAINT_TURN :
                    display->driver == KL_CORE_DRIVER_MTK && opening_chapter && app->current != SIZE_MAX ?
                    PAINT_CHAPTER_OPEN : PAINT_PAGE;
                if (paint(app, display, from_shelf, view, refresh)) return -1;
            }
            if (reveal_reviews && view == READER_TEXT && !receipt &&
                paint(app, display, from_shelf, view, PAINT_REGIONAL)) return -1;
            if (!touched && view == READER_COMMENTS && kl_comments_poll(&app->comments) &&
                paint(app, display, from_shelf, view, PAINT_PANEL)) return -1;
            if (!touched && view == READER_TITLE_IMAGE && poll_title_photo(app) &&
                paint(app, display, from_shelf, view, PAINT_SCENE)) return -1;
            if (!rc && !display->animation.active) {
                int text_visible = view == READER_TEXT && !book_loading(app) && !opening_failed(app);
                int device_visible = view == READER_SETTINGS && app->settings->page == KL_SETTINGS_DEVICE;
                if (!touched && poll_device_status(app, text_visible || device_visible) && device_visible &&
                    paint_settings_controls(app, display, from_shelf)) return -1;
                if (!touched && text_visible) {
                    int progress_changed = !app->worker.pid && !app->request_failed &&
                        poll_whole_pagination(app, reader->width, reader->height);
                    if ((progress_changed || app->status_dirty || time(NULL) / 60 != app->painted_minute) &&
                        paint(app, display, from_shelf, view, PAINT_CHROME)) return -1;
                }
                if (!receipt && !touched && !app->worker.pid && view != READER_COMMENTS) {
                    if (schedule_download(app) && view == READER_DIRECTORY &&
                        paint_toc(app, display, toc_page, KL_CORE_EINK_UI)) return -1;
                    if (view != READER_DIRECTORY && !app->worker.pid) prefetch_next(app);
                }
            }
        }
        int selection_started = 0;
        if (touched && hold_deadline && view == READER_TEXT &&
            (!rc || event.type == KL_CORE_EV_TOUCH_MOVE || event.type == KL_CORE_EV_TOUCH_UP) &&
            ((rc && event.at_ms) ? event.at_ms : animation_clock()) >= hold_deadline) {
            hold_deadline = 0;
            if (!kl_core_reader_marker_hit(reader, x, y) && !kl_core_reader_opening_image_hit(reader, (int)x, (int)y) &&
                kl_annotations_select(&app->marks, reader, (int)x, (int)y)) {
                selection.word = app->marks.selection;
                dragging = selection_started = 1;
                view = READER_MARKS;
                if (!rc && paint(app, display, from_shelf, view, PAINT_SELECTION_DRAG)) return -1;
            }
        }
        if (dragging && touched && selection.edge_due && view == READER_MARKS &&
            (!rc || (event.type == KL_CORE_EV_TOUCH_MOVE && selection_edge(reader, (int)event.y) == selection.edge)) &&
            animation_clock() >= selection.edge_due) {
            selection.edge_due = 0;
            int handle = selection.handle ? selection.handle : selection.edge < 0 ? 1 : 2;
            if (kl_annotations_turn(&app->marks, reader, selection.edge, handle)) {
                selection.handle = handle;
                selection.word = (kl_core_selection){0};
                selection.dx = selection.dy = 0;
                // Leaving the margin re-arms the turn and resumes dragging on this page.
                selection.edge_turned = selection.page_turned = 1;
                if (paint(app, display, from_shelf, view, PAINT_SELECTION_EDGE_TURN)) return -1;
                continue;
            }
        }
        if (!rc) continue;

        int direction = 0, tapped = 0, back = 0, released = 0;
        if (event.type == KL_CORE_EV_KEY && event.value == 1) {
            touched = 0;
            hold_deadline = 0;
            selection = (selection_gesture){0};
            if (event.code == KEY_BACK) back = 1;
            if (event.code == KEY_PAGEDOWN) direction = 1;
            if (event.code == KEY_PAGEUP) direction = -1;
            if (!back && !direction && view == READER_MARKS && (dragging || display->selection_fast) &&
                paint(app, display, from_shelf, view, PAINT_PANEL)) return -1;
        } else if (event.type == KL_CORE_EV_TOUCH_CANCEL) {
            touched = 0;
            hold_deadline = 0;
            selection = (selection_gesture){0};
            if (view == READER_MARKS && (dragging || display->selection_fast) &&
                paint(app, display, from_shelf, view, PAINT_PANEL)) return -1;
        } else if (event.type == KL_CORE_EV_TOUCH_DOWN) {
            touched = 1;
            x = event.x;
            y = event.y;
            selection = (selection_gesture){0};
            hold_deadline = view == READER_TEXT && !book_loading(app) && !opening_failed(app) ?
                            (event.at_ms ? event.at_ms : animation_clock()) + SELECT_HOLD_MS : 0;
            if (view == READER_MARKS && !app->marks.notice)
                selection.handle = kl_annotations_handle(&app->marks, reader, (int)x, (int)y,
                                                         &selection.dx, &selection.dy);
        } else if (view == READER_MARKS && dragging && touched &&
                   (event.type == KL_CORE_EV_TOUCH_MOVE || event.type == KL_CORE_EV_TOUCH_UP)) {
            int slop = kl_core_ui_unit(reader->width, 10);
            if (abs((int)event.x - (int)x) >= slop || abs((int)event.y - (int)y) >= slop)
                selection.moved = 1;
            int edge = selection_edge(reader, (int)event.y);
            if (event.type == KL_CORE_EV_TOUCH_MOVE && selection.moved && edge != selection.edge) {
                selection.edge = edge;
                selection.edge_turned = 0;
                selection.edge_due = edge ? animation_clock() + SELECT_EDGE_MS : 0;
            }
            int changed = selection.moved && !(selection.edge_turned && edge == selection.edge) &&
                kl_annotations_drag(&app->marks, reader, selection.handle,
                &selection.word, (int)event.x + selection.dx, (int)event.y + selection.dy);
            if (event.type == KL_CORE_EV_TOUCH_UP) {
                int page_turned = selection.page_turned;
                selection = (selection_gesture){0};
                touched = 0;
                if (paint(app, display, from_shelf, view, PAINT_PANEL)) return -1;
                if (page_turned) (void)save_position(app);
            } else if ((selection_started || changed) &&
                       paint(app, display, from_shelf, view, PAINT_SELECTION_DRAG)) return -1;
            continue;
        } else if (event.type == KL_CORE_EV_TOUCH_MOVE && touched) {
            if (abs((int)event.x - (int)x) >= 25 || abs((int)event.y - (int)y) >= 25)
                hold_deadline = 0;
            continue;
        } else if (event.type == KL_CORE_EV_TOUCH_UP && touched) {
            touched = 0;
            released = 1;
            int dx = (int)event.x - (int)x;
            int dy = (int)event.y - (int)y;
            tapped = abs(dx) < 30 && abs(dy) < 30;
            if ((view == READER_NOTE || view == READER_DICTIONARY) && dy >= 80 && abs(dx) < dy / 2 &&
                y >= (uint32_t)kl_reader_note_top(reader, view == READER_NOTE ? KL_NOTE_FOOTNOTE : app->dictionary_kind)) {
                view = READER_TEXT;
                if (paint(app, display, from_shelf, view, PAINT_PANEL)) return -1;
                continue;
            }
            hold_deadline = 0;
            uint32_t swipe_bottom = view == READER_MENU ? (uint32_t)kl_reader_menu_top(reader) : display->yres;
            uint32_t swipe_top = view == READER_COMMENTS ? (uint32_t)app->comments.top : (uint32_t)reader->top;
            if (!tapped && y >= swipe_top && event.y >= swipe_top &&
                y < swipe_bottom && event.y < swipe_bottom &&
                abs(dx) >= 80 && abs(dy) < abs(dx) / 2)
                direction = dx < 0 ? 1 : -1;
        }
        if (view == READER_TEXT && opening_failed(app)) {
            if (back) break;
            failure_layout layout = arrange_failure(app);
            failure_action action = tapped ? failure_hit(&layout, x, y) : direction ? OPEN_RETRY : OPEN_IGNORE;
            if (tapped && action != failure_hit(&layout, event.x, event.y)) continue;
            if (action == OPEN_LEAVE) break;
            if (action == OPEN_PICK) {
                if (show_directory(app, display, &view, &toc_page)) return -1;
            } else if (action == OPEN_RETRY && !failed_read_waiting(app, app->requested)) {
                request_chapter(app, app->requested, app->direction);
                if (paint(app, display, from_shelf, view, PAINT_PAGE)) return -1;
            }
            continue;
        }
        if (view == READER_TEXT && tapped && reading_match(app)) {
            kl_match_action choice = kl_reader_match_hit(reader->width, reader->height, (int)x, (int)y);
            kl_match_action up = kl_reader_match_hit(reader->width, reader->height, (int)event.x, (int)event.y);
            if (choice != up && (choice || up)) continue;
            if (choice == KL_MATCH_LIST || (choice == KL_MATCH_NEXT && app->find.scan.current == app->find.count &&
                !app->find.notice && app->find.scan.scanned < app->book->linear_count)) {
                if (!kl_find_resume(&app->find, app->book, reader)) continue;
                find_parent = READER_TEXT;
                view = READER_FIND;
                if (paint_find(app, display, 1)) return -1;
                continue;
            }
            if (choice == KL_MATCH_PREVIOUS || choice == KL_MATCH_NEXT) {
                size_t current = app->find.scan.current;
                if (choice == KL_MATCH_PREVIOUS && current <= 1) continue;
                if (!kl_find_select(&app->find, choice == KL_MATCH_NEXT ? current : current - 2)) continue;
                open_text_match(app, app->find.selected.start);
                if (paint(app, display, from_shelf, view, PAINT_PAGE)) return -1;
                continue;
            }
            if (choice == KL_MATCH_RETURN) {
                return_epub_link(app);
                if (paint(app, display, from_shelf, view, PAINT_SCENE)) return -1;
                continue;
            }
        }
        int link_back = tapped &&
            kl_reader_link_back_hit(reader->width, reader->height, (int)x, (int)y) &&
            kl_reader_link_back_hit(reader->width, reader->height, (int)event.x, (int)event.y);
        if (view == READER_TEXT && app->link_depth && (back || link_back)) {
            return_epub_link(app);
            if (paint(app, display, from_shelf, view, PAINT_SCENE)) return -1;
            continue;
        }
        if (view == READER_TEXT && book_loading(app)) {
            if (back) break;
            continue;
        }
        if (view == READER_TITLE_IMAGE) {
            if (back || tapped) {
                close_title_photo(app);
                view = READER_TEXT;
                if (paint(app, display, from_shelf, view, PAINT_SCENE)) return -1;
            }
            continue;
        }
        if (view == READER_COMMENTS) {
            if (back) kl_comments_back(&app->comments);
            else if (tapped) kl_comments_tap(&app->comments, app->program, app->worker_state, display, (int)x, (int)y);
            else if (direction) kl_comments_turn(&app->comments, app->program, app->worker_state, direction);
            if (!app->comments.active) view = READER_TEXT;
            if ((back || tapped || direction) && paint(app, display, from_shelf, view, PAINT_PANEL)) return -1;
            continue;
        }
        if (view == READER_MARKS) {
            int selected_text = app->marks.view == KL_MARKS_SELECT;
            if (selected_text && direction && !back) {
                int turned = kl_annotations_turn(&app->marks, reader, direction, direction < 0 ? 1 : 2);
                if ((turned || dragging || display->selection_fast) &&
                    paint(app, display, from_shelf, view, turned ? PAINT_SELECTION_TURN : PAINT_PANEL)) return -1;
                if (turned) (void)save_position(app);
                continue;
            }
            int editing_note = app->marks.view == KL_MARKS_EDIT && app->marks.keyboard;
            kl_marks_action action = back ? kl_annotations_back(&app->marks) : tapped || direction ?
                kl_annotations_tap(&app->marks, reader, review_chapter(app),
                                   tapped ? (int)x : -1, tapped ? (int)y : -1, direction) : KL_MARKS_IDLE;
            if (action == KL_MARKS_IDLE) continue;
            if (action == KL_MARKS_STRIP && display->render_buffer && display->shown_buffer && !display->rgb_shown.width) {
                if (!pending_strip) pending_strip = 1;
                continue;
            }
            pending_strip = 0;
            // A note editor covers only the lower part of the book. Reuse the
            // unchanged page and keep typing on the same UI refresh path.
            if (editing_note && action == KL_MARKS_DRAW && app->marks.view == KL_MARKS_EDIT &&
                app->marks.keyboard && display->render_buffer && display->shown_buffer && !display->rgb_shown.width) {
                memcpy(display->render_buffer, display->shown_buffer, (size_t)display->line_length * reader->height);
                if (kl_annotations_draw(&app->marks, reader, display, app->book) ||
                    kl_core_eink_present(display, KL_CORE_EINK_UI | KL_CORE_EINK_TEXT_ENTRY, 0)) return -1;
                continue;
            }
            if (action == KL_MARKS_FIND) {
                find_parent = READER_TEXT;
                view = READER_FIND;
                app->highlight_end = 0;
                kl_find_from_selection(&app->find, app->book, reader, &app->marks.input);
                if (paint_find(app, display, 1)) return -1;
                continue;
            }
            if (action == KL_MARKS_EXPORT_MD || action == KL_MARKS_EXPORT_TXT) {
                int markdown = action == KL_MARKS_EXPORT_MD;
                int failed = kl_annotations_export(&app->marks, app->book, getenv("KL_INBOX"), markdown);
                app->marks.export_notice = failed ? "导出失败，请检查存储空间" :
                    app->marks.damaged_original ? "已导出至 exports" :
                    markdown ? "已导出至 exports 目录（MD）" : "已导出至 exports 目录（TXT）";
            }
            if (action == KL_MARKS_OPEN) {
                if (jump_annotation(app)) action = KL_MARKS_CLOSE;
                else app->marks.notice = "原文位置已变化";
            }
            if (action == KL_MARKS_CLOSE) view = READER_TEXT;
            if (action == KL_MARKS_LOOKUP) {
                int found = kl_dictionary_lookup(app->dictionary, app->worker_state, reader,
                                                 &app->marks.selection, app->shelf_title, &app->word);
                app->dictionary_kind = KL_NOTE_DICTIONARY;
                snprintf(app->dictionary_title,sizeof(app->dictionary_title),"词典  %s",app->word.term);
                if (found > 0)
                    app->dictionary_kind = app->word.saved ? KL_NOTE_SAVED_WORD :
                                           app->word.manual ? KL_NOTE_ADD_WORD : KL_NOTE_RETRY_WORD;
                else
                    snprintf(app->word.meaning, sizeof(app->word.meaning), "%s",
                             found < 0 ? "无法读取词库。" : "词库中没有这个词条。");
                app->note_page = app->note_pages = 0;
                view = READER_DICTIONARY;
                printf("reader dictionary=%s\n", found > 0 ? "found" : "unavailable");
            }
            if (paint(app, display, from_shelf, view,
                      selected_text && view == READER_TEXT ? PAINT_REGIONAL : PAINT_PANEL)) return -1;
            continue;
        }
        if (view == READER_NOTE || view == READER_DICTIONARY) {
            kl_note_action action = back ? KL_NOTE_CLOSE : KL_NOTE_NONE;
            if (tapped) {
                kl_note_kind kind = view == READER_NOTE ? KL_NOTE_FOOTNOTE : app->dictionary_kind;
                action = kl_reader_note_hit(reader, kind, (int)x, (int)y);
                if (action != kl_reader_note_hit(reader, kind, (int)event.x, (int)event.y)) action = KL_NOTE_NONE;
            }
            if (action == KL_NOTE_CLOSE) view = READER_TEXT;
            else if (action == KL_NOTE_SAVE && view == READER_DICTIONARY)
                app->dictionary_kind = kl_word_store(app->worker_state,&app->word) ? KL_NOTE_RETRY_WORD : KL_NOTE_SAVED_WORD;
            else if ((action == KL_NOTE_PREVIOUS || direction < 0) && app->note_page) app->note_page--;
            else if ((action == KL_NOTE_NEXT || direction > 0) && app->note_page + 1 < app->note_pages) app->note_page++;
            else continue;
            if (paint(app, display, from_shelf, view, PAINT_PANEL)) return -1;
            continue;
        }
        if (view == READER_FIND) {
            if (!back && !tapped && !direction) continue;
            size_t target;
            kl_find_action action = kl_find_event(&app->find, app->book, find_body(app),
                reader->width, reader->height, tapped ? (int)x : -1, tapped ? (int)y : -1, direction, back, &target);
            if (action == KL_FIND_IDLE) continue;
            if (action == KL_FIND_STRIP && display->render_buffer && display->shown_buffer) {
                if (!pending_strip) pending_strip = 1;
                continue;
            }
            pending_strip = 0;
            if (action == KL_FIND_OPEN) {
                close_cached_directory(&app->cached);
                if (app->find.text) open_text_match(app, target);
                else open_directory_entry(app, target, 1);
                view = READER_TEXT;
            } else if (action == KL_FIND_CANCEL) {
                if (!app->find.scan.current) app->highlight_end = 0;
                view = find_parent;
            }
            if (view == READER_DIRECTORY ? paint_toc(app, display, toc_page, KL_CORE_EINK_UI | KL_CORE_EINK_SCENE_UI) :
                paint(app, display, from_shelf, view, view == READER_FIND ? PAINT_PANEL : PAINT_SCENE)) return -1;
            continue;
        }
        if (view == READER_DIRECTORY) {
            toc_layout layout = arrange_toc(app);
            if (tapped && toc_contains(layout.find, x, y)) {
                kl_worker_close(&app->cached.worker);
                find_parent = view;
                view = READER_FIND;
                kl_find_open(&app->find, 0);
                if (paint_find(app, display, 1)) return -1;
                continue;
            }
            if (back || (tapped && toc_contains(layout.close, x, y))) {
                close_cached_directory(&app->cached);
                if (app->job == REFRESH_CHAPTER) cancel_request(app);
                view = READER_TEXT;
                if (paint(app, display, from_shelf, view, PAINT_SCENE)) return -1;
                continue;
            }
            if (tapped && toc_contains(layout.download, x, y)) {
                toggle_download(app, app->only_new);
                if (paint_toc(app, display, toc_page, KL_CORE_EINK_UI)) return -1;
                continue;
            }
            if (tapped && (toc_contains(layout.update, x, y) || toc_contains(layout.refresh, x, y))) {
                if (app->cached.active) toc_page = toggle_cached(app, toc_page, layout.row_count);
                start_refresh(app, toc_contains(layout.update, x, y) ? REFRESH_TOC : REFRESH_CHAPTER);
                if (paint_toc(app, display, toc_page, KL_CORE_EINK_UI)) return -1;
                continue;
            }
            if (tapped && toc_contains(layout.updates, x, y)) {
                toc_page = toggle_updates(app, layout.row_count);
                if (paint_toc(app, display, toc_page, KL_CORE_EINK_UI)) return -1;
                continue;
            }
            if (tapped && toc_contains(layout.offline, x, y)) {
                toc_page = toggle_cached(app, toc_page, layout.row_count);
                if (paint_toc(app, display, toc_page, KL_CORE_EINK_UI)) return -1;
                continue;
            }
            if (tapped && app->cached.failed && toc_contains(layout.notice, x, y)) {
                app->cached.failed = 0;
                if (paint_toc(app, display, toc_page, KL_CORE_EINK_UI)) return -1;
                continue;
            }
            if (tapped && toc_contains(layout.rows, x, y)) {
                size_t row = toc_page * layout.row_count + (y - (uint32_t)layout.rows.y) / (uint32_t)layout.row_height;
                size_t raw = directory_entry(app, row);
                if (raw != SIZE_MAX) {
                    const kl_toc_entry *entry = app->book->navigation_count ? &app->book->navigation[raw] : NULL;
                    if (kl_toc_has_children(app->book, raw)) {
                        int edge = layout.rows.x + kl_core_ui_unit(layout.scale, 24) +
                                   (int)entry->depth * kl_core_ui_unit(layout.scale, 26) + kl_toc_disclosure_width(layout.scale);
                        if (entry->chapter == SIZE_MAX || (int)x < edge) {
                            kl_toc_toggle(app->book, raw);
                            if (paint_toc(app, display, toc_page, KL_CORE_EINK_UI)) return -1;
                            continue;
                        }
                    }
                    if (!open_directory_entry(app, raw, 0)) continue;
                    view = READER_TEXT;
                    if (paint(app, display, from_shelf, view, PAINT_SCENE)) return -1;
                }
                continue;
            }
            if (tapped && toc_contains(layout.previous, x, y)) direction = -1;
            if (tapped && toc_contains(layout.next, x, y)) direction = 1;
            size_t old = toc_page;
            if (direction < 0 && toc_page) toc_page--;
            if (direction > 0 && toc_page + 1 < toc_pages(app, layout.row_count)) toc_page++;
            if (toc_page != old && paint_toc(app, display, toc_page, KL_CORE_EINK_UI)) return -1;
            continue;
        }
        if (view == READER_SETTINGS) {
            kl_settings_result action = KL_SETTINGS_NONE;
            if (released || back) {
                action = kl_settings_touch(app->settings,reader,display,input,back ? 0 : (int)x,back ? -1 : (int)y,
                                           back ? 0 : (int)event.x,back ? -1 : (int)event.y,tapped || back);
            }
            if (action == KL_SETTINGS_NONE) continue;
            if (action == KL_SETTINGS_FAILED) return -1;
            if (action == KL_SETTINGS_WIFI_RETRY) {
                app->next_status_check = 0;
                poll_device_status(app, 1);
            }
            if (action == KL_SETTINGS_BACK) view = READER_MENU;
            if (action == KL_SETTINGS_LAYOUT || action == KL_SETTINGS_READER_OPTIONS) {
                if (action == KL_SETTINGS_LAYOUT) {
                    app->layout_revision++;
                    if (app->book && !strcmp(app->book->source, KL_LOCAL_SOURCE)) app->prefetch_attempted = 0;
                }
                app->custom_style = 1;
                int style_saved = app->style_path ? kl_core_reader_style_save(app->style_path,&reader->style) : 0;
                int position_saved = action == KL_SETTINGS_LAYOUT ? save_position(app) : 0;
                if (style_saved || position_saved)
                    app->settings->notice = "设置保存失败，请检查可用空间";
            }
            if (action == KL_SETTINGS_ROTATED) {
                app->preferred_rotation = display->landscape;
                if (app->book && !strcmp(app->book->source, KL_LOCAL_SOURCE)) app->prefetch_attempted = 0;
            }
            int redraw = action == KL_SETTINGS_ROTATED ? paint(app, display, from_shelf, view, PAINT_SCENE) :
                         action == KL_SETTINGS_LAYOUT ? paint(app, display, from_shelf, view, PAINT_PAGE) :
                         action == KL_SETTINGS_BACK ? paint(app, display, from_shelf, view, PAINT_MENU_OPEN) :
                         paint_settings_controls(app, display, from_shelf);
            if (redraw) return -1;
            continue;
        }
        int menu_closed = 0;
        if (view == READER_MENU) {
            int directory = app->book && app->book->count > 0;
            kl_offline_state offline = reader_offline_state(app);
            kl_menu_action action = back ? KL_MENU_CLOSE : KL_MENU_NONE;
            if (tapped) {
                action = kl_reader_menu_hit(reader, (int)x, (int)y, directory, offline);
                if (action != kl_reader_menu_hit(reader, (int)event.x, (int)event.y, directory, offline))
                    action = KL_MENU_NONE;
            }
            if (action == KL_MENU_LEAVE) break;
            if (action == KL_MENU_DOWNLOAD) {
                if (reader_download_action(app) != offline) {
                    if (paint(app, display, from_shelf, view, PAINT_REGIONAL)) return -1;
                } else if (offline == KL_OFFLINE_AVAILABLE && (app->reader.status_message || app->download_problem)) {
                    if (app->download_problem) app->reader.status_message = app->download_problem;
                    view = READER_TEXT;
                    if (paint(app, display, from_shelf, view, PAINT_MENU_CLOSE)) return -1;
                }
                continue;
            }
            if (action == KL_MENU_BOOKMARK) {
                if (kl_annotations_toggle_bookmark(&app->marks, reader, review_chapter(app))) {
                    kl_annotations_list(&app->marks);
                    if (!app->marks.damaged_original) app->marks.notice = "书签保存失败";
                    view = READER_MARKS;
                } else {
                    puts("reader annotation=bookmark");
                    view = READER_TEXT;
                }
                if (paint(app, display, from_shelf, view, view == READER_TEXT ? PAINT_MENU_CLOSE : PAINT_PANEL)) return -1;
                continue;
            }
            if (action == KL_MENU_MARKS) {
                kl_annotations_list(&app->marks);
                view = READER_MARKS;
                if (paint(app, display, from_shelf, view, PAINT_PANEL)) return -1;
                continue;
            }
            if (action == KL_MENU_SCRIPT) {
                if (toggle_script(app)) reader->status_message = "未能切换正文显示";
                view = READER_TEXT;
                if (paint(app, display, from_shelf, view, PAINT_MENU_CLOSE)) return -1;
                continue;
            }
            if (action == KL_MENU_REVIEW_MARKS) {
                int hidden = !app->hide_review_marks;
                if (kl_review_marks_save(app->review_pref, hidden)) {
                    reader->status_message = "段评设置保存失败";
                    view = READER_TEXT;
                } else {
                    app->hide_review_marks = hidden;
                    if (hidden && app->review_marks.worker.pid) {
                        kl_worker_close(&app->review_marks.worker);
                        app->review_marks.attempted = 0;
                    }
                    printf("review_marks_hidden=%d\n", hidden);
                }
                if (paint(app, display, from_shelf, view, view == READER_MENU ? PAINT_REGIONAL : PAINT_MENU_CLOSE)) return -1;
                continue;
            }
            if (action == KL_MENU_TYPE || action == KL_MENU_DEVICE) {
                kl_settings_open(app->settings, action == KL_MENU_TYPE ? KL_SETTINGS_TYPE : KL_SETTINGS_DEVICE,
                                 app->font);
                if (action == KL_MENU_DEVICE) {
                    if (animation_clock() >= app->next_status_check) app->settings->wifi_known = 0;
                    app->next_status_check = 0;
                    poll_device_status(app, 1);
                }
                view = READER_SETTINGS;
                if (paint(app, display, from_shelf, view, PAINT_REGIONAL)) return -1;
                continue;
            }
            if (action == KL_MENU_FIND) {
                find_parent = view;
                view = READER_FIND;
                if (!reading_match(app) || !kl_find_resume(&app->find, app->book, reader))
                    kl_find_open(&app->find, find_body(app) != NULL);
                if (paint_find(app, display, 1)) return -1;
                continue;
            }
            if (action == KL_MENU_DIRECTORY) {
                if (show_directory(app, display, &view, &toc_page)) return -1;
                continue;
            }
            if (action == KL_MENU_CLOSE || direction) {
                view = READER_TEXT;
                menu_closed = 1;
            } else continue;
        } else {
            if (back) break;
            if (tapped && !(app->worker.pid && (app->job == READ_CHAPTER || app->open_cached)) &&
                !(app->local && app->local->opening)) {
                if (kl_core_reader_opening_image_hit(reader, (int)x, (int)y) &&
                    kl_core_reader_opening_image_hit(reader, (int)event.x, (int)event.y)) {
                    if (start_title_photo(app)) app->title_photo_notice = "书源图片加载失败";
                    view = READER_TITLE_IMAGE;
                    if (paint(app, display, from_shelf, view, PAINT_SCENE)) return -1;
                    continue;
                }
                if (open_note(app, (int)x, (int)y, (int)event.x, (int)event.y)) {
                    view = READER_NOTE;
                    if (paint(app, display, from_shelf, view, PAINT_PANEL)) return -1;
                    continue;
                }
                if (open_epub_link(app, (int)x, (int)y, (int)event.x, (int)event.y)) {
                    if (paint(app, display, from_shelf, view, PAINT_SCENE)) return -1;
                    continue;
                }
                if (kl_annotations_pick(&app->marks, reader, review_chapter(app), (int)x, (int)y)) {
                    view = READER_MARKS;
                    if (paint(app, display, from_shelf, view, PAINT_PANEL)) return -1;
                    continue;
                }
                const kl_review_mark *paragraph = NULL, *released = NULL;
                if (!app->hide_review_marks) {
                    paragraph = kl_review_mark_hit(&app->review_marks, reader, (int)x, (int)y);
                    released = kl_review_mark_hit(&app->review_marks, reader, (int)event.x, (int)event.y);
                }
                int chapter = chapter_review_available(app) && kl_reader_chapter_review_hit(reader, (int)x, (int)y) &&
                              kl_reader_chapter_review_hit(reader, (int)event.x, (int)event.y);
                if (chapter || ((paragraph || released) && (!paragraph || !released || paragraph == released))) {
                    kl_comments_open(&app->comments, app->program, app->worker_state, review_chapter(app),
                                     "本章评论", chapter ? NULL : paragraph ? paragraph : released, kl_reader_original(reader).text, app->book);
                    view = READER_COMMENTS;
                    if (paint(app, display, from_shelf, view, PAINT_SCENE)) return -1;
                    continue;
                }
            }
            if (tapped && kl_reader_menu_trigger(reader, (int)x, (int)y) &&
                kl_reader_menu_trigger(reader, (int)event.x, (int)event.y)) {
                view = READER_MENU;
                if (paint(app, display, from_shelf, view, PAINT_MENU_OPEN)) return -1;
                continue;
            }
            if (tapped && y >= (uint32_t)reader->top && event.y >= (uint32_t)reader->top) {
                uint32_t footer = (uint32_t)(reader->height - reader->bottom);
                if (y >= footer || event.y >= footer) {
                    if (app->request_failed && y >= footer && event.y >= footer) {
                        if (failed_read_waiting(app, app->requested)) continue;
                        request_chapter(app, app->requested, app->direction);
                        if (paint(app, display, from_shelf, view, PAINT_PAGE)) return -1;
                    } else if (y >= footer && event.y >= footer && reader->layout.page_count &&
                               (!app->book || app->current < app->book->linear_count) &&
                               x >= 2 * display->xres / 3 && event.x >= 2 * display->xres / 3) {
                        kl_reader_toggle_progress();
                        app->whole.retry_at = 0;
                        app->whole.waiting_for_cache = 0;
                        if (paint(app, display, from_shelf, view, PAINT_PANEL)) return -1;
                    }
                    continue;
                }
                direction = kl_reader_tap_direction(display->xres, x, event.x, app->settings->left_tap_next,
                                                    app->book && app->book->fixed_rtl);
            }
        }
        if (event.type == KL_CORE_EV_TOUCH_UP && app->book && app->book->fixed_rtl) direction = -direction;
        int blocked = (app->worker.pid && (app->job == READ_CHAPTER || app->open_cached)) ||
                      (app->local && app->local->opening);
        size_t previous_page = reader->page;
        int changed = direction && !blocked ? turn_page(app, direction) : 0;
        if (changed < 0) return -1;
        if (changed) {
            app->highlight_end = 0;
            kl_find_clear_scan(&app->find);
            int turn = reader->page != previous_page ? direction : 0;
            if (paint_page_and_save(app, display, from_shelf, view, turn, menu_closed)) return -1;
        } else if (menu_closed && paint(app, display, from_shelf, view, PAINT_MENU_CLOSE)) return -1;
    }
    close_cached_directory(&app->cached);
    cancel_request(app);
    (void)save_position(app);
    return 0;
}

static int read_pages(reading *app, kl_core_eink *display, kl_core_input *input, int cover, int from_shelf, kl_power *power) {
    if (app->reader.style.page_animation && kl_core_eink_buffered(display))
        fputs("reader page animation buffers unavailable\n", stderr);
    kl_settings_menu settings = {.style_path = app->style_path};
    kl_settings_load_taps(&settings);
    app->hide_review_marks = kl_review_marks_hidden(app->review_pref);
    app->settings = &settings;
    app->display = display;
    app->input = input;
    app->preferred_rotation = display->landscape;
    kl_core_device_status_init(&app->device_status);
    app->next_status_check = 0;
    if (!app->opening_sync.pid) kl_annotations_load(&app->marks, app->position);
    if (!app->book) kl_annotations_capture_anchors(&app->marks, &app->reader, NULL);
    int result = read_pages_loop(app,display,input,cover,from_shelf,power);
    close_title_photo(app);
    const struct timespec status_wait = {.tv_nsec = 1000000};
    while (!kl_core_status_task_close(&app->status_task)) nanosleep(&status_wait, NULL);
    if (app->animation_position_pending) (void)save_position(app);
    reading_checkpoint(app);
    kl_worker_close(&app->review_marks.worker);
    kl_comments_close(&app->comments);
    finish_shelf_open(app, 1);
    kl_find_clear_scan(&app->find);
    kl_settings_close(&settings);
    kl_annotations_free(&app->marks);
    app->annotation_jump = 0;
    app->settings = NULL;
    if (display->landscape) {
        if (kl_core_eink_landscape(display,0) < 0) return -1;
        input->landscape = 0;
        kl_core_input_discard(input);
    }
    return result;
}

static int lock_session_file(const char *state, const char *name, int mode) {
    char path[1024];
    int length = snprintf(path, sizeof(path), "%s/%s", state, name);
    if (length <= 0 || (size_t)length >= sizeof(path)) return -1;
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    while (flock(fd, mode)) {
        if (errno == EINTR && !stop) continue;
        close(fd);
        return -1;
    }
    return fd;
}

static int lock_reading(const char *state) {
    return lock_session_file(state, "kindle-reading.lock", LOCK_EX);
}

static int lock_maintenance_shared(const char *state) {
    /* Keep the root in sync with the worker for both device and test layouts. */
    const char suffix[] = "data/source-state";
    size_t length = strlen(state), n = sizeof(suffix) - 1;
    int standard = length >= n && (length == n || state[length-n-1] == '/') &&
                   !strcmp(state + length - n, suffix);
    return lock_session_file(state, standard ? "../../.kindle-maintenance.lock" : ".kindle-maintenance.lock",
                             LOCK_SH | LOCK_NB);
}

static int run_library(reading *app, kl_core_eink *display, kl_core_input *input, int cover, kl_auto_sync *sync, kl_power *power) {
    kl_shelf_cache *cache = kl_shelf_cache_create();
    if (!cache) return -1;
    int opening = 1;
    int result = 0;
    kl_downloads downloads = {.program = app->program, .state = app->worker_state, .progress = app->position};
    while (!stop) {
        kl_selection selected;
        result = kl_library_run(display, input, app->font, app->menu_font, app->program, app->worker_state,
                                app->inbox, app->position, &stop, cover, opening, sync, power, cache, &downloads, &selected);
        opening = 0;
        if (result <= 0) break;
        char position[1024];
        if (kl_book_position_path(position, sizeof(position), app->position, selected.id, selected.binding)) {
            result = -1;
            break;
        }
        /* Restore replaces data/ (including the reading lease). Hold the
           worker's stable shared lock even while sync releases that lease. */
        int maintenance = lock_maintenance_shared(app->worker_state);
        if (maintenance < 0) continue;
        kl_book book = {0};
        memcpy(book.source, selected.source, sizeof(book.source));
        memcpy(book.reading_name, selected.title, sizeof(book.reading_name));
        memcpy(book.reading_author, selected.author, sizeof(book.reading_author));
        memcpy(book.book_url, selected.book_url, sizeof(book.book_url));
        memcpy(book.toc_url, selected.toc, sizeof(book.toc_url));
        reading opened = {.font = app->font,
                          .menu_font = app->menu_font, .style_path = app->style_path, .ppi = app->ppi,
                          .review_pref = app->review_pref, .script_pref = app->script_pref, .dictionary = app->dictionary,
                          .position = position, .program = app->program, .worker_state = app->worker_state,
                          .book = &book, .shelf_id = selected.id, .shelf_title = selected.title,
                          .shelf_binding = selected.binding,
                          .downloads = &downloads,
                          .cloud_book = selected.cloud, .reading_lease = -1,
                          .wallpaper_cover = selected.cover_file,
                          .auto_sync = sync};
        uint64_t started = animation_clock();
        if (started && kl_auto_sync_open(sync, &selected, &opened.opening_sync)) {
            opened.opening_deadline = started + OPENING_SYNC_MS;
        } else {
            opened.reading_lease = lock_reading(app->worker_state);
            if (opened.reading_lease < 0) opened.auto_sync = NULL;
        }
        kl_core_input_discard(input);
        (void)reader_download(&opened, 0);
        result = open_reading(&opened, NULL, 0, display->xres, display->yres);
        if (!result) result = read_pages(&opened, display, input, cover, 1, power);
        kl_worker_close(&opened.opening_sync);
        if (!result && opened.shelf_open_recorded)
            kl_shelf_cache_mark_opened(cache, &selected, book.new_count);
        close_reading(&opened);
        kl_book_close(&book);
        if (opened.reading_lease >= 0) close(opened.reading_lease);
        close(maintenance);
        if (result) break;
        sync->returned_to_shelf = 1;
        kl_core_input_discard(input);
    }
    kl_shelf_cache_close(cache);
    kl_download_close(&downloads);
    return result;
}

static int run_reader(reading *app, const char *text, size_t length, const char *output) {
    (void)output;
    const char *model = getenv("KL_CORE_DEVICE_MODEL");
    if (!model || !getenv("KL_CORE_EINK_DRIVER")) {
        fputs("the Kindle session must provide its preflight model and display driver\n", stderr);
        return -1;
    }
    app->ppi = kl_core_device_model_ppi(model);
    if (!app->ppi) app->ppi = 300;
    FILE *script = app->script_pref ? fopen(app->script_pref, "r") : NULL;
    if (script) {
        kl_set_simplified(fgetc(script) == '1' && fgetc(script) == '\n');
        fclose(script);
    }
    struct sigaction action = {.sa_handler = terminate};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGTERM, &action, NULL) || sigaction(SIGINT, &action, NULL)) return -1;
    kl_core_eink display;
    if (kl_core_eink_open(&display)) return -1;
    // Native swipe waits were slow on PW5 and Basic 2022. Scribe 2025 and
    // Scribe Colorsoft hit pipeline timeouts. Use segmented updates on these panels.
    if (display.driver == KL_CORE_DRIVER_MTK &&
        (!strcmp(model, "Paperwhite5") || !strcmp(model, "Basic2022") ||
         !strcmp(model, "Scribe2025") || !strcmp(model, "ScribeColorsoft")))
        display.native_swipe = 0;
    int buffered = !kl_core_eink_buffered(&display);
    if (!buffered && display.bpp == 32) {
        fputs("32-bit display requires grayscale render buffers\n", stderr);
        kl_core_eink_close(&display);
        return -1;
    }
    display.defer_text = buffered && display.driver == KL_CORE_DRIVER_CLASSIC && !strcmp(model, "Paperwhite3");
    kl_core_input input;
    if (kl_core_input_open(&input, display.xres, display.yres)) {
        kl_core_eink_close(&display);
        return -1;
    }
    kl_core_input_orientation(&input, model, display.rotation);
    const char *cover_state = getenv("KL_COVER_STATE");
    int cover = cover_state && *cover_state ? open(cover_state, O_RDONLY | O_CLOEXEC) : -1;
    kl_power power = {0};
    int result = input.orientation_pending ? kl_rotate_portrait(&display, &input, (unsigned)input.orientation_value) : 0;
    if (result >= 0) result = kl_power_open(&power, app->worker_state, getenv("KL_INBOX"));
    if (result >= 0 && app->inbox) {
        kl_auto_sync sync = {.program = app->program, .state = app->worker_state,
                             .inbox = app->inbox, .progress = app->position};
        result = run_library(app, &display, &input, cover, &sync, &power);
        kl_worker_close(&sync.worker);
        kl_worker_close(&sync.originals_worker);
    } else if (result >= 0) {
        result = open_reading(app, text, length, display.xres, display.yres);
        if (!result) result = read_pages(app, &display, &input, cover, 0, &power);
    }
    kl_core_power_close(&power.system);
    if (cover >= 0) close(cover);
    kl_core_input_close(&input);
    if (kl_core_eink_flush(&display)) result = -1;
    kl_core_eink_close(&display);
    return result;
}
#endif

int main(int argc, char **argv) {
#ifdef KL_DEVICE
    int helper = kl_core_status_helper(argc, argv);
    if (helper >= 0) return helper;
#endif
    setvbuf(stdout, NULL, _IOLBF, 0);
    reading app = {0};
    kl_book book = {0};
    const char *output = NULL;
    char *text = NULL;
    size_t length = 0;
    app.style_path = getenv("KL_READER_STYLE");
    app.menu_font = getenv("KL_MENU_FONT");
#ifdef KL_DEVICE
    char menu_path[512];
    app.menu_font = kl_core_font_catalog_menu(KL_CORE_SHARED_FONT_ROOT,
        app.menu_font && *app.menu_font ? app.menu_font : KL_CORE_UI_FONT, menu_path);
    app.review_pref = getenv("KL_PARAGRAPH_COMMENTS");
    app.script_pref = getenv("KL_READER_SCRIPT");
    app.dictionary = getenv("KL_DICTIONARY");
    enum { BOOK_ARGUMENTS = 7 };
    if (argc == 7 && !strcmp(argv[1], "--library")) {
        app.font = argv[2];
        app.program = argv[3];
        app.worker_state = argv[4];
        app.inbox = argv[5];
        app.position = argv[6];
    } else
#else
    enum { BOOK_ARGUMENTS = 8 };
#endif
    if (argc == BOOK_ARGUMENTS && !strcmp(argv[1], "--book")) {
        app.font = argv[2];
        app.program = argv[4];
        app.worker_state = argv[5];
        app.position = argv[6];
        if (argc > 7) output = argv[7];
        if (kl_book_open(&book, argv[3])) {
            perror(argv[3]);
            return 1;
        }
        app.book = &book;
    } else if (argc == 4) {
        app.font = argv[1];
#ifdef KL_DEVICE
        app.position = argv[3];
#else
        output = argv[3];
#endif
        text = kl_read_text(argv[2], KL_CHAPTER_LIMIT, &length);
        if (!text) {
            perror(argv[2]);
            return 1;
        }
    } else {
#ifdef KL_DEVICE
        fputs("usage: kindle-legado --library FONT WORKER STATE INBOX PROGRESS_DIR\n"
              "       kindle-legado --book FONT BOOK WORKER STATE POSITION\n"
              "       kindle-legado FONT TEXT POSITION\n", stderr);
#else
        fputs("usage: kindle-legado-preview --book FONT BOOK WORKER STATE POSITION OUTPUT.pgm\n"
              "       kindle-legado-preview FONT TEXT OUTPUT.pgm\n", stderr);
#endif
        return 2;
    }
    int result = run_reader(&app, text, length, output);
    close_reading(&app);
    kl_book_close(&book);
    free(text);
    if (result) fputs("reading session failed\n", stderr);
    return result ? 1 : 0;
}
