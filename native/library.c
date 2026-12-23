#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "cover.h"
#include "app_settings.h"
#include "display.h"
#include "epub.h"
#include "library.h"
#include "shelf_controls.h"
#include "dictionary.h"
#include "reader_chrome.h"
#include "reviews.h"
#include "reader_controls.h"
#include "text_projection.h"
#include "wallpaper.h"
#include "protocol/json_util.h"
#include "reader/settings.h"
#include "ui/painter.h"
#include "ui/text_keyboard.h"
#include "ui/clipboard.h"

#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <inttypes.h>
#include <limits.h>
#include <linux/input.h>
#include <net/if.h>
#include <poll.h>
#include <stdio.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "vendor/stb_image.h"

enum { ROWS_PER_PAGE = 8, LIST_LIMIT = 16384, COVER_IMAGE_LIMIT = 2 * 1024 * 1024,
       CUSTOM_COVER_IMAGE_LIMIT = 8 * 1024 * 1024 };
enum { SOURCE_SEARCH_WEBVIEW = 1u << 4, SOURCE_RULES_KNOWN = 1u << 5,
       SOURCE_PARAGRAPH = 1u << 6, SOURCE_CHAPTER = 1u << 7 };
static const struct { const char *key, *label; } source_rule_fields[] = {
    {"search", "搜书"}, {"bookInfo", "详情"}, {"toc", "目录"}, {"content", "正文"},
};
typedef enum { SHELF, SOURCES, SEARCH, RESULTS, DETAIL, SWITCH_SOURCES, SWITCH_TOC } screen;
typedef enum { NAV_SHELF, NAV_SEARCH, NAV_SETTINGS, NAV_COUNT } library_tab;
typedef enum { IDLE, GET_SHELF, GET_SOURCES, IMPORT, IMPORT_LOCAL, TOGGLE, DELETE_SOURCES, FIND, GET_DETAIL, ADD,
               FIND_SWITCH, PREPARE_SWITCH, APPLY_SWITCH, MANAGED_SOURCE, REMOVE, CLEAR_OFFLINE, EXPORT_CACHED_BOOK,
               SYNC, SYNC_CHECK, SYNC_FILE, SYNC_POSITIONS, SYNC_PICK, OPEN_CLOUD, SHELF_EDIT,
               SHELF_DETAILS, SHELF_DETAIL_INTRO, SCAN_ART, REPAIR_ART, RESTORE_POSITION, SET_SHELF_REFRESH, BATCH_SOURCES, BATCH_SWITCH, LINK_DETAIL,
               ANDROID_BOOKS_LIST, ANDROID_BOOKS_IMPORT, CLOUD_BOOKS_DOWNLOAD_ALL, TEST_SOURCE, READ_STATISTICS, TOOL_JOB } operation;
typedef enum { READING_UNCHECKED, READING_UNOPENED, READING_ACTIVE, READING_FINISHED } shelf_reading;
typedef enum { IMPORT_HIDDEN, IMPORT_METHODS, IMPORT_WIFI, IMPORT_LINK, IMPORT_ANDROID_BOOKS } import_panel;
typedef enum { APP_CLOSED, APP_SETTINGS, APP_WALLPAPER, APP_STATISTICS, APP_WEBDAV, APP_WALLPAPER_PICK,
               APP_DAV_CONTENT } app_page;
typedef enum { BARS_WEEK, BARS_MONTH, BARS_YEAR, BARS_TOTAL, BARS_COUNT } bar_range;
typedef enum { GROUP_CLOSED, GROUP_FILTER, GROUP_ASSIGN, GROUP_ACTIONS, GROUP_EDITOR, GROUP_DELETE, GROUP_REMOVE } group_panel_mode;
typedef enum { SHELF_PANEL_CLOSED, SHELF_PANEL_FILTER, SHELF_PANEL_MORE } shelf_panel_mode;
typedef enum {
    TOOLS_CLOSED, SOURCE_TOOLS, SOURCE_FILTER, SOURCE_FIELDS, SOURCE_EDIT, SOURCE_LINK, SOURCE_SUBSCRIBE,
    SOURCE_KEYWORD, SOURCE_CHECKS, SOURCE_REPORT, SUBSCRIPTIONS, SUBSCRIPTION_ACTIONS, REFRESH_TIMER,
    STORAGE_HOME, STORAGE_CONFIRM, RESTORED, SOURCE_ASSIGN, WORD_TOOLS, APP_UPGRADE
} tools_page;
typedef enum { JOB_SETTINGS, JOB_UPDATE, JOB_READ_RULE, JOB_WRITE_RULE, JOB_CHECK, JOB_STORAGE, JOB_DICTIONARY, JOB_UPGRADE } tools_job;
typedef enum { WORD_HOME, WORD_IMPORT, WORD_INSTALLED, WORD_ACTIONS, WORD_REPLACE, WORD_UNINSTALL,
               WORD_LIST, WORD_CARD, WORD_DELETE } word_screen;
typedef struct { char name[256], id[65]; int enabled; long entries; } dictionary_row;
typedef struct {
    word_screen page;
    dictionary_row *dicts;
    size_t count, offset, current;
    int manual, revealed;
    char status[192], action[16];
    kl_word_row *list;
    kl_word card;
    size_t words, index, part, parts;
} word_tools;
typedef struct {
    word_tools words;
    struct {
        char current[24], version[24], status[24], route[16];
        long bytes;
        int progress, downloading;
    } upgrade;
    tools_page page;
    tools_job job;
    char filter[193], source[256], revision[65], storage[32];
    int field, offset, count, active, hours, ready;
    unsigned rules;
    struct { char id[65], host[256]; int failed; long protected_count; } feeds[32];
    int64_t sizes[5];
    size_t next, checked, failed, uncertain, total;
    kl_worker timer;
    time_t last_poll, next_poll, deadline;
} library_tools;
typedef enum { SOURCE_BROWSE, SOURCE_SELECT, SOURCE_CONFIRM } source_selection;
enum { SHELF_GROUP_LIMIT = 63, GROUP_ROWS = 4 };
typedef struct {
    char id[33], name[97];
    int pinned;
    long rank;
    size_t count, preview[4];
} shelf_group;
typedef struct { kl_read_rank ranks[KL_READ_RANKS]; size_t count; } statistics_ranks;

enum { SYNC_CHOICES = 9, SYNC_PER_PAGE = 3 };
enum { ANDROID_BOOK_MAX_ROWS = 32, ANDROID_BOOK_DEPTH = 12, ANDROID_BOOK_NAME = 256 };

typedef struct { char name[ANDROID_BOOK_NAME]; int directory, downloaded; } android_book_row;
typedef struct {
    char folders[ANDROID_BOOK_DEPTH][ANDROID_BOOK_NAME];
    android_book_row rows[ANDROID_BOOK_MAX_ROWS];
    size_t page_size, depth, offset, count, total, active;
    int progress;
    char summary[144];
    const char *notice;
} android_book_browser;

typedef struct {
    char id[65], preview[192], chapter[192], place[48];
    int local, missing;
} sync_choice;

typedef struct {
    char *name, *author, *source, *source_name, *url, *toc, *id;
    char binding[33], cover_file[KL_COVER_FILE_CAP];
    unsigned source_rules;
    long rank;
    const char *check;
    int suspect;
    unsigned unread_chapters;
    uint64_t group_mask;
    int pinned, selected, skip_shelf_refresh;
    int enabled, opened, cover_checked, sync_conflict, remote_file, cloud_only;
    shelf_reading reading;
} item;

typedef struct {
    item *book;
    shelf_group *group;
    size_t order;
} shelf_tile;

typedef struct {
    item *items;
    size_t count, capacity;
    screen view;
} list;

typedef enum { BATCH_CLOSED, BATCH_PICK, BATCH_RUNNING, BATCH_DONE } batch_stage;
typedef struct { const item *book; const char *result; } batch_book;
typedef struct {
    batch_stage stage;
    list sources;
    batch_book *books;
    size_t count, online, page, next, switched, failed;
    char source[256], name[256];
    const char *notice;
    int stopping;
} shelf_switch;

typedef struct {
    kl_worker worker;
    size_t next, end, total, checked, failed, updated, added, baselines, skipped;
    int visible, single, stopping, limited;
    time_t deadline;
} shelf_refresh;

typedef struct { size_t index; char token[65]; } art_target;
typedef struct {
    art_target *targets;
    size_t count, next, missing;
    int partial, full, changed, failed;
    const char *notice;
} art_repair;

static void clear_art(art_repair *art) {
    free(art->targets);
    *art = (art_repair){0};
}

static int repairing_art(operation op) {
    return op == SCAN_ART || op == REPAIR_ART;
}

enum { SHELF_THUMBNAILS = 24, SHELF_THUMBNAIL_BYTES = 2 * 1024 * 1024 };
typedef struct {
    char name[KL_COVER_FILE_CAP];
    struct stat file;
    uint8_t *pixels;
    int width, height, local;
} shelf_thumbnail;

struct kl_shelf_cache {
    list rows;
    char recent_binding[33];
    char recent_cover[KL_COVER_FILE_CAP];
    char group_filter[33];
    size_t parent_page;
    char query[KL_CORE_TEXT_INPUT_MAX_BYTES + 1];
    int origin_filter, reading_filter, title_order, list_view;
    shelf_group groups[SHELF_GROUP_LIMIT];
    size_t group_count;
    shelf_thumbnail thumbnails[SHELF_THUMBNAILS];
    size_t thumbnail_count, thumbnail_bytes;
};

typedef struct {
    const char *program, *state, *inbox, *progress, *notice;
    char source[256], source_name[256];
    struct {
        int visible, passed;
        long chapters;
        char book[256], chapter[256];
        const char *failure;
    } source_test;
    char book_source[256], book_source_name[256], results_notice[192], import_notice[192];
    char book_url[KL_URL_CAP], book_title[256], book_author[256], book_intro[4096], book_toc[KL_URL_CAP];
    char switch_id[33], switch_binding[33], book_cover[KL_COVER_FILE_CAP], cover_id[33], cover_binding[33];
    char intro_id[33], intro_binding[33], recent_intro[513];
    char managed_source[256], cache_notice[96];
    kl_core_text_input entry;
    kl_core_text_input dav_entry;
    /* The shared input edits up to the caret. Keep the suffix for middle edits. */
    char dav_tail[KL_DAV_VALUE_MAX_BYTES + 1];
    app_page settings_page;
    int statistics_day, statistics_bar, statistics_ranking, statistics_all_time;
    bar_range statistics_bars;
    struct {
        statistics_ranks recent, all;
        uint64_t imported;
        int loaded;
    } reading_history;
    int dav_field, dav_upper, dav_refresh, dav_unreadable, native_sleep;
    const char *settings_notice;
    kl_wallpaper_settings wallpaper;
    kl_wallpaper_list wallpaper_files;
    size_t wallpaper_page;
    kl_worker worker, cover_worker, intro_worker, uploader;
    shelf_refresh catalog;
    shelf_switch batch;
    kl_downloads *downloads;
    size_t downloads_page;
    int downloads_open;
    char cache_id[33], cache_binding[33];
    kl_auto_sync *auto_sync;
    kl_comments comments;
    operation pending;
    time_t deadline;
    time_t upload_deadline, upload_checked;
    screen view;
    list rows, switch_choices;
    source_selection source_mode;
    library_tools tools;
    int moving, move_pin;
    char move_id[33];
    size_t source_selected;
    shelf_group groups[SHELF_GROUP_LIMIT];
    size_t group_count, group_page, visible_count, visible_capacity, selected_count;
    int selected_online;
    shelf_tile *tiles;
    char active_group[33];
    group_panel_mode group_panel;
    shelf_panel_mode shelf_panel;
    kl_core_text_input group_entry;
    kl_core_text_input shelf_entry;
    int shelf_search;
    int shelf_visible, controls_visible, removing_from_group;
    kl_shelf_controls controls;
    item *detail_book;
    int detail_manage, confirm_remove;
    art_repair art;
    char detail_source[256], detail_cached[48], detail_download[96], detail_intro[2049];
    size_t detail_first, detail_total, detail_continuous;
    int detail_complete, detail_repair, detail_needs_refresh, detail_intro_checked;
    char resume_text[1536], resume_token[65];
    int show_resume, at_previous, resume_continued;
    size_t detail_page, detail_pages;
    int cover_picker, cover_writing;
    size_t cover_page;
    const char *cover_notice;
    time_t cover_deadline;
    kl_wallpaper_list cover_files;
    const item *managed_book, *sync_book;
    int manual_original_upload;
    char cache_export_file[256], cache_export_message[192];
    int exporting_cache;
    sync_choice sync_choices[SYNC_CHOICES];
    size_t sync_count, sync_page;
    char sync_message[384];
    size_t page, suggested, switch_choices_page;
    int search_page, search_requested, search_retry, search_end, search_page_has_new;
    int search_batch_failed, search_remaining;
    size_t search_page_start;
    int search_legacy, search_preview, search_final;
    long search_source_offset;
    char search_resume[64 + LIST_LIMIT + 1]; /* Query digest and one byte per enabled source. */
    int open_after_add, keyboard, search_edit, columns, choosing_columns, managing, confirm_cache;
    int refresh_shelf_footer;
    import_panel importing;
    android_book_browser android_books;
    struct {
        kl_core_text_input entry;
        int keyboard, upper, preview, on_shelf;
        long chapters;
    } link;
    int closing_upload;
    char upload_bind[INET_ADDRSTRLEN], upload_mask[INET_ADDRSTRLEN], upload_url[48], upload_code[9];
    const char *upload_notice;
    kl_shelf_cache *shelf_cache;
    int shelf_loaded;
    kl_selection *selection;
} library;

static void free_list(list *rows) {
    for (size_t i = 0; i < rows->count; i++) {
        item *entry = &rows->items[i];
        free(entry->name);
        free(entry->author);
        free(entry->source);
        free(entry->source_name);
        free(entry->url);
        free(entry->toc);
        free(entry->id);
    }
    free(rows->items);
    *rows = (list){0};
}

kl_shelf_cache *kl_shelf_cache_create(void) {
    return calloc(1, sizeof(kl_shelf_cache));
}

void kl_shelf_cache_close(kl_shelf_cache *cache) {
    if (!cache) return;
    free_list(&cache->rows);
    for (size_t i = 0; i < cache->thumbnail_count; i++) free(cache->thumbnails[i].pixels);
    free(cache);
}

static void remember_shelf_cover(kl_shelf_cache *cache, const list *shelf) {
    cache->recent_binding[0] = '\0';
    cache->recent_cover[0] = '\0';
    if (shelf->count && shelf->items[0].opened) {
        strcpy(cache->recent_binding, shelf->items[0].binding);
        strcpy(cache->recent_cover, shelf->items[0].cover_file);
    }
}

void kl_shelf_cache_mark_opened(kl_shelf_cache *cache, const kl_selection *book, size_t new_count) {
    // A book added from search may be read before the cached shelf contains it.
    strcpy(cache->recent_binding, book->binding);
    strcpy(cache->recent_cover, book->cover_file);
    list *shelf = &cache->rows;
    for (size_t i = 0; i < shelf->count; i++) {
        item entry = shelf->items[i];
        if (strcmp(entry.id, book->id) || strcmp(entry.binding, book->binding)) continue;
        entry.opened = 1;
        entry.unread_chapters = (unsigned)new_count;
        if (!entry.cover_file[0] && kl_cover_name_valid(book->cover_file))
            memcpy(entry.cover_file, book->cover_file, sizeof(entry.cover_file));
        entry.reading = READING_UNCHECKED;
        memmove(shelf->items + 1, shelf->items, i * sizeof(*shelf->items));
        shelf->items[0] = entry;
        remember_shelf_cover(cache, shelf);
        return;
    }
}

static void retain_shelf(library *ui) {
    if (ui->view != SHELF || !ui->rows.count) return;
    free_list(&ui->shelf_cache->rows);
    ui->shelf_cache->rows = ui->rows;
    ui->rows = (list){0};
}

static int reserve_rows(list *rows, size_t count) {
    if (count <= rows->capacity) return 0;
    if (count > LIST_LIMIT) return -1;
    size_t capacity = rows->capacity ? rows->capacity * 2 : 16;
    if (capacity < count) capacity = count;
    if (capacity > LIST_LIMIT) capacity = LIST_LIMIT;
    item *entries = realloc(rows->items, capacity * sizeof(*entries));
    if (!entries) return -1;
    rows->items = entries;
    rows->capacity = capacity;
    return 0;
}

static int compare_search_items(const void *left, const void *right) {
    const item *a = *(const item *const *)left, *b = *(const item *const *)right;
    int source = strcmp(a->source, b->source);
    return source ? source : strcmp(a->url, b->url);
}

static int append_search_rows(list *rows, list *batch) {
    if (!rows->count) {
        free_list(rows);
        *rows = *batch;
        *batch = (list){0};
        return 0;
    }
    if (!batch->count || rows->count == LIST_LIMIT) return 0;
    const item **existing = malloc(rows->count * sizeof(*existing));
    if (!existing) return -1;
    for (size_t i = 0; i < rows->count; i++) existing[i] = &rows->items[i];
    qsort(existing, rows->count, sizeof(*existing), compare_search_items);
    size_t added = 0, available = LIST_LIMIT - rows->count;
    for (size_t i = 0; i < batch->count && added < available; i++) {
        const item *entry = &batch->items[i];
        if (bsearch(&entry, existing, rows->count, sizeof(*existing), compare_search_items)) continue;
        item swap = batch->items[added];
        batch->items[added++] = *entry;
        batch->items[i] = swap;
    }
    free(existing);
    if (!added) return 0;
    if (reserve_rows(rows, rows->count + added)) return -1;
    memcpy(rows->items + rows->count, batch->items, added * sizeof(*rows->items));
    rows->count += added;
    memset(batch->items, 0, added * sizeof(*batch->items));
    return 0;
}

static int safe_id(const char *id) {
    return id && strlen(id) == 32 && strspn(id, "0123456789abcdef") == 32;
}

static void read_cover_file(const char *json, size_t length, const char *key, char cover[KL_COVER_FILE_CAP]) {
    if (kl_core_json_str(json, length, key, cover, KL_COVER_FILE_CAP) || !kl_cover_name_valid(cover))
        cover[0] = '\0';
}

static int read_binding(const char *json, size_t length, const char *key, const char *id, char binding[33]) {
    if (!kl_core_json_has(json, length, key)) memcpy(binding, id, 33);
    else if (kl_core_json_str(json, length, key, binding, 33)) return 0;
    return safe_id(binding);
}

static int read_source_rule(const char *value, size_t length, void *context) {
    unsigned *rules = context;
    char key[64];
    if (kl_core_json_string_value(value, length, key, sizeof(key))) return -1;
    for (size_t i = 0; i < sizeof(source_rule_fields) / sizeof(source_rule_fields[0]); i++)
        if (!strcmp(key, source_rule_fields[i].key)) *rules |= 1u << i;
    if (!strcmp(key, "paragraphReview")) *rules |= SOURCE_PARAGRAPH;
    if (!strcmp(key, "chapterReview")) *rules |= SOURCE_CHAPTER;
    if (!strcmp(key, "searchWebView")) *rules |= SOURCE_SEARCH_WEBVIEW;
    return 0;
}

static int parse_row(const char *json, size_t size, void *context) {
    list *rows = context;
    enum { NAME, SOURCE, ENABLED, BOOK_URL, SOURCE_NAME, URL, AUTHOR, TOC_URL, ID, BINDING,
           LAST_OPENED, COVER_FILE, CONFLICT, REMOTE_FILE, CLOUD_ONLY, GROUP_MASK, PINNED, SKIP_REFRESH, UNREAD };
    kl_core_json_field fields[] = {
        [NAME] = {.key = "name"},
        [SOURCE] = {.key = "source"},
        [ENABLED] = {.key = "enabled"},
        [BOOK_URL] = {.key = "bookUrl"},
        [SOURCE_NAME] = {.key = "sourceName"},
        [URL] = {.key = "url"},
        [AUTHOR] = {.key = "author"},
        [TOC_URL] = {.key = "tocUrl"},
        [ID] = {.key = "id"},
        [BINDING] = {.key = "bindingId"},
        [LAST_OPENED] = {.key = "lastOpened"},
        [COVER_FILE] = {.key = "coverFile"},
        [CONFLICT] = {.key = "syncConflict"},
        [REMOTE_FILE] = {.key = "remoteFile"},
        [CLOUD_ONLY] = {.key = "cloudOnly"},
        [GROUP_MASK] = {.key = "groupMask"},
        [PINNED] = {.key = "pinned"},
        [SKIP_REFRESH] = {.key = "skipShelfRefresh"},
        [UNREAD] = {.key = "unreadChapters"},
    };
    if (kl_core_json_fields(json, size, fields, sizeof(fields) / sizeof(fields[0]))) return 0;
    char name[256], author[256] = "", source[256] = "", source_name[256] = "", url[KL_URL_CAP] = "";
    char toc[KL_URL_CAP] = "", id[33] = "", binding[33] = "";
    int enabled = 0;
    if (rows->count >= LIST_LIMIT) return -1;
    if (kl_core_json_span_str(fields[NAME].value, name, sizeof(name)) || !name[0]) {
        if (rows->view != SWITCH_TOC) return 0;
        snprintf(name, sizeof(name), "第 %zu 章", rows->count + 1);
    }
    if (rows->view == SOURCES) {
        if (kl_core_json_span_str(fields[SOURCE].value, source, sizeof(source)) || !source[0] ||
            kl_core_json_span_bool(fields[ENABLED].value, &enabled)) return 0;
        (void)kl_core_json_str(json, size, "group", author, sizeof(author));
        (void)kl_core_json_str(json, size, "kind", source_name, sizeof(source_name));
    } else {
        if ((rows->view == RESULTS || rows->view == SWITCH_SOURCES) &&
            (kl_core_json_span_str(fields[BOOK_URL].value, url, sizeof(url)) || !url[0] ||
             kl_core_json_span_str(fields[SOURCE].value, source, sizeof(source)) || !source[0] ||
             kl_core_json_span_str(fields[SOURCE_NAME].value, source_name, sizeof(source_name)) || !source_name[0])) return 0;
        if (rows->view == SWITCH_TOC &&
            (kl_core_json_span_str(fields[URL].value, url, sizeof(url)) || !url[0])) return 0;
        if (kl_core_json_span_str(fields[AUTHOR].value, author, sizeof(author))) author[0] = 0;
        if (rows->view == SHELF &&
            (kl_core_json_span_str(fields[SOURCE].value, source, sizeof(source)) || !source[0] ||
             kl_core_json_span_str(fields[TOC_URL].value, toc, sizeof(toc)) || !toc[0] ||
             kl_core_json_span_str(fields[ID].value, id, sizeof(id)) || !safe_id(id))) return 0;
        if (rows->view == SHELF) {
            if (!fields[BINDING].value.text) memcpy(binding, id, sizeof(binding));
            else if (kl_core_json_span_str(fields[BINDING].value, binding, sizeof(binding)) || !safe_id(binding))
                return 0;
            (void)kl_core_json_span_str(fields[BOOK_URL].value, url, sizeof(url));
        }
    }
    if (reserve_rows(rows, rows->count + 1)) return -1;
    item *entry = &rows->items[rows->count++];
    *entry = (item){.name = strdup(name), .author = strdup(author), .source = strdup(source),
                    .source_name = strdup(source_name),
                    .url = strdup(url), .toc = strdup(toc), .id = strdup(id), .enabled = enabled};
    memcpy(entry->binding, binding, sizeof(binding));
    if (rows->view == SHELF) (void)kl_core_json_int(json, size, "manualRank", &entry->rank);
    if (rows->view == SOURCES) {
        unsigned rules = 0;
        if (!kl_core_json_array_view(json, size, "capabilities", read_source_rule, &rules))
            entry->source_rules = rules | SOURCE_RULES_KNOWN;
    } else if (rows->view == SHELF) {
        int64_t sequence = 0, mask = 0;
        long unread = 0;
        entry->opened = !kl_core_json_span_int64(fields[LAST_OPENED].value, &sequence) && sequence > 0;
        if (kl_core_json_span_str(fields[COVER_FILE].value, entry->cover_file, sizeof(entry->cover_file)) ||
            !kl_cover_name_valid(entry->cover_file)) entry->cover_file[0] = 0;
        (void)kl_core_json_span_bool(fields[CONFLICT].value, &entry->sync_conflict);
        (void)kl_core_json_span_bool(fields[REMOTE_FILE].value, &entry->remote_file);
        (void)kl_core_json_span_bool(fields[CLOUD_ONLY].value, &entry->cloud_only);
        if (!kl_core_json_span_int64(fields[GROUP_MASK].value, &mask) && mask > 0) entry->group_mask = (uint64_t)mask;
        (void)kl_core_json_span_bool(fields[PINNED].value, &entry->pinned);
        (void)kl_core_json_span_bool(fields[SKIP_REFRESH].value, &entry->skip_shelf_refresh);
        if (!kl_core_json_span_int(fields[UNREAD].value, &unread) && unread > 0 && unread <= 16384)
            entry->unread_chapters = (unsigned)unread;
    }
    return entry->name && entry->author && entry->source && entry->source_name && entry->url &&
           entry->toc && entry->id ? 0 : -1;
}

static void cancel(library *ui) {
    kl_worker_close(&ui->worker);
    ui->pending = IDLE;
}

static int opening_book(operation op) {
    return op == OPEN_CLOUD;
}

static int cloud_download(operation op) {
    return op == ANDROID_BOOKS_IMPORT || op == CLOUD_BOOKS_DOWNLOAD_ALL;
}

static void enqueue(library *ui, operation op, const char *message, const char *json) {
    cancel(ui);
    struct timespec now;
    int with_progress = cloud_download(op) || (op == TOOL_JOB && ui->tools.job == JOB_UPGRADE && ui->tools.upgrade.downloading);
    if (clock_gettime(CLOCK_MONOTONIC, &now) ||
        (with_progress ? kl_worker_start_sidecar(&ui->worker, ui->program, ui->state, json, strlen(json)) :
         kl_worker_start(&ui->worker, ui->program, ui->state, json, strlen(json)))) {
        ui->notice = "任务无法启动";
        return;
    }
    ui->pending = op;
    ui->removing_from_group = 0;
    ui->deadline = now.tv_sec + (op == SYNC_FILE || op == OPEN_CLOUD || op == ANDROID_BOOKS_IMPORT ? 1860 :
                                op == IMPORT_LOCAL || op == EXPORT_CACHED_BOOK ||
                                (op == TOOL_JOB && (ui->tools.job == JOB_DICTIONARY || ui->tools.job == JOB_UPGRADE)) ? 900 :
                                op == IMPORT || op == DELETE_SOURCES ||
                                op == SCAN_ART || (op == TOOL_JOB && ui->tools.job == JOB_WRITE_RULE) ? 300 : op == SYNC ? 180 :
                                30);
    ui->notice = message;
}

static void clear_shelf_selection(library *ui) {
    for (size_t i = 0; i < ui->rows.count; i++) ui->rows.items[i].selected = 0;
    ui->selected_count = 0;
    ui->selected_online = 0;
}

static int shelf_is_filtered(const kl_shelf_cache *cache) {
    return cache->group_filter[0] || cache->origin_filter || cache->reading_filter || cache->query[0];
}

static void reset_shelf_filters(library *ui) {
    kl_shelf_cache *cache = ui->shelf_cache;
    ui->page = cache->group_filter[0] ? cache->parent_page : 0;
    cache->parent_page = 0;
    cache->group_filter[0] = cache->query[0] = '\0';
    cache->origin_filter = cache->reading_filter = 0;
    ui->notice = NULL;
}

static void show(library *ui, screen view) {
    if (view == SHELF && ui->view >= SWITCH_SOURCES) ui->refresh_shelf_footer = 1;
    retain_shelf(ui);
    ui->view = view;
    ui->page = 0;
    ui->keyboard = view == SEARCH;
    ui->search_edit = 0;
    ui->source_test.visible = 0;
    ui->managed_book = ui->sync_book = NULL;
    clear_art(&ui->art);
    ui->detail_manage = ui->confirm_remove = 0;
    ui->detail_book = NULL;
    ui->shelf_search = 0;
    ui->link.preview = 0;
    ui->sync_message[0] = '\0';
    ui->managing = 0;
    ui->tools.page = TOOLS_CLOSED;
    ui->moving = 0;
    ui->move_id[0] = 0;
    ui->source_mode = SOURCE_BROWSE;
    ui->source_selected = 0;
    ui->group_panel = GROUP_CLOSED;
    ui->shelf_panel = SHELF_PANEL_CLOSED;
    ui->choosing_columns = 0;
    ui->confirm_cache = 0;
    ui->notice = NULL;
    ui->import_notice[0] = '\0';
    ui->results_notice[0] = '\0';
    ui->search_page = ui->search_requested = ui->search_retry = 0;
    ui->search_end = ui->search_page_has_new = 0;
    ui->search_batch_failed = 0;
    ui->search_source_offset = 0;
    ui->search_remaining = 0;
    ui->search_resume[0] = '\0';
    cancel(ui);
    kl_worker_close(&ui->cover_worker);
    kl_worker_close(&ui->intro_worker);
    ui->intro_id[0] = ui->recent_intro[0] = '\0';
    free_list(&ui->rows);
    free_list(&ui->switch_choices);
    if (view == SHELF) {
        ui->rows = ui->shelf_cache->rows;
        ui->shelf_cache->rows = (list){0};
        clear_shelf_selection(ui);
        enqueue(ui, GET_SHELF, ui->rows.count ? NULL : "正在读取书架", "{\"op\":\"shelf_view\"}");
    }
    if (view == SOURCES) {
        char filter[1200], request[1300];
        if (kl_core_json_quote(ui->tools.filter, filter, sizeof(filter))) return;
        snprintf(request, sizeof(request), "{\"op\":\"source_view\",\"filter\":%s}", filter);
        enqueue(ui, GET_SOURCES, "正在读取书源", request);
    }
}

static void finish_search_request(library *ui, char *json, size_t capacity) {
    size_t used = strlen(json);
    if (ui->search_resume[0])
        snprintf(json + used, capacity - used, ",\"sourceResume\":\"%s\"}", ui->search_resume);
    else if (ui->search_source_offset > 0)
        snprintf(json + used, capacity - used, ",\"sourceOffset\":%ld}", ui->search_source_offset);
    else snprintf(json + used, capacity - used, "}");
}

static void read_search_resume(library *ui, const char *json, size_t size) {
    if (kl_core_json_str(json, size, "result.sourceResume", ui->search_resume, sizeof(ui->search_resume)) ||
        strlen(ui->search_resume) <= 64 ||
        ui->search_resume[strspn(ui->search_resume, "0123456789abcdefpsx")])
        ui->search_resume[0] = '\0';
}

static void find_switch_sources(library *ui) {
    char json[128 + sizeof(ui->search_resume)];
    if (!ui->search_remaining && !ui->search_resume[0]) ui->search_batch_failed = 0;
    snprintf(json, sizeof(json), "{\"op\":\"switch_sources\",\"id\":\"%s\"", ui->switch_id);
    finish_search_request(ui, json, sizeof(json));
    enqueue(ui, FIND_SWITCH, ui->search_remaining ? "正在搜索剩余书源" : "正在查找备用书源", json);
    if (ui->pending != FIND_SWITCH) ui->search_batch_failed = 1;
}

static void begin_switch(library *ui, const char *id) {
    if (!safe_id(id)) return;
    memcpy(ui->switch_id, id, sizeof(ui->switch_id));
    show(ui, SWITCH_SOURCES);
    find_switch_sources(ui);
}

static void select_all_sources(library *ui, int selected) {
    for (size_t i = 0; i < ui->rows.count; i++) ui->rows.items[i].selected = selected;
    ui->source_selected = selected ? ui->rows.count : 0;
    ui->notice = NULL;
}

static void pause_search(library *ui) {
    cancel(ui);
    if (ui->search_preview && !ui->search_final) {
        ui->search_retry = ui->search_requested;
        snprintf(ui->results_notice, sizeof(ui->results_notice), "%zu 条结果 · 搜索已停止", ui->rows.count);
    }
    ui->notice = ui->results_notice;
}

static void back(library *ui) {
    if (ui->view == SOURCES) {
        if (ui->pending != IDLE) return;
        if (ui->source_mode == SOURCE_CONFIRM) ui->source_mode = SOURCE_SELECT;
        else if (ui->source_mode == SOURCE_SELECT) {
            select_all_sources(ui, 0);
            ui->source_mode = SOURCE_BROWSE;
        } else show(ui, SEARCH);
    } else if (ui->view == DETAIL) {
        if (ui->link.preview && ui->pending == ADD) return;
        cancel(ui);
        if (ui->link.preview) {
            ui->link.preview = 0;
            ui->view = SEARCH;
            ui->importing = IMPORT_LINK;
            ui->notice = NULL;
        } else {
            ui->view = RESULTS;
            ui->notice = ui->results_notice;
        }
    } else if (ui->view == RESULTS && ui->pending == FIND && (ui->search_page || ui->rows.count || ui->search_remaining)) {
        pause_search(ui);
    } else if (ui->view == SWITCH_SOURCES && (ui->pending == PREPARE_SWITCH ||
               (ui->pending == FIND_SWITCH && (ui->rows.count || ui->search_remaining)))) {
        cancel(ui);
        ui->notice = ui->results_notice;
    } else if (ui->view == SWITCH_TOC) {
        cancel(ui);
        free_list(&ui->rows);
        ui->rows = ui->switch_choices;
        ui->switch_choices = (list){0};
        ui->view = SWITCH_SOURCES;
        ui->page = ui->switch_choices_page;
        ui->notice = ui->results_notice;
    } else {
        show(ui, ui->view == RESULTS ? SEARCH : SHELF);
    }
}

static int in_search_section(screen view) {
    return view >= SOURCES && view <= DETAIL;
}

static void open_tab(library *ui, library_tab tab) {
    if (tab == NAV_SETTINGS) {
        if (ui->pending == TEST_SOURCE) {
            cancel(ui);
            ui->notice = NULL;
        }
        ui->settings_page = APP_SETTINGS;
        ui->settings_notice = getenv("KL_UPDATE_FAILED") ? "上次升级未完成，已保留原版本" : NULL;
        unsetenv("KL_UPDATE_FAILED");
        return;
    }
    if (tab == NAV_SEARCH && ui->view == SOURCES && ui->pending != IDLE) return;
    ui->settings_page = APP_CLOSED;
    if (tab == NAV_SHELF) {
        reset_shelf_filters(ui);
        if (ui->view == SHELF) {
            ui->managing = 0;
            clear_shelf_selection(ui);
            return;
        }
    }
    if (tab == NAV_SEARCH && !in_search_section(ui->view))
        ui->source[0] = ui->source_name[0] = '\0';
    show(ui, tab == NAV_SHELF ? SHELF : SEARCH);
}

static void import_sources(library *ui) {
    char inbox[6 * 1024 + 3], request[sizeof(inbox) + 48];
    if (kl_core_json_quote(ui->inbox, inbox, sizeof(inbox)) < 0) {
        ui->notice = "无法读取书源导入目录";
        return;
    }
    snprintf(request, sizeof(request), "{\"op\":\"import_sources_file\",\"inbox\":%s}", inbox);
    enqueue(ui, IMPORT, "正在导入书源", request);
}

static void change_selected_sources(library *ui, const char *group) {
    if (!ui->source_selected) return;
    char *request = NULL;
    size_t length = 0;
    FILE *stream = open_memstream(&request, &length);
    if (!stream) { ui->notice = "无法提交任务"; return; }
    int valid = group ? fprintf(stream, "{\"op\":\"set_source_group\",\"group\":%s,\"sources\":[", group) > 0 :
                        fputs("{\"op\":\"delete_sources\",\"sources\":[", stream) >= 0;
    size_t added = 0;
    for (size_t i = 0; valid && i < ui->rows.count; i++) {
        const item *entry = &ui->rows.items[i];
        if (!entry->selected) continue;
        char name[6 * sizeof(ui->source) + 3];
        valid = !kl_core_json_quote(entry->source, name, sizeof(name)) &&
                fprintf(stream, "%s%s", added++ ? "," : "", name) > 0;
    }
    valid = valid && fputs("]}", stream) >= 0;
    int failed = fclose(stream);
    ui->source_mode = SOURCE_SELECT;
    if (valid && !failed && length <= KL_REQUEST_LIMIT) {
        if (group) {
            ui->tools.job = JOB_WRITE_RULE;
            enqueue(ui, TOOL_JOB, "正在修改分组", request);
        } else enqueue(ui, DELETE_SOURCES, "正在删除书源", request);
    } else ui->notice = length > KL_REQUEST_LIMIT ? "请选择较少的书源后重试" : "无法提交任务";
    free(request);
}

static void import_local_books(library *ui) {
    char inbox[6 * 1024 + 3], request[sizeof(inbox) + 48];
    if (kl_core_json_quote(ui->inbox, inbox, sizeof(inbox)) < 0) {
        ui->notice = "无法读取本地导入目录";
        return;
    }
    snprintf(request, sizeof(request), "{\"op\":\"import_local_books\",\"inbox\":%s}", inbox);
    enqueue(ui, IMPORT_LOCAL, "正在导入本地书", request);
}

static void open_link_import(library *ui) {
    if (ui->pending != IDLE) return;
    kl_core_text_input_init_with_limit(&ui->link.entry, "", KL_CORE_TEXT_INPUT_STORAGE_BYTES);
    kl_core_text_input_set_mode(&ui->link.entry, KL_CORE_TEXT_ENGLISH);
    ui->link.keyboard = ui->link.upper = 0;
    ui->importing = IMPORT_LINK;
    ui->notice = NULL;
    kl_worker_close(&ui->cover_worker);
    kl_worker_close(&ui->intro_worker);
}

static void preview_book_link(library *ui, const char *text) {
    if (ui->pending == LINK_DETAIL) return;
    if (!*text) { ui->notice = "请粘贴或输入书籍链接"; return; }
    char value[6 * KL_URL_CAP + 3];
    if (strnlen(text, KL_URL_CAP) == KL_URL_CAP || kl_core_json_quote(text, value, sizeof(value)) < 0) {
        ui->notice = "链接过长或包含无效字符";
        return;
    }
    char request[sizeof(value) + 48];
    snprintf(request, sizeof(request), "{\"op\":\"preview_book_link\",\"text\":%s}", value);
    ui->link.keyboard = 0;
    enqueue(ui, LINK_DETAIL, "正在匹配书源…", request);
}

static void paste_book_link(library *ui) {
    if (ui->pending == LINK_DETAIL) return;
    const char *text = kl_core_clipboard_text();
    char *file = NULL;
    if (!*text) {
        char path[1024];
        size_t length;
        int n = snprintf(path, sizeof(path), "%s/book-link.txt", ui->inbox);
        if (n > 0 && (size_t)n < sizeof(path)) file = kl_read_text(path, KL_URL_CAP - 1, &length);
        if (!file) {
            ui->notice = "请先复制链接，或放入 inbox/book-link.txt";
            return;
        }
        text = file;
    }
    kl_core_text_input_clear(&ui->link.entry);
    (void)kl_core_text_input_paste(&ui->link.entry, text);
    preview_book_link(ui, text);
    free(file);
}

static void close_link_import(library *ui) {
    if (ui->pending == LINK_DETAIL) cancel(ui);
    ui->link.keyboard = 0;
    ui->importing = IMPORT_HIDDEN;
    ui->notice = NULL;
}

static int wifi_ip(char address[INET_ADDRSTRLEN], char *netmask) {
    struct ifaddrs *interfaces;
    if (getifaddrs(&interfaces)) return -1;
    int result = -1;
    for (const struct ifaddrs *it = interfaces; it; it = it->ifa_next) {
        if (strcmp(it->ifa_name, "wlan0") || !it->ifa_addr ||
            it->ifa_addr->sa_family != AF_INET || !(it->ifa_flags & IFF_UP)) continue;
        const struct sockaddr_in *ip = (const struct sockaddr_in *)it->ifa_addr;
        if (ip->sin_addr.s_addr && inet_ntop(AF_INET, &ip->sin_addr, address, INET_ADDRSTRLEN)) {
            const struct sockaddr_in *mask = (const struct sockaddr_in *)it->ifa_netmask;
            if (!mask || !inet_ntop(AF_INET, &mask->sin_addr, netmask, INET_ADDRSTRLEN)) continue;
            result = 0;
            break;
        }
    }
    freeifaddrs(interfaces);
    return result;
}

static void start_upload(library *ui) {
    if (wifi_ip(ui->upload_bind, ui->upload_mask)) {
        ui->upload_notice = "请先连接 Wi-Fi";
        return;
    }
    struct timespec now;
    char request[128];
    snprintf(request, sizeof(request), "{\"op\":\"upload_books\",\"address\":\"%s\",\"netmask\":\"%s\"}",
             ui->upload_bind, ui->upload_mask);
    if (clock_gettime(CLOCK_MONOTONIC, &now) ||
        kl_worker_start(&ui->uploader, ui->program, ui->state, request, strlen(request))) {
        ui->upload_notice = "无法开启 Wi-Fi 传书";
        return;
    }
    ui->upload_url[0] = ui->upload_code[0] = '\0';
    ui->importing = IMPORT_WIFI;
    ui->closing_upload = 0;
    ui->upload_deadline = now.tv_sec + 12;
    ui->upload_checked = now.tv_sec;
    ui->upload_notice = NULL;
}

static void end_upload(library *ui) {
    if (!ui->uploader.pid || ui->closing_upload) return;
    (void)kill(ui->uploader.pid, SIGTERM);
    struct timespec now;
    ui->upload_deadline = clock_gettime(CLOCK_MONOTONIC, &now) ? 0 : now.tv_sec + 3;
    ui->closing_upload = 1;
}

static int poll_upload(library *ui) {
    if (ui->importing != IMPORT_WIFI) return 0;
    struct timespec now;
    int result = kl_worker_poll(&ui->uploader);
    const char *reply = ui->uploader.reply;
    size_t length = ui->uploader.length;
    const char *line = length ? memchr(reply, '\n', length) : NULL;
    if (!result && !clock_gettime(CLOCK_MONOTONIC, &now)) {
        if (!ui->closing_upload && !ui->upload_url[0] && line) {
            size_t ready = (size_t)(line - reply);
            if (!kl_core_json_str(reply, ready, "address", ui->upload_url, sizeof(ui->upload_url)) &&
                !kl_core_json_str(reply, ready, "code", ui->upload_code, sizeof(ui->upload_code))) {
                puts("wifi_upload=ready");
                return 1;
            }
            ui->upload_url[0] = '\0';
            end_upload(ui);
            return 1;
        }
        if (!ui->closing_upload && ui->upload_url[0] && now.tv_sec > ui->upload_checked) {
            ui->upload_checked = now.tv_sec;
            char address[INET_ADDRSTRLEN], mask[INET_ADDRSTRLEN];
            if (wifi_ip(address, mask) || strcmp(address, ui->upload_bind) || strcmp(mask, ui->upload_mask)) {
                end_upload(ui);
                return 1;
            }
        }
        if ((!ui->closing_upload && ui->upload_url[0]) || now.tv_sec < ui->upload_deadline) return 0;
    }
    long added = 0;
    int opened = ui->upload_url[0] || ui->closing_upload;
    if (result == 1 && line && line + 1 < reply + length)
        (void)kl_core_json_int(line + 1, (size_t)(reply + length - (line + 1)), "result.added", &added);
    long sources = 0;
    if (result == 1 && line && line + 1 < reply + length)
        (void)kl_core_json_int(line + 1, (size_t)(reply + length - line - 1), "result.sources", &sources);
    kl_worker_close(&ui->uploader);
    if (result != 1 && getenv("KL_UPLOAD_FIREWALL"))
        (void)system("/bin/sh \"$KL_UPLOAD_FIREWALL\" close");
    if (!opened && ui->view == SOURCES) {
        ui->importing = IMPORT_HIDDEN;
        ui->tools.page = SOURCE_TOOLS;
        ui->notice = "无法开启 Wi-Fi 上传";
    } else if (!opened) {
        ui->importing = IMPORT_METHODS;
        ui->upload_notice = "无法开启 Wi-Fi 传书";
    } else {
        ui->importing = IMPORT_HIDDEN;
        if (ui->view == SOURCES) ui->tools.filter[0] = 0;
        show(ui, ui->view == SOURCES ? SOURCES : SHELF);
        if (added || sources) ui->auto_sync->returned_to_shelf = 1;
        if (sources) snprintf(ui->import_notice, sizeof(ui->import_notice), "新增 %ld 本 · 处理 %ld 个书源", added, sources);
        else if (added) snprintf(ui->import_notice, sizeof(ui->import_notice), "传书完成 · 新增 %ld 本", added);
        else snprintf(ui->import_notice, sizeof(ui->import_notice), "Wi-Fi 传书已结束");
        ui->notice = ui->import_notice;
        printf("wifi_upload=closed added=%ld\n", added);
    }
    return 1;
}

static void search_failure(library *ui, const char *message) {
    ui->search_retry = ui->search_requested;
    snprintf(ui->results_notice, sizeof(ui->results_notice), "%s", message);
    ui->notice = ui->results_notice;
}

static void suspend_search(library *ui) {
    cancel(ui);
    search_failure(ui, "休眠已暂停搜索，唤醒后可重试");
}

static void search_page(library *ui, int page) {
    char key[6 * (KL_CORE_TEXT_INPUT_MAX_BYTES + 1) + 3], source[6 * sizeof(ui->source) + 3] = "null";
    const char *query = kl_core_text_input_query(&ui->entry);
    if (page != ui->search_retry) {
        ui->search_source_offset = 0;
        ui->search_resume[0] = '\0';
        ui->search_remaining = 0;
    }
    if (!ui->search_remaining) ui->search_batch_failed = 0;
    if (page != ui->search_requested) ui->search_page_start = ui->rows.count;
    ui->search_preview = ui->search_final = 0;
    ui->search_requested = page;
    if (kl_core_json_quote(query, key, sizeof(key)) < 0 ||
        (ui->source[0] && kl_core_json_quote(ui->source, source, sizeof(source)) < 0)) {
        search_failure(ui, "无法读取搜索条件");
        return;
    }
    char json[sizeof(key) + sizeof(source) + sizeof(ui->search_resume) + 128];
    snprintf(json, sizeof(json), "{\"op\":\"search_sources\",\"source\":%s,\"key\":%s,\"page\":%d%s",
             source, key, page, ui->source[0] || ui->search_legacy ? "" : ",\"preview\":true");
    finish_search_request(ui, json, sizeof(json));
    const char *message = ui->search_remaining ? "正在搜索剩余书源" :
                          ui->search_resume[0] && ui->search_retry <= ui->search_page ? "正在重试失败书源" :
                          ui->rows.count ? "正在搜索更多结果" :
                          ui->source[0] ? "正在搜索所选书源" : "正在搜索全部启用书源";
    enqueue(ui, FIND, message, json);
    if (ui->pending != FIND) search_failure(ui, ui->notice);
}

static void search(library *ui) {
    const char *query = kl_core_text_input_query(&ui->entry);
    if (kl_core_text_input_confirm(&ui->entry) < 0 || !query[0]) { ui->notice = "请输入书名并确认候选字"; return; }
    show(ui, RESULTS);
    search_page(ui, 1);
}

static void test_source(library *ui) {
    ui->source_test.visible = 0;
    if (ui->pending == TEST_SOURCE) {
        cancel(ui);
        ui->notice = NULL;
        return;
    }
    const char *query = kl_core_text_input_query(&ui->entry);
    if (!query[0] || ui->entry.composition[0]) {
        ui->keyboard = 1;
        ui->notice = "请输入要测试的书名";
        return;
    }
    char key[6 * (KL_CORE_TEXT_INPUT_MAX_BYTES + 1) + 3], source[6 * sizeof(ui->source) + 3];
    char json[sizeof(key) + sizeof(source) + 64];
    if (kl_core_json_quote(query, key, sizeof(key)) < 0 || kl_core_json_quote(ui->source, source, sizeof(source)) < 0) {
        ui->notice = "无法读取测试条件";
        return;
    }
    snprintf(json, sizeof(json), "{\"op\":\"test_source\",\"source\":%s,\"key\":%s}", source, key);
    ui->keyboard = 0;
    enqueue(ui, TEST_SOURCE, "正在测试书源", json);
}

static void select_book(library *ui, const char *id, const char *binding, const char *source,
                        const char *book_url, const char *toc, const char *cover_file, const char *title, const char *author) {
    if (!safe_id(id) || !safe_id(binding) || !source[0] || !toc[0]) return;
    snprintf(ui->selection->id, sizeof(ui->selection->id), "%s", id);
    snprintf(ui->selection->binding, sizeof(ui->selection->binding), "%s", binding);
    snprintf(ui->selection->source, sizeof(ui->selection->source), "%s", source);
    snprintf(ui->selection->book_url, sizeof(ui->selection->book_url), "%s", book_url);
    snprintf(ui->selection->toc, sizeof(ui->selection->toc), "%s", toc);
    snprintf(ui->selection->author, sizeof(ui->selection->author), "%s", author ? author : "");
    if (!title) title = "";
    size_t length = strlen(title);
    if (length >= sizeof(ui->selection->title)) {
        length = sizeof(ui->selection->title) - 1;
        while (length && ((unsigned char)title[length] & 0xc0) == 0x80) --length;
    }
    memcpy(ui->selection->title, title, length);
    ui->selection->title[length] = '\0';
    if (kl_cover_name_valid(cover_file))
        memcpy(ui->selection->cover_file, cover_file, sizeof(ui->selection->cover_file));
}

static void prepare_switch(library *ui, const item *entry) {
    char source[6 * sizeof(ui->book_source) + 3], url[6 * KL_URL_CAP + 3], progress[6 * 1024 + 3];
    if (kl_core_json_quote(entry->source, source, sizeof(source)) < 0 ||
        kl_core_json_quote(entry->url, url, sizeof(url)) < 0 ||
        kl_core_json_quote(ui->progress, progress, sizeof(progress)) < 0) return;
    char json[sizeof(source) + sizeof(url) + sizeof(progress) + 120];
    snprintf(json, sizeof(json), "{\"op\":\"prepare_switch\",\"id\":\"%s\",\"source\":%s,\"url\":%s,\"progress\":%s}",
             ui->switch_id, source, url, progress);
    enqueue(ui, PREPARE_SWITCH, "正在核对章节目录", json);
}

static void apply_switch(library *ui, const char *chapter, int manual) {
    char source[6 * sizeof(ui->book_source) + 3], url[6 * KL_URL_CAP + 3], toc[sizeof(url)], selected[sizeof(url)];
    char progress[6 * 1024 + 3];
    if (kl_core_json_quote(ui->book_source, source, sizeof(source)) < 0 ||
        kl_core_json_quote(ui->book_url, url, sizeof(url)) < 0 ||
        kl_core_json_quote(ui->book_toc, toc, sizeof(toc)) < 0 ||
        kl_core_json_quote(chapter, selected, sizeof(selected)) < 0 ||
        kl_core_json_quote(ui->progress, progress, sizeof(progress)) < 0) return;
    char json[sizeof(source) + sizeof(url) + sizeof(toc) + sizeof(selected) + sizeof(progress) + 230];
    snprintf(json, sizeof(json), "{\"op\":\"read_switch\",\"id\":\"%s\",\"binding\":\"%s\","
             "\"target\":{\"source\":%s,\"bookUrl\":%s,\"tocUrl\":%s},\"chapter\":%s,\"progress\":%s,\"manual\":%s}",
             ui->switch_id, ui->switch_binding, source, url, toc, selected, progress, manual ? "true" : "false");
    enqueue(ui, APPLY_SWITCH, "正在读取备用源章节", json);
}

static void manage_book(library *ui, const item *book);

enum { SYNC_INTERVAL = 300, SYNC_RETRY = 30 };

typedef enum { DAV_MANUAL, DAV_CHECK, DAV_SHELF, DAV_CHECKPOINT, DAV_OPEN_CLOUD, DAV_ORIGINALS } dav_job;

enum { DAV_PATH_CAP = 6 * 1024 + 3 };

static int sync_paths(const kl_auto_sync *sync, char *config, char *progress) {
    char path[1024];
    int length = snprintf(path, sizeof(path), "%s/webdav.json", sync->inbox);
    return length > 0 && (size_t)length < sizeof(path) &&
        kl_core_json_quote(path, config, DAV_PATH_CAP) >= 0 &&
        kl_core_json_quote(sync->progress, progress, DAV_PATH_CAP) >= 0;
}

static size_t sync_request(char *request, size_t capacity, const kl_auto_sync *sync,
                           dav_job job, const item *book) {
    char config[DAV_PATH_CAP], progress[DAV_PATH_CAP];
    int length;
    if (!sync_paths(sync, config, progress)) return 0;
    if (job == DAV_CHECK) {
        length = snprintf(request, capacity, "{\"op\":\"check_webdav\",\"config\":%s}", config);
    } else if (job == DAV_ORIGINALS) {
        length = snprintf(request, capacity, "{\"op\":\"publish_webdav_books\",\"config\":%s}", config);
    } else if (book) {
        length = snprintf(request, capacity,
                          "{\"op\":\"transfer_webdav_book\",\"config\":%s,\"progress\":%s,"
                          "\"id\":\"%s\",\"binding\":\"%s\",\"upload\":%s,\"temporary\":%s}",
                          config, progress, book->id, book->binding, book->remote_file ? "false" : "true",
                          job == DAV_OPEN_CLOUD ? "true" : "false");
    } else {
        length = snprintf(request, capacity,
                          "{\"op\":\"sync_webdav\",\"config\":%s,\"progress\":%s,\"background\":%s,"
                          "\"shelf_data\":%s,\"checkpoint\":%s}",
                          config, progress, job == DAV_MANUAL ? "false" : "true",
                          job == DAV_MANUAL || job == DAV_SHELF ? "true" : "false",
                          job == DAV_CHECKPOINT ? "true" : "false");
    }
    return length > 0 && (size_t)length < capacity ? (size_t)length : 0;
}

static void cancel_background_sync(kl_auto_sync *sync) {
    kl_worker_close(&sync->originals_worker);
    sync->publish_originals = 0;
    if (!sync->worker.pid) return;
    // A worker may have committed a shelf update before its reply was read.
    sync->refresh = 1;
    kl_worker_close(&sync->worker);
}

static int cloud_sync_enabled(const char *inbox, int include_shelf) {
    char address[KL_DAV_VALUE_MAX_BYTES + 1], enabled[2], library[2], annotations[2], shelf_data[2];
    return !kl_dav_get(inbox, KL_DAV_URL, address, sizeof(address)) && address[0] &&
        !kl_dav_get(inbox, KL_DAV_AUTO, enabled, sizeof(enabled)) && enabled[0] == '1' &&
        ((!kl_dav_get(inbox, KL_DAV_SYNC_LIBRARY, library, sizeof(library)) && library[0] == '1') ||
         (!kl_dav_get(inbox, KL_DAV_SYNC_ANNOTATIONS, annotations, sizeof(annotations)) && annotations[0] == '1') ||
         (include_shelf && !kl_dav_get(inbox, KL_DAV_SYNC_SHELF_DATA, shelf_data, sizeof(shelf_data)) &&
          shelf_data[0] == '1'));
}

int kl_auto_sync_open(kl_auto_sync *sync, const kl_selection *book, kl_worker *worker) {
    char address[INET_ADDRSTRLEN], mask[INET_ADDRSTRLEN];
    struct timespec now;
    // A fresh cloud download already fetched reading state.
    if ((book->cloud && !book->cached) || !safe_id(book->id) || !safe_id(book->binding) ||
        (sync->retry_seconds && !clock_gettime(CLOCK_MONOTONIC, &now) && now.tv_sec < sync->next) ||
        !cloud_sync_enabled(sync->inbox, 0) || wifi_ip(address, mask)) return 0;
    char config[DAV_PATH_CAP], progress[DAV_PATH_CAP], request[2 * DAV_PATH_CAP + 192];
    if (!sync_paths(sync, config, progress)) return 0;
    int length = snprintf(request, sizeof(request),
        "{\"op\":\"resume_webdav_book\",\"config\":%s,\"progress\":%s,\"id\":\"%s\",\"binding\":\"%s\"}",
        config, progress, book->id, book->binding);
    return length > 0 && (size_t)length < sizeof(request) &&
           !kl_worker_start_background(worker, sync->program, sync->state, request, (size_t)length);
}

static int offer_manual_upload(const char *inbox) {
    char address[KL_DAV_VALUE_MAX_BYTES + 1], automatic[2], books[2];
    return !kl_dav_get(inbox, KL_DAV_URL, address, sizeof(address)) && address[0] &&
        ((!kl_dav_get(inbox, KL_DAV_AUTO, automatic, sizeof(automatic)) && automatic[0] == '0') ||
         (!kl_dav_get(inbox, KL_DAV_SYNC_LIBRARY, books, sizeof(books)) && books[0] == '0'));
}

static const char *sync_partial_failure(const char *json, size_t size) {
    int failed = 0;
    char status[24] = "";
    if (!kl_core_json_bool(json, size, "result.coversFailed", &failed) && failed) return "封面同步未完成，可重试";
    if (!kl_core_json_bool(json, size, "result.orderFailed", &failed) && failed) return "排序同步未完成，可重试";
    if (!kl_core_json_str(json, size, "result.readingStats.status", status, sizeof(status)) &&
        !strcmp(status, "failed")) return "阅读统计同步未完成，可重试";
    return NULL;
}

/* Wait for the worker pipe or a power event, leaving the latter for the UI.
   The same total budget covers partial replies, EINTR and child exit. */
static int wait_checkpoint(kl_worker *worker, int power_fd) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return -1;
    int64_t deadline = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000 + 1200;
    for (;;) {
        int result = kl_worker_poll(worker);
        if (result) return result;
        if (clock_gettime(CLOCK_MONOTONIC, &now)) return -1;
        int64_t left = deadline - (int64_t)now.tv_sec * 1000 - now.tv_nsec / 1000000;
        if (left <= 0) return 0;
        /* EOF can briefly precede a successful waitpid(WNOHANG). */
        if (worker->output < 0 && left > 5) left = 5;
        struct pollfd fds[] = {{worker->output, POLLIN, 0}, {power_fd, POLLIN, 0}};
        int ready = poll(fds, 2, (int)left);
        if (ready < 0 && errno != EINTR) return -1;
        if (ready > 0 && fds[1].revents) return kl_worker_poll(worker);
    }
}

int kl_auto_sync_checkpoint(kl_auto_sync *sync, int power_fd) {
    if (!sync) return 0;
    char address[INET_ADDRSTRLEN], mask[INET_ADDRSTRLEN], request[12 * 1024 + 256];
    if (!cloud_sync_enabled(sync->inbox, 0) || wifi_ip(address, mask)) return 0;
    size_t length = sync_request(request, sizeof(request), sync, DAV_CHECKPOINT, NULL);
    kl_worker worker = {0};
    if (!length || kl_worker_start(&worker, sync->program, sync->state, request, length)) return 0;
    int result = wait_checkpoint(&worker, power_fd);
    char status[24] = "", annotations[24] = "";
    int ok = 0;
    if (result == 1 && !kl_core_json_bool(worker.reply, worker.length, "ok", &ok) && ok) {
        (void)kl_core_json_str(worker.reply, worker.length, "result.status", status, sizeof(status));
        (void)kl_core_json_str(worker.reply, worker.length, "result.annotations.status", annotations, sizeof(annotations));
    }
    int synced = !strcmp(status, "synced") && (!annotations[0] || !strcmp(annotations, "synced")) &&
                 !sync_partial_failure(worker.reply, worker.length);
    printf("webdav_checkpoint=%s\n", synced ? "synced" : "retry_on_shelf");
    kl_worker_close(&worker);
    return synced ? 1 : -1;
}

void kl_auto_sync_suspend(kl_auto_sync *sync) {
    if (!sync) return;
    cancel_background_sync(sync);
    sync->wifi_address[0] = '\0';
    sync->wifi_check = 0;
}

void kl_auto_sync_poll(kl_auto_sync *sync, int idle) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return;
    if (now.tv_sec >= sync->config_check) {
        sync->enabled = cloud_sync_enabled(sync->inbox, 1);
        sync->config_check = now.tv_sec + SYNC_RETRY;
        if (!sync->enabled) {
            cancel_background_sync(sync);
            sync->wifi_address[0] = '\0';
            sync->wifi_check = 0;
        }
    }
    if (!sync->enabled) return;
    if (now.tv_sec >= sync->wifi_check) {
        char address[INET_ADDRSTRLEN], mask[INET_ADDRSTRLEN];
        if (wifi_ip(address, mask)) address[0] = '\0';
        if (strcmp(address, sync->wifi_address)) {
            cancel_background_sync(sync);
            strcpy(sync->wifi_address, address);
            sync->retry_seconds = 0;
            if (address[0]) sync->next = now.tv_sec;
        }
        sync->wifi_check = now.tv_sec + 3;
    }
    if (sync->worker.pid) {
        int result = kl_worker_poll(&sync->worker);
        if (!result && now.tv_sec < sync->deadline) return;
        int ok = 0, changed = 0;
        char status[24] = "", annotations_status[24] = "", shelf_status[24] = "";
        const char *json = sync->worker.reply;
        size_t size = sync->worker.length;
        if (result == 1 && !kl_core_json_bool(json, size, "ok", &ok) && ok) {
            (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
            (void)kl_core_json_bool(json, size, "result.changed", &changed);
            (void)kl_core_json_str(json, size, "result.annotations.status", annotations_status, sizeof(annotations_status));
            (void)kl_core_json_str(json, size, "result.shelfData.status", shelf_status, sizeof(shelf_status));
        }
        if (!strcmp(status, "synced")) {
            sync->refresh |= changed;
            sync->publish_originals = kl_core_json_has(json, size, "result.added");
            printf("webdav_background=synced changed=%d\n", changed);
        } else if (!ok) {
            puts("webdav_background=retry");
        }
        if (!strcmp(status, "synced") && (!annotations_status[0] || !strcmp(annotations_status, "synced")) &&
            (!shelf_status[0] || !strcmp(shelf_status, "synced")) && !sync_partial_failure(json, size)) {
            sync->retry_seconds = 0;
            sync->last_synced = time(NULL);
        }
        else if (!sync->retry_seconds) sync->retry_seconds = SYNC_RETRY;
        else if (sync->retry_seconds <= SYNC_INTERVAL / 2) sync->retry_seconds *= 2;
        else sync->retry_seconds = SYNC_INTERVAL;
        sync->next = now.tv_sec + (sync->retry_seconds ? sync->retry_seconds : SYNC_INTERVAL);
        kl_worker_close(&sync->worker);
    }
    if (!idle || !sync->wifi_address[0]) return;
    if (sync->originals_worker.pid) {
        int result = kl_worker_poll(&sync->originals_worker);
        if (result) {
            long uploaded = 0;
            if (result == 1) (void)kl_core_json_int(sync->originals_worker.reply, sync->originals_worker.length,
                                               "result.uploaded", &uploaded);
            if (uploaded) printf("webdav_originals_uploaded=%ld\n", uploaded);
            kl_worker_close(&sync->originals_worker);
        }
    }
    if (sync->publish_originals && !sync->originals_worker.pid && !sync->worker.pid) {
        char request[12 * 1024 + 128];
        size_t length = sync_request(request, sizeof(request), sync, DAV_ORIGINALS, NULL);
        sync->publish_originals = 0;
        if (length) (void)kl_worker_start_background(&sync->originals_worker, sync->program, sync->state, request, length);
    }
    if (sync->originals_worker.pid || sync->worker.pid) return;
    if (sync->returned_to_shelf) {
        sync->next = now.tv_sec;
        sync->returned_to_shelf = 0;
    }
    if (now.tv_sec < sync->next) return;
    char request[12 * 1024 + 128];
    size_t length = sync_request(request, sizeof(request), sync, DAV_SHELF, NULL);
    sync->next = now.tv_sec + SYNC_RETRY;
    if (!length) return;
    if (kl_worker_start_background(&sync->worker, sync->program, sync->state, request, length)) return;
    sync->deadline = now.tv_sec + 180;
}

static void run_sync(library *ui, int check) {
    ui->settings_notice = NULL;
    char address[KL_DAV_VALUE_MAX_BYTES + 1], allow_http[2];
    const char *problem = NULL;
    if (kl_dav_get(ui->inbox, KL_DAV_URL, address, sizeof(address)) ||
        kl_dav_get(ui->inbox, KL_DAV_ALLOW_HTTP, allow_http, sizeof(allow_http)))
        problem = "请检查 inbox/webdav.json 的格式";
    else if (!address[0])
        problem = "请在 WebDAV 设置中填写服务器地址";
    else if (!strncasecmp(address, "http://", 7) && allow_http[0] != '1')
        problem = "请在设置中打开「允许 HTTP」后重试";
    if (problem) {
        snprintf(ui->sync_message, sizeof(ui->sync_message), "%s", problem);
        return;
    }
    char request[12 * 1024 + 128];
    if (!sync_request(request, sizeof(request), ui->auto_sync, check ? DAV_CHECK : DAV_MANUAL, NULL)) {
        snprintf(ui->sync_message, sizeof(ui->sync_message), "WebDAV 配置路径无效");
        return;
    }
    cancel_background_sync(ui->auto_sync);
    operation op = check ? SYNC_CHECK : SYNC;
    enqueue(ui, op, NULL, request);
    snprintf(ui->sync_message, sizeof(ui->sync_message), "%s",
             ui->pending != op ? "WebDAV 任务无法启动" : check ? "正在测试连接" : "正在同步");
}

static void transfer_book(library *ui, const item *book) {
    char request[12 * 1024 + 256];
    if (!sync_request(request, sizeof(request), ui->auto_sync, DAV_MANUAL, book)) {
        ui->notice = "同步路径无效";
        return;
    }
    cancel_background_sync(ui->auto_sync);
    ui->managed_book = NULL;
    enqueue(ui, SYNC_FILE, NULL, request);
    if (ui->pending == SYNC_FILE)
        snprintf(ui->sync_message, sizeof(ui->sync_message), "%s", book->remote_file ? "正在下载" : "正在上传");
}

static int quote_android_books_config(const library *ui, char *quoted, size_t size) {
    char path[1024];
    int length = snprintf(path, sizeof(path), "%s/webdav.json", ui->inbox);
    return length > 0 && (size_t)length < sizeof(path) && !kl_core_json_quote(path, quoted, size);
}

static void request_android_books(library *ui, operation op) {
    android_book_browser *browser = &ui->android_books;
    char config[6 * 1024 + 3], location[(ANDROID_BOOK_DEPTH + 1) * (6 * ANDROID_BOOK_NAME + 4) + 4];
    char request[sizeof(config) + sizeof(location) + 160];
    int importing = op == ANDROID_BOOKS_IMPORT;
    if (importing && (!browser->active || browser->active > browser->count)) return;
    if (!quote_android_books_config(ui, config, sizeof(config))) {
        browser->notice = "WebDAV 配置路径无效";
        return;
    }
    size_t used = 0;
    location[used++] = '[';
    for (size_t i = 0; i < browser->depth + importing; i++) {
        if (i) location[used++] = ',';
        const char *segment = i == browser->depth ? browser->rows[browser->active - 1].name : browser->folders[i];
        if (kl_core_json_quote(segment, location + used, sizeof(location) - used - 2)) {
            browser->notice = "书库路径无效";
            return;
        }
        used += strlen(location + used);
    }
    location[used++] = ']';
    location[used] = '\0';
    if (importing) {
        snprintf(request, sizeof(request),
                 "{\"op\":\"import_android_book\",\"config\":%s,\"path\":%s,\"report_progress\":true}",
                 config, location);
    } else if (op == CLOUD_BOOKS_DOWNLOAD_ALL) {
        snprintf(request, sizeof(request),
                 "{\"op\":\"download_all_cloud_books\",\"config\":%s,\"folder\":%s,\"report_progress\":true}",
                 config, location);
    } else {
        browser->count = browser->total = 0;
        snprintf(request, sizeof(request),
                 "{\"op\":\"list_android_books\",\"config\":%s,\"folder\":%s,\"offset\":%zu,\"page_size\":%zu}",
                 config, location, browser->offset, browser->page_size);
    }
    if (cloud_download(op)) {
        cancel_background_sync(ui->auto_sync);
        browser->progress = 0;
    }
    enqueue(ui, op, NULL, request);
    browser->notice = ui->pending != op ? "书库任务无法启动" :
                      op == ANDROID_BOOKS_LIST ? "正在读取目录…" : NULL;
}

static void open_android_books(library *ui, size_t page_size) {
    ui->android_books = (android_book_browser){.page_size = page_size};
    ui->importing = IMPORT_ANDROID_BOOKS;
    request_android_books(ui, ANDROID_BOOKS_LIST);
}

static void back_android_books(library *ui) {
    android_book_browser *browser = &ui->android_books;
    if (cloud_download(ui->pending)) {
        cancel(ui);
        browser->active = 0;
        ui->auto_sync->refresh = 1;
        browser->notice = "下载已取消";
        return;
    }
    if (ui->pending == ANDROID_BOOKS_LIST) cancel(ui);
    if (browser->depth) {
        browser->depth--;
        browser->offset = 0;
        request_android_books(ui, ANDROID_BOOKS_LIST);
    } else {
        ui->importing = IMPORT_METHODS;
    }
}

static void sync_positions(library *ui, const item *book, const char *revision) {
    char progress[6 * 1024 + 3], request[sizeof(progress) + 244];
    if (kl_core_json_quote(ui->progress, progress, sizeof(progress)) < 0) return;
    if (revision) {
        snprintf(request, sizeof(request),
                 "{\"op\":\"choose_sync_position\",\"id\":\"%s\",\"binding\":\"%s\","
                 "\"progress\":%s,\"revision\":\"%s\"}", book->id, book->binding, progress, revision);
        enqueue(ui, SYNC_PICK, NULL, request);
    } else {
        snprintf(request, sizeof(request),
                 "{\"op\":\"sync_positions\",\"id\":\"%s\",\"binding\":\"%s\",\"progress\":%s}",
                 book->id, book->binding, progress);
        enqueue(ui, SYNC_POSITIONS, NULL, request);
    }
    if (ui->pending != IDLE) {
        ui->sync_book = book;
        ui->sync_count = ui->sync_page = 0;
    }
}

static void open_row(library *ui, const item *entry, int right) {
    if (ui->view == SHELF) {
        if (right) {
            if (!entry->remote_file || entry->cloud_only) manage_book(ui, entry);
        } else if (entry->remote_file) {
            char request[12 * 1024 + 256];
            if (!sync_request(request, sizeof(request), ui->auto_sync, DAV_OPEN_CLOUD, entry)) return;
            cancel_background_sync(ui->auto_sync);
            enqueue(ui, OPEN_CLOUD, NULL, request);
            if (ui->pending != OPEN_CLOUD) return;
            select_book(ui, entry->id, entry->binding, entry->source, entry->url, entry->toc, entry->cover_file, entry->name, entry->author);
            ui->selection->cloud = 1;
        } else if (entry->sync_conflict) sync_positions(ui, entry, NULL);
        else
            select_book(ui, entry->id, entry->binding, entry->source, entry->url, entry->toc, entry->cover_file, entry->name, entry->author);
    } else if (ui->view == SWITCH_SOURCES) {
        prepare_switch(ui, entry);
    } else if (ui->view == SWITCH_TOC) {
        apply_switch(ui, entry->url, entry != &ui->rows.items[ui->suggested]);
    } else if (ui->view == SOURCES && right) {
        char source[6 * sizeof(ui->source) + 3], json[sizeof(source) + 70];
        if (kl_core_json_quote(entry->source, source, sizeof(source)) < 0) return;
        snprintf(json, sizeof(json), "{\"op\":\"set_source\",\"source\":%s,\"enabled\":%s}",
                 source, entry->enabled ? "false" : "true");
        enqueue(ui, TOGGLE, "正在保存书源设置", json);
    } else if (ui->view == SOURCES) {
        if (!entry->enabled) { ui->notice = "请先启用该书源"; return; }
        int needs_webview = (entry->source_rules & SOURCE_SEARCH_WEBVIEW) != 0;
        snprintf(ui->source, sizeof(ui->source), "%s", entry->source);
        snprintf(ui->source_name, sizeof(ui->source_name), "%s", entry->name);
        show(ui, SEARCH);
        if (needs_webview) ui->notice = "此书源声明搜书需要 WebView";
    } else if (ui->view == RESULTS) {
        char url[6 * KL_URL_CAP + 3], source[6 * sizeof(ui->source) + 3];
        if (kl_core_json_quote(entry->url, url, sizeof(url)) < 0 ||
            kl_core_json_quote(entry->source, source, sizeof(source)) < 0) return;
        char json[sizeof(url) + sizeof(source) + 96];
        // This view is text-only. Let shelf_cover look up artwork in the
        // background after adding the book, without restarting a slow search.
        snprintf(json, sizeof(json), "{\"op\":\"detail\",\"source\":%s,\"url\":%s,\"from_search\":true}",
                 source, url);
        snprintf(ui->book_source, sizeof(ui->book_source), "%s", entry->source);
        snprintf(ui->book_source_name, sizeof(ui->book_source_name), "%s", entry->source_name);
        snprintf(ui->book_url, sizeof(ui->book_url), "%s", entry->url);
        snprintf(ui->book_title, sizeof(ui->book_title), "%s", entry->name);
        snprintf(ui->book_author, sizeof(ui->book_author), "%s", entry->author);
        ui->book_intro[0] = ui->book_toc[0] = ui->book_cover[0] = 0;
        if (ui->pending == FIND) pause_search(ui);
        ui->view = DETAIL;
        enqueue(ui, GET_DETAIL, "正在读取图书详情", json);
    }
}

static void request_shelf_intro(library *ui) {
    /* Download progress only changes the local coverage. Even an empty
       introduction should not trigger another network lookup on this visit. */
    if (ui->detail_intro_checked) {
        cancel(ui);
        return;
    }
    const item *book = ui->detail_book;
    char request[150];
    snprintf(request, sizeof(request), "{\"op\":\"shelf_intro\",\"id\":\"%s\",\"binding\":\"%s\",\"full\":true}",
             book->id, book->binding);
    enqueue(ui, SHELF_DETAIL_INTRO, NULL, request);
}

static void request_detail_scan(library *ui, int full_art) {
    const item *book = ui->detail_book;
    ui->detail_first = ui->detail_total = ui->detail_continuous = 0;
    ui->detail_complete = ui->detail_repair = ui->detail_needs_refresh = 0;
    char progress[6 * 1024 + 3], request[sizeof(progress) + 256];
    if (kl_core_json_quote(ui->progress, progress, sizeof(progress)) < 0)
        strcpy(progress, "null");
    snprintf(request, sizeof(request), "{\"op\":\"shelf_details\",\"id\":\"%s\",\"binding\":\"%s\",\"progress\":%s,\"full_art\":%s}",
             book->id, book->binding, progress, full_art ? "true" : "false");
    enqueue(ui, full_art ? SCAN_ART : SHELF_DETAILS, NULL, request);
}

static void request_shelf_details(library *ui) {
    request_detail_scan(ui, 0);
}

static int read_art_target(const char *json, size_t size, void *context) {
    art_repair *art = context;
    long index;
    if (art->next >= art->count || kl_core_json_int(json, size, "index", &index) ||
        index < 0 || index >= 16384) return -1;
    art_target *target = &art->targets[art->next++];
    target->index = (size_t)index;
    return kl_core_json_str(json, size, "token", target->token, sizeof(target->token)) ||
           strlen(target->token) != 64 || strspn(target->token, "0123456789abcdef") != 64;
}

static void read_art_targets(art_repair *art, const char *json, size_t size, long total, int partial) {
    const char *notice = art->notice;
    clear_art(art);
    art->notice = notice;
    art->partial = partial;
    long count, missing;
    /* A chapter can also have a title image outside the body placements. */
    if (kl_core_json_int(json, size, "result.artChapters", &count) || count < 1 || count > total ||
        kl_core_json_int(json, size, "result.missingImages", &missing) || missing < count ||
        missing > count * (KL_SOURCE_IMAGE_LIMIT + 1)) return;
    art->targets = calloc((size_t)count, sizeof(*art->targets));
    if (!art->targets) return;
    art->count = (size_t)count;
    if (kl_core_json_array_view(json, size, "result.artTargets", read_art_target, art) ||
        art->next != art->count) {
        clear_art(art);
        return;
    }
    art->next = 0;
    art->missing = (size_t)missing;
}

static void finish_art_repair(library *ui, const char *notice) {
    int full = ui->art.full;
    clear_art(&ui->art);
    ui->art.notice = notice;
    request_detail_scan(ui, full);
}

/* A repair owns only the detail view's worker. Do not replace the book's
   download task, advance its checkpoint or alter a reading bookmark. */
static void next_art_target(library *ui) {
    art_repair *art = &ui->art;
    const item *book = ui->detail_book;
    if (!book || art->next >= art->count) return;
    if (kl_download_source_retry(ui->downloads, book->source, time(NULL))) {
        finish_art_repair(ui, "书源限流，请稍后重试");
        return;
    }
    const art_target *target = &art->targets[art->next];
    char request[256];
    snprintf(request, sizeof(request),
             "{\"op\":\"repair_illustrations\",\"id\":\"%s\",\"binding\":\"%s\",\"index\":%zu,\"token\":\"%s\"}",
             book->id, book->binding, target->index, target->token);
    enqueue(ui, REPAIR_ART, NULL, request);
    if (ui->pending != REPAIR_ART) finish_art_repair(ui, "补图未启动，请重试");
}

static void art_receipt(library *ui, const char *json, size_t size, int valid) {
    art_repair *art = &ui->art;
    if (!ui->detail_book || !art->targets) { cancel(ui); return; }
    char status[24] = "", code[48] = "";
    if (valid) (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
    else if (json) (void)kl_core_json_str(json, size, "errorCode", code, sizeof(code));
    printf("illustration_repair chapter=%zu status=%s\n", art->targets[art->next].index + 1,
           status[0] ? status : "failed");
    if (!strcmp(code, "RATE_LIMITED")) {
        kl_download_defer_source(ui->downloads, ui->detail_book->source, kl_book_retry_at(&ui->worker, time(NULL)));
        finish_art_repair(ui, "书源限流，请稍后重试");
        return;
    }
    if (!valid && (!json || !strcmp(code, "NETWORK_FAILED") || !strcmp(code, "STORAGE_FULL"))) {
        finish_art_repair(ui, "补图中断，请重试");
        return;
    }
    if (!strcmp(status, "changed")) art->changed = 1;
    else if (strcmp(status, "repaired") && strcmp(status, "ready")) art->failed = 1;
    if (++art->next < art->count) next_art_target(ui);
    else if (art->changed || art->failed)
        finish_art_repair(ui, art->changed ? "章节有变化，已保留原文" : "部分插图暂不可用");
    else {
        /* Each receipt confirms that chapter has no gaps left. The body
           coverage is unchanged, so a second full scan would just repeat I/O. */
        int partial = art->partial;
        clear_art(art);
        art->partial = partial;
        art->notice = partial ? "已补齐查到的插图" : "已补齐";
        if (ui->show_resume) cancel(ui);
        else request_shelf_intro(ui);
    }
}

static void restore_position(library *ui) {
    const item *book = ui->detail_book;
    char progress[6 * 1024 + 3], request[sizeof(progress) + 236];
    if (strlen(ui->resume_token) != 64 || strspn(ui->resume_token, "0123456789abcdef") != 64 ||
        kl_core_json_quote(ui->progress, progress, sizeof(progress)) < 0) return;
    snprintf(request, sizeof(request),
             "{\"op\":\"restore_reading_position\",\"progress\":%s,\"id\":\"%s\",\"binding\":\"%s\",\"token\":\"%s\"}",
             progress, book->id, book->binding, ui->resume_token);
    enqueue(ui, RESTORE_POSITION, NULL, request);
    ui->cover_notice = ui->pending == RESTORE_POSITION ? "切换中…" : "切换失败，请重试";
}

static int catalog_eligible(const item *book) {
    return !book->remote_file && strcmp(book->source, KL_LOCAL_SOURCE);
}

static void release_batch_switch(shelf_switch *batch) {
    free_list(&batch->sources);
    free(batch->books);
    *batch = (shelf_switch){0};
}

static void open_batch_switch(library *ui) {
    if (ui->pending != IDLE || !ui->selected_count) return;
    shelf_switch *batch = &ui->batch;
    batch->books = calloc(ui->selected_count, sizeof(*batch->books));
    if (!batch->books) { ui->notice = "无法读取已选书籍"; return; }
    for (size_t i = 0; i < ui->rows.count; i++) {
        const item *book = &ui->rows.items[i];
        if (!book->selected) continue;
        batch->books[batch->count++].book = book;
        if (catalog_eligible(book)) batch->online++;
    }
    batch->stage = BATCH_PICK;
    if (!batch->online) return;
    kl_worker_close(&ui->cover_worker);
    kl_worker_close(&ui->intro_worker);
    enqueue(ui, BATCH_SOURCES, NULL, "{\"op\":\"sources\"}");
    if (ui->pending != BATCH_SOURCES) batch->notice = "无法读取书源";
}

static void finish_batch_book(library *ui, const char *status, const char *code) {
    shelf_switch *batch = &ui->batch;
    batch_book *row = &batch->books[batch->next++];
    const item *book = row->book;
    if (!strcmp(status, "switched") || !strcmp(status, "unread")) {
        batch->switched++;
        row->result = !strcmp(status, "switched") ? "已换源 · 已保留书签" : "已换源 · 尚未阅读";
        kl_download_task *task = kl_download_find(ui->downloads, book->id, book->binding);
        if (task) kl_download_cancel(ui->downloads, task);
    } else if (!strcmp(status, "local")) row->result = "本地书籍";
    else if (!strcmp(status, "same")) row->result = "已在目标书源";
    else if (!strcmp(status, "unmatched")) row->result = "未找到匹配书籍";
    else if (!strcmp(status, "multiple")) row->result = "存在多个候选，需手动选择";
    else if (!strcmp(status, "position")) row->result = "无法定位章节，需手动选择";
    else if (!strcmp(status, "changed")) row->result = "书架条目已变化";
    else {
        batch->failed++;
        row->result = kl_book_rule_problem(code);
        if (!row->result) row->result = !strcmp(code, "NETWORK_FAILED") ? "连接失败" :
            !strcmp(code, "RATE_LIMITED") ? "书源限流" :
            !strcmp(code, "SOURCE_HTTP_FAILED") ? "目标书源无法访问" : "换源失败";
    }
    printf("batch_switch=%s id=%s\n", status[0] ? status : "failed", book->id);
}

static void advance_batch_switch(library *ui) {
    shelf_switch *batch = &ui->batch;
    char source[6 * sizeof(batch->source) + 3], progress[6 * 1024 + 3];
    int invalid = kl_core_json_quote(batch->source, source, sizeof(source)) < 0 ||
                  kl_core_json_quote(ui->progress, progress, sizeof(progress)) < 0;
    while (!batch->stopping && batch->next < batch->count) {
        const item *book = batch->books[batch->next].book;
        if (!catalog_eligible(book)) finish_batch_book(ui, "local", "");
        else if (!strcmp(book->source, batch->source)) finish_batch_book(ui, "same", "");
        else if (invalid) finish_batch_book(ui, "failed", "");
        else {
            char request[sizeof(source) + sizeof(progress) + 160];
            snprintf(request, sizeof(request), "{\"op\":\"batch_switch_book\",\"id\":\"%s\","
                     "\"binding\":\"%s\",\"source\":%s,\"progress\":%s}", book->id, book->binding, source, progress);
            enqueue(ui, BATCH_SWITCH, NULL, request);
            if (ui->pending == BATCH_SWITCH) return;
            finish_batch_book(ui, "failed", "");
        }
    }
    batch->stage = BATCH_DONE;
    printf("batch_switch=finished checked=%zu total=%zu switched=%zu skipped=%zu failed=%zu\n",
           batch->next, batch->count, batch->switched, batch->next - batch->switched - batch->failed, batch->failed);
}

static void start_batch_switch(library *ui, const item *source) {
    shelf_switch *batch = &ui->batch;
    snprintf(batch->source, sizeof(batch->source), "%s", source->source);
    snprintf(batch->name, sizeof(batch->name), "%s", source->name);
    free_list(&batch->sources);
    batch->page = 0;
    batch->stage = BATCH_RUNNING;
    cancel_background_sync(ui->auto_sync);
    kl_download_suspend(ui->downloads);
    advance_batch_switch(ui);
}

static void close_batch_switch(library *ui) {
    if (ui->batch.stage == BATCH_RUNNING) {
        ui->batch.stopping = 1;
        return;
    }
    int reload = ui->batch.stage == BATCH_DONE;
    if (ui->pending == BATCH_SOURCES) cancel(ui);
    release_batch_switch(&ui->batch);
    if (reload) show(ui, SHELF);
}

static int parse_batch_source(const char *json, size_t size, void *context) {
    int enabled;
    if (kl_core_json_bool(json, size, "enabled", &enabled) || !enabled) return 0;
    return parse_row(json, size, context);
}

static kl_download_ref download_ref(const item *book) {
    return (kl_download_ref){book->id, book->binding, book->name, book->source, book->url, book->toc, book->author};
}

static void open_shelf_details(library *ui, item *book) {
    clear_art(&ui->art);
    ui->detail_manage = ui->confirm_remove = 0;
    ui->cover_notice = NULL;
    ui->detail_book = book;
    ui->detail_intro_checked = 0;
    ui->show_resume = ui->at_previous = 0;
    ui->resume_text[0] = ui->resume_token[0] = '\0';
    ui->detail_page = ui->detail_pages = 0;
    ui->detail_source[0] = ui->detail_cached[0] = ui->detail_download[0] = ui->detail_intro[0] = '\0';
    ui->notice = NULL;
    kl_worker_close(&ui->cover_worker);
    if (book->remote_file && !book->cloud_only) {
        snprintf(ui->detail_download, sizeof(ui->detail_download), "打开后可保存离线副本");
        return;
    }
    if (catalog_eligible(book)) (void)kl_download_track(ui->downloads, download_ref(book), 0);
    request_shelf_details(ui);
}

static void close_shelf_details(library *ui) {
    if (ui->pending == SET_SHELF_REFRESH || ui->pending == RESTORE_POSITION) return;
    if (ui->pending == SHELF_DETAILS || ui->pending == SHELF_DETAIL_INTRO || repairing_art(ui->pending)) cancel(ui);
    clear_art(&ui->art);
    ui->detail_manage = ui->confirm_remove = 0;
    ui->detail_book = NULL;
    ui->cover_notice = NULL;
}

static void open_downloads(library *ui) {
    for (size_t i = 0; i < ui->rows.count; ++i) {
        const item *book = &ui->rows.items[i];
        if (catalog_eligible(book)) (void)kl_download_track(ui->downloads, download_ref(book), 0);
    }
    kl_worker_close(&ui->cover_worker);
    ui->downloads_open = 1;
    ui->downloads_page = 0;
}

static void prune_downloads(library *ui) {
    for (size_t i = ui->downloads->count; i > 0; --i) {
        const kl_download_task *task = &ui->downloads->tasks[i - 1];
        size_t row;
        for (row = 0; row < ui->rows.count; ++row) {
            const item *book = &ui->rows.items[row];
            if (!strcmp(book->id, task->id) && !strcmp(book->binding, task->binding)) break;
        }
        if (row == ui->rows.count) kl_download_forget(ui->downloads, i - 1);
    }
}

static void next_catalog_refresh(library *ui) {
    shelf_refresh *run = &ui->catalog;
    while (!run->stopping && run->next < run->end) {
        const item *book = &ui->rows.items[run->next++];
        if (!catalog_eligible(book) || (!run->single && book->skip_shelf_refresh)) continue;
        if (!run->single && kl_download_source_retry(ui->downloads, book->source, time(NULL))) {
            run->limited = 1;
            run->skipped++;
            run->total--;
            continue;
        }
        struct timespec now;
        char request[176];
        int length = snprintf(request, sizeof(request),
                              "{\"op\":\"refresh_shelf_catalog\",\"id\":\"%s\",\"binding\":\"%s\",\"batch\":%s}",
                              book->id, book->binding, run->single ? "false" : "true");
        if (!clock_gettime(CLOCK_MONOTONIC, &now) && length > 0 && (size_t)length < sizeof(request) &&
            !kl_worker_start(&run->worker, ui->program, ui->state, request, (size_t)length)) {
            run->deadline = now.tv_sec + 30;
            return;
        }
        run->checked++;
        run->failed++;
    }
    printf("shelf_catalog=finished checked=%zu total=%zu failed=%zu updated=%zu added=%zu baselines=%zu skipped=%zu\n",
           run->checked, run->total, run->failed, run->updated, run->added, run->baselines, run->skipped);
}

static void start_catalog_refresh(library *ui, const item *book) {
    size_t first = book ? (size_t)(book - ui->rows.items) : 0;
    size_t end = book ? first + 1 : ui->rows.count;
    ui->catalog = (shelf_refresh){.next = first, .end = end, .visible = 1, .single = book != NULL};
    for (size_t i = first; i < end; i++) {
        const item *candidate = &ui->rows.items[i];
        if (!catalog_eligible(candidate)) continue;
        if (!book && candidate->skip_shelf_refresh) ui->catalog.skipped++;
        else ui->catalog.total++;
    }
    kl_download_suspend(ui->downloads);
    kl_worker_close(&ui->cover_worker);
    next_catalog_refresh(ui);
}

static int poll_catalog_refresh(library *ui) {
    shelf_refresh *run = &ui->catalog;
    kl_worker *worker = &run->worker;
    if (!worker->pid) return 0;
    int result = kl_worker_poll(worker), ok = 0, baseline = 0;
    struct timespec now;
    if (!result && !clock_gettime(CLOCK_MONOTONIC, &now) && now.tv_sec < run->deadline) return 0;
    char status[24] = "", code[40] = "";
    long added = 0, unread = 0, total = 0;
    run->checked++;
    if (result == 1 && !kl_core_json_validate_object(worker->reply, worker->length) &&
        !kl_core_json_bool(worker->reply, worker->length, "ok", &ok) && ok)
        (void)kl_core_json_str(worker->reply, worker->length, "result.status", status, sizeof(status));
    if (!run->single && !strcmp(status, "skipped")) {
        ui->rows.items[run->next - 1].skip_shelf_refresh = 1;
        run->total--;
        run->checked--;
        run->skipped++;
    } else if (!strcmp(status, "refreshed") && !kl_core_json_int(worker->reply, worker->length, "result.added", &added) &&
        !kl_core_json_int(worker->reply, worker->length, "result.unread", &unread) &&
        added >= 0 && added <= 16384 && unread >= 0 && unread <= 16384) {
        item *book = &ui->rows.items[run->next - 1];
        book->unread_chapters = (unsigned)unread;
        book->reading = READING_UNCHECKED;
        (void)kl_core_json_bool(worker->reply, worker->length, "result.baseline", &baseline);
        run->baselines += !!baseline;
        run->updated += added > 0;
        run->added += (size_t)added;
        kl_download_task *task = kl_download_track(ui->downloads, download_ref(book), 0);
        if (task && !kl_core_json_int(worker->reply, worker->length, "result.total", &total) &&
            total > 0 && total <= 16384 && (added || (!kl_download_partial(task) && task->total && task->total != (size_t)total)))
            kl_download_catalog_changed(ui->downloads, task, (size_t)total);
        if (run->single && ui->detail_book) request_shelf_details(ui);
    } else {
        run->failed++;
        if (result == 1 && !kl_core_json_str(worker->reply, worker->length, "errorCode", code, sizeof(code)) &&
            !strcmp(code, "RATE_LIMITED")) {
            run->limited = 1;
            kl_download_defer_source(ui->downloads, ui->rows.items[run->next - 1].source,
                                     kl_book_retry_at(worker, time(NULL)));
        }
    }
    kl_worker_close(worker);
    next_catalog_refresh(ui);
    return 1;
}

static void close_catalog_panel(library *ui) {
    if (ui->catalog.worker.pid) ui->catalog.stopping = 1;
    else ui->catalog.visible = 0;
}

static void edit_shelf_cover(library *ui, const char *name) {
    const item *book = ui->detail_book;
    char inbox[6 * 1024 + 3], filename[6 * KL_WALLPAPER_NAME + 3], edit[sizeof(filename) + 52];
    char request[sizeof(inbox) + sizeof(edit) + 160];
    struct timespec now;
    if (kl_core_json_quote(ui->inbox, inbox, sizeof(inbox)) < 0 ||
        (name && kl_core_json_quote(name, filename, sizeof(filename)) < 0) || clock_gettime(CLOCK_MONOTONIC, &now)) {
        ui->cover_notice = "无法读取图片目录";
        return;
    }
    if (name) snprintf(edit, sizeof(edit), "{\"action\":\"choose\",\"name\":%s}", filename);
    else strcpy(edit, "{\"action\":\"reset\"}");
    int length = snprintf(request, sizeof(request), "{\"op\":\"set_shelf_cover\",\"id\":\"%s\",\"binding\":\"%s\","
                          "\"inbox\":%s,\"edit\":%s}", book->id, book->binding, inbox, edit);
    if (length <= 0 || (size_t)length >= sizeof(request) ||
        kl_worker_start(&ui->cover_worker, ui->program, ui->state, request, (size_t)length)) {
        ui->cover_notice = "无法启动封面保存";
        return;
    }
    ui->cover_deadline = now.tv_sec + 30;
    ui->cover_writing = 1;
    ui->cover_notice = "正在保存…";
}

static int poll_cover_choice(library *ui) {
    if (!ui->cover_writing) return 0;
    kl_worker *worker = &ui->cover_worker;
    int result = kl_worker_poll(worker), ok = 0;
    struct timespec now;
    if (!result && !clock_gettime(CLOCK_MONOTONIC, &now) && now.tv_sec < ui->cover_deadline) return 0;
    char status[24] = "";
    if (result > 0 && !kl_core_json_validate_object(worker->reply, worker->length) &&
        !kl_core_json_bool(worker->reply, worker->length, "ok", &ok) && ok) {
        (void)kl_core_json_str(worker->reply, worker->length, "result.status", status, sizeof(status));
    }
    int saved = !strcmp(status, "saved"), reset = !strcmp(status, "reset");
    if (saved || reset) {
        item *book = ui->detail_book;
        read_cover_file(worker->reply, worker->length, "result.coverFile", book->cover_file);
        book->cover_checked = saved;
        remember_shelf_cover(ui->shelf_cache, &ui->rows);
        ui->cover_picker = 0;
        ui->detail_manage = 0;
        kl_wallpaper_list_close(&ui->cover_files);
        ui->auto_sync->returned_to_shelf = 1;
        ui->cover_notice = saved ? "封面已更新" : "已恢复原封面";
        printf("shelf_cover_edit=%s\n", status);
    } else {
        ui->cover_notice = !strcmp(status, "invalid_image") ? "无法读取这张图片，请检查格式或尺寸" :
                           !strcmp(status, "changed") ? "书籍已变化，请重新打开详情" : "封面保存失败，请重试";
        printf("shelf_cover_edit=%s\n", status[0] ? status : "failed");
    }
    kl_worker_close(worker);
    ui->cover_writing = 0;
    return 1;
}

static void add_book(library *ui, int open) {
    if (!ui->book_toc[0]) return;
    char source[6 * sizeof(ui->book_source) + 3], title[6 * sizeof(ui->book_title) + 3];
    char author[6 * sizeof(ui->book_author) + 3], url[6 * KL_URL_CAP + 3], toc[sizeof(url)];
    if (kl_core_json_quote(ui->book_source, source, sizeof(source)) < 0 ||
        kl_core_json_quote(ui->book_title, title, sizeof(title)) < 0 ||
        kl_core_json_quote(ui->book_author, author, sizeof(author)) < 0 ||
        kl_core_json_quote(ui->book_url, url, sizeof(url)) < 0 ||
        kl_core_json_quote(ui->book_toc, toc, sizeof(toc)) < 0) return;
    char json[sizeof(source) + sizeof(title) + sizeof(author) + sizeof(url) + sizeof(toc) + 200];
    snprintf(json, sizeof(json), "{\"op\":\"add_book\",\"book\":{\"source\":%s,"
             "\"name\":%s,\"author\":%s,\"bookUrl\":%s,\"tocUrl\":%s,\"coverFile\":\"%s\"}}",
             source, title, author, url, toc, ui->book_cover);
    ui->open_after_add = open;
    enqueue(ui, ADD, "正在加入书架", json);
}

static void manage_book(library *ui, const item *book) {
    ui->managed_book = book;
    ui->confirm_cache = 0;
    ui->exporting_cache = 0;
    ui->managed_source[0] = '\0';
    ui->manual_original_upload = !book->remote_file && !strcmp(book->source, KL_LOCAL_SOURCE) &&
                                 offer_manual_upload(ui->inbox);
    if (strcmp(book->source, KL_LOCAL_SOURCE))
        enqueue(ui, MANAGED_SOURCE, ui->notice, "{\"op\":\"sources\"}");
}

static void cancel_book_management(library *ui) {
    ui->managed_book = NULL;
    ui->exporting_cache = 0;
    if (ui->pending == MANAGED_SOURCE || ui->pending == EXPORT_CACHED_BOOK) cancel(ui);
}

static void export_cached_book(library *ui, const char *format) {
    const item *book = ui->managed_book;
    char inbox[6 * 1024 + 3], request[sizeof(inbox) + 200];
    if (kl_core_json_quote(ui->inbox, inbox, sizeof(inbox)) < 0) {
        snprintf(ui->cache_export_message, sizeof(ui->cache_export_message), "无法读取导出目录");
        return;
    }
    snprintf(request, sizeof(request), "{\"op\":\"export_cached_book\",\"id\":\"%s\",\"binding\":\"%s\","
             "\"inbox\":%s,\"format\":\"%s\"}", book->id, book->binding, inbox, format);
    enqueue(ui, EXPORT_CACHED_BOOK, NULL, request);
    snprintf(ui->cache_export_message, sizeof(ui->cache_export_message), "%s",
             ui->pending == EXPORT_CACHED_BOOK ? "正在导出缓存…" : "导出任务无法启动");
    ui->notice = NULL;
}

static int read_managed_source(const char *json, size_t size, void *context) {
    library *ui = context;
    char source[256];
    if (!kl_core_json_str(json, size, "source", source, sizeof(source)) &&
        !strcmp(source, ui->managed_book->source)) {
        (void)kl_core_json_str(json, size, "name", ui->managed_source, sizeof(ui->managed_source));
    }
    return 0;
}

static void remove_book(library *ui, int delete_local) {
    const item *book = ui->managed_book;
    char json[160];
    snprintf(json, sizeof(json), "{\"op\":\"remove_book\",\"id\":\"%s\",\"binding\":\"%s\",\"delete_local\":%s}",
             book->id, book->binding, delete_local ? "true" : "false");
    kl_download_task *task = kl_download_find(ui->downloads, book->id, book->binding);
    if (task) kl_download_cancel(ui->downloads, task);
    ui->managed_book = NULL;
    if (delete_local) cancel_background_sync(ui->auto_sync);
    enqueue(ui, REMOVE, delete_local ? "正在删除本地文件" : "正在移出书架", json);
}

static void clear_offline_cache(library *ui) {
    const item *book = ui->managed_book;
    char progress[6 * 1024 + 3], json[sizeof(progress) + 128];
    ui->managed_book = NULL;
    if (kl_core_json_quote(ui->progress, progress, sizeof(progress)) < 0) {
        ui->notice = "无法读取本地数据路径";
        return;
    }
    snprintf(json, sizeof(json), "{\"op\":\"clear_book_cache\",\"id\":\"%s\",\"binding\":\"%s\",\"progress\":%s}",
             book->id, book->binding, progress);
    kl_download_task *task = kl_download_track(ui->downloads, download_ref(book), 0);
    if (task) kl_download_cancel(ui->downloads, task);
    strcpy(ui->cache_id, book->id);
    strcpy(ui->cache_binding, book->binding);
    enqueue(ui, CLEAR_OFFLINE, "正在清理离线正文", json);
}

static void optional_field(const char *json, size_t size, const char *path, char *field, size_t capacity) {
    char value[4096];
    if (capacity <= sizeof(value) && !kl_core_json_str(json, size, path, value, capacity) && value[0])
        memcpy(field, value, strlen(value) + 1);
}

static void search_summary(library *ui, const char *json, size_t size, size_t added) {
    long total = 0, successful = 0, failed = 0, unfinished = 0, webview = 0, script_timeout = 0;
    long login_required = 0, oversized = 0, incomplete = 0, rate_limited = 0;
    long verification = 0, check_failed = 0;
    int truncated = 0;
    (void)kl_core_json_int(json, size, "result.total", &total);
    (void)kl_core_json_int(json, size, "result.successful", &successful);
    (void)kl_core_json_int(json, size, "result.failed", &failed);
    (void)kl_core_json_int(json, size, "result.unfinished", &unfinished);
    (void)kl_core_json_bool(json, size, "result.truncated", &truncated);
    (void)kl_core_json_int(json, size, "result.webViewRequired", &webview);
    (void)kl_core_json_int(json, size, "result.jsTimedOut", &script_timeout);
    (void)kl_core_json_int(json, size, "result.loginRequired", &login_required);
    (void)kl_core_json_int(json, size, "result.verificationRequired", &verification);
    (void)kl_core_json_int(json, size, "result.loginCheckFailed", &check_failed);
    (void)kl_core_json_int(json, size, "result.oversizedResponses", &oversized);
    (void)kl_core_json_int(json, size, "result.incompleteResponses", &incomplete);
    (void)kl_core_json_int(json, size, "result.rateLimited", &rate_limited);
    if (ui->pending == FIND || ui->pending == FIND_SWITCH) {
        long next_offset = 0;
        (void)kl_core_json_int(json, size, "result.nextSourceOffset", &next_offset);
        int resumed = ui->search_resume[0] != '\0';
        read_search_resume(ui, json, size);
        if (ui->search_resume[0] || resumed) {
            // New replies include failures from earlier batches. A successful
            // retry clears those failures, even if the first source was slow.
            ui->search_batch_failed = 0;
            ui->search_source_offset = 0;
        } else if (!unfinished || ui->rows.count == LIST_LIMIT) ui->search_source_offset = 0;
        else if (next_offset > ui->search_source_offset) ui->search_source_offset = next_offset;
        ui->search_remaining = unfinished > 0 && ui->rows.count < LIST_LIMIT &&
                               (ui->search_resume[0] || ui->search_source_offset);
        ui->search_batch_failed |= failed > 0 || (unfinished > 0 && !ui->search_remaining);
        if (ui->search_source_offset) printf("search_source_offset=%ld\n", ui->search_source_offset);
    }
    if (ui->pending == FIND) {
        int requested = ui->search_requested;
        if (successful && requested > ui->search_page) {
            ui->search_page = requested;
            ui->search_page_has_new = added > 0;
        } else if (requested == ui->search_page && added) ui->search_page_has_new = 1;
        ui->search_retry = (ui->search_remaining || ui->search_batch_failed) ? requested : 0;
        if (!total || ui->rows.count == LIST_LIMIT) ui->search_end = 1;
        else if (successful) ui->search_end = !ui->search_page_has_new;
        printf("search_page requested=%d loaded=%d added=%zu retry=%d end=%d\n",
               requested, ui->search_page, added, ui->search_retry, ui->search_end);
    }
    char headline[48], login[48] = "", limited[48] = "", failures[48] = "", pending[48] = "";
    if (ui->rows.count) snprintf(headline, sizeof(headline), "%zu 条结果", ui->rows.count);
    else snprintf(headline, sizeof(headline), "%s", !total ? "没有启用的书源" :
                  unfinished ? "搜索未完成" : !successful ? "书源搜索失败" : "没有匹配的书");
    if (ui->pending == FIND && ui->search_end && !ui->search_retry && ui->rows.count &&
        !truncated && ui->rows.count < LIST_LIMIT)
        snprintf(headline, sizeof(headline), "%zu 条结果 · 已到底", ui->rows.count);
    if (verification) snprintf(failures, sizeof(failures), " · %ld 源需验证码", verification);
    else if (check_failed) snprintf(failures, sizeof(failures), " · %ld 源登录检查失败", check_failed);
    else if (webview && script_timeout) snprintf(failures, sizeof(failures), "%s", " · 需 WebView / 脚本超时");
    else if (webview) snprintf(failures, sizeof(failures), " · %ld 需 WebView", webview);
    else if (script_timeout) snprintf(failures, sizeof(failures), " · %ld 脚本超时", script_timeout);
    else if (oversized) snprintf(failures, sizeof(failures), " · %ld 源页面过大", oversized);
    else if (incomplete) snprintf(failures, sizeof(failures), " · %ld 源页面不完整", incomplete);
    else if (failed > login_required + rate_limited)
        snprintf(failures, sizeof(failures), " · %ld 源失败", failed - login_required - rate_limited);
    if (login_required > 0) snprintf(login, sizeof(login), " · %ld 源需登录", login_required);
    if (rate_limited > 0) snprintf(limited, sizeof(limited), " · %ld 源限流", rate_limited);
    if (unfinished) snprintf(pending, sizeof(pending), " · %ld 源未完成", unfinished);
    snprintf(ui->results_notice, sizeof(ui->results_notice), "%s%s%s%s%s%s", headline, login, limited, failures, pending,
             truncated ? " · 仅显示部分结果" : "");
    ui->notice = ui->results_notice;
    printf("search_sources total=%ld successful=%ld failed=%ld unfinished=%ld truncated=%d login_required=%ld rate_limited=%ld\n",
           total, successful, failed, unfinished, truncated, login_required, rate_limited);
}

static int read_sync_choice(const char *json, size_t size, void *context) {
    library *ui = context;
    if (ui->sync_count >= SYNC_CHOICES) return -1;
    sync_choice *choice = &ui->sync_choices[ui->sync_count];
    if (kl_core_json_str(json, size, "id", choice->id, sizeof(choice->id)) ||
        strlen(choice->id) != 64 || strspn(choice->id, "0123456789abcdef") != 64 ||
        kl_core_json_str(json, size, "preview", choice->preview, sizeof(choice->preview)) ||
        kl_core_json_str(json, size, "chapter", choice->chapter, sizeof(choice->chapter)) ||
        kl_core_json_str(json, size, "place", choice->place, sizeof(choice->place)) ||
        kl_core_json_bool(json, size, "missing", &choice->missing) ||
        kl_core_json_bool(json, size, "local", &choice->local)) return -1;
    ui->sync_count++;
    return 0;
}

typedef struct { shelf_group rows[SHELF_GROUP_LIMIT]; size_t count; } shelf_group_list;

static int parse_group(const char *json, size_t length, void *context) {
    shelf_group_list *groups = context;
    if (groups->count == SHELF_GROUP_LIMIT) return -1;
    shelf_group *group = &groups->rows[groups->count];
    if (kl_core_json_str(json, length, "id", group->id, sizeof(group->id)) || !safe_id(group->id) ||
        kl_core_json_str(json, length, "name", group->name, sizeof(group->name)) || !group->name[0]) return -1;
    (void)kl_core_json_bool(json, length, "pinned", &group->pinned);
    (void)kl_core_json_int(json, length, "manualRank", &group->rank);
    groups->count++;
    return 0;
}

static int parse_android_book(const char *json, size_t length, void *context) {
    android_book_browser *browser = context;
    if (browser->count >= browser->page_size) return -1;
    android_book_row *row = &browser->rows[browser->count];
    *row = (android_book_row){0};
    if (kl_core_json_str(json, length, "name", row->name, sizeof(row->name)) || !row->name[0] ||
        strpbrk(row->name, "/\\") || kl_core_json_bool(json, length, "directory", &row->directory)) return -1;
    browser->count++;
    return 0;
}

static void android_books_receipt(library *ui, operation op, const char *json, size_t size, int valid) {
    android_book_browser *browser = &ui->android_books;
    char status[32] = "", code[48] = "";
    if (valid) (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
    else if (json) (void)kl_core_json_str(json, size, "errorCode", code, sizeof(code));
    const char *notice = !strcmp(status, "unconfigured") ? "请先在设置中填写 WebDAV 连接信息" :
                         !strcmp(code, "WEBDAV_AUTH_FAILED") ? "WebDAV 账号或密码有误" :
                         !strcmp(code, "WEBDAV_FORBIDDEN") ? "WebDAV 未授予访问权限" :
                         !strcmp(status, "missing_folder") ? "云端书库目录尚未建立" :
                         !strcmp(status, "missing_file") ? "原书已移走，请刷新目录" :
                         op == ANDROID_BOOKS_LIST ? "书库读取失败，可点刷新重试" : "传输失败，请检查网络和剩余空间";
    if (op == ANDROID_BOOKS_LIST) {
        long total, offset;
        if (!strcmp(status, "listed") && !kl_core_json_int(json, size, "result.total", &total) &&
            !kl_core_json_int(json, size, "result.offset", &offset) && offset >= 0 && total >= offset &&
            !kl_core_json_array_view(json, size, "result.rows", parse_android_book, browser)) {
            browser->offset = (size_t)offset;
            browser->total = (size_t)total;
            notice = total ? NULL : "目录里没有可下载的书籍";
        } else browser->count = 0;
        browser->notice = notice;
    } else if (op == CLOUD_BOOKS_DOWNLOAD_ALL) {
        long downloaded, local, failed;
        if (!strcmp(status, "complete") && !kl_core_json_int(json, size, "result.downloaded", &downloaded) &&
            !kl_core_json_int(json, size, "result.alreadyLocal", &local) &&
            !kl_core_json_int(json, size, "result.failed", &failed)) {
            if (!failed) for (size_t i = 0; i < browser->count; i++)
                browser->rows[i].downloaded = !browser->rows[i].directory;
            if (failed) snprintf(browser->summary, sizeof(browser->summary), "已下载 %ld 本 · 失败 %ld 项 · 已有 %ld 本",
                                 downloaded, failed, local);
            else snprintf(browser->summary, sizeof(browser->summary), "已下载 %ld 本 · 本机已有 %ld 本", downloaded, local);
            browser->notice = downloaded || local || failed ? browser->summary : "目录里没有可下载的书籍";
            printf("cloud_download_all downloaded=%ld local=%ld failed=%ld\n", downloaded, local, failed);
        } else browser->notice = notice;
        ui->auto_sync->refresh = 1;
    } else if (!strcmp(status, "downloaded") || !strcmp(status, "already_local")) {
        if (browser->active && browser->active <= browser->count)
            browser->rows[browser->active - 1].downloaded = 1;
        browser->notice = NULL;
        ui->auto_sync->refresh = 1;
    } else {
        browser->notice = notice;
    }
    browser->active = 0;
    cancel(ui);
    printf("android_books=%s\n", status[0] ? status : "failed");
}

static void annotation_sync_notice(const char *json, size_t size, char *text, size_t capacity) {
    char status[24] = "";
    if (kl_core_json_str(json, size, "result.annotations.status", status, sizeof(status))) return;
    if (!strcmp(status, "failed")) snprintf(text, capacity, "标注同步失败，可重试");
    else if (!strcmp(status, "deferred")) snprintf(text, capacity, "返回书架时同步标注");
    else {
        long received = 0, removed = 0, skipped = 0;
        (void)kl_core_json_int(json, size, "result.annotations.received", &received);
        (void)kl_core_json_int(json, size, "result.annotations.removed", &removed);
        (void)kl_core_json_int(json, size, "result.annotations.skipped", &skipped);
        if (skipped) snprintf(text, capacity, "接收标注 %ld 条，%ld 本待同步", received, skipped);
        else if (received || removed) snprintf(text, capacity, "接收标注 %ld 条，移除 %ld 条", received, removed);
        else snprintf(text, capacity, "标注已同步");
    }
}

static const char *source_test_problem(const char *code) {
    const char *rule = kl_book_rule_problem(code);
    if (rule) return rule;
    if (!strcmp(code, "SOURCE_TEST_NO_BOOK")) return "没有找到可用的书籍";
    if (!strcmp(code, "SOURCE_TEST_NO_DETAIL")) return "详情缺少书名或地址";
    if (!strcmp(code, "SOURCE_TEST_NO_TOC")) return "目录为空或无法显示";
    if (!strcmp(code, "SOURCE_TEST_NO_CONTENT")) return "正文为空";
    if (!strcmp(code, "SOURCE_TEST_PAID")) return "目录中没有免费章节";
    if (!strcmp(code, "SOURCE_TEST_TIMEOUT")) return "测试超时";
    if (!strcmp(code, "SOURCE_NOT_FOUND")) return "书源未启用或已移除";
    if (!strcmp(code, "RATE_LIMITED")) return "书源限流，请稍后重试";
    if (!strcmp(code, "NETWORK_FAILED")) return "网络连接失败";
    if (!strcmp(code, "SOURCE_HTTP_FAILED")) return "站点响应异常";
    if (!strcmp(code, "SOURCE_PARSE_FAILED")) return "规则未能解析页面";
    return "读取失败";
}

static int read_statistic_seconds(const char *json, size_t size, const char *path, uint64_t *seconds) {
    char value[24], *end;
    if (kl_core_json_str(json, size, path, value, sizeof(value)) || !value[0] ||
        strspn(value, "0123456789") != strlen(value)) return -1;
    errno = 0;
    uintmax_t parsed = strtoumax(value, &end, 10);
    if (errno || *end || parsed > UINT64_MAX) return -1;
    *seconds = (uint64_t)parsed;
    return 0;
}

static int read_history_rank(const char *json, size_t size, void *context) {
    statistics_ranks *list = context;
    if (list->count == KL_READ_RANKS) return -1;
    kl_read_rank *rank = &list->ranks[list->count];
    if (kl_core_json_str(json, size, "title", rank->title, sizeof(rank->title)) ||
        read_statistic_seconds(json, size, "seconds", &rank->seconds) || !rank->seconds) return -1;
    ++list->count;
    return 0;
}

static void shelf_preference_path(const char *state, const char *name, char *path, size_t size);

static void refresh_reading_statistics(library *ui) {
    memset(&ui->reading_history, 0, sizeof(ui->reading_history));
    char imported[1024], peers[1024];
    shelf_preference_path(ui->state, "android-read-records.json", imported, sizeof(imported));
    shelf_preference_path(ui->state, "reading-time-peers-v1", peers, sizeof(peers));
    if ((imported[0] && !access(imported, F_OK)) || (peers[0] && !access(peers, F_OK))) {
        enqueue(ui, READ_STATISTICS, NULL, "{\"op\":\"reading_statistics\"}");
        if (ui->pending != READ_STATISTICS) ui->settings_notice = "阅读排行读取失败";
    }
}

static int settings_limit(int value, int min, int max) {
    return value < min ? min : value > max ? max : value;
}

static int merge_search_books(library *ui, const char *json, size_t size) {
    list batch = {.view = ui->view};
    int error = kl_core_json_array_view(json, size, "result.books", parse_row, &batch) ||
                append_search_rows(&ui->rows, &batch);
    free_list(&batch);
    return error;
}

static int receive_search(const kl_worker *frame, void *context) {
    library *ui = context;
    const char *json = frame->reply;
    size_t size = frame->length, before = ui->rows.count;
    int ok, preview = 0;
    if (ui->search_final || kl_core_json_validate_object(json, size) ||
        kl_core_json_bool(json, size, "ok", &ok)) return -1;
    if (!ok) {
        char error[256];
        // Older workers reject the optional field before contacting any source.
        if (!ui->search_legacy && !ui->source[0] && !ui->search_preview &&
            !kl_core_json_str(json, size, "error", error, sizeof(error)) &&
            strstr(error, "unknown field `preview`") == error) {
            ui->search_final = -1;
            return 0;
        }
        return -1;
    }
    long total;
    (void)kl_core_json_bool(json, size, "result.preview", &preview);
    if ((preview && ui->search_preview) ||
        (!preview && kl_core_json_int(json, size, "result.total", &total)) ||
        merge_search_books(ui, json, size)) return -1;
    if (ui->search_requested > ui->search_page && before == ui->search_page_start &&
        before == (ui->page + 1) * ROWS_PER_PAGE && ui->rows.count > before) ui->page++;
    if (preview) {
        read_search_resume(ui, json, size);
        ui->search_preview = 1;
        if (ui->rows.count > before) {
            snprintf(ui->results_notice, sizeof(ui->results_notice), "已找到 %zu 条 · 正在搜索其他书源", ui->rows.count);
            ui->notice = ui->results_notice;
        }
    } else {
        // The final reply includes the preview. Count new rows across the whole
        // requested page, including a previous attempt stopped by the reader.
        search_summary(ui, json, size, ui->rows.count - ui->search_page_start);
        ui->search_final = 1;
    }
    return 0;
}

static int search_receipt(library *ui) {
    struct timespec now;
    size_t before = ui->rows.count;
    int result = kl_worker_poll_frames(&ui->worker, receive_search, ui);
    if (!result && !clock_gettime(CLOCK_MONOTONIC, &now) && now.tv_sec < ui->deadline)
        return ui->rows.count > before && !ui->search_final;
    cancel(ui);
    if (result != 1 || !ui->search_final) {
        search_failure(ui, ui->rows.count ? "搜索中断，已保留结果" : "搜索失败，请检查网络或书源");
    } else if (ui->search_final < 0) {
        ui->search_legacy = 1;
        search_page(ui, ui->search_requested);
    }
    return 1;
}

static int tools_receipt(library *ui, int valid, const char *json, size_t size);

static int receipt(library *ui) {
    if (ui->pending == IDLE) return 0;
    if (ui->pending == FIND) return search_receipt(ui);
    if (ui->pending == GET_SHELF && (ui->managed_book || ui->sync_book || ui->detail_book)) return 0;
    struct timespec now;
    int result = kl_worker_poll(&ui->worker);
    if (!result && (ui->pending == CLOUD_BOOKS_DOWNLOAD_ALL || (ui->pending == TOOL_JOB && ui->tools.job == JOB_STORAGE) ||
                    (!clock_gettime(CLOCK_MONOTONIC, &now) && now.tv_sec < ui->deadline))) {
        unsigned char percent;
        if (ui->pending == TOOL_JOB && ui->tools.job == JOB_UPGRADE && ui->worker.sidecar &&
            pread(fileno(ui->worker.sidecar), &percent, 1, 0) == 1 && percent <= 100) {
            int previous = ui->tools.upgrade.progress;
            // Coalesce progress changes on e-ink. Repaint at completion or every 5%.
            if (previous < 0 || percent / 5 != previous / 5) {
                ui->tools.upgrade.progress = percent;
                return 1;
            }
        }
        if (cloud_download(ui->pending) && ui->worker.sidecar &&
            pread(fileno(ui->worker.sidecar), &percent, 1, 0) == 1) {
            int value = percent <= 100 ? percent : -1;
            if (ui->android_books.progress != value) {
                ui->android_books.progress = value;
                printf("cloud_download_progress=%d\n", value);
                return 1;
            }
        }
        return 0;
    }
    const char *json = ui->worker.reply;
    size_t size = ui->worker.length;
    int ok;
    operation op = ui->pending;
    int valid = result == 1 && !kl_core_json_validate_object(json, size) && !kl_core_json_bool(json, size, "ok", &ok) && ok;
    if (op == TOOL_JOB) return tools_receipt(ui, valid, json, size);
    if (op == REPAIR_ART) {
        art_receipt(ui, json, size, valid);
        return 1;
    }
    if (op == OPEN_CLOUD) {
        char status[32] = "";
        if (valid) (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
        printf("webdav_open=%s cloud=1\n", status[0] ? status : result ? "failed" : "timeout");
        if (strcmp(status, "downloaded")) {
            *ui->selection = (kl_selection){0};
            ui->notice = !strcmp(status, "not_uploaded") ? "云端暂无原书，可在原设备同步后重试" :
                         !strcmp(status, "invalid_file") ? "云端书籍校验失败" :
                         !strcmp(status, "unconfigured") ? "请先配置 WebDAV" : "无法打开云端书籍，请检查网络";
        }
        if (ui->selection->id[0]) {
            (void)kl_core_json_bool(json, size, "result.cached", &ui->selection->cached);
            if (kl_core_json_has(json, size, "result.coverFile"))
                (void)kl_core_json_str(json, size, "result.coverFile", ui->selection->cover_file, sizeof(ui->selection->cover_file));
        }
        cancel(ui);
        return 1;
    }
    if (op == READ_STATISTICS) {
        ui->reading_history.all.count = ui->reading_history.recent.count = 0;
        ui->reading_history.loaded = valid &&
            !read_statistic_seconds(json, size, "result.imported", &ui->reading_history.imported) &&
            !kl_core_json_array_view(json, size, "result.ranking", read_history_rank, &ui->reading_history.all) &&
            !kl_core_json_array_view(json, size, "result.recent", read_history_rank, &ui->reading_history.recent) ? 1 : -1;
        if (ui->reading_history.loaded < 0) ui->settings_notice = "阅读排行读取失败";
        printf("reading_history loaded=%d imported=%" PRIu64 " ranks=%zu\n",
               ui->reading_history.loaded, ui->reading_history.imported, ui->reading_history.all.count);
        cancel(ui);
        return 1;
    }
    if (op == TEST_SOURCE) {
        long passed = 0;
        char code[64] = "";
        const long stages = sizeof(source_rule_fields) / sizeof(*source_rule_fields);
        memset(&ui->source_test, 0, sizeof(ui->source_test));
        if (valid && !kl_core_json_int(json, size, "result.passed", &passed) && passed >= 0 && passed <= stages) {
            optional_field(json, size, "result.failure", code, sizeof(code));
            optional_field(json, size, "result.book", ui->source_test.book, sizeof(ui->source_test.book));
            optional_field(json, size, "result.chapter", ui->source_test.chapter, sizeof(ui->source_test.chapter));
            (void)kl_core_json_int(json, size, "result.chapters", &ui->source_test.chapters);
            ui->source_test.visible = 1;
            ui->source_test.passed = (int)passed;
            ui->source_test.failure = passed < stages ? source_test_problem(code) : NULL;
            ui->notice = NULL;
            printf("source_test passed=%ld failure=%s\n", passed, code[0] ? code : "none");
        } else {
            ui->notice = result == 0 ? "书源测试超时，可重试" : "无法完成书源测试";
        }
        cancel(ui);
        return 1;
    }
    if (op == DELETE_SOURCES) {
        long removed = 0, failed = 0;
        valid = valid && !kl_core_json_int(json, size, "result.removed", &removed) &&
                !kl_core_json_int(json, size, "result.failed", &failed);
        if (valid && removed) ui->auto_sync->returned_to_shelf = 1;
        show(ui, SOURCES);
        if (!valid) snprintf(ui->import_notice, sizeof(ui->import_notice), "删除未完成，正在核对剩余书源");
        else if (failed) snprintf(ui->import_notice, sizeof(ui->import_notice), "已删除 %ld 个 · 失败 %ld 个", removed, failed);
        else snprintf(ui->import_notice, sizeof(ui->import_notice), "已删除 %ld 个书源", removed);
        ui->notice = ui->import_notice;
        printf("source_delete removed=%ld failed=%ld valid=%d\n", removed, failed, valid);
        return 1;
    }
    if (op == ANDROID_BOOKS_LIST || op == ANDROID_BOOKS_IMPORT || op == CLOUD_BOOKS_DOWNLOAD_ALL) {
        // Parse the reply while it is still owned by the worker.
        android_books_receipt(ui, op, json, size, valid);
        return 1;
    }
    if (op == EXPORT_CACHED_BOOK) {
        char status[24] = "";
        long exported = 0, total = 0;
        if (valid) (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
        if (!strcmp(status, "exported") &&
            !kl_core_json_str(json, size, "result.file", ui->cache_export_file, sizeof(ui->cache_export_file)) &&
            !kl_core_json_int(json, size, "result.exported", &exported) && !kl_core_json_int(json, size, "result.total", &total)) {
            long images = 0, missing = 0;
            (void)kl_core_json_int(json, size, "result.images", &images);
            (void)kl_core_json_int(json, size, "result.missingImages", &missing);
            if (missing > 0)
                snprintf(ui->cache_export_message, sizeof(ui->cache_export_message),
                         "已导出 %ld / %ld 章 · 缺图 %ld 处", exported, total, missing);
            else if (images > 0)
                snprintf(ui->cache_export_message, sizeof(ui->cache_export_message),
                         "已导出 %ld / %ld 章 · 插图 %ld 处", exported, total, images);
            else
                snprintf(ui->cache_export_message, sizeof(ui->cache_export_message),
                         "已导出 %ld / %ld 章", exported, total);
        } else {
            ui->cache_export_file[0] = '\0';
            const char *message = !strcmp(status, "empty") ? "没有可导出的章节，可先下载正文" :
                                  !strcmp(status, "changed") ? "书籍已变更，请重新打开详情" :
                                  result == 0 ? "导出超时，可重试" : "导出失败，请检查剩余空间或尝试 TXT";
            snprintf(ui->cache_export_message, sizeof(ui->cache_export_message), "%s", message);
        }
        printf("cache_export=%s chapters=%ld total=%ld\n", status[0] ? status : "failed", exported, total);
        cancel(ui);
        return 1;
    }
    if (op == LINK_DETAIL) {
        char status[24] = "";
        if (valid) (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
        if (!strcmp(status, "matched") &&
            !kl_core_json_str(json, size, "result.name", ui->book_title, sizeof(ui->book_title)) && ui->book_title[0] &&
            !kl_core_json_str(json, size, "result.source", ui->book_source, sizeof(ui->book_source)) && ui->book_source[0] &&
            !kl_core_json_str(json, size, "result.bookUrl", ui->book_url, sizeof(ui->book_url)) && ui->book_url[0] &&
            !kl_core_json_str(json, size, "result.tocUrl", ui->book_toc, sizeof(ui->book_toc)) && ui->book_toc[0]) {
            ui->book_source_name[0] = ui->book_author[0] = ui->book_intro[0] = '\0';
            optional_field(json, size, "result.sourceName", ui->book_source_name, sizeof(ui->book_source_name));
            optional_field(json, size, "result.author", ui->book_author, sizeof(ui->book_author));
            optional_field(json, size, "result.intro", ui->book_intro, sizeof(ui->book_intro));
            read_cover_file(json, size, "result.coverFile", ui->book_cover);
            ui->link.chapters = 0;
            ui->link.on_shelf = 0;
            (void)kl_core_json_int(json, size, "result.chapters", &ui->link.chapters);
            (void)kl_core_json_bool(json, size, "result.onShelf", &ui->link.on_shelf);
            ui->importing = IMPORT_HIDDEN;
            ui->link.preview = 1;
            ui->view = DETAIL;
            ui->notice = NULL;
            printf("book_link=matched chapters=%ld on_shelf=%d\n", ui->link.chapters, ui->link.on_shelf);
        } else {
            ui->notice = !strcmp(status, "invalid") ? "没有找到有效的 HTTP 或 HTTPS 链接" :
                         !strcmp(status, "unmatched") ? "没有匹配的已启用书源" :
                         !strcmp(status, "unavailable") ? "未能读取图书详情和目录，请检查链接或书源" :
                         "链接识别失败，请重试";
            printf("book_link=%s\n", status[0] ? status : "failed");
        }
        cancel(ui);
        return 1;
    }
    if (op == BATCH_SOURCES) {
        ui->batch.sources.view = SOURCES;
        if (!valid || kl_core_json_array_view(json, size, "result", parse_batch_source, &ui->batch.sources)) {
            free_list(&ui->batch.sources);
            ui->batch.notice = "无法读取书源";
        }
        printf("batch_sources=%zu\n", ui->batch.sources.count);
        cancel(ui);
        return 1;
    }
    if (op == BATCH_SWITCH) {
        char status[32] = "", code[64] = "";
        if (valid) (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
        else if (result == 1) (void)kl_core_json_str(json, size, "errorCode", code, sizeof(code));
        finish_batch_book(ui, status, code);
        cancel(ui);
        advance_batch_switch(ui);
        return 1;
    }
    if (!valid) {
        if (op == SET_SHELF_REFRESH || op == RESTORE_POSITION) {
            ui->cover_notice = "保存失败，请重试";
            cancel(ui);
            return 1;
        }
        if (op == SCAN_ART) {
            finish_art_repair(ui, "核对中断，请重试");
            return 1;
        }
        if (op == SHELF_DETAILS) {
            request_shelf_intro(ui);
            return 1;
        }
        if (op == SHELF_DETAIL_INTRO) {
            ui->detail_intro_checked = 1;
            cancel(ui);
            return 1;
        }
        if (op == MANAGED_SOURCE) {
            cancel(ui);
            return 1;
        }
        if (op == SYNC || op == SYNC_CHECK || op == SYNC_FILE || op == SYNC_POSITIONS || op == SYNC_PICK) {
            ui->sync_book = NULL;
            char code[64] = "";
            if (result == 1) (void)kl_core_json_str(json, size, "errorCode", code, sizeof(code));
            const char *message =
                !strcmp(code, "WEBDAV_AUTH_FAILED") ? "身份验证失败，请检查账号和应用密码" :
                !strcmp(code, "WEBDAV_FORBIDDEN") ? "WebDAV 拒绝访问，请检查目录权限" :
                !strcmp(code, "WEBDAV_DIRECTORY_MISSING") ? "找不到 WebDAV 目录，请检查服务器地址" :
                !strcmp(code, "WEBDAV_DIRECTORY_CONFLICT") ? "同步目录冲突，请检查云端是否存在同名文件" :
                !strcmp(code, "WEBDAV_ENDPOINT_INVALID") ? "服务器拒绝了当前 WebDAV 操作，请检查地址和服务设置" :
                !strcmp(code, "WEBDAV_STRONG_ETAG_REQUIRED") ? "WebDAV 服务器缺少强 ETag，请检查服务器配置" :
                !strcmp(code, "WEBDAV_RATE_LIMITED") ? "WebDAV 请求过于频繁，请稍后再同步" :
                !strcmp(code, "WEBDAV_STORAGE_FULL") ? "WebDAV 存储空间不足" :
                !strcmp(code, "WEBDAV_CHANGED") ? "云端版本校验连续冲突，请稍后再同步" :
                !strcmp(code, "WEBDAV_TIMEOUT") ? "WebDAV 请求超时，请稍后重试" :
                !strcmp(code, "WEBDAV_SERVER_ERROR") ? "WebDAV 服务暂时无法处理请求，请稍后重试" :
                !strcmp(code, "WEBDAV_HTTP_ERROR") ? "WebDAV 请求失败" :
                op == SYNC_CHECK ? "连接失败，请检查网络和服务器地址" :
                op == SYNC ? "同步失败，请检查网络和 WebDAV 配置" :
                op == SYNC_FILE ? "文件传输失败，请检查网络和剩余空间" : "读取位置失败，请重试";
            long http_status;
            char method[12] = "";
            if (result == 1 && !kl_core_json_int(json, size, "httpStatus", &http_status) &&
                http_status >= 100 && http_status <= 599 &&
                !kl_core_json_str(json, size, "httpMethod", method, sizeof(method)))
                snprintf(ui->sync_message, sizeof(ui->sync_message), "%s\n%s · HTTP %ld", message, method, http_status);
            else
                snprintf(ui->sync_message, sizeof(ui->sync_message), "%s", message);
            cancel(ui);
            return 1;
        }
        char code[64] = "";
        if (result == 1) (void)kl_core_json_str(json, size, "errorCode", code, sizeof(code));
        const char *rule_problem = kl_book_rule_problem(code);
        ui->notice = rule_problem ? rule_problem : !strcmp(code, "RATE_LIMITED") ? "书源限流，请稍后重试" :
                     !strcmp(code, "SOURCE_IMPORT_MISSING") ? "请将文件命名为 sources.json 并放入 inbox" :
                     !strcmp(code, "SOURCE_IMPORT_TOO_LARGE") ? "书源文件超过 16 MiB，请分批导入" :
                     !strcmp(code, "SOURCE_IMPORT_ENCODING") ? "书源编码无法读取，请另存为 UTF-8" :
                     !strcmp(code, "SOURCE_IMPORT_JSON") ? "JSON 格式错误，请检查书源文件" :
                     !strcmp(code, "SOURCE_IMPORT_FORMAT") ? "请选择单条书源或书源数组的 JSON" :
                     !strcmp(code, "SOURCE_IMPORT_EMPTY") ? "未找到有效的书源，请检查书源名称和地址" :
                     !strcmp(code, "SOURCE_IMPORT_READ") ? "无法读取 inbox/sources.json" :
                     op == IMPORT && (ui->tools.page == SOURCE_LINK || ui->tools.page == SOURCE_SUBSCRIBE) ?
                        "导入失败，请检查网络和书源链接后重试" :
                     op == IMPORT ? (result == 0 ? "书源导入超时，可重试" : "书源导入未完成，请检查剩余空间") :
                     op == IMPORT_LOCAL ? "本地导入失败，可重试" :
                     op == ADD || op == TOGGLE ? "本地保存失败" :
                     op == REMOVE ? (ui->confirm_cache ? "本地文件清除未完成，可重试" : "移出失败，请重试") :
                     op == SHELF_EDIT ? "无法保存，请检查分组名或重新选择书籍" :
                     op == CLEAR_OFFLINE ? "清理未完成，可重试" :
                     op == PREPARE_SWITCH ? "无法打开备用目录，请选其他书源" :
                     op == APPLY_SWITCH ? "换源未完成，请重试或选其他章节" :
                     op == GET_SHELF || op == GET_SOURCES ? "本地列表读取失败" :
                     "读取失败，请检查网络或书源";
        if (op == FIND_SWITCH) ui->search_batch_failed = 1;
        cancel(ui);
        return 1;
    }
    ui->notice = NULL;
    switch (op) {
    case RESTORE_POSITION: {
        char status[24] = "";
        (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
        if (!strcmp(status, "busy")) {
            ui->cover_notice = "同步中，请稍后重试";
            break;
        }
        ui->cover_notice = !strcmp(status, "restored") ? NULL : "位置已变，请重新确认";
        ui->detail_page = ui->detail_pages = 0;
        ui->resume_token[0] = '\0';
        printf("reading_position=%s\n", status);
        request_shelf_details(ui);
        return 1;
    }
    case SET_SHELF_REFRESH: {
        char status[24] = "";
        int skip;
        (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
        if (ui->detail_book && !strcmp(status, "saved") && !kl_core_json_bool(json, size, "result.skipShelfRefresh", &skip)) {
            ui->detail_book->skip_shelf_refresh = skip;
            ui->cover_notice = NULL;
            printf("shelf_refresh_setting=%s\n", skip ? "off" : "on");
        } else {
            ui->cover_notice = !strcmp(status, "changed") ? "书籍已变更，请重新打开详情" : "保存失败，请重试";
        }
        break;
    }
    case TOOL_JOB:
    case ANDROID_BOOKS_LIST:
    case ANDROID_BOOKS_IMPORT:
    case CLOUD_BOOKS_DOWNLOAD_ALL:
    case EXPORT_CACHED_BOOK:
    case REPAIR_ART:
        break;
    case SCAN_ART:
    case SHELF_DETAILS: {
        char status[24] = "";
        int had_resume = ui->resume_text[0] != 0;
        ui->resume_text[0] = ui->resume_token[0] = '\0';
        ui->at_previous = ui->resume_continued = 0;
        if (ui->detail_book && !ui->detail_book->sync_conflict) {
            optional_field(json, size, "result.resume.text", ui->resume_text, sizeof(ui->resume_text));
            optional_field(json, size, "result.resume.token", ui->resume_token, sizeof(ui->resume_token));
            (void)kl_core_json_bool(json, size, "result.resume.atPrevious", &ui->at_previous);
            (void)kl_core_json_bool(json, size, "result.resume.continued", &ui->resume_continued);
        }
        if (!had_resume || !ui->resume_text[0]) ui->show_resume = ui->resume_text[0] != 0;
        long cached = 0, total = 0, first = 0, continuous = 0, unreadable = 0, checked = 0;
        ui->detail_cached[0] = '\0';
        optional_field(json, size, "result.sourceName", ui->detail_source, sizeof(ui->detail_source));
        optional_field(json, size, "result.download", status, sizeof(status));
        (void)kl_core_json_int(json, size, "result.cached", &cached);
        (void)kl_core_json_int(json, size, "result.total", &total);
        (void)kl_core_json_int(json, size, "result.unreadable", &unreadable);
        int partial = !kl_core_json_int(json, size, "result.checked", &checked) && checked < total;
        if (total <= 0 || total > 16384) clear_art(&ui->art);
        else {
            read_art_targets(&ui->art, json, size, total, partial);
            ui->detail_total = (size_t)total;
            ui->detail_complete = !strcmp(status, "complete") && cached == total;
            ui->detail_repair = unreadable > 0 && unreadable <= total;
            /* An incomplete scan proves a gap only if a checked item failed. */
            if (ui->detail_book && (!partial || checked > cached)) {
                const item *book = ui->detail_book;
                kl_download_confirm_coverage(ui->downloads, kl_download_find(ui->downloads, book->id, book->binding),
                                             ui->detail_complete);
            }
            if (!kl_core_json_int(json, size, "result.startChapter", &first) &&
                !kl_core_json_int(json, size, "result.continuous", &continuous) &&
                first >= 1 && first <= total && continuous >= 0 && continuous <= total - first + 1) {
                ui->detail_first = (size_t)first;
                ui->detail_continuous = (size_t)continuous;
            }
        }
        if (ui->detail_book && ui->detail_book->remote_file)
            strcpy(ui->detail_download, !strcmp(status, "local") ? "已缓存 · 可保存离线副本" : "打开后可保存离线副本");
        else if (partial) {
            snprintf(ui->detail_cached, sizeof(ui->detail_cached), "已核对 %ld 章", checked);
            if (ui->detail_first)
                snprintf(ui->detail_download, sizeof(ui->detail_download), "已确认连续 %ld 章", continuous);
            else strcpy(ui->detail_download, "尚未核对整本");
        }
        else if (ui->detail_repair) {
            snprintf(ui->detail_cached, sizeof(ui->detail_cached), "可读 %ld/%ld", cached, total);
            if (ui->detail_first)
                snprintf(ui->detail_download, sizeof(ui->detail_download), "连续 %ld 章 · 需修复 %ld 章", continuous, unreadable);
            else snprintf(ui->detail_download, sizeof(ui->detail_download), "需修复 %ld 章", unreadable);
        }
        else if (!strcmp(status, "complete") || !strcmp(status, "partial")) {
            snprintf(ui->detail_cached, sizeof(ui->detail_cached), "已存 %ld/%ld", cached, total);
            if (!strcmp(status, "complete"))
                strcpy(ui->detail_download, "整本正文已缓存");
            else if (!ui->detail_first)
                strcpy(ui->detail_download, "部分章节已缓存");
            else if (!continuous)
                strcpy(ui->detail_download, first == 1 ? "首章未缓存" : "本章未缓存");
            else
                snprintf(ui->detail_download, sizeof(ui->detail_download), "%s连续缓存 %ld 章",
                         first == 1 ? "开头" : "本章起", continuous);
        }
        else snprintf(ui->detail_download, sizeof(ui->detail_download), "%s",
                      !strcmp(status, "local") ? "本地文件可离线阅读" :
                      !strcmp(status, "missing") ? "本地文件缺失" :
                      !strcmp(status, "none") ? "未缓存正文" : "暂无法确认");
        printf("shelf_details=%s cached=%ld total=%ld\n", status, cached, total);
        if (op == SCAN_ART && !ui->art.notice) {
            if (ui->art.count) {
                ui->art.full = 1;
                next_art_target(ui);
                return 1;
            }
            ui->art.notice = partial || !total ? "未查完，请重试" : "未发现缺图";
        }
        if (ui->show_resume) cancel(ui);
        else request_shelf_intro(ui);
        return 1;
    }
    case SHELF_DETAIL_INTRO:
        ui->detail_intro_checked = 1;
        optional_field(json, size, "result.intro", ui->detail_intro, sizeof(ui->detail_intro));
        printf("shelf_detail_intro=%s\n", ui->detail_intro[0] ? "ready" : "empty");
        break;
    case SYNC_CHECK: {
        char status[24] = "";
        (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
        const char *message = !strcmp(status, "connected") ? "WebDAV 连接正常" :
                              !strcmp(status, "unconfigured") ? "请在设置中填写 WebDAV 连接信息" :
                              "连接测试回执无效，请重试";
        snprintf(ui->sync_message, sizeof(ui->sync_message), "%s", message);
        break;
    }
    case SYNC: {
        char status[24] = "";
        (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
        if (!strcmp(status, "unconfigured")) {
            snprintf(ui->sync_message, sizeof(ui->sync_message), "请在设置中填写 WebDAV 连接信息");
        } else if (!strcmp(status, "no_content")) {
            snprintf(ui->sync_message, sizeof(ui->sync_message), "请在 WebDAV 的「同步内容」中打开至少一项");
        } else if (!strcmp(status, "synced")) {
            long added = 0, positions = 0, conflicts = 0;
            long removed = 0, covers = 0, sources = 0, updated = 0, deleted = 0, source_conflicts = 0;
            const char *partial = sync_partial_failure(json, size);
            char details[24] = "";
            char marks_status[24] = "";
            char annotations[96] = "";
            int synced_library = !kl_core_json_int(json, size, "result.added", &added);
            (void)kl_core_json_int(json, size, "result.positions", &positions);
            (void)kl_core_json_int(json, size, "result.conflicts", &conflicts);
            (void)kl_core_json_str(json, size, "result.shelfData.status", details, sizeof(details));
            (void)kl_core_json_str(json, size, "result.annotations.status", marks_status, sizeof(marks_status));
            (void)kl_core_json_int(json, size, "result.removed", &removed);
            (void)kl_core_json_int(json, size, "result.customCovers", &covers);
            (void)kl_core_json_int(json, size, "result.shelfData.updated", &updated);
            (void)kl_core_json_int(json, size, "result.shelfData.removed", &deleted);
            (void)kl_core_json_int(json, size, "result.shelfData.sources", &sources);
            (void)kl_core_json_int(json, size, "result.shelfData.conflicts", &source_conflicts);
            annotation_sync_notice(json, size, annotations, sizeof(annotations));
            ui->auto_sync->refresh = 1;
            if (!partial && (!details[0] || !strcmp(details, "synced")) && (!marks_status[0] || !strcmp(marks_status, "synced"))) {
                ui->auto_sync->retry_seconds = 0;
                ui->auto_sync->last_synced = time(NULL);
            }
            ui->sync_message[0] = '\0';
            if (synced_library) snprintf(ui->sync_message, sizeof(ui->sync_message),
                  "书架新增 %ld · 移出 %ld · 更新封面 %ld\n进度更新 %ld 本，待选 %ld 本", added, removed, covers, positions, conflicts);
            size_t used = strlen(ui->sync_message);
            const char *newline = used ? "\n" : "";
            if (!strcmp(details, "synced")) snprintf(ui->sync_message + used, sizeof(ui->sync_message) - used,
                "%s书源新增 %ld · 更新 %ld · 删除 %ld%s", newline, sources, updated, deleted,
                source_conflicts ? "（冲突取云端）" : "");
            else if (!strcmp(details, "failed")) snprintf(ui->sync_message + used, sizeof(ui->sync_message) - used,
                "%s分组和书源同步失败，可重试", newline);
            if (*annotations) {
                used = strlen(ui->sync_message);
                snprintf(ui->sync_message + used, sizeof(ui->sync_message) - used, "%s%s", used ? "\n" : "", annotations);
            }
            if (partial) {
                used = strlen(ui->sync_message);
                snprintf(ui->sync_message + used, sizeof(ui->sync_message) - used, "%s%s", used ? "\n" : "", partial);
            }
            if (!ui->sync_message[0]) snprintf(ui->sync_message, sizeof(ui->sync_message), "同步完成");
            break;
        } else {
            snprintf(ui->sync_message, sizeof(ui->sync_message), "同步回执无效，请重试");
        }
        break;
    }
    case SYNC_FILE: {
        char status[32] = "";
        int synced = 0, library_disabled = 0, location_unpublished = 0;
        (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
        (void)kl_core_json_bool(json, size, "result.synced", &synced);
        (void)kl_core_json_bool(json, size, "result.libraryDisabled", &library_disabled);
        (void)kl_core_json_bool(json, size, "result.locationUnpublished", &location_unpublished);
        if (!strcmp(status, "downloaded") || !strcmp(status, "uploaded")) {
            int downloaded = !strcmp(status, "downloaded");
            const char *message = downloaded ? "已下载，点书籍封面继续阅读" : "已上传原书\n可从「云端书库」下载";
            if (location_unpublished) message = "原书已上传，封面下载链接更新失败\n仍可从「云端书库」下载";
            else if (!synced && !library_disabled) message = downloaded ? "已保存离线副本，进度将在下次同步时更新" :
                                                                        "已上传原书，书架数据将在下次同步时更新";
            char annotations[96] = "";
            annotation_sync_notice(json, size, annotations, sizeof(annotations));
            show(ui, SHELF);
            snprintf(ui->sync_message, sizeof(ui->sync_message), "%s%s%s", message, *annotations ? "\n" : "", annotations);
            printf("webdav_file=%s synced=%d\n", status, synced);
            return 1;
        }
        const char *message = !strcmp(status, "not_uploaded") ? "找不到这本书的原文件\n可到「导入 → 云端书库」查看，或在原设备上传" :
                              !strcmp(status, "sync_required") ? "请先同步书架" :
                              !strcmp(status, "unconfigured") ? "请在设置中填写 WebDAV 连接信息" :
                              !strcmp(status, "original_missing") ? "请重新导入同一本书的原始文件后再上传" :
                              !strcmp(status, "name_conflict") ? "云端有同名文件，上传已停止" :
                              !strcmp(status, "missing_file") ? "云端文件已移走，可重试" :
                              !strcmp(status, "invalid_file") ? "云端文件校验失败" : "文件传输失败";
        snprintf(ui->sync_message, sizeof(ui->sync_message), "%s", message);
        break;
    }
    case SYNC_POSITIONS:
    case SYNC_PICK: {
        char status[24] = "";
        (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
        if (op == SYNC_POSITIONS && !kl_core_json_array_view(json, size, "result.choices", read_sync_choice, ui)
            && ui->sync_count) break;
        const item *book = ui->sync_book;
        ui->sync_book = NULL;
        if (op == SYNC_PICK && book && !strcmp(status, "selected")) {
            select_book(ui, book->id, book->binding, book->source, book->url, book->toc, book->cover_file, book->name, book->author);
        } else {
            const char *message = !strcmp(status, "busy") ? "正在同步或阅读，请稍后重试" :
                !strcmp(status, "changed") ? "进度已变化，请重新打开这本书" :
                !strcmp(status, "missing") ? "当前目录中找不到该章，已保留本机进度" :
                "无法确认阅读位置，请重新同步";
            snprintf(ui->sync_message, sizeof(ui->sync_message), "%s", message);
            if (ui->auto_sync && !strcmp(status, "changed")) ui->auto_sync->refresh = 1;
        }
        break;
    }
    case MANAGED_SOURCE:
        (void)kl_core_json_array_view(json, size, "result", read_managed_source, ui);
        break;
    case CLEAR_OFFLINE: {
        char status[32] = "";
        long removed = 0, shared = 0;
        (void)kl_core_json_str(json, size, "result.status", status, sizeof(status));
        if (!strcmp(status, "catalog_missing")) ui->notice = "请先联网更新本书目录";
        else if (!strcmp(status, "other_catalog_missing")) ui->notice = "相关书籍缺少目录，无法安全清理";
        else if (!strcmp(status, "cleared") &&
                 !kl_core_json_int(json, size, "result.removed", &removed) &&
                 !kl_core_json_int(json, size, "result.shared", &shared)) {
            kl_download_reset_progress(ui->downloads,
                                       kl_download_find(ui->downloads, ui->cache_id, ui->cache_binding), 0);
            if (removed || shared) {
                snprintf(ui->cache_notice, sizeof(ui->cache_notice), "已清理 %ld 章%s",
                         removed, shared ? "，保留共用章节" : "");
                ui->notice = ui->cache_notice;
            } else ui->notice = "没有可清理的离线正文";
        } else ui->notice = "清理结果读取失败";
        break;
    }
    case FIND_SWITCH: {
        size_t before = ui->rows.count;
        if (merge_search_books(ui, json, size)) {
            ui->notice = "备用书源列表读取失败";
            ui->search_batch_failed = 1;
        } else {
            search_summary(ui, json, size, ui->rows.count - before);
        }
        break;
    }
    case GET_SHELF:
    case SHELF_EDIT: {
        list rows = {.view = SHELF};
        shelf_group_list groups = {0};
        if (kl_core_json_array_view(json, size, "result.books", parse_row, &rows) ||
            kl_core_json_array_view(json, size, "result.groups", parse_group, &groups)) {
            free_list(&rows);
            ui->notice = "书架读取失败";
        } else {
            if (op == SHELF_EDIT && !ui->moving) ui->auto_sync->returned_to_shelf = 1;
            free_list(&ui->rows);
            ui->rows = rows;
            prune_downloads(ui);
            ui->group_count = groups.count;
            memcpy(ui->groups, groups.rows, groups.count * sizeof(groups.rows[0]));
            ui->shelf_cache->group_count = groups.count;
            memcpy(ui->shelf_cache->groups, groups.rows, groups.count * sizeof(groups.rows[0]));
            ui->shelf_loaded = 1;
            remember_shelf_cover(ui->shelf_cache, &rows);
            if (op == SHELF_EDIT) {
                char moved[33] = "";
                int assigned = !kl_core_json_str(json, size, "result.movedTo", moved, sizeof(moved)) && safe_id(moved);
                if (ui->removing_from_group) {
                    ui->managing = 0;
                } else if (assigned || ui->group_panel == GROUP_ASSIGN) {
                    reset_shelf_filters(ui);
                    ui->managing = 0;
                    if (assigned) strcpy(ui->shelf_cache->group_filter, moved);
                }
                ui->notice = ui->removing_from_group ? "已移出分组" : assigned ? "已移入分组" :
                             ui->group_panel == GROUP_ASSIGN ? "已移回书架" : "已保存";
                ui->group_panel = GROUP_CLOSED;
                ui->shelf_panel = SHELF_PANEL_CLOSED;
                if (!ui->moving && !ui->removing_from_group) ui->page = 0;
                if (!rows.count) ui->managing = 0;
            } else if (ui->import_notice[0]) ui->notice = ui->import_notice;
        }
        break;
    }
    case REMOVE: {
        int deleted_local = 0;
        (void)kl_core_json_bool(json, size, "result.deletedLocal", &deleted_local);
        if (!deleted_local) ui->auto_sync->returned_to_shelf = 1;
        show(ui, SHELF);
        snprintf(ui->import_notice, sizeof(ui->import_notice), "%s", deleted_local ? "已删除本地文件" : "已移出书架");
        return 1;
    }
    case GET_SOURCES: {
        list rows = {.view = ui->view};
        if (kl_core_json_array_view(json, size, "result", parse_row, &rows)) {
            free_list(&rows);
            ui->notice = "列表读取失败";
        } else {
            free_list(&ui->rows);
            ui->rows = rows;
            if (ui->view == SHELF) remember_shelf_cover(ui->shelf_cache, &ui->rows);
            if (op == GET_SOURCES && ui->source[0]) {
                size_t i = 0;
                while (i < rows.count &&
                       (strcmp(rows.items[i].source, ui->source) || !rows.items[i].enabled)) i++;
                if (i == rows.count) ui->source[0] = ui->source_name[0] = 0;
            }
            if (op == GET_SOURCES && ui->import_notice[0]) ui->notice = ui->import_notice;
        }
        break;
    }
    case IMPORT_LOCAL: {
        long added = 0, unchanged = 0, failed = 0;
        (void)kl_core_json_int(json, size, "result.added", &added);
        (void)kl_core_json_int(json, size, "result.unchanged", &unchanged);
        (void)kl_core_json_int(json, size, "result.failed", &failed);
        if (added) ui->auto_sync->returned_to_shelf = 1;
        show(ui, SHELF);
        if (failed)
            snprintf(ui->import_notice, sizeof(ui->import_notice), "导入 %ld 本 · 失败 %ld 本", added, failed);
        else if (added)
            snprintf(ui->import_notice, sizeof(ui->import_notice), "已导入 %ld 本", added);
        else
            snprintf(ui->import_notice, sizeof(ui->import_notice), "%s", unchanged ? "文件已在书架" : "没找到支持的书籍文件");
        ui->notice = ui->import_notice;
        printf("local_import added=%ld unchanged=%ld failed=%ld\n", added, unchanged, failed);
        return 1;
    }
    case IMPORT: {
        long imported = 0, added = 0, updated = 0, unchanged = 0, skipped = 0;
        (void)kl_core_json_int(json, size, "result.imported", &imported);
        long protected_count = 0;
        (void)kl_core_json_int(json, size, "result.protected", &protected_count);
        int counted = !kl_core_json_int(json, size, "result.added", &added) &&
                      !kl_core_json_int(json, size, "result.updated", &updated) &&
                      !kl_core_json_int(json, size, "result.unchanged", &unchanged) &&
                      !kl_core_json_int(json, size, "result.skipped", &skipped);
        if (added || updated) ui->auto_sync->returned_to_shelf = 1;
        ui->tools.filter[0] = 0;
        show(ui, SOURCES);
        if (protected_count)
            snprintf(ui->import_notice, sizeof(ui->import_notice), "新增 %ld · 更新 %ld · 保留本机修改 %ld",
                     added, updated, protected_count);
        else if (counted)
            snprintf(ui->import_notice, sizeof(ui->import_notice), "新增 %ld · 更新 %ld · 未变 %ld · 跳过 %ld",
                     added, updated, unchanged, skipped);
        else
            snprintf(ui->import_notice, sizeof(ui->import_notice), "已处理 %ld 个书源", imported);
        ui->notice = ui->import_notice;
        printf("source_import added=%ld updated=%ld unchanged=%ld skipped=%ld\n", added,updated,unchanged,skipped);
        return 1;
    }
    case TOGGLE:
        ui->auto_sync->returned_to_shelf = 1;
        show(ui, SOURCES);
        return 1;
    case GET_DETAIL:
        read_cover_file(json, size, "result.coverFile", ui->book_cover);
        optional_field(json, size, "result.name", ui->book_title, sizeof(ui->book_title));
        optional_field(json, size, "result.author", ui->book_author, sizeof(ui->book_author));
        optional_field(json, size, "result.intro", ui->book_intro, sizeof(ui->book_intro));
        optional_field(json, size, "result.tocUrl", ui->book_toc, sizeof(ui->book_toc));
        if (!ui->book_toc[0]) snprintf(ui->book_toc, sizeof(ui->book_toc), "%s", ui->book_url);
        break;
    case PREPARE_SWITCH: {
        list rows = {.view = SWITCH_TOC};
        if (kl_core_json_str(json, size, "result.binding", ui->switch_binding, sizeof(ui->switch_binding)) ||
            !safe_id(ui->switch_binding) ||
            kl_core_json_str(json, size, "result.target.source", ui->book_source, sizeof(ui->book_source)) || !ui->book_source[0] ||
            kl_core_json_str(json, size, "result.target.bookUrl", ui->book_url, sizeof(ui->book_url)) || !ui->book_url[0] ||
            kl_core_json_str(json, size, "result.target.tocUrl", ui->book_toc, sizeof(ui->book_toc)) || !ui->book_toc[0] ||
            kl_core_json_array_view(json, size, "result.chapters", parse_row, &rows) || !rows.count) {
            free_list(&rows);
            ui->notice = "无法读取备用目录";
            break;
        }
        long suggested = -1;
        (void)kl_core_json_int(json, size, "result.suggested", &suggested);
        ui->switch_choices = ui->rows;
        ui->switch_choices_page = ui->page;
        ui->rows = rows;
        ui->view = SWITCH_TOC;
        ui->page = 0;
        ui->suggested = rows.count;
        cancel(ui);
        if (suggested >= 0 && (size_t)suggested < rows.count) {
            printf("source_switch=matched chapter=%ld\n", suggested + 1);
            ui->suggested = (size_t)suggested;
            ui->page = ui->suggested / ROWS_PER_PAGE;
            apply_switch(ui, rows.items[ui->suggested].url, 0);
        } else {
            puts("source_switch=choose_chapter");
            ui->notice = "请选择备用源章节";
        }
        return 1;
    }
    case ADD:
    case APPLY_SWITCH: {
        char id[33], binding[33], source[sizeof(ui->book_source)], toc[KL_URL_CAP], book_url[KL_URL_CAP] = "";
        if (!kl_core_json_str(json, size, "result.id", id, sizeof(id)) && safe_id(id) &&
            read_binding(json, size, "result.bindingId", id, binding) &&
            !kl_core_json_str(json, size, "result.source", source, sizeof(source)) && source[0] &&
            !kl_core_json_str(json, size, "result.tocUrl", toc, sizeof(toc)) && toc[0]) {
            if (kl_core_json_str(json, size, "result.bookUrl", book_url, sizeof(book_url))) book_url[0] = '\0';
            char cover_file[KL_COVER_FILE_CAP];
            read_cover_file(json, size, "result.coverFile", cover_file);
            ui->auto_sync->returned_to_shelf = 1;
            if (op == ADD && !cover_file[0]) memcpy(cover_file, ui->book_cover, sizeof(cover_file));
            if (op == ADD && ui->link.preview) {
                ui->view = SHELF;
                show(ui, SHELF);
                snprintf(ui->import_notice, sizeof(ui->import_notice), "已加入书架");
                ui->notice = ui->import_notice;
                puts("book_link=added");
                return 1;
            }
            if (op == APPLY_SWITCH || ui->open_after_add)
                select_book(ui, id, binding, source, book_url, toc, cover_file, ui->book_title, ui->book_author);
            if (op == APPLY_SWITCH) {
                kl_download_task *task = kl_download_find(ui->downloads, id, ui->switch_binding);
                if (task && strcmp(ui->switch_binding, binding)) kl_download_cancel(ui->downloads, task);
                puts("source_switch=committed");
            }
            ui->notice = op == ADD ? "已加入书架" : "已换源";
        } else ui->notice = "书架回执无效";
        break;
    }
    case OPEN_CLOUD:
    case FIND:
    case IDLE:
    case BATCH_SOURCES:
    case BATCH_SWITCH:
    case DELETE_SOURCES:
    case TEST_SOURCE:
    case READ_STATISTICS:
    case LINK_DETAIL: break;
    }
    cancel(ui);
    return 1;
}

static int hit(kl_core_ui_box box, int x, int y) {
    return x >= box.x && x < box.x + box.w && y >= box.y && y < box.y + box.h;
}

typedef struct {
    int width, height, header, row, top, status;
    kl_core_ui_box previous, next, back, retry;
} geometry;

static library_tab tab_at(geometry g, int x) {
    if (x < g.width / NAV_COUNT) return NAV_SHELF;
    return x < NAV_SETTINGS * g.width / NAV_COUNT ? NAV_SEARCH : NAV_SETTINGS;
}

static geometry layout(const kl_core_eink *display) {
    int w = display->xres, h = display->yres - kl_shelf_bar_height(w);
    int header = kl_core_ui_unit(w, 86), status = kl_core_ui_unit(w, 64), top = header + status;
    int row = (h - top - header) / ROWS_PER_PAGE;
    int desired = kl_core_ui_unit(w, 138), retry = kl_core_ui_unit(w, 224);
    if (row > desired) row = desired;
    return (geometry){.width = w, .height = h, .header = header, .status = status, .top = top,
        .row = row, .previous = {0, h - header, w / 3, header},
        .next = {2 * w / 3, h - header, w - 2 * w / 3, header},
        .back = {w / 3, h - header, 2 * w / 3 - w / 3, header},
        .retry = {w - retry - kl_core_ui_unit(w, 44), header + kl_core_ui_unit(w, 8), retry, status - kl_core_ui_unit(w, 16)}};
}

static int can_search_more(const library *ui) {
    return ui->view == RESULTS && ui->pending == IDLE && !ui->search_remaining &&
           !ui->search_end && ui->search_page < INT_MAX;
}

static int can_retry_batch(const library *ui) {
    if (ui->pending != IDLE || ui->rows.count == LIST_LIMIT) return 0;
    if (ui->view == SWITCH_SOURCES) return ui->search_remaining || ui->search_batch_failed;
    return ui->view == RESULTS &&
           ui->search_retry && (ui->search_remaining || ui->search_retry <= ui->search_page);
}

typedef struct {
    kl_core_ui_box recent, heading, layout, filter, import, manage, more, summary, reset, batch_switch;
    kl_core_ui_box actions[4];
    int left, top, columns, span, gap, cover_width, cover_height, row_height, list_view;
    size_t offset, capacity, pages;
} shelf_grid;

typedef struct { kl_core_ui_box cover, title, area; } shelf_card;

static int shelf_has_recent(const library *ui) {
    const kl_shelf_cache *cache = ui->shelf_cache;
    return !ui->moving && ui->rows.count && ui->rows.items[0].opened && !ui->managing && !shelf_is_filtered(cache);
}

static int shelf_group_index(const library *ui, const char *id) {
    for (size_t i = 0; i < ui->group_count; i++)
        if (!strcmp(ui->groups[i].id, id)) return (int)i;
    return -1;
}

static void read_shelf_status(const library *ui, item *entry);

static int pin_rank(const shelf_tile *tile) {
    return tile->group ? 2 * tile->group->pinned : tile->book->pinned;
}

static int compare_shelf(const void *left, const void *right) {
    const shelf_tile *a = left, *b = right;
    int pins = pin_rank(b) - pin_rank(a);
    return pins ? pins : (a->order > b->order) - (a->order < b->order);
}

static int compare_manual(const void *left, const void *right) {
    const shelf_tile *a = left, *b = right;
    long x = a->group ? a->group->rank : a->book->rank;
    long y = b->group ? b->group->rank : b->book->rank;
    if (pin_rank(a) != pin_rank(b) || x == y) return compare_shelf(left, right);
    return x > 0 && (!y || x < y) ? -1 : 1;
}

static int compare_shelf_titles(const void *left, const void *right) {
    const shelf_tile *a = left, *b = right;
    if (pin_rank(a) == pin_rank(b)) {
        int title = strcmp(a->group ? a->group->name : a->book->name,
                           b->group ? b->group->name : b->book->name);
        if (title) return title;
    }
    return compare_shelf(left, right);
}

static int contains_query(const char *text, const char *query) {
    size_t length = strlen(query);
    for (; *text; text++) if (!strncasecmp(text, query, length)) return 1;
    return 0;
}

enum { SHELF_ORIGIN_ALL, SHELF_ORIGIN_LOCAL, SHELF_ORIGIN_ONLINE, SHELF_ORIGIN_CLOUD };

static int prepare_shelf_view(library *ui) {
    kl_shelf_cache *cache = ui->shelf_cache;
    int group = shelf_group_index(ui, cache->group_filter);
    if (group < 0) cache->group_filter[0] = '\0';
    // Search, filters and batch selection always operate on individual books.
    int root = !ui->managing && !shelf_is_filtered(cache);
    size_t recent = (size_t)shelf_has_recent(ui);
    size_t capacity = ui->rows.count + (root ? ui->group_count : 0);
    if (capacity > ui->visible_capacity) {
        shelf_tile *tiles = realloc(ui->tiles, capacity * sizeof(*tiles));
        if (!tiles) return -1;
        ui->tiles = tiles;
        ui->visible_capacity = capacity;
    }
    for (size_t g = 0; g < ui->group_count; ++g) ui->groups[g].count = 0;
    ui->visible_count = ui->selected_count = 0;
    ui->selected_online = 0;
    for (size_t i = 0; i < ui->rows.count; i++) {
        item *book = &ui->rows.items[i];
        int origin = book->remote_file ? SHELF_ORIGIN_CLOUD :
                     !strcmp(book->source, KL_LOCAL_SOURCE) ? SHELF_ORIGIN_LOCAL : SHELF_ORIGIN_ONLINE;
        if (book->selected) {
            ui->selected_count++;
            ui->selected_online |= catalog_eligible(book);
        }
        if (cache->query[0] && !contains_query(book->name, cache->query) && !contains_query(book->author, cache->query)) continue;
        if (group >= 0 && !(book->group_mask & (UINT64_C(1) << group))) continue;
        if (cache->origin_filter != SHELF_ORIGIN_ALL && origin != cache->origin_filter) continue;
        if (cache->reading_filter) {
            read_shelf_status(ui, book);
            if (book->reading != (shelf_reading)(READING_ACTIVE + cache->reading_filter - 1)) continue;
        }
        if (root && book->group_mask) {
            int grouped = 0;
            for (size_t g = 0; g < ui->group_count; ++g) {
                if (!(book->group_mask & (UINT64_C(1) << g))) continue;
                shelf_group *folder = &ui->groups[g];
                if (folder->count < 4) folder->preview[folder->count] = i;
                folder->count++;
                grouped = 1;
            }
            // The recent banner has its own reserved slot, even for a grouped book.
            if (grouped && i >= recent) continue;
        }
        ui->tiles[ui->visible_count++] = (shelf_tile){.book = book, .order = i};
    }
    if (root) for (size_t g = 0; g < ui->group_count; ++g) {
        shelf_group *folder = &ui->groups[g];
        size_t order = folder->count ? folder->preview[0] : ui->rows.count + g;
        ui->tiles[ui->visible_count++] = (shelf_tile){.group = folder, .order = order};
    }
    if (ui->visible_count > recent + 1)
        qsort(ui->tiles + recent, ui->visible_count - recent, sizeof(*ui->tiles),
              cache->title_order == 2 ? compare_manual : cache->title_order ? compare_shelf_titles : compare_shelf);
    return 0;
}

static shelf_grid arrange_shelf(geometry g, const library *ui) {
    static const int recent_percent[] = {24, 30, 34};
    int list_view = ui->shelf_cache->list_view;
    int w = g.width, columns = list_view ? 1 : ui->columns, inset = kl_core_ui_unit(w, 48), gap = kl_core_ui_unit(w, 24);
    int span = w - 2 * inset + gap;
    int recent_y = g.header + kl_core_ui_unit(w, 20);
    int recent_height = list_view ? kl_core_ui_unit(w, 296)
        : (g.height - 2 * g.header) * recent_percent[columns - KL_SHELF_MIN_COLUMNS] / 100;
    int recent_limit = (g.height - g.header) / 3;
    if (recent_height > recent_limit) recent_height = recent_limit;
    int recent_space = recent_height + kl_core_ui_unit(w, 20);
    int toolbar = kl_core_ui_unit(w, 64), footer = g.height - g.header;
    int has_recent = shelf_has_recent(ui);
    int tools_y = recent_y + (has_recent ? recent_space : 0);
    int extra = ui->managing || (!ui->moving && shelf_is_filtered(ui->shelf_cache)) ? kl_core_ui_unit(w, 66) : 0;
    int top = tools_y + toolbar + extra + kl_core_ui_unit(w, 12);
    int available = footer - top;
    size_t recent = (size_t)has_recent;
    size_t count = ui->visible_count > recent ? ui->visible_count - recent : 0;
    int cover_width, row_height, rows;
    if (list_view) {
        cover_width = kl_core_ui_unit(w, 76);
        row_height = kl_core_ui_unit(w, 148);
        rows = available / row_height;
    } else {
        int row_space = kl_core_ui_unit(w, 11) + kl_core_ui_unit(w, 36) + kl_core_ui_unit(w, 14);
        int max_cover = span / columns - gap - kl_core_ui_unit(w, 10);
        int minimum_row = max_cover * 3 / 2 * (ui->managing ? 65 : 70) / 100 + row_space;
        if (ui->managing && count > 2 * (size_t)columns && available >= 3 * minimum_row) rows = 3;
        else rows = count > (size_t)columns && available >= 2 * minimum_row ? 2 : 1;
        row_height = available / rows;
        cover_width = (row_height - row_space) * 2 / 3;
        if (cover_width > max_cover) cover_width = max_cover;
        if (cover_width < 1) cover_width = 1;
        if (rows == 1 && row_height > cover_width * 3 / 2 + row_space)
            row_height = cover_width * 3 / 2 + row_space;
    }
    size_t capacity = (size_t)(rows > 0 ? rows : 1) * (size_t)columns;
    int button_gap = kl_core_ui_unit(w, 12), button_h = kl_core_ui_unit(w, 58), button_w = kl_core_ui_unit(w, 136);
    int more_x = w - inset - button_w;
    int manage_x = more_x - button_w - button_gap;
    int import_x = manage_x - button_w - button_gap;
    int filter_x = import_x - button_w - button_gap;
    int layout_x = filter_x - button_gap - button_w;
    if (ui->managing || ui->moving) manage_x = more_x;
    int button_y = tools_y + (toolbar - button_h) / 2;
    int buttons = !ui->managing && !ui->moving;
    shelf_grid grid = {
        .recent = {inset, recent_y, has_recent ? w - 2 * inset : 0, recent_height},
        .heading = {inset, tools_y, (buttons ? layout_x : manage_x) - inset - gap, toolbar},
        .layout = {layout_x, button_y, buttons * button_w, button_h},
        .filter = {filter_x, button_y, buttons * button_w, button_h},
        .import = {import_x, button_y, buttons * button_w, button_h},
        .manage = {manage_x, button_y, button_w, button_h},
        .more = {more_x, button_y, buttons * button_w, button_h},
        .left = inset, .top = top, .columns = columns,
        .span = span, .gap = gap, .cover_width = cover_width, .cover_height = cover_width * 3 / 2,
        .row_height = row_height, .offset = recent + ui->page * capacity, .capacity = capacity,
        .pages = count ? 1 + (count - 1) / capacity : 1,
        .list_view = list_view,
    };
    int extra_y = tools_y + toolbar + kl_core_ui_unit(w, 6), extra_h = extra - kl_core_ui_unit(w, 10);
    if (ui->managing) {
        int count = 5;
        int action_w = (w - 2 * inset - (count - 1) * button_gap) / count;
        for (int i = 0; i < 4; i++) grid.actions[i] = (kl_core_ui_box){inset + i * (action_w + button_gap), extra_y, action_w, extra_h};
        grid.batch_switch = (kl_core_ui_box){inset + 4 * (action_w + button_gap), extra_y, action_w, extra_h};
    } else if (extra) {
        int reset_w = kl_core_ui_unit(w, 152);
        grid.summary = (kl_core_ui_box){inset, extra_y, w - 2 * inset - reset_w - gap, extra_h};
        grid.reset = (kl_core_ui_box){w - inset - reset_w, extra_y, reset_w, extra_h};
    }
    return grid;
}

static shelf_card card_at(shelf_grid grid, int width, size_t index) {
    int column = (int)(index % grid.columns);
    int start = column * grid.span / grid.columns;
    int left = grid.left + start;
    int cell = (column + 1) * grid.span / grid.columns - start - grid.gap;
    int top = grid.top + (int)(index / grid.columns) * grid.row_height;
    if (grid.list_view) {
        int pad = kl_core_ui_unit(width, 16), label_x = left + grid.cover_width + kl_core_ui_unit(width, 32);
        return (shelf_card){
            .area = {left, top, cell, grid.row_height},
            .cover = {left + pad / 2, top + pad, grid.cover_width, grid.cover_height},
            .title = {label_x, top + kl_core_ui_unit(width, 24), cell - (label_x - left), kl_core_ui_unit(width, 48)},
        };
    }
    int cover_left = left + (cell - grid.cover_width) / 2;
    int text = top + grid.cover_height + kl_core_ui_unit(width, 11);
    int title_height = kl_core_ui_unit(width, 36);
    return (shelf_card){
        .area = {left, top, cell, grid.row_height - kl_core_ui_unit(width, 10)},
        .cover = {cover_left, top, grid.cover_width, grid.cover_height},
        .title = {cover_left, text, grid.cover_width, title_height},
    };
}

static int start_shelf_cover(library *ui, item *entry) {
    if (entry->cover_checked || !strcmp(entry->source, KL_LOCAL_SOURCE)) return 0;
    entry->cover_checked = 1;
    if (!safe_id(entry->id) || !safe_id(entry->binding)) return 0;
    char request[132];
    int length = snprintf(request, sizeof(request), "{\"op\":\"shelf_cover\",\"id\":\"%s\",\"binding\":\"%s\"}",
                          entry->id, entry->binding);
    if (length < 0 || (size_t)length >= sizeof(request) ||
        kl_worker_start(&ui->cover_worker, ui->program, ui->state, request, (size_t)length)) return 0;
    memcpy(ui->cover_id, entry->id, sizeof(ui->cover_id));
    memcpy(ui->cover_binding, entry->binding, sizeof(ui->cover_binding));
    return 1;
}

static int shelf_cover_step(library *ui, geometry g) {
    if (ui->view != SHELF || ui->pending != IDLE || !ui->rows.count) return 0;
    kl_worker *worker = &ui->cover_worker;
    if (worker->pid) {
        int status = kl_worker_poll(worker), ok = 0;
        if (!status) return 0;
        char cover[KL_COVER_FILE_CAP] = "";
        if (status > 0 && !kl_core_json_bool(worker->reply, worker->length, "ok", &ok) && ok)
            read_cover_file(worker->reply, worker->length, "result.coverFile", cover);
        kl_worker_close(worker);
        if (!cover[0]) return 0;
        for (size_t i = 0; i < ui->rows.count; i++) {
            item *entry = &ui->rows.items[i];
            if (strcmp(entry->id, ui->cover_id) || strcmp(entry->binding, ui->cover_binding)) continue;
            memcpy(entry->cover_file, cover, sizeof(entry->cover_file));
            if (!strcmp(entry->binding, ui->shelf_cache->recent_binding))
                strcpy(ui->shelf_cache->recent_cover, cover);
            printf("shelf_cover=ready id=%s\n", entry->id);
            return 1;
        }
        return 0;
    }
    shelf_grid grid = arrange_shelf(g, ui);
    if (grid.recent.w && start_shelf_cover(ui, &ui->rows.items[0])) return 0;
    for (size_t i = grid.offset; i < ui->visible_count && i < grid.offset + grid.capacity; i++)
        if (ui->tiles[i].book && start_shelf_cover(ui, ui->tiles[i].book)) break;
    return 0;
}

static int shelf_intro_step(library *ui) {
    if (ui->view != SHELF || !shelf_has_recent(ui)) return 0;
    const item *book = &ui->rows.items[0];
    kl_worker *worker = &ui->intro_worker;
    if (!book->opened || !safe_id(book->id) || !safe_id(book->binding)) return 0;
    if (strcmp(book->id, ui->intro_id) || strcmp(book->binding, ui->intro_binding)) {
        kl_worker_close(worker);
        int had_intro = ui->recent_intro[0] != '\0';
        ui->recent_intro[0] = '\0';
        memcpy(ui->intro_id, book->id, sizeof(ui->intro_id));
        memcpy(ui->intro_binding, book->binding, sizeof(ui->intro_binding));
        char request[132];
        int length = snprintf(request, sizeof(request), "{\"op\":\"shelf_intro\",\"id\":\"%s\",\"binding\":\"%s\"}",
                              book->id, book->binding);
        if (length > 0 && (size_t)length < sizeof(request))
            kl_worker_start(worker, ui->program, ui->state, request, (size_t)length);
        return had_intro;
    }
    if (!worker->pid) return 0;
    int status = kl_worker_poll(worker), ok = 0;
    if (!status) return 0;
    if (status > 0 && !kl_core_json_bool(worker->reply, worker->length, "ok", &ok) && ok)
        optional_field(worker->reply, worker->length, "result.intro", ui->recent_intro, sizeof(ui->recent_intro));
    kl_worker_close(worker);
    if (!ui->recent_intro[0]) return 0;
    printf("shelf_intro=ready id=%s\n", book->id);
    return 1;
}

static int same_cover(const struct stat *a, const struct stat *b) {
    return a->st_ino == b->st_ino && a->st_size == b->st_size &&
           a->st_mtim.tv_sec == b->st_mtim.tv_sec && a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
           a->st_ctim.tv_sec == b->st_ctim.tv_sec && a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

static void discard_thumbnail(kl_shelf_cache *cache, size_t index) {
    shelf_thumbnail *entries = cache->thumbnails;
    cache->thumbnail_bytes -= (size_t)entries[index].width * entries[index].height;
    free(entries[index].pixels);
    cache->thumbnail_count--;
    memmove(entries + index, entries + index + 1, (cache->thumbnail_count - index) * sizeof(*entries));
}

static const uint8_t *shelf_cover_pixels(kl_shelf_cache *cache, kl_core_ui_box cover, const char *state,
                                        const char *name, int local) {
    if (cover.w <= 0 || cover.h <= 0 || (size_t)cover.w > SHELF_THUMBNAIL_BYTES / (size_t)cover.h) return NULL;
    char path[1024];
    if (kl_cover_path(state, name, path, sizeof(path))) return NULL;
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    int custom = kl_cover_is_custom(name);
    int byte_limit = custom ? CUSTOM_COVER_IMAGE_LIMIT : COVER_IMAGE_LIMIT;
    struct stat info;
    if (fstat(fileno(file), &info) || !S_ISREG(info.st_mode) || info.st_size <= 0 || info.st_size > byte_limit) {
        fclose(file);
        return NULL;
    }
    shelf_thumbnail *entries = cache->thumbnails;
    for (size_t i = 0; i < cache->thumbnail_count; i++) {
        shelf_thumbnail *entry = &entries[i];
        if (entry->width != cover.w || entry->height != cover.h || entry->local != local || strcmp(entry->name, name)) continue;
        if (same_cover(&entry->file, &info)) {
            shelf_thumbnail hit = *entry;
            memmove(entries + 1, entries, i * sizeof(*entries));
            entries[0] = hit;
            fclose(file);
            return hit.pixels;
        }
        discard_thumbnail(cache, i);
        break;
    }
    int w, h, channels;
    size_t pixel_limit = custom ? CUSTOM_COVER_IMAGE_LIMIT : local ? KL_EPUB_IMAGE_PIXELS : COVER_IMAGE_LIMIT;
    unsigned char *image = NULL;
    if (stbi_info_from_file(file, &w, &h, &channels) && w >= 2 && h >= 2 &&
        (size_t)w <= pixel_limit / (size_t)h) {
        image = stbi_load_from_file(file, &w, &h, &channels, 2);
    }
    fclose(file);
    if (!image) return NULL;
    size_t bytes = (size_t)cover.w * cover.h;
    while (cache->thumbnail_count == SHELF_THUMBNAILS || bytes + cache->thumbnail_bytes > SHELF_THUMBNAIL_BYTES)
        discard_thumbnail(cache, cache->thumbnail_count - 1);
    uint8_t *pixels = malloc(bytes);
    if (!pixels) {
        stbi_image_free(image);
        return NULL;
    }
    int crop_w = w, crop_h = h;
    if (w * cover.h > h * cover.w) crop_w = h * cover.w / cover.h;
    else crop_h = w * cover.h / cover.w;
    int left = (w - crop_w) / 2, top = (h - crop_h) / 2;
    for (int y = 0; y < cover.h; y++) {
        uint8_t *dest = pixels + (size_t)y * cover.w;
        const uint8_t *source = image + (size_t)(top + y * crop_h / cover.h) * w * 2;
        for (int x = 0; x < cover.w; x++) {
            const uint8_t *sample = source + (left + x * crop_w / cover.w) * 2;
            dest[x] = (uint8_t)((sample[0] * sample[1] + 255u * (255 - sample[1]) + 127) / 255);
        }
    }
    stbi_image_free(image);
    memmove(entries + 1, entries, cache->thumbnail_count * sizeof(*entries));
    entries[0] = (shelf_thumbnail){.file = info, .pixels = pixels, .width = cover.w, .height = cover.h, .local = local};
    strcpy(entries[0].name, name);
    cache->thumbnail_count++;
    cache->thumbnail_bytes += bytes;
    return pixels;
}

static int draw_cached_cover(painter *p, kl_core_ui_box cover, int radius, const library *ui, const char *name, int local) {
    const uint8_t *pixels = shelf_cover_pixels(ui->shelf_cache, cover, ui->state, name, local);
    if (!pixels) return 0;
    for (int y = 0; y < cover.h; y++) {
        uint8_t *dest = p->c + (size_t)(cover.y + y) * p->s + cover.x;
        const uint8_t *source = pixels + (size_t)y * cover.w;
        int edge_y = y < cover.h / 2 ? y : cover.h - 1 - y;
        if (edge_y >= radius) {
            memcpy(dest, source, (size_t)cover.w);
            continue;
        }
        for (int x = 0; x < cover.w; x++) {
            int edge_x = x < cover.w / 2 ? x : cover.w - 1 - x;
            unsigned edge = edge_x < radius ? kl_core_ui_corner_alpha(radius, edge_x, edge_y) : 255;
            dest[x] = (uint8_t)((dest[x] * (255 - edge) + source[x] * edge + 127) / 255);
        }
    }
    return 1;
}

static int draw_generated_cover(painter *p, kl_core_ui_box cover, int radius, const item *entry, int badge_space) {
    unsigned variant = (unsigned char)entry->id[0] % 3;
    uint8_t background = variant == 0 ? 48 : variant == 1 ? 239 : 213;
    uint8_t ink = variant == 0 ? 255 : 0;
    uint8_t rule = variant == 0 ? 134 : 166;
    rounded(p, cover, radius, background);
    int spine = cover.w / 12, inset = cover.w / 6, thickness = kl_core_ui_unit(p->w, 2);
    fill(p, (kl_core_ui_box){cover.x + spine, cover.y + radius, thickness, cover.h - 2 * radius}, rule);
    fill(p, (kl_core_ui_box){cover.x + inset, cover.y + cover.h / 5, cover.w / 4, thickness}, rule);
    int size = cover.w / 6;
    int max_size = kl_core_ui_unit(p->w, 46);
    if (size > max_size) size = max_size;
    if (size < 12) size = 12;
    int author_size = size * 2 / 3;
    if (author_size < 12) author_size = 12;
    int author_top = cover.y + cover.h - badge_space - kl_core_ui_unit(p->w, 25);
    int title_y = cover.y + cover.h / 4;
    kl_core_ui_box title = {cover.x + inset, title_y, cover.w - 2 * inset, author_top - title_y};
    kl_core_ui_box author = {title.x, author_top, title.w, kl_core_ui_unit(p->w, 22)};
    return kl_core_font_size(p->font, (unsigned)size) || wrapped(p, title, entry->name, 3, ink) ||
           kl_core_font_size(p->font, (unsigned)author_size) || label(p, author, entry->author, 0, ink);
}

static void read_shelf_status(const library *ui, item *entry) {
    if (entry->reading != READING_UNCHECKED) return;
    char path[1024];
    kl_position position;
    if (!kl_book_position_path(path, sizeof(path), ui->progress, entry->id, entry->binding) &&
        !kl_book_read_position(path, entry->source, entry->toc, &position)) {
        entry->reading = position.finished_chapter[0] && !entry->unread_chapters ? READING_FINISHED : READING_ACTIVE;
    } else entry->reading = entry->opened ? READING_ACTIVE : READING_UNOPENED;
}

static int draw_shelf_cover(painter *p, kl_core_ui_box cover, const library *ui, item *entry) {
    int radius = kl_core_ui_unit(p->w, 17), border = kl_core_ui_unit(p->w, 2);
    int shadow_x = kl_core_ui_unit(p->w, 6), shadow_y = kl_core_ui_unit(p->w, 9);
    rounded(p, (kl_core_ui_box){cover.x + shadow_x, cover.y + shadow_y, cover.w, cover.h}, radius, 212);
    rounded(p, cover, radius, 0);
    cover = (kl_core_ui_box){cover.x + border, cover.y + border, cover.w - 2 * border, cover.h - 2 * border};
    radius -= border;
    int inset = kl_core_ui_unit(p->w, 7), width = kl_core_ui_unit(p->w, 60), height = kl_core_ui_unit(p->w, 29);
    int local = !strcmp(entry->source, KL_LOCAL_SOURCE);
    if (draw_cached_cover(p, cover, radius, ui, entry->cover_file, local)) entry->cover_checked = 1;
    else if (draw_generated_cover(p, cover, radius, entry, height + inset +
             (entry == ui->detail_book ? kl_core_ui_unit(p->w, 18) : 0))) return -1;
    read_shelf_status(ui, entry);
    int badge_radius = kl_core_ui_unit(p->w, 6);
    kl_download_task *task = ui->downloads ? kl_download_find(ui->downloads, entry->id, entry->binding) : NULL;
    int offline = !entry->remote_file && !local && kl_download_saved(task);
    int icon_space = offline ? kl_core_ui_unit(p->w, 23) : 0;
    kl_core_ui_box kind = {cover.x + inset, cover.y + cover.h - height - inset, width + icon_space, height};
    rounded(p, kind, badge_radius, 246);
    if (offline) {
        kl_core_ui_box glyph = {kind.x + kl_core_ui_unit(p->w, 6), kind.y, icon_space, kind.h};
        kl_reader_download_icon(p, glyph, kl_core_ui_unit(p->w, 16), KL_OFFLINE_SAVED);
        kind.x += icon_space;
        kind.w -= icon_space;
    }
    int badge_font = kl_core_ui_unit(p->w, 20);
    if (badge_font < 12) badge_font = 12;
    if (kl_core_font_size(p->font, (unsigned)badge_font) ||
        label(p, kind, entry->remote_file ? "云端" : local ? "本地" : "在线", 1, 28)) return -1;
    int show_status = entry->sync_conflict || entry->reading == READING_FINISHED;
    if (entry->unread_chapters) {
        char text[20];
        snprintf(text, sizeof(text), entry->unread_chapters > 99 ? "新 99+" : "新 %u", entry->unread_chapters);
        int tag_width = kl_core_ui_unit(p->w, entry->unread_chapters < 10 ? 54 : entry->unread_chapters < 100 ? 66 : 78);
        kl_core_ui_box badge = {cover.x + inset, cover.y + inset, tag_width, height};
        if (show_status && 2 * inset + width + tag_width + kl_core_ui_unit(p->w, 4) > cover.w) {
            badge.x = cover.x + cover.w - tag_width - inset;
            badge.y = kind.y - height - kl_core_ui_unit(p->w, 14);
        }
        rounded(p, badge, badge_radius, 24);
        if (label(p, badge, text, 1, 255)) return -1;
    }
    if (show_status) {
        kl_core_ui_box status = {cover.x + cover.w - width - inset, cover.y + inset, width, height};
        rounded(p, status, badge_radius, 28);
        if (label(p, status, entry->sync_conflict ? "待选" : "读完", 1, 255)) return -1;
    }
    return 0;
}

typedef enum { ICON_SHELF, ICON_SOURCES, ICON_SEARCH, ICON_SETTINGS, ICON_IMPORT, ICON_MANAGE,
               ICON_DONE, ICON_FILTER, ICON_MORE, ICON_WALLPAPER, ICON_STATISTICS, ICON_DAV, ICON_EXIT,
               ICON_LAYOUT, ICON_DICTIONARY, ICON_BACK, ICON_FORWARD, ICON_REFRESH, ICON_TRASH } library_icon;
typedef struct { float x0, y0, x1, y1; } icon_segment;

static const icon_segment dictionary_icon[] = {
    {2,5,7,4}, {7,4,12,6}, {12,6,17,4}, {17,4,22,5}, {2,5,2,18}, {22,5,22,18},
    {2,18,7,17}, {7,17,12,19}, {12,19,17,17}, {17,17,22,18}, {12,6,12,19},
    {5,9,8,9}, {5,12,8,12}, {16,9,19,9}, {16,12,19,12},
};
static const icon_segment layout_icon[] = {
    {3, 3, 21, 3}, {21, 3, 21, 21}, {21, 21, 3, 21}, {3, 21, 3, 3},
    {12, 3, 12, 21}, {3, 12, 21, 12},
};

static const icon_segment shelf_icon[] = {
    {3, 20, 21, 20}, {4, 20, 4, 6}, {4, 6, 8, 6}, {8, 6, 8, 20},
    {8, 4, 13, 4}, {13, 4, 13, 20}, {15, 7, 18, 6}, {18, 6, 21, 18}, {21, 18, 17, 19},
};
static const icon_segment sources_icon[] = {
    {4, 4, 20, 4}, {20, 4, 20, 20}, {20, 20, 4, 20}, {4, 20, 4, 4},
    {8, 9, 16, 9}, {8, 13, 16, 13}, {8, 17, 13, 17},
};
static const icon_segment search_icon[] = {{15, 15, 21, 21}};
static const icon_segment settings_icon[] = {
    {3, 5, 9, 5}, {13, 5, 21, 5}, {9, 3, 9, 7}, {13, 3, 13, 7},
    {9, 3, 13, 3}, {9, 7, 13, 7},
    {3, 12, 15, 12}, {19, 12, 21, 12}, {15, 10, 15, 14}, {19, 10, 19, 14},
    {15, 10, 19, 10}, {15, 14, 19, 14},
    {3, 19, 6, 19}, {10, 19, 21, 19}, {6, 17, 6, 21}, {10, 17, 10, 21},
    {6, 17, 10, 17}, {6, 21, 10, 21},
};
static const icon_segment import_icon[] = {
    {12, 3, 12, 14}, {8, 10, 12, 14}, {12, 14, 16, 10},
    {4, 14, 4, 19}, {4, 19, 5, 20}, {5, 20, 19, 20}, {19, 20, 20, 19}, {20, 19, 20, 14},
};
static const icon_segment manage_icon[] = {
    {4, 5, 19, 5}, {19, 5, 20, 6}, {20, 6, 20, 18}, {20, 18, 19, 19},
    {19, 19, 5, 19}, {5, 19, 4, 18}, {4, 18, 4, 5},
    {7, 11, 9, 13}, {9, 13, 12, 9}, {14, 11, 17, 11}, {14, 15, 17, 15},
};
static const icon_segment done_icon[] = {{5, 12, 10, 17}, {10, 17, 20, 7}};
static const icon_segment back_icon[] = {{15, 5, 8, 12}, {8, 12, 15, 19}};
static const icon_segment forward_icon[] = {{9, 5, 16, 12}, {16, 12, 9, 19}};
static const icon_segment trash_icon[] = {
    {4, 6, 20, 6}, {9, 6, 9, 3}, {9, 3, 15, 3}, {15, 3, 15, 6},
    {6, 6, 7, 21}, {7, 21, 17, 21}, {17, 21, 18, 6}, {10, 10, 10, 17}, {14, 10, 14, 17},
};
static const icon_segment refresh_icon[] = {
    {20,10,18,6}, {18,6,14,4}, {14,4,10,4}, {10,4,6,6}, {6,6,4,10},
    {20,5,20,10}, {20,10,15,10}, {4,14,6,18}, {6,18,10,20}, {10,20,14,20},
    {14,20,18,18}, {18,18,20,14}, {4,19,4,14}, {4,14,9,14},
};
static const icon_segment filter_icon[] = {
    {3, 5, 21, 5}, {21, 5, 14, 13}, {14, 13, 14, 18},
    {14, 18, 10, 20}, {10, 20, 10, 13}, {10, 13, 3, 5},
};
static const icon_segment wallpaper_icon[] = {
    {4, 5, 20, 5}, {20, 5, 20, 19}, {20, 19, 4, 19}, {4, 19, 4, 5},
    {4, 16, 10, 10}, {10, 10, 15, 15}, {15, 15, 17, 13}, {17, 13, 20, 16}, {16, 9, 17, 9},
};
static const icon_segment statistics_icon[] = {
    {4, 4, 4, 20}, {4, 20, 21, 20}, {8, 16, 8, 12}, {12, 16, 12, 7}, {16, 16, 16, 10}, {20, 16, 20, 5},
};
static const icon_segment dav_icon[] = {
    {4, 5, 20, 5}, {20, 5, 20, 19}, {20, 19, 4, 19}, {4, 19, 4, 5}, {4, 12, 20, 12},
    {7, 9, 8, 9}, {7, 16, 8, 16}, {12, 9, 17, 9}, {12, 16, 17, 16},
};
static const icon_segment exit_icon[] = {
    {12, 5, 4, 5}, {4, 5, 4, 19}, {4, 19, 12, 19}, {9, 12, 21, 12}, {17, 8, 21, 12}, {21, 12, 17, 16},
};

static int icon_ink(library_icon icon, float x, float y) {
    const float half = .95f;
    if (icon == ICON_MORE) {
        float dy = y - 12;
        for (int center = 5; center <= 19; center += 7) {
            float dx = x - center;
            if (dx * dx + dy * dy <= 2.25f) return 1;
        }
        return 0;
    }
    if (icon == ICON_SEARCH) {
        const float center = 10.0f, radius = 7.0f;
        float dx = x - center, dy = y - center, d2 = dx * dx + dy * dy;
        if (d2 >= (radius - half) * (radius - half) && d2 <= (radius + half) * (radius + half)) return 1;
    }
#define ICON_SEGMENTS(a) {a, sizeof(a) / sizeof(*(a))}
    static const struct { const icon_segment *segments; size_t count; } shapes[] = {
        [ICON_SHELF] = ICON_SEGMENTS(shelf_icon), [ICON_SOURCES] = ICON_SEGMENTS(sources_icon),
        [ICON_SEARCH] = ICON_SEGMENTS(search_icon), [ICON_SETTINGS] = ICON_SEGMENTS(settings_icon),
        [ICON_IMPORT] = ICON_SEGMENTS(import_icon), [ICON_MANAGE] = ICON_SEGMENTS(manage_icon),
        [ICON_DONE] = ICON_SEGMENTS(done_icon), [ICON_FILTER] = ICON_SEGMENTS(filter_icon),
        [ICON_WALLPAPER] = ICON_SEGMENTS(wallpaper_icon), [ICON_STATISTICS] = ICON_SEGMENTS(statistics_icon),
        [ICON_DAV] = ICON_SEGMENTS(dav_icon), [ICON_EXIT] = ICON_SEGMENTS(exit_icon),
        [ICON_LAYOUT] = ICON_SEGMENTS(layout_icon), [ICON_DICTIONARY] = ICON_SEGMENTS(dictionary_icon),
        [ICON_BACK] = ICON_SEGMENTS(back_icon), [ICON_FORWARD] = ICON_SEGMENTS(forward_icon),
        [ICON_REFRESH] = ICON_SEGMENTS(refresh_icon), [ICON_TRASH] = ICON_SEGMENTS(trash_icon),
    };
#undef ICON_SEGMENTS
    for (size_t i = 0; i < shapes[icon].count; i++) {
        const icon_segment *line = &shapes[icon].segments[i];
        float wx = line->x1 - line->x0, wy = line->y1 - line->y0;
        float dx = x - line->x0, dy = y - line->y0;
        float along = (dx * wx + dy * wy) / (wx * wx + wy * wy);
        if (along < 0) along = 0;
        if (along > 1) along = 1;
        dx -= along * wx;
        dy -= along * wy;
        if (dx * dx + dy * dy <= half * half) return 1;
    }
    return 0;
}

static void draw_library_icon(painter *p, kl_core_ui_box box, library_icon icon, uint8_t ink) {
    float scale = 24.0f / box.w;
    for (int y = 0; y < box.h; y++) {
        uint8_t *row = p->c + (size_t)(box.y + y) * p->s + box.x;
        for (int x = 0; x < box.w; x++) {
            int samples = 0;
            for (int v = 0; v < 2; v++)
                for (int u = 0; u < 2; u++)
                    samples += icon_ink(icon, (x + .25f + .5f * u) * scale, (y + .25f + .5f * v) * scale);
            row[x] = (uint8_t)((row[x] * (4 - samples) + ink * samples + 2) / 4);
        }
    }
}

static int icon_label(painter *p, kl_core_ui_box box, library_icon icon, int size, const char *text, uint8_t ink) {
    int width = 0;
    size_t at = 0, length = strlen(text);
    while (at < length) {
        uint32_t cp;
        if (kl_core_utf8_next(text, length, &at, &cp)) return -1;
        int advance = kl_core_font_advance(p->font, cp);
        if (advance < 0) return -1;
        width += advance;
    }
    int gap = kl_core_ui_unit(p->w, 10);
    int x = box.x + (box.w - size - gap - width) / 2;
    if (x < box.x) return label(p, box, text, 1, ink);
    draw_library_icon(p, (kl_core_ui_box){x, box.y + (box.h - size) / 2, size, size}, icon, ink);
    return label(p, (kl_core_ui_box){x + size + gap, box.y, width, box.h}, text, 0, ink);
}

static void draw_more(painter *p, kl_core_ui_box box, uint8_t ink) {
    int dot = kl_core_ui_unit(p->w, 6), gap = kl_core_ui_unit(p->w, 12);
    int x = box.x + (box.w - dot) / 2, y = box.y + (box.h - dot) / 2;
    for (int i = -1; i <= 1; i++)
        rounded(p, (kl_core_ui_box){x + i * gap, y, dot, dot}, dot / 2, ink);
}

static kl_core_ui_box recent_action(kl_core_ui_box area, int width) {
    int inset = kl_core_ui_unit(width, 26), button_w = kl_core_ui_unit(width, 70), button_h = kl_core_ui_unit(width, 58);
    return (kl_core_ui_box){area.x + area.w - inset - button_w, area.y + area.h - inset - button_h,
                       button_w, button_h};
}

static int draw_recent(painter *p, kl_core_ui_box area, const library *ui) {
    item *entry = &ui->rows.items[0];
    int local = !strcmp(entry->source, KL_LOCAL_SOURCE);
    int inset = kl_core_ui_unit(p->w, 28), gap = kl_core_ui_unit(p->w, 42), cover_inset = kl_core_ui_unit(p->w, 16);
    int height = area.h - 2 * cover_inset;
    kl_core_ui_box cover = {area.x + inset, area.y + cover_inset, height * 2 / 3, height};
    int left = cover.x + cover.w + gap;
    kl_core_ui_box change = recent_action(area, p->w);
    kl_core_ui_box resume = {left, change.y, kl_core_ui_unit(p->w, 206), change.h};
    int text_w = area.x + area.w - inset - left;
    const char *intro = !strcmp(entry->id, ui->intro_id) && !strcmp(entry->binding, ui->intro_binding)
        ? ui->recent_intro : "";
    int inline_actions = area.h < kl_core_ui_unit(p->w, 248);
    if (inline_actions) {
        resume.x = change.x - kl_core_ui_unit(p->w, 10) - resume.w;
        text_w = resume.x - kl_core_ui_unit(p->w, 18) - left;
    }
    int compact = inline_actions;
    kl_core_ui_box caption = {left, area.y + (compact ? cover_inset : inset), text_w, kl_core_ui_unit(p->w, compact ? 29 : 35)};
    kl_core_ui_box title = {left, caption.y + caption.h, text_w, kl_core_ui_unit(p->w, compact ? 48 : 61)};
    kl_core_ui_box author = {left, title.y + title.h, text_w, kl_core_ui_unit(p->w, compact ? 31 : 39)};
    int intro_y = author.y + author.h + kl_core_ui_unit(p->w, compact ? 2 : 10);
    int excerpt_bottom = inline_actions ? area.y + area.h - cover_inset : resume.y - kl_core_ui_unit(p->w, 10);
    kl_core_ui_box excerpt = {left, intro_y, text_w, excerpt_bottom - intro_y};
    rounded(p, area, kl_core_ui_unit(p->w, 26), 245);
    rounded(p, resume, resume.h / 2, 27);
    draw_more(p, change, 0);
    if (draw_shelf_cover(p, cover, ui, entry) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(p->w, compact ? 26 : 29)) ||
        label(p, caption, "上次阅读", 0, 81) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(p->w, compact ? 40 : 47)) ||
        kl_ellipsized_label(p, title, entry->name, 0, 20) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(p->w, compact ? 25 : 29)) ||
        kl_ellipsized_label(p, author, local && !entry->author[0] ? "本地书籍" : entry->author, 0, 81)) return -1;
    if (intro[0] && excerpt.h >= kl_core_ui_unit(p->w, 26) &&
        (kl_core_font_size(p->font, (unsigned)kl_core_ui_unit(p->w, compact ? 23 : 26)) ||
        wrapped(p, excerpt, intro, 5, 60))) return -1;
    return kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 29)) ||
           label(p, resume, entry->sync_conflict ? "选择进度 ›" : "继续阅读 ›", 1, 255);
}

static kl_core_ui_box shelf_more(shelf_card card, int width, int list_view, int managing) {
    if (!list_view && !managing) {
        int pad = kl_core_ui_unit(width, 9), button = kl_core_ui_unit(width, 56), height = kl_core_ui_unit(width, 40);
        return (kl_core_ui_box){card.cover.x + card.cover.w - button - pad, card.cover.y + card.cover.h - height - pad, button, height};
    }
    int size = kl_core_ui_unit(width, list_view ? 116 : 48), height = kl_core_ui_unit(width, list_view ? 60 : 48);
    int y = list_view ? card.area.y + (card.area.h - height) / 2 : card.title.y;
    return (kl_core_ui_box){card.area.x + card.area.w - size, y, size, height};
}

static int draw_shelf_list_row(painter *p, shelf_card card, kl_core_ui_box action, const library *ui, item *book) {
    int local = !strcmp(book->source, KL_LOCAL_SOURCE), radius = kl_core_ui_unit(p->w, 9);
    if (!draw_cached_cover(p, card.cover, radius, ui, book->cover_file, local)) {
        rounded(p, card.cover, radius, 232);
        int size = card.cover.w / 2;
        draw_library_icon(p, (kl_core_ui_box){card.cover.x + (card.cover.w - size) / 2,
                                       card.cover.y + (card.cover.h - size) / 2, size, size}, ICON_SHELF, 116);
    }
    kl_core_ui_box author = card.title;
    author.y += author.h;
    char subtitle[336], updates[28] = "";
    const char *kind = book->remote_file ? "云端" : local ? "本地" : "在线";
    read_shelf_status(ui, book);
    const char *status = book->reading == READING_FINISHED ? " · 读完" : book->reading == READING_ACTIVE ? " · 在读" : "";
    if (book->unread_chapters) snprintf(updates, sizeof(updates), "新 %u 章 · ", book->unread_chapters);
    snprintf(subtitle, sizeof(subtitle), "%s%s%s%s%s%s", book->sync_conflict ? "进度待选 · " : "",
             updates, book->author, book->author[0] ? " · " : "", kind, status);
    fill(p, (kl_core_ui_box){card.area.x, card.area.y + card.area.h - 1, card.area.w, 1}, 225);
    rounded(p, action, radius, 240);
    if (ui->managing) draw_more(p, action, 48);
    return kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 34)) || kl_ellipsized_label(p, card.title, book->name, 0, 22) ||
           kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 26)) || kl_ellipsized_label(p, author, subtitle, 0, 74) ||
           (!ui->managing && label(p, action, "详情", 1, 32));
}

static int shelf_all_pinned(const library *ui) {
    if (!ui->selected_count) return 0;
    for (size_t i = 0; i < ui->rows.count; i++)
        if (ui->rows.items[i].selected && !ui->rows.items[i].pinned) return 0;
    return 1;
}

static const char *const shelf_filter_names[] = {"类型", "状态", "排序"};
static const char *const shelf_filter_labels[][4] = {
    {"全部", "本地", "在线", "云端"}, {"全部", "在读", "读完"}, {"最近打开", "按书名", "手动"},
};
static const int shelf_filter_counts[] = {4, 3, 3};
static const char *const shelf_more_labels[] = {"刷新整架目录", "离线下载任务", "查找书架", "手动排序"};
enum { SHELF_MORE_ROWS = sizeof(shelf_more_labels) / sizeof(*shelf_more_labels) };

static int draw_group_card(painter *p, shelf_card card, kl_core_ui_box more, const library *ui,
                           const shelf_group *group, int list_view) {
    kl_core_ui_box cover = card.cover;
    int pad = cover.w / 14, gap = pad / 2, radius = kl_core_ui_unit(p->w, 10);
    int strip = list_view ? 0 : cover.y + cover.h - more.y;
    int w = (cover.w - 2 * pad - gap) / 2, h = (cover.h - strip - 2 * pad - gap) / 2;
    rounded(p, cover, radius, 228);
    for (size_t i = 0; i < 4; i++) {
        kl_core_ui_box mini = {cover.x + pad + (int)(i % 2) * (w + gap),
                               cover.y + pad + (int)(i / 2) * (h + gap), w, h};
        if (i >= group->count) {
            rounded(p, mini, radius / 2, 242);
            continue;
        }
        const item *book = &ui->rows.items[group->preview[i]];
        if (draw_cached_cover(p, mini, radius / 2, ui, book->cover_file, !strcmp(book->source, KL_LOCAL_SOURCE))) continue;
        rounded(p, mini, radius / 2, i % 3 ? 108 : 51);
        fill(p, (kl_core_ui_box){mini.x + w / 8, mini.y + h / 12, 1, h * 5 / 6}, 175);
        if (!list_view && w > 18) {
            size_t n = 0;
            uint32_t cp;
            char first[5] = "";
            if (!kl_core_utf8_next(book->name, strlen(book->name), &n, &cp) && n < sizeof(first))
                memcpy(first, book->name, n);
            unsigned size = (unsigned)(w / 2);
            if (size < 12) size = 12;
            if (size > 96) size = 96;
            if (kl_core_font_size(p->font, size) || label(p, mini, first, 1, 255)) return -1;
        }
    }
    char count[80];
    if (list_view) {
        kl_core_ui_box info = card.title;
        info.y += info.h;
        snprintf(count, sizeof(count), "分组 · %zu 本%s", group->count, group->pinned ? " · 已置顶" : "");
        fill(p, (kl_core_ui_box){card.area.x, card.area.y + card.area.h - 1, card.area.w, 1}, 225);
        if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 26)) ||
            kl_ellipsized_label(p, info, count, 0, 74)) return -1;
    } else {
        kl_core_ui_box info = {cover.x + pad, more.y, more.x - cover.x - pad, more.h};
        snprintf(count, sizeof(count), "%zu 本", group->count);
        if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 24)) ||
            kl_ellipsized_label(p, info, count, 0, 38)) return -1;
        if (group->pinned) {
            kl_core_ui_box pin = {cover.x, cover.y, kl_core_ui_unit(p->w, 66), kl_core_ui_unit(p->w, 36)};
            rounded(p, pin, radius, 18);
            if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 22)) || label(p, pin, "置顶", 1, 255)) return -1;
        }
    }
    rounded(p, more, radius, 249);
    draw_more(p, more, 40);
    return kl_core_font_size(p->font, kl_core_ui_text_size(p->w, list_view ? 34 : 28)) ||
           kl_ellipsized_label(p, card.title, group->name, 0, 20);
}

static int draw_shelf(library *ui, painter *p, geometry g) {
    if (prepare_shelf_view(ui)) return -1;
    shelf_grid grid = arrange_shelf(g, ui);
    if (ui->page >= grid.pages) {
        ui->page = grid.pages - 1;
        grid = arrange_shelf(g, ui);
    }
    if (grid.recent.w) {
        ui->controls.panel_bottom = kl_shelf_panel_bottom(g.width, grid.recent, recent_action(grid.recent, g.width));
        if (draw_recent(p, grid.recent, ui)) return -1;
    }

    char heading[64];
    int query_active = ui->shelf_cache->query[0] != '\0';
    snprintf(heading, sizeof(heading), ui->managing ? "已选 %zu 本" : query_active ? "找到 %zu 本" : "藏书  ·  %zu 本",
             ui->managing ? ui->selected_count : shelf_is_filtered(ui->shelf_cache) ? ui->visible_count : ui->rows.count);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 32)) ||
        kl_ellipsized_label(p, grid.heading, ui->notice ? ui->notice : heading, 0, 47))
        return -1;
    if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 29))) return -1;
    int radius = kl_core_ui_unit(p->w, 13);
    int icon_size = kl_core_ui_unit(p->w, 26);
    const kl_shelf_cache *cache = ui->shelf_cache;
    if (ui->moving) {
        rounded(p, grid.manage, radius, 30);
        if (label(p, grid.manage, "完成", 1, 255)) return -1;
    } else if (!ui->managing) {
        int filter_active = cache->group_filter[0] || cache->origin_filter || cache->reading_filter;
        rounded(p, grid.layout, radius, 240);
        rounded(p, grid.filter, radius, filter_active ? 33 : 240);
        rounded(p, grid.import, radius, 240);
        rounded(p, grid.more, radius, 240);
        if (icon_label(p, grid.layout, ICON_LAYOUT, icon_size, "布局", 0) ||
            icon_label(p, grid.filter, ICON_FILTER, icon_size, "筛选", filter_active ? 255 : 0) ||
            icon_label(p, grid.import, ICON_IMPORT, icon_size, "导入", 0) ||
            icon_label(p, grid.more, ICON_MORE, icon_size, "更多", 0)) return -1;
    }
    if (!ui->moving) rounded(p, grid.manage, radius, ui->managing ? 30 : 240);
    if (!ui->moving && icon_label(p, grid.manage, ui->managing ? ICON_DONE : ICON_MANAGE, icon_size,
                   ui->managing ? "完成" : "管理", ui->managing ? 255 : ui->rows.count ? 0 : 144)) return -1;
    if (ui->managing) {
        const char *actions[] = {"全选本页", "分组", shelf_all_pinned(ui) ? "取消置顶" : "置顶",
                                 cache->group_filter[0] ? "移出分组" : "移出书架"};
        for (int i = 0; i < 4; i++) {
            if (i > 0 && !ui->selected_count) outline(p, grid.actions[i], radius, 216);
            else rounded(p, grid.actions[i], radius, 235);
            if (label(p, grid.actions[i], actions[i], 1, 0)) return -1;
        }
        if (ui->selected_online) rounded(p, grid.batch_switch, radius, 35);
        else outline(p, grid.batch_switch, radius, 216);
        if (label(p, grid.batch_switch, "批量换源", 1, ui->selected_online ? 255 : 0)) return -1;
    } else if (!ui->moving && grid.reset.w) {
        int group = shelf_group_index(ui, cache->group_filter);
        const char *parts[] = {
            group < 0 ? "" : ui->groups[group].name,
            cache->origin_filter ? shelf_filter_labels[0][cache->origin_filter] : "",
            cache->reading_filter ? shelf_filter_labels[1][cache->reading_filter] : "", cache->query,
        };
        char summary[KL_CORE_TEXT_INPUT_MAX_BYTES + sizeof(ui->groups[0].name) + 96] = "";
        size_t used = 0;
        for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++)
            if (*parts[i]) used += (size_t)snprintf(summary + used, sizeof(summary) - used, "%s%s", used ? "  ·  " : "", parts[i]);
        rounded(p, grid.reset, radius, 240);
        if (kl_ellipsized_label(p, grid.summary, summary, 0, 60) ||
            label(p, grid.reset, group >= 0 ? "返回书架" : "查看全部", 1, 32)) return -1;
    }
    for (size_t i = 0; i < grid.capacity && grid.offset + i < ui->visible_count; i++) {
        const shelf_tile *tile = &ui->tiles[grid.offset + i];
        item *entry = tile->book;
        shelf_card card = card_at(grid, g.width, i);
        kl_core_ui_box more = shelf_more(card, p->w, grid.list_view, ui->managing);
        int space = kl_core_ui_unit(p->w, 8);
        if ((grid.list_view || ui->managing) && more.x - space < card.title.x + card.title.w)
            card.title.w = more.x - space - card.title.x;
        if (ui->moving && !strcmp(ui->move_id, tile->group ? tile->group->id : entry->id)) {
            kl_core_ui_box mark = card.area;
            int thick = kl_core_ui_unit(g.width, 4);
            for (int j = 0; j < thick; ++j) {
                outline(p, mark, kl_core_ui_unit(g.width, 15), 0);
                mark.x++; mark.y++; mark.w -= 2; mark.h -= 2;
            }
        }
        if (tile->group) {
            if (draw_group_card(p, card, more, ui, tile->group, grid.list_view)) return -1;
            continue;
        }
        if (grid.list_view) {
            if (draw_shelf_list_row(p, card, more, ui, entry)) return -1;
        } else {
            if (draw_shelf_cover(p, card.cover, ui, entry) ||
                kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 28)) ||
                kl_ellipsized_label(p, card.title, entry->name, 0, 20)) return -1;
            if (!ui->managing) rounded(p, more, kl_core_ui_unit(p->w, 8), 245);
            draw_more(p, more, 40);
        }
        if ((ui->managing && (!entry->remote_file || entry->cloud_only)) || (!ui->managing && entry->pinned)) {
            int size = kl_core_ui_unit(p->w, 50), margin = kl_core_ui_unit(p->w, 9);
            kl_core_ui_box tag = {card.cover.x + margin, card.cover.y + margin, size, size * 2 / 3};
            if (!grid.list_view && entry->unread_chapters) tag.y += kl_core_ui_unit(p->w, 33);
            int marked = entry->selected || (!ui->managing && entry->pinned);
            rounded(p, tag, kl_core_ui_unit(p->w, 8), marked ? 28 : 240);
            if (ui->managing && marked) {
                int icon = kl_core_ui_unit(p->w, 24);
                draw_library_icon(p, (kl_core_ui_box){tag.x + (tag.w - icon) / 2, tag.y + (tag.h - icon) / 2, icon, icon},
                                  ICON_DONE, 255);
            } else if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 22)) ||
                       label(p, tag, ui->managing ? "□" : "置顶", 1, marked ? 255 : 32)) return -1;
        }
    }
    int has_next = grid.offset + grid.capacity < ui->visible_count;
    if (ui->page || has_next) {
        char number[64];
        snprintf(number, sizeof(number), "%zu / %zu", ui->page + 1, grid.pages);
        fill(p, (kl_core_ui_box){grid.left, g.previous.y, p->w - 2 * grid.left, 1}, 215);
        if ((ui->page && label(p, g.previous, "‹ 上一页", 1, 32)) ||
            (has_next && label(p, g.next, "下一页 ›", 1, 32)) ||
            label(p, g.back, number, 1, 81)) return -1;
    }
    if (ui->pending == IDLE && !ui->visible_count &&
        label(p, (kl_core_ui_box){grid.left, grid.top, g.width - 2 * grid.left, g.row},
              query_active ? "没有找到符合条件的书" : cache->group_filter[0] && !cache->reading_filter && !cache->origin_filter ? "分组里还没有书" : ui->rows.count ? "没有符合当前筛选的书" :
              "搜书加入书架，或将本地书放入 inbox/books", 0, 78)) return -1;
    return 0;
}

typedef struct { kl_core_ui_box box, title, rows[GROUP_ROWS], secondary[GROUP_ROWS], controls[4]; } group_geometry;

static group_geometry arrange_group_rows(geometry g, int rows) {
    int width = g.width - 2 * kl_core_ui_unit(g.width, 66), row = kl_core_ui_unit(g.width, 76);
    int pad = kl_core_ui_unit(g.width, 25), height = (rows + 2) * row + 2 * pad;
    int x = (g.width - width) / 2, y = (g.height - height) / 2;
    int inner = width - 2 * pad, control = inner / 4, secondary = kl_core_ui_unit(g.width, 136);
    group_geometry panel = {.box = {x, y, width, height}, .title = {x + pad, y + pad, inner, row}};
    for (int i = 0; i < rows; i++) {
        int top = panel.title.y + (i + 1) * row;
        panel.rows[i] = (kl_core_ui_box){x + pad, top, inner, row - kl_core_ui_unit(g.width, 9)};
        panel.secondary[i] = (kl_core_ui_box){x + pad + inner - secondary, top, secondary, panel.rows[i].h};
    }
    for (int i = 0; i < 4; i++) panel.controls[i] = (kl_core_ui_box){x + pad + i * control,
        y + height - pad - row, control, row};
    return panel;
}

static group_geometry arrange_groups(geometry g) {
    return arrange_group_rows(g, GROUP_ROWS);
}

static kl_core_ui_box shelf_filter_choice(geometry g, kl_core_ui_box row, int kind, int option) {
    int inset = kl_core_ui_unit(g.width, 136), gap = kl_core_ui_unit(g.width, 12);
    int count = shelf_filter_counts[kind];
    int width = (row.w - inset - (count - 1) * gap) / count;
    return (kl_core_ui_box){row.x + inset + option * (width + gap), row.y, width, row.h};
}

static int draw_shelf_panel(painter *p, geometry g, const library *ui) {
    int filter = ui->shelf_panel == SHELF_PANEL_FILTER;
    group_geometry panel = arrange_group_rows(g, filter ? GROUP_ROWS : SHELF_MORE_ROWS);
    int radius = kl_core_ui_unit(g.width, 20), button_radius = kl_core_ui_unit(g.width, 12);
    rounded(p, panel.box, radius, 250);
    outline(p, panel.box, radius, 130);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 32)) ||
        label(p, panel.title, ui->notice ? ui->notice : filter ? "筛选和排序" : "更多操作", 1, 22)) return -1;
    if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 29))) return -1;
    if (filter) {
        const kl_shelf_cache *cache = ui->shelf_cache;
        int group = shelf_group_index(ui, cache->group_filter);
        kl_core_ui_box row = panel.rows[0];
        int side = kl_core_ui_unit(g.width, 50);
        kl_core_ui_box value = shelf_filter_choice(g, row, 2, 0);
        value.w = row.x + row.w - value.x - side;
        rounded(p, (kl_core_ui_box){value.x, row.y, value.w + side, row.h}, button_radius, 237);
        if (label(p, row, "分组", 0, 28) ||
            kl_ellipsized_label(p, value, group < 0 ? "全部藏书" : ui->groups[group].name, 1, 28) ||
            label(p, (kl_core_ui_box){value.x + value.w, row.y, side, row.h}, "›", 1, 54)) return -1;
        int selected[] = {cache->origin_filter, cache->reading_filter, cache->title_order};
        for (int i = 0; i < 3; i++) {
            row = panel.rows[i + 1];
            if (label(p, row, shelf_filter_names[i], 0, 28)) return -1;
            for (int j = 0; j < shelf_filter_counts[i]; j++) {
                kl_core_ui_box choice = shelf_filter_choice(g, row, i, j);
                rounded(p, choice, button_radius, selected[i] == j ? 36 : 237);
                if (label(p, choice, shelf_filter_labels[i][j], 1, selected[i] == j ? 255 : 28)) return -1;
            }
        }
        if (shelf_is_filtered(cache) && label(p, panel.controls[0], "查看全部", 1, 30)) return -1;
    } else {
        for (int i = 0; i < SHELF_MORE_ROWS; i++) {
            rounded(p, panel.rows[i], button_radius, 237);
            if (label(p, panel.rows[i], shelf_more_labels[i], 1, 28)) return -1;
        }
    }
    return label(p, panel.controls[3], filter ? "完成" : "关闭", 1, 22);
}

static int draw_catalog_refresh(painter *p, geometry g, const library *ui) {
    const shelf_refresh *run = &ui->catalog;
    group_geometry panel = arrange_groups(g);
    int radius = kl_core_ui_unit(g.width, 20);
    outline(p, panel.box, radius, 108);
    const char *title = run->single ? "刷新目录" : "刷新整架目录";
    if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 36)) || label(p, panel.title, title, 1, 22) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 29))) return -1;
    char progress[112], summary[144];
    const char *detail = NULL;
    if (!run->total) snprintf(summary, sizeof(summary), "%s", run->limited ? "书源限流，本次未刷新" :
                             run->skipped ? "没有参与刷新的书籍" : "书架上没有可刷新的在线书");
    else if (!run->worker.pid && run->single) {
        if (run->failed) snprintf(summary, sizeof(summary), "目录刷新失败，保留已有目录");
        else if (run->added) snprintf(summary, sizeof(summary), "发现 %zu 个新章节", run->added);
        else snprintf(summary, sizeof(summary), "%s", run->baselines ? "目录已加载，后续刷新会比对新增章节" : "没有新增章节");
    } else {
        const char *status = run->worker.pid ? "已检查" : run->checked < run->total ? "已停止" : "已完成";
        snprintf(summary, sizeof(summary), "%s %zu / %zu 本", status, run->checked, run->total);
        if (run->worker.pid) detail = ui->rows.items[run->next - 1].name;
    }
    if (!detail && !run->single && (run->total || run->skipped)) {
        if (!run->total) snprintf(progress, sizeof(progress), "已跳过 %zu 本", run->skipped);
        else if (run->skipped)
            snprintf(progress, sizeof(progress), "%zu 本有新章 · %zu 本失败 · 跳过 %zu 本", run->updated, run->failed, run->skipped);
        else snprintf(progress, sizeof(progress), "%zu 本有新章 · 共 %zu 章 · %zu 本失败", run->updated, run->added, run->failed);
        detail = progress;
    }
    const char *hint = run->worker.pid && run->stopping ? "当前书籍结束后停止" :
                       run->limited ? "遇到书源限流，请稍后重试" :
                       run->failed ? "失败的书籍可在详情中重试" : NULL;
    rounded(p, panel.controls[3], kl_core_ui_unit(g.width, 12), 240);
    return label(p, panel.rows[0], summary, 1, 32) ||
           (detail && kl_ellipsized_label(p, panel.rows[1], detail, 1, 55)) ||
           label(p, panel.rows[2], hint, 1, 72) ||
           label(p, panel.controls[3], run->worker.pid ? "停止" : "关闭", 1, 28);
}

static int draw_group_panel(painter *p, geometry g, const library *ui) {
    group_geometry panel = arrange_groups(g);
    rounded(p, panel.box, kl_core_ui_unit(g.width, 20), 250);
    outline(p, panel.box, kl_core_ui_unit(g.width, 20), 130);
    int editing = ui->group_panel == GROUP_EDITOR;
    int list = ui->group_panel == GROUP_FILTER || ui->group_panel == GROUP_ASSIGN;
    int active = shelf_group_index(ui, ui->active_group);
    const char *title = editing ? (active < 0 ? "新建分组" : "重命名分组") :
        ui->group_panel == GROUP_ASSIGN ? "选择目标分组" : ui->group_panel == GROUP_REMOVE ? "将选中的书移出书架？" :
        ui->group_panel == GROUP_DELETE ? "删除分组？" :
        ui->group_panel == GROUP_ACTIONS && active >= 0 ? ui->groups[active].name : "分组";
    if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 32)) ||
        kl_ellipsized_label(p, panel.title, ui->notice ? ui->notice : title, 1, 22)) return -1;
    if (editing) {
        kl_core_ui_box cancel_box = {panel.title.x + panel.title.w - kl_core_ui_unit(g.width, 100), panel.title.y,
                                kl_core_ui_unit(g.width, 100), panel.title.h};
        if (label(p, cancel_box, "取消", 1, 58) ||
            kl_ellipsized_label(p, panel.rows[0], ui->group_entry.text[0] ? ui->group_entry.text : "输入分组名", 1, 32))
            return -1;
        return kl_core_text_keyboard_render(&ui->group_entry, p->font, p->c, p->w, p->h, p->s,
                                            ui->managing && active < 0 ? "建组移入" : "保存");
    }
    if (list) {
        size_t count = ui->group_count + 1;
        size_t offset = ui->group_page * GROUP_ROWS;
        for (size_t i = 0; i < GROUP_ROWS && offset + i < count; i++) {
            size_t at = offset + i;
            kl_core_ui_box text = panel.rows[i];
            if (at) text.w -= panel.secondary[i].w;
            const char *name = at ? ui->groups[at - 1].name : ui->group_panel == GROUP_FILTER ? "全部藏书" :
                               ui->shelf_cache->group_filter[0] ? "移出当前分组" : "移回主书架";
            rounded(p, panel.rows[i], kl_core_ui_unit(g.width, 9), 236);
            if (kl_ellipsized_label(p, text, name, 1, 28) ||
                (at && label(p, panel.secondary[i], ui->group_panel == GROUP_FILTER ? "⋯" : "移入", 1, 52))) return -1;
        }
        if (label(p, panel.controls[0], "新建", 1, 22) ||
            (offset && label(p, panel.controls[1], "上一页", 1, 22)) ||
            (offset + GROUP_ROWS < count && label(p, panel.controls[2], "下一页", 1, 22))) return -1;
    } else if (ui->group_panel == GROUP_ACTIONS) {
        if (label(p, panel.rows[0], active >= 0 && ui->groups[active].pinned ? "取消置顶" : "置顶分组", 1, 22) ||
            label(p, panel.rows[1], "重命名", 1, 22) || label(p, panel.rows[2], "删除分组", 1, 22)) return -1;
    } else if (label(p, panel.rows[0], ui->group_panel == GROUP_DELETE ? "保留书籍和阅读进度" :
                    "同步后各设备移出，保留原书和进度", 1, 60) || label(p, panel.controls[0], "确认", 1, 22)) return -1;
    return label(p, panel.controls[3], ui->shelf_panel == SHELF_PANEL_FILTER ? "返回" : "关闭", 1, 22);
}

typedef struct { kl_core_ui_box box, title, rows[SYNC_PER_PAGE], close, prev, next; } sync_panel;

static sync_panel arrange_sync(geometry g, const library *ui) {
    size_t rows = ui->sync_book ? ui->sync_count - ui->sync_page * SYNC_PER_PAGE : 0;
    if (rows > SYNC_PER_PAGE) rows = SYNC_PER_PAGE;
    int width = kl_core_ui_unit(g.width, rows ? 936 : 830);
    int lines = 1;
    for (const char *next = ui->sync_message; (next = strchr(next, '\n')); next++) lines++;
    int message_height = lines > 3 ? 174 + 48 * lines : 332;
    int row = kl_core_ui_unit(g.width, rows ? 174 : 120);
    int height = rows ? kl_core_ui_unit(g.width, 212) + (int)rows * row : kl_core_ui_unit(g.width, message_height);
    int x = (g.width - width) / 2, y = (g.height - height) / 2;
    int inset = kl_core_ui_unit(g.width, 32);
    int controls = (width - 2 * inset) / 3, foot = y + height - kl_core_ui_unit(g.width, 84);
    sync_panel panel = {
        .box = {x, y, width, height},
        .title = {x + inset, y + kl_core_ui_unit(g.width, 12), width - 2 * inset, kl_core_ui_unit(g.width, 78)},
        .close = {x + inset + controls, foot, controls, kl_core_ui_unit(g.width, 62)},
        .prev = {x + inset, foot, controls, kl_core_ui_unit(g.width, 62)},
        .next = {x + inset + 2 * controls, foot, controls, kl_core_ui_unit(g.width, 62)},
    };
    for (size_t i = 0; i < SYNC_PER_PAGE; i++) {
        panel.rows[i] = (kl_core_ui_box){x + inset, panel.title.y + panel.title.h + (int)i * row,
                                    width - 2 * inset, row - kl_core_ui_unit(g.width, 12)};
    }
    return panel;
}

/* Avoid leaving just the last couple of characters on a second line.
   Prefer a phrase boundary when the rest still fits below it. */
static int draw_sync_excerpt(painter *p, kl_core_ui_box box, const sync_choice *choice) {
    char text[sizeof(choice->preview) + sizeof("…")];
    size_t length = strlen(choice->preview);
    memcpy(text, choice->preview, length + 1);
    if (length >= KL_POSITION_CONTEXT - 3 && length <= KL_POSITION_CONTEXT) {
        memcpy(text + length, "…", sizeof("…"));
        length += sizeof("…") - 1;
    }
    int width = 0, phrase_width = 0;
    size_t phrase = 0, end = 0;
    for (size_t at = 0; at < length;) {
        uint32_t cp;
        if (kl_core_utf8_next(text, length, &at, &cp)) return -1;
        int step = kl_core_font_advance(p->font, cp);
        if (step < 0) return -1;
        width += step;
        if (width <= box.w) end = at;
        if (width >= box.w / 2 && width <= box.w * 4 / 5 &&
            (cp == 0x3002 || cp == 0xff0c || cp == 0xff1f || cp == 0xff01 || cp == ' ')) {
            phrase = at;
            phrase_width = width;
        }
    }
    if (width <= box.w || !end) return kl_ellipsized_label(p, box, text, 0, 0);
    if (phrase && width - phrase_width <= box.w) end = phrase;
    box.h /= 2;
    char next = text[end];
    text[end] = '\0';
    if (label(p, box, text, 0, 0)) return -1;
    text[end] = next;
    box.y += box.h;
    return kl_ellipsized_label(p, box, text + end, 0, 0);
}

static int draw_sync_choice(painter *p, kl_core_ui_box row, const sync_choice *choice) {
    int inset = kl_core_ui_unit(p->w, 20), gap = kl_core_ui_unit(p->w, 12);
    kl_core_ui_box badge = {row.x + inset, row.y + gap, kl_core_ui_unit(p->w, 88), kl_core_ui_unit(p->w, 44)};
    kl_core_ui_box title = {badge.x + badge.w + gap, badge.y, row.w - 2 * inset - badge.w - gap, badge.h};
    kl_core_ui_box quote = {badge.x, badge.y + badge.h + gap / 2, row.w - 2 * inset, row.h - badge.h - gap * 3 / 2};
    if (choice->missing) outline(p, row, gap, 175);
    else rounded(p, row, gap, 242);
    if (choice->local) rounded(p, badge, gap / 2, 22);
    else outline(p, badge, gap / 2, 16);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 26)) ||
        label(p, badge, choice->local ? "本机" : "云端", 1, choice->local ? 255 : 0)) return -1;
    if (choice->place[0]) {
        int w = kl_core_ui_unit(p->w, 136);
        kl_core_ui_box order = {title.x + title.w - w, title.y, w, title.h};
        title.w -= w + gap;
        if (label(p, order, choice->place, 1, 0)) return -1;
    }
    const char *heading = choice->missing ? "当前目录中找不到该章" :
        choice->chapter[0] ? choice->chapter : "阅读位置";
    return kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 31)) ||
           kl_ellipsized_label(p, title, heading, 0, 0) ||
           kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 27)) ||
           draw_sync_excerpt(p, quote, choice);
}

static int draw_sync_panel(painter *p, geometry g, const library *ui) {
    sync_panel panel = arrange_sync(g, ui);
    int radius = kl_core_ui_unit(g.width, 14);
    const char *title = ui->sync_book ? "选择阅读位置" : "云端同步";
    outline(p, panel.box, 2 * radius, 84);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 37)) ||
        label(p, panel.title, title, 1, 22) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 29))) return -1;
    if (ui->pending == SYNC_FILE || ui->pending == SYNC_CHECK)
        return label(p, panel.rows[0], ui->sync_message, 1, 64);
    if (ui->pending == SYNC || ui->pending == SYNC_POSITIONS || ui->pending == SYNC_PICK)
        return label(p, panel.rows[0], ui->pending == SYNC_PICK ? "正在保存" :
                     ui->pending == SYNC ? "正在同步" : "正在读取", 1, 64);
    if (!ui->sync_book) {
        kl_core_ui_box message = panel.rows[0];
        message.h = panel.close.y - message.y;
        if (wrapped(p, message, ui->sync_message, 5, 50)) return -1;
    } else {
        size_t offset = ui->sync_page * SYNC_PER_PAGE;
        for (size_t i = 0; i < SYNC_PER_PAGE && offset + i < ui->sync_count; i++) {
            if (draw_sync_choice(p, panel.rows[i], &ui->sync_choices[offset + i])) return -1;
        }
        if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 29))) return -1;
        if ((ui->sync_page && label(p, panel.prev, "‹ 上一页", 1, 32)) ||
            (offset + SYNC_PER_PAGE < ui->sync_count && label(p, panel.next, "下一页 ›", 1, 32))) return -1;
    }
    rounded(p, panel.close, radius, 232);
    return label(p, panel.close, "关闭", 1, 30);
}

typedef struct { kl_core_ui_box box, choices[4], close; } column_panel;

static column_panel arrange_column_panel(geometry g) {
    int width = kl_core_ui_unit(g.width, 670), height = kl_core_ui_unit(g.width, 310);
    int x = (g.width - width) / 2, y = (g.height - height) / 2;
    int inset = kl_core_ui_unit(g.width, 32), gap = kl_core_ui_unit(g.width, 16);
    int cell_width = (width - 2 * inset - 3 * gap) / 4;
    int cell_y = y + kl_core_ui_unit(g.width, 94), cell_height = kl_core_ui_unit(g.width, 111);
    column_panel panel = {
        .box = {x, y, width, height},
        .close = {x + inset, y + height - kl_core_ui_unit(g.width, 88), width - 2 * inset, kl_core_ui_unit(g.width, 60)},
    };
    for (int i = 0; i < 4; i++)
        panel.choices[i] = (kl_core_ui_box){x + inset + i * (cell_width + gap), cell_y, cell_width, cell_height};
    return panel;
}

static int draw_column_panel(painter *p, geometry g, int columns, int list_view) {
    column_panel panel = arrange_column_panel(g);
    kl_core_ui_box box = panel.box;
    int radius = kl_core_ui_unit(g.width, 23), row = kl_core_ui_unit(g.width, 75);
    outline(p, box, radius, 90);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 36)) ||
        label(p, (kl_core_ui_box){box.x, box.y + kl_core_ui_unit(g.width, 6), box.w, row}, "书架布局", 1, 22) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 29))) return -1;
    for (int i = 0; i < 4; i++) {
        kl_core_ui_box choice = panel.choices[i];
        int count = KL_SHELF_MIN_COLUMNS + i, selected = i == 3 ? list_view : !list_view && columns == count;
        uint8_t ink = selected ? 255 : 42;
        rounded(p, choice, kl_core_ui_unit(g.width, 13), selected ? 32 : 238);
        int bar_w = kl_core_ui_unit(g.width, 12), gap = kl_core_ui_unit(g.width, 6);
        int left = choice.x + (choice.w - bar_w * count - gap * (count - 1)) / 2;
        char caption[16];
        if (i == 3) {
            int size = kl_core_ui_unit(g.width, 32);
            draw_library_icon(p, (kl_core_ui_box){choice.x + (choice.w - size) / 2, choice.y + kl_core_ui_unit(g.width, 13), size, size},
                              ICON_SOURCES, ink);
            strcpy(caption, "列表");
        } else {
            for (int j = 0; j < count; j++)
                rounded(p, (kl_core_ui_box){left + j * (bar_w + gap), choice.y + kl_core_ui_unit(g.width, 17),
                                       bar_w, kl_core_ui_unit(g.width, 27)}, bar_w / 4, ink);
            snprintf(caption, sizeof(caption), "%d 列", count);
        }
        int offset = kl_core_ui_unit(g.width, 48);
        if (label(p, (kl_core_ui_box){choice.x, choice.y + offset, choice.w, choice.h - offset},
                  caption, 1, ink)) return -1;
    }
    rounded(p, panel.close, kl_core_ui_unit(g.width, 13), 240);
    return label(p, panel.close, "返回书架", 1, 30);
}

typedef struct { kl_core_ui_box box, usb, wifi, cloud, close; } import_geometry;

static import_geometry arrange_import(geometry g, int transfer) {
    int width = kl_core_ui_unit(g.width, 720), height = kl_core_ui_unit(g.width, transfer ? 336 : 440);
    int x = (g.width - width) / 2, y = (g.height - height) / 2;
    int inset = kl_core_ui_unit(g.width, 34), gap = kl_core_ui_unit(g.width, 14);
    int button_w = width - 2 * inset;
    int button_y = y + kl_core_ui_unit(g.width, 111), button_h = kl_core_ui_unit(g.width, 66);
    int step = button_h + gap;
    return (import_geometry){
        .box = {x, y, width, height},
        .usb = {x + inset, button_y, button_w, button_h},
        .wifi = {x + inset, button_y + step, button_w, button_h},
        .cloud = {x + inset, button_y + 2 * step, button_w, button_h},
        .close = {x + inset, transfer ? y + height - kl_core_ui_unit(g.width, 92) : button_y + 3 * step,
                  button_w, button_h}
    };
}

static int draw_import_panel(painter *p, geometry g, const library *ui) {
    int transfer = ui->importing == IMPORT_WIFI;
    import_geometry panel = arrange_import(g, transfer);
    kl_core_ui_box box = panel.box;
    int row = kl_core_ui_unit(g.width, 55), radius = kl_core_ui_unit(g.width, 16);
    outline(p, box, kl_core_ui_unit(g.width, 24), 90);
    rounded(p, panel.close, radius, 237);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 37)) ||
        label(p, (kl_core_ui_box){box.x, box.y + kl_core_ui_unit(g.width, 22), box.w, row},
              transfer ? "Wi-Fi 传书" : "导入书籍", 1, 20)) return -1;
    if (!transfer) {
        rounded(p, panel.usb, radius, 237);
        rounded(p, panel.wifi, radius, 237);
        rounded(p, panel.cloud, radius, 237);
        const char *tip = ui->upload_notice ? ui->upload_notice : "本地文件放入 kindle-legado/inbox/books/";
        kl_core_ui_box hint = {box.x, box.y + kl_core_ui_unit(g.width, 73), box.w, kl_core_ui_unit(g.width, 33)};
        return kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 28)) || label(p, hint, tip, 1, 76) ||
               kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 32)) ||
               label(p, panel.usb, "本地文件", 1, 30) || label(p, panel.wifi, "Wi-Fi 传书", 1, 30) ||
               label(p, panel.cloud, "云端文件", 1, 30) || label(p, panel.close, "返回书架", 1, 30);
    }
    char code[48] = "";
    int y = box.y + kl_core_ui_unit(g.width, 118);
    if (ui->upload_code[0]) snprintf(code, sizeof(code), "访问码  %s", ui->upload_code);
    const char *tip = ui->closing_upload ? ui->upload_notice : "用同一 Wi-Fi 下的设备打开此地址";
    return kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 35)) ||
           label(p, (kl_core_ui_box){box.x, y, box.w, row}, ui->upload_url[0] ? ui->upload_url : "正在开启…", 1, 25) ||
           kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 28)) ||
           label(p, (kl_core_ui_box){box.x, y + row, box.w, row}, code, 1, 75) ||
           label(p, (kl_core_ui_box){box.x, box.y + kl_core_ui_unit(g.width, 72), box.w, row}, tip, 1, 76) ||
           label(p, panel.close, ui->closing_upload ? "正在结束…" : "结束传书", 1, 27);
}

typedef struct { kl_core_ui_box box, cancel, change, clear, remove, export; } book_action_panel;

static book_action_panel arrange_book_actions(geometry g, const library *ui) {
    const item *book = ui->managed_book;
    int confirm_cache = ui->confirm_cache, cloud = book->remote_file;
    int local = !strcmp(book->source, KL_LOCAL_SOURCE);
    int margin = kl_core_ui_unit(g.width, 72), padding = kl_core_ui_unit(g.width, 34);
    int height = kl_core_ui_unit(g.width, 372), y = (g.height - height) / 2;
    int width = g.width - 2 * margin;
    int gap = kl_core_ui_unit(g.width, 13), count = (confirm_cache || cloud) ? 2 : local ? 3 : 4;
    int button = (width - 2 * padding - (count - 1) * gap) / count;
    int first = margin + padding;
    int bar = kl_core_ui_unit(g.width, 65), bottom = y + height - padding - bar;
    int right = margin + width - padding - button;
    int export_width = !confirm_cache && !cloud && (!local || ui->manual_original_upload) ?
                       kl_core_ui_unit(g.width, local ? 226 : 205) : 0;
    return (book_action_panel){
        .box = {margin, y, width, height},
        .cancel = {first, bottom, button, bar},
        .change = {first + button + gap, bottom, confirm_cache || local ? 0 : button, bar},
        .clear = {confirm_cache ? right : first + (local ? 1 : 2) * (button + gap), bottom, cloud && !confirm_cache ? 0 : button, bar},
        .remove = {right, bottom, confirm_cache ? 0 : button, bar},
        .export = {margin + width - padding - export_width,
                   y + padding, export_width, bar},
    };
}

static int draw_cache_export(painter *p, geometry g, const library *ui, book_action_panel panel) {
    int pad = kl_core_ui_unit(g.width, 34), radius = kl_core_ui_unit(g.width, 12);
    kl_core_ui_box line = {panel.box.x + pad, panel.box.y + pad, panel.box.w - 2 * pad, kl_core_ui_unit(g.width, 60)};
    if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 39)) || label(p, line, "导出离线正文", 0, 22)) return -1;
    line.y += line.h;
    if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 34)) || kl_ellipsized_label(p, line, ui->managed_book->name, 0, 23)) return -1;
    line.y += line.h;
    line.h = kl_core_ui_unit(g.width, 48);
    const char *message = ui->cache_export_message[0] ? ui->cache_export_message : "按目录顺序导出已缓存的章节";
    if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 28)) || kl_ellipsized_label(p, line, message, 0, 55)) return -1;
    line.y += line.h;
    if (ui->cache_export_file[0]) {
        char path[sizeof(ui->cache_export_file) + sizeof("exports/")];
        snprintf(path, sizeof(path), "exports/%s", ui->cache_export_file);
        if (kl_ellipsized_label(p, line, path, 0, 0)) return -1;
    } else if (!ui->cache_export_message[0] && label(p, line, "EPUB 保留已缓存的插图和脚注", 0, 0)) return -1;
    if (label(p, panel.cancel, ui->pending == EXPORT_CACHED_BOOK ? "取消" : "关闭", 1, 30)) return -1;
    if (ui->pending == EXPORT_CACHED_BOOK || ui->cache_export_file[0]) return 0;
    rounded(p, panel.clear, radius, 241);
    rounded(p, panel.remove, radius, 29);
    return label(p, panel.clear, "TXT", 1, 30) || label(p, panel.remove, "EPUB", 1, 255);
}

static int draw_book_actions(painter *p, geometry g, const library *ui) {
    const item *book = ui->managed_book;
    int local = !strcmp(book->source, KL_LOCAL_SOURCE);
    book_action_panel panel = arrange_book_actions(g, ui);
    kl_core_ui_box box = panel.box;
    int padding = kl_core_ui_unit(p->w, 34), radius = kl_core_ui_unit(p->w, 22);
    kl_core_ui_box text = {box.x + padding, box.y + padding, box.w - 2 * padding, kl_core_ui_unit(p->w, 60)};
    rounded(p, box, radius, 255);
    outline(p, box, radius, 116);
    rounded(p, panel.cancel, kl_core_ui_unit(p->w, 12), 241);
    if (ui->exporting_cache) return draw_cache_export(p, g, ui, panel);
    int loading = ui->pending == MANAGED_SOURCE;
    if (ui->confirm_cache) rounded(p, panel.clear, kl_core_ui_unit(p->w, 12), 29);
    else {
        if (!local && !loading) rounded(p, panel.change, kl_core_ui_unit(p->w, 12), 241);
        if (!loading) rounded(p, panel.clear, kl_core_ui_unit(p->w, 12), 241);
        rounded(p, panel.remove, kl_core_ui_unit(p->w, 12), loading ? 219 : 29);
    }
    if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 39)) ||
        label(p, text, ui->confirm_remove ? "移出书架？" : !ui->confirm_cache ? "图书管理" : local ? "删除本地文件？" : "清理离线正文？", 0, 22)) return -1;
    if (panel.export.w) {
        rounded(p, panel.export, kl_core_ui_unit(p->w, 12), 241);
        if (label(p, panel.export, local ? "手动上传原书" : "导出缓存", 1, 30)) return -1;
    }
    text.y += text.h;
    if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 34)) ||
        kl_ellipsized_label(p, text, book->name, 0, 20)) return -1;
    text.y += text.h;
    text.h = kl_core_ui_unit(p->w, 40);
    const char *host = strstr(book->url, "://");
    char source[192] = "";
    if (host) {
        host += 3;
        const char *end = host + strcspn(host, "/?#");
        const char *user = memchr(host, '@', (size_t)(end - host));
        if (user) host = user + 1;
        if ((size_t)(end - host) < sizeof(source)) memcpy(source, host, (size_t)(end - host));
    }
    const char *identity = book->remote_file ? "云端书籍" : local ? "本地书籍" :
                           ui->managed_source[0] ? ui->managed_source : *source ? source : book->author;
    if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 29)) || kl_ellipsized_label(p, text, identity, 0, 91)) return -1;
    text.y += text.h;
    const char *notice = ui->confirm_remove || !ui->confirm_cache ? "同步后各设备移出，保留原书和进度" :
        local ? "仅删除本机副本，保留进度和笔记" : "清理本书正文缓存，保留进度";
    if (label(p, text, notice, 0, 68)) return -1;
    if (ui->confirm_cache && !ui->confirm_remove && local) {
        text.y += text.h;
        if (label(p, text, "已上传的云端副本会保留", 0, 68)) return -1;
    }
    return label(p, panel.cancel, "取消", 1, 30) ||
           (panel.change.w && label(p, panel.change, "换源", 1, 0)) ||
           (panel.clear.w && label(p, panel.clear, ui->confirm_remove ? "确认移出" : local ? (ui->confirm_cache ? "确认删除" : "删除本地文件") :
                 (ui->confirm_cache ? "清理正文" : "清理缓存"), 1, ui->confirm_cache ? 255 : 0)) ||
           (!ui->confirm_cache && label(p, panel.remove, "移出书架", 1, loading ? 0 : 255));
}

static void book_subtitle(char *note, size_t size, const char *source, const char *author) {
    snprintf(note, size, "%s%s%s", source, *source && *author ? " · " : "", author);
}

static int draw_source_rules(painter *p, kl_core_ui_box area, unsigned rules) {
    if (!(rules & SOURCE_RULES_KNOWN)) return label(p, area, "规则配置未知", 0, 95);
    enum { COUNT = sizeof(source_rule_fields) / sizeof(source_rule_fields[0]) };
    for (int i = 0; i < COUNT; i++) {
        int left = area.x + i * area.w / COUNT;
        int right = area.x + (i + 1) * area.w / COUNT;
        const char *state = i == 0 && (rules & SOURCE_SEARCH_WEBVIEW) ? "需网页" :
                            rules & (1u << i) ? "有规则" : "未声明";
        char text[32];
        snprintf(text, sizeof(text), "%s %s", source_rule_fields[i].label, state);
        if (label(p, (kl_core_ui_box){left, area.y, right - left, area.h}, text, 0, 95)) return -1;
    }
    return 0;
}

static kl_core_ui_box book_review_button(geometry g) {
    int margin = kl_core_ui_unit(g.width, 44), width = kl_core_ui_unit(g.width, 190);
    return (kl_core_ui_box){g.width - margin - width, g.height - g.header - g.row, width, g.row / 2};
}

static int draw_library_tabs(painter *p, geometry g, screen view, int settings) {
    static const struct { library_icon icon; const char *text; } tabs[] = {
        [NAV_SHELF] = {ICON_SHELF, "书架"},
        [NAV_SEARCH] = {ICON_SEARCH, "搜书"},
        [NAV_SETTINGS] = {ICON_SETTINGS, "设置"},
    };
    int active = settings ? NAV_SETTINGS : in_search_section(view) ? NAV_SEARCH : NAV_SHELF;
    int inset = kl_core_ui_unit(g.width, 17), top = kl_core_ui_unit(g.width, 12);
    int icon = kl_core_ui_unit(g.width, 33);
    fill(p, (kl_core_ui_box){0, g.header - 1, g.width, 1}, 205);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 34))) return -1;
    for (int i = 0; i < NAV_COUNT; i++) {
        int left = i * g.width / NAV_COUNT, right = (i + 1) * g.width / NAV_COUNT;
        kl_core_ui_box tab = {left + inset, top, right - left - 2 * inset, g.header - 2 * top};
        if (i == active) rounded(p, tab, kl_core_ui_unit(g.width, 14), 225);
        if (icon_label(p, tab, tabs[i].icon, icon, tabs[i].text, 0)) return -1;
    }
    return 0;
}

typedef struct { kl_core_ui_box query, scope, reset, manage, test, link; } search_geometry;

static search_geometry arrange_search(geometry g, int scoped) {
    int margin = kl_core_ui_unit(g.width, 48), gap = kl_core_ui_unit(g.width, 14);
    int height = kl_core_ui_unit(g.width, 64);
    if (height > g.row) height = g.row;
    int manage_width = kl_core_ui_unit(g.width, 218);
    int link_width = kl_core_ui_unit(g.width, 166);
    int reset_width = scoped ? kl_core_ui_unit(g.width, 132) : 0;
    int test_width = scoped ? kl_core_ui_unit(g.width, 152) : 0;
    int right = g.width - margin, manage_x = right - manage_width;
    int link_x = manage_x - gap - link_width;
    int reset_x = link_x - gap - reset_width, y = g.top + height + gap;
    int test_x = reset_x - gap - test_width;
    return (search_geometry){
        .query = {margin, g.top, right - margin, height},
        .scope = {margin, y, (scoped ? test_x : link_x) - margin - gap, height},
        .reset = {reset_x, y, reset_width, height},
        .manage = {manage_x, y, manage_width, height},
        .test = {test_x, y, test_width, height},
        .link = {link_x, y, link_width, height},
    };
}

static int draw_source_test(painter *p, geometry g, search_geometry search, const library *ui) {
    int x = search.query.x, width = search.query.w;
    int gap = kl_core_ui_unit(g.width, 22), top = search.scope.y + search.scope.h + gap;
    int row = kl_core_ui_unit(g.width, 60), inset = kl_core_ui_unit(g.width, 22);
    int stages = sizeof(source_rule_fields) / sizeof(*source_rule_fields);
    int lines = stages + !!ui->source_test.book[0] + !!ui->source_test.chapter[0];
    if (top + lines * row + gap > g.height) row = (g.height - top - gap) / lines;
    if (row < 1) return 0;
    rounded(p, (kl_core_ui_box){x, top, width, lines * row}, kl_core_ui_unit(g.width, 12), 242);
    x += inset;
    width -= 2 * inset;
    if (ui->source_test.book[0]) {
        char sample[320];
        if (ui->source_test.chapters > 0)
            snprintf(sample, sizeof(sample), "%s · %ld 章", ui->source_test.book, ui->source_test.chapters);
        else snprintf(sample, sizeof(sample), "%s", ui->source_test.book);
        if (kl_ellipsized_label(p, (kl_core_ui_box){x, top, width, row}, sample, 0, 24)) return -1;
        top += row;
    }
    if (ui->source_test.chapter[0]) {
        if (kl_ellipsized_label(p, (kl_core_ui_box){x, top, width, row}, ui->source_test.chapter, 0, 65)) return -1;
        top += row;
    }
    int label_width = kl_core_ui_unit(g.width, 120);
    for (int i = 0; i < stages; i++, top += row) {
        const char *state = i < ui->source_test.passed ? "通过" :
                            i == ui->source_test.passed ? ui->source_test.failure : "未执行";
        fill(p, (kl_core_ui_box){x, top, width, 1}, 217);
        if (label(p, (kl_core_ui_box){x, top, label_width, row}, source_rule_fields[i].label, 0, 30) ||
            kl_ellipsized_label(p, (kl_core_ui_box){x + label_width, top, width - label_width, row},
                                state, 0, i == ui->source_test.passed ? 20 : 74)) return -1;
    }
    return 0;
}

typedef struct { kl_core_ui_box primary, manage, all, group; } source_toolbar;

static source_toolbar arrange_source_toolbar(geometry g) {
    int width = kl_core_ui_unit(g.width, 192), margin = kl_core_ui_unit(g.width, 48), gap = kl_core_ui_unit(g.width, 12);
    int height = kl_core_ui_unit(g.width, 62);
    if (height > g.row) height = g.row;
    int right = g.width - margin, y = g.top + (g.row - height) / 2;
    return (source_toolbar){
        .primary = {right - width, y, width, height},
        .manage = {right - 2 * width - gap, y, width, height},
        .all = {right - 3 * width - 2 * gap, y, width, height},
        .group = {right - 3 * width - 3 * gap - width * 2 / 3, y, width * 2 / 3, height},
    };
}

static int draw_source_toolbar(painter *p, geometry g, const library *ui, int margin) {
    source_toolbar bar = arrange_source_toolbar(g);
    int selecting = ui->source_mode != SOURCE_BROWSE;
    int active = ui->pending == IDLE;
    int radius = kl_core_ui_unit(g.width, 12);
    int enabled = active && (!selecting || ui->source_selected);
    rounded(p, bar.primary, radius, enabled ? 34 : 239);
    if (active && ui->rows.count) rounded(p, bar.manage, radius, 239);
    else outline(p, bar.manage, radius, 216);
    char title[64] = "书源管理";
    if (selecting) {
        snprintf(title, sizeof(title), "已选 %zu", ui->source_selected);
        if (enabled) rounded(p, bar.group, radius, 239);
        else outline(p, bar.group, radius, 216);
        if (label(p, bar.group, "分组", 1, 0)) return -1;
        if (active) rounded(p, bar.all, radius, 239);
        else outline(p, bar.all, radius, 216);
        if (label(p, bar.all, ui->source_selected == ui->rows.count ? "取消全选" : "全选", 1, 0))
            return -1;
    }
    else {
        rounded(p, bar.all, radius, *ui->tools.filter ? 40 : 239);
        if (label(p, bar.all, *ui->tools.filter ? "清除筛选" : "分组筛选", 1, *ui->tools.filter ? 255 : 26)) return -1;
    }
    int edge = selecting ? bar.group.x : bar.all.x;
    return label(p, (kl_core_ui_box){margin, g.top, edge - 2 * margin, g.row}, title, 0, 24) ||
           label(p, bar.manage, selecting ? "检测" : "批量管理", 1, 0) ||
           label(p, bar.primary, selecting ? "删除" : "导入 / 订阅", 1, enabled ? 255 : 0);
}

static int draw_source_delete(painter *p, geometry g, const library *ui) {
    sync_panel panel = arrange_sync(g, ui);
    int radius = kl_core_ui_unit(g.width, 15);
    outline(p, panel.box, 2 * radius, 119);
    rounded(p, panel.prev, radius, 238);
    rounded(p, panel.next, radius, 30);
    char title[64];
    snprintf(title, sizeof(title), "删除 %zu 个书源？", ui->source_selected);
    kl_core_ui_box detail = panel.rows[0];
    detail.h /= 2;
    if (label(p, panel.title, title, 1, 22) || label(p, detail, "同步后各设备删除，保留书籍和进度", 1, 52)) return -1;
    detail.y += detail.h;
    return label(p, detail, "关联书籍可能需要换源", 1, 68) ||
           label(p, panel.prev, "取消", 1, 32) || label(p, panel.next, "确认删除", 1, 255);
}

enum {
    DAV_CONTENT_ROW = KL_DAV_SYNC_LIBRARY, DAV_STATUS_ROW, DAV_ACTION_ROW, APP_ROWS,
};
typedef struct { kl_core_ui_box title, back, rows[APP_ROWS]; } app_geometry;
enum { WALLPAPER_ROWS = 5 };
static const kl_wallpaper_mode wallpaper_modes[] = {KL_WALLPAPER_CUSTOM, KL_WALLPAPER_SYSTEM, KL_WALLPAPER_COVER};
static const char *const dav_fields[KL_DAV_FIELD_COUNT] = {
    "服务器地址", "账号", "密码", "自动同步", "允许 HTTP",
    "书架、原书与进度", "分组与书源", "书签、划线与笔记",
};
static app_geometry arrange_app(geometry g) {
    int margin = kl_core_ui_unit(g.width, 48), width = g.width - 2 * margin;
    int top = g.header + kl_core_ui_unit(g.width, 34), row = kl_core_ui_unit(g.width, 92);
    int back_width = kl_core_ui_unit(g.width, 132), rows = top + row + kl_core_ui_unit(g.width, 24);
    app_geometry panel = {
        .title = {margin, top, width - back_width, row - kl_core_ui_unit(g.width, 18)},
        .back = {g.width - margin - back_width, top, back_width, kl_core_ui_unit(g.width, 60)},
    };
    for (size_t i = 0; i < sizeof(panel.rows) / sizeof(panel.rows[0]); i++)
        panel.rows[i] = (kl_core_ui_box){margin, rows + (int)i * row, width, row - kl_core_ui_unit(g.width, 9)};
    return panel;
}

enum { SETTINGS_ROWS = 7 };
_Static_assert(SETTINGS_ROWS < APP_ROWS, "settings home exceeds panel");
static void arrange_settings_home(geometry g, app_geometry *panel) {
    int gap = kl_core_ui_unit(g.width, 17), top = panel->rows[0].y + kl_core_ui_unit(g.width, 10);
    int bottom = kl_core_ui_unit(g.width, 24);
    int row_height = (g.height - top - bottom - SETTINGS_ROWS * gap) / (SETTINGS_ROWS + 1);
    int preferred = kl_core_ui_unit(g.width, 122);
    if (row_height > preferred) row_height = preferred;
    kl_core_ui_box row = panel->rows[0];
    for (int i = 0; i <= SETTINGS_ROWS; i++)
        panel->rows[i] = (kl_core_ui_box){row.x, top + i * (row_height + gap), row.w, row_height};
}

static int settings_home_row(painter *p, kl_core_ui_box row, library_icon icon, const char *title, int subpage) {
    int inset = kl_core_ui_unit(p->w, 24), radius = kl_core_ui_unit(p->w, 17);
    int plate = row.h * 3 / 5;
    int limit = kl_core_ui_unit(p->w, 72);
    if (plate > limit) plate = limit;
    kl_core_ui_box icon_box = {row.x + inset, row.y + (row.h - plate) / 2, plate, plate};
    rounded(p, row, radius, 246);
    rounded(p, icon_box, kl_core_ui_unit(p->w, 13), 228);
    int size = plate * 3 / 5;
    draw_library_icon(p, (kl_core_ui_box){icon_box.x + (plate - size) / 2, icon_box.y + (plate - size) / 2, size, size}, icon, 0);
    int left = icon_box.x + icon_box.w + kl_core_ui_unit(p->w, 27);
    int right = row.x + row.w - inset, arrow = kl_core_ui_unit(p->w, 32);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 34))) return -1;
    return label(p, (kl_core_ui_box){left, row.y, right - left - arrow, row.h}, title, 0, 26) ||
           (subpage && label(p, (kl_core_ui_box){right - arrow, row.y, arrow, row.h}, "›", 1, 83)) ? -1 : 0;
}

static int app_row(painter *p, kl_core_ui_box box, const char *name, const char *value, int dark) {
    int inset = kl_core_ui_unit(p->w, 25);
    rounded(p, box, kl_core_ui_unit(p->w, 14), dark ? 39 : 243);
    box.x += inset;
    box.w -= 2 * inset;
    if (!value) return label(p, box, name, 1, dark ? 255 : 23);
    int first = box.w * 39 / 100;
    kl_core_ui_box key = {box.x, box.y, first, box.h}, caption = {box.x + first, box.y, box.w - first, box.h};
    return label(p, key, name, 0, 26) || kl_ellipsized_label(p, caption, value, 1, 68);
}

static void fit_settings_rows(geometry g, app_geometry *panel, int count) {
    int desired = kl_core_ui_unit(g.width, 72);
    int step = settings_limit((g.height - panel->rows[0].y - kl_core_ui_unit(g.width, 22)) / count, 1, desired);
    int gap = kl_core_ui_unit(g.width, 8);
    for (int i = 0; i < count; i++) {
        panel->rows[i].y = panel->rows[0].y + i * step;
        panel->rows[i].h = step > gap ? step - gap : step;
    }
}

static void fit_dav_settings(geometry g, app_geometry *panel) {
    int count = APP_ROWS;
    kl_core_ui_box last = panel->rows[count - 1];
    if (last.y + last.h > g.height - kl_core_ui_unit(g.width, 12)) fit_settings_rows(g, panel, count);
}

static int dav_settings_fields(app_page page, int *end) {
    if (page == APP_DAV_CONTENT) {
        *end = KL_DAV_FIELD_COUNT;
        return KL_DAV_SYNC_LIBRARY;
    }
    *end = KL_DAV_SYNC_LIBRARY;
    return KL_DAV_URL;
}

static kl_core_ui_box dav_action(const app_geometry *panel, int width, int check) {
    kl_core_ui_box box = panel->rows[DAV_ACTION_ROW];
    int gap = kl_core_ui_unit(width, 14);
    box.w = (box.w - gap) / 2;
    if (!check) box.x += box.w + gap;
    return box;
}

static kl_core_ui_box dav_edit_button(const app_geometry *panel, int width, int index) {
    kl_core_ui_box row = panel->rows[0];
    int button = kl_core_ui_unit(width, 132);
    int gap = kl_core_ui_unit(width, 12);
    return (kl_core_ui_box){row.x + row.w - (3 - index) * button - (2 - index) * gap, row.y,
                       button, kl_core_ui_unit(width, 58)};
}

static unsigned dav_keyboard_options(const library *ui) {
    return KL_CORE_TEXT_KEYBOARD_DAV | (ui->dav_upper ? KL_CORE_TEXT_KEYBOARD_UPPER : 0);
}

enum { DAV_PREVIEW_BYTES = KL_DAV_VALUE_MAX_BYTES + KL_CORE_TEXT_INPUT_COMPOSITION_BYTES };
_Static_assert(KL_DAV_VALUE_MAX_BYTES <= KL_CORE_TEXT_INPUT_STORAGE_BYTES, "WebDAV input exceeds editor storage");
typedef struct {
    kl_core_ui_box box;
    char text[DAV_PREVIEW_BYTES];
    uint16_t start[DAV_PREVIEW_BYTES];
    size_t rows, caret_row, first, visible;
    int line_height, caret_x;
} dav_preview;

static int arrange_dav_preview(const library *ui, const app_geometry *panel, kl_core_font *font,
                               int width, int height, dav_preview *preview) {
    kl_core_text_keyboard_layout keyboard;
    if (kl_core_text_keyboard_geometry_with_options(&ui->dav_entry, width, height, dav_keyboard_options(ui), &keyboard) ||
        kl_core_font_size(font, kl_core_ui_text_size(width, 32))) return -1;
    kl_core_ui_box clear = dav_edit_button(panel, width, 2);
    int pad = kl_core_ui_unit(width, 22);
    int top = clear.y + clear.h + 2 * pad;
    int bottom = keyboard.panel.y - 2 * pad;
    preview->box = (kl_core_ui_box){panel->rows[0].x + pad, top, panel->rows[0].w - 2 * pad, bottom - top};
    preview->line_height = kl_core_font_height(font) + kl_core_ui_unit(width, 8);
    int visible = preview->box.h / preview->line_height;
    if (visible < 1 || preview->box.w < 1) return -1;
    preview->visible = (size_t)visible;
    const char *prefix = kl_core_text_input_query(&ui->dav_entry);
    size_t caret = strlen(prefix) + strlen(ui->dav_entry.composition);
    int length = snprintf(preview->text, sizeof(preview->text), "%s%s%s",
                          prefix, ui->dav_entry.composition, ui->dav_tail);
    if (length < 0 || (size_t)length >= sizeof(preview->text)) return -1;
    preview->rows = 1;
    preview->start[0] = 0;
    int x = 0;
    for (size_t at = 0; at < (size_t)length;) {
        size_t begin = at;
        uint32_t cp;
        if (kl_core_utf8_next(preview->text, (size_t)length, &at, &cp)) return -1;
        int step = kl_core_font_advance(font, cp);
        if (step < 0) return -1;
        if (x && x + step > preview->box.w) {
            preview->start[preview->rows++] = begin;
            x = 0;
        }
        if (begin == caret) {
            preview->caret_row = preview->rows - 1;
            preview->caret_x = x;
        }
        x += step;
    }
    if (caret == (size_t)length) {
        preview->caret_row = preview->rows - 1;
        preview->caret_x = x;
    }
    preview->start[preview->rows] = (size_t)length;
    int needed = (int)(preview->rows < 4 ? 4 : preview->rows) * preview->line_height;
    if (needed < preview->box.h) preview->box.h = needed;
    preview->first = preview->caret_row >= preview->visible ? preview->caret_row - preview->visible + 1 : 0;
    return 0;
}

static int draw_dav_editor(painter *p, const app_geometry *panel, const library *ui) {
    if (app_row(p, dav_edit_button(panel, p->w, 0), "←", NULL, 0) ||
        app_row(p, dav_edit_button(panel, p->w, 1), "→", NULL, 0) ||
        app_row(p, dav_edit_button(panel, p->w, 2), "清空", NULL, 0)) return -1;
    dav_preview preview;
    if (arrange_dav_preview(ui, panel, p->font, p->w, p->h, &preview)) return -1;
    int pad = kl_core_ui_unit(p->w, 22);
    kl_core_ui_box box = preview.box;
    outline(p, (kl_core_ui_box){box.x - pad, box.y - pad, box.w + 2 * pad, box.h + 2 * pad},
            kl_core_ui_unit(p->w, 12), 145);
    if (!preview.text[0] && label(p, (kl_core_ui_box){box.x + pad, box.y, box.w - pad, preview.line_height},
                                  "请输入内容", 0, 125)) return -1;
    for (size_t row = preview.first; row < preview.rows && row < preview.first + preview.visible; row++) {
        size_t end = preview.start[row + 1];
        char saved = preview.text[end];
        preview.text[end] = '\0';
        kl_core_ui_box line = {box.x, box.y + (int)(row - preview.first) * preview.line_height, box.w, preview.line_height};
        if (label(p, line, preview.text + preview.start[row], 0, 24)) return -1;
        preview.text[end] = saved;
        if (row == preview.caret_row) {
            int inset = kl_core_ui_unit(p->w, 5);
            fill(p, (kl_core_ui_box){line.x + preview.caret_x, line.y + inset,
                                kl_core_ui_unit(p->w, 2), line.h - 2 * inset}, 24);
        }
    }
    return kl_core_text_keyboard_render_with_options(&ui->dav_entry, p->font, p->c, p->w, p->h, p->s,
                                                "保存", dav_keyboard_options(ui));
}

static void draw_toggle(painter *p, kl_core_ui_box box, int enabled) {
    int w = kl_core_ui_unit(p->w, 75), h = kl_core_ui_unit(p->w, 38), gap = kl_core_ui_unit(p->w, 5);
    int x = box.x + box.w - w - kl_core_ui_unit(p->w, 25), y = box.y + (box.h - h) / 2;
    rounded(p, (kl_core_ui_box){x, y, w, h}, h / 2, enabled ? 33 : 188);
    int knob = h - 2 * gap;
    rounded(p, (kl_core_ui_box){x + (enabled ? w - knob - gap : gap), y + gap, knob, knob}, knob / 2, 255);
}

static int settings_toggle(painter *p, kl_core_ui_box box, const char *name, int enabled) {
    if (app_row(p, box, name, "", 0)) return -1;
    draw_toggle(p, box, enabled);
    return 0;
}

static int wallpaper_pager(painter *p, kl_core_ui_box box, size_t page, size_t count) {
    if (count <= WALLPAPER_ROWS) return 0;
    size_t pages = (count + WALLPAPER_ROWS - 1) / WALLPAPER_ROWS;
    int third = box.w / 3;
    char current[32];
    snprintf(current, sizeof(current), "%zu / %zu", page + 1, pages);
    return (page && app_row(p, (kl_core_ui_box){box.x, box.y, third, box.h}, "上一页", NULL, 0)) ||
           label(p, (kl_core_ui_box){box.x + third, box.y, third, box.h}, current, 1, 75) ||
           (page + 1 < pages && app_row(p, (kl_core_ui_box){box.x + 2 * third, box.y, third, box.h}, "下一页", NULL, 0));
}

static int draw_wallpaper_settings(painter *p, const app_geometry *panel, const library *ui) {
    const kl_wallpaper_settings *settings = &ui->wallpaper;
    if (ui->settings_page == APP_WALLPAPER_PICK) {
        const kl_wallpaper_list *list = &ui->wallpaper_files;
        if (!list->count) {
            const char *help = "将 PNG、JPG 或 JPEG 图片放入 kindle-legado/inbox/wallpapers，再打开此页。";
            kl_core_ui_box area = panel->rows[0];
            area.h += panel->rows[1].h;
            return wrapped(p, area, help, 3, 67);
        }
        size_t offset = ui->wallpaper_page * WALLPAPER_ROWS;
        for (size_t i = 0; i < WALLPAPER_ROWS && offset + i < list->count; i++) {
            const char *name = list->files[offset + i].name;
            int checked = !strcmp(name, settings->fixed);
            kl_core_ui_box box = panel->rows[i];
            int pad = kl_core_ui_unit(p->w, 25), status = kl_core_ui_unit(p->w, 107);
            rounded(p, box, kl_core_ui_unit(p->w, 14), checked ? 221 : 243);
            if (kl_ellipsized_label(p, (kl_core_ui_box){box.x + pad, box.y, box.w - 3 * pad - status, box.h}, name, 0, 26) ||
                label(p, (kl_core_ui_box){box.x + box.w - status - pad, box.y, status, box.h},
                      checked ? "已选" : "未选", 1, checked ? 32 : 92)) return -1;
        }
        return wallpaper_pager(p, panel->rows[5], ui->wallpaper_page, list->count);
    }
    static const char *const names[] = {"自定义壁纸", "系统壁纸", "当前书籍封面"};
    for (size_t i = 0; i < sizeof(wallpaper_modes) / sizeof(*wallpaper_modes); i++) {
        const char *value = settings->mode == wallpaper_modes[i] ? "已选" : "○";
        if (app_row(p, panel->rows[i], names[i], value, 0)) return -1;
    }
    int custom = settings->mode == KL_WALLPAPER_CUSTOM;
    if (settings->mode != KL_WALLPAPER_COVER &&
        settings_toggle(p, panel->rows[3], "轮选壁纸", settings->rotate)) return -1;
    if (custom && !settings->rotate && app_row(p, panel->rows[4], "自定义图片",
                                               settings->fixed[0] ? settings->fixed : "选择图片  ›", 0)) return -1;
    if (custom && settings->rotate &&
        (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 25)) ||
         wrapped(p, panel->rows[4], "每次休眠轮换 inbox/wallpapers 中的图片。", 2, 69))) return -1;
    kl_core_ui_box note = panel->rows[custom ? 5 : settings->mode == KL_WALLPAPER_SYSTEM ? 4 : 3];
    return kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 25)) ||
           label(p, note, ui->native_sleep ? "电源键 · 设备休眠" : "电源键 · 系统休眠", 0, 69);
}

static void app_duration(char text[64], uint64_t seconds) {
    if (!seconds) strcpy(text, "0 分钟");
    else if (seconds >= 3600) {
        uint64_t minutes = seconds / 60 % 60;
        if (minutes) snprintf(text, 64, "%" PRIu64 " 小时 %" PRIu64 " 分钟", seconds / 3600, minutes);
        else snprintf(text, 64, "%" PRIu64 " 小时", seconds / 3600);
    } else if (seconds >= 60) snprintf(text, 64, "%" PRIu64 " 分钟", seconds / 60);
    else snprintf(text, 64, "%" PRIu64 " 秒", seconds);
}

typedef struct { kl_core_ui_box tabs, summary, calendar, grid, chart; int columns, pitch, month_height; } statistics_geometry;

static statistics_geometry arrange_statistics(geometry g, const app_geometry *panel, const kl_read_time *reading) {
    kl_core_ui_box tabs = panel->rows[0];
    int w = g.width, inset = kl_core_ui_unit(w, 30), section_gap = kl_core_ui_unit(w, 20);
    int columns = reading ? (reading->half_year_count + reading->half_year_weekday + 6) / 7 : 28;
    tabs.h = kl_core_ui_unit(w, 57);
    kl_core_ui_box summary = {tabs.x, tabs.y + tabs.h + kl_core_ui_unit(w, 16), tabs.w, kl_core_ui_unit(w, 248)};
    kl_core_ui_box calendar = {summary.x, summary.y + summary.h + section_gap, summary.w, 0};
    int heading = kl_core_ui_unit(w, 63), footer = kl_core_ui_unit(w, 86), month_height = kl_core_ui_unit(w, 34);
    int axis = kl_core_ui_unit(w, 40);
    int width = calendar.w - 2 * inset - axis, minimum_chart = kl_core_ui_unit(w, 268);
    int rows = 7, pitch = width / columns;
    int height_pitch = (g.height - calendar.y - inset - section_gap - minimum_chart - heading - footer -
                        month_height) / rows;
    if (pitch > height_pitch) pitch = height_pitch;
    if (pitch < 1) pitch = 1;
    kl_core_ui_box grid = {calendar.x + inset + axis, calendar.y + heading + month_height, width, rows * pitch};
    calendar.h = heading + month_height + grid.h + footer;
    int chart_y = calendar.y + calendar.h + section_gap;
    kl_core_ui_box chart = {calendar.x, chart_y, calendar.w, g.height - inset - chart_y};
    return (statistics_geometry){tabs, summary, calendar, grid, chart, columns, pitch, month_height};
}

static const char *const bar_labels[BARS_COUNT] = {"周", "月", "年", "累计"};
enum { BAR_FILTER_WIDTH = 82 };

static kl_core_ui_box statistics_filter(kl_core_ui_box box, int width, int unit, int count, int index) {
    int inset = kl_core_ui_unit(width, 30), gap = kl_core_ui_unit(width, 7), button = kl_core_ui_unit(width, unit);
    return (kl_core_ui_box){box.x + box.w - inset - (count - index) * button - (count - index - 1) * gap,
                       box.y + kl_core_ui_unit(width, 11), button, kl_core_ui_unit(width, 43)};
}

static int draw_statistics_filters(painter *p, kl_core_ui_box box, const char *const *labels, int unit, int count, int active) {
    for (int i = 0; i < count; ++i) {
        kl_core_ui_box button = statistics_filter(box, p->w, unit, count, i);
        rounded(p, button, kl_core_ui_unit(p->w, 10), i == active ? 37 : 225);
        if (label(p, button, labels[i], 1, i == active ? 255 : 44)) return -1;
    }
    return 0;
}

static int statistic_value(painter *p, kl_core_ui_box box, const char *title, uint64_t seconds, unsigned size) {
    char duration[64];
    app_duration(duration, seconds);
    int heading = kl_core_ui_unit(p->w, 43);
    return kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 28)) ||
           label(p, (kl_core_ui_box){box.x, box.y, box.w, heading}, title, 0, 72) ||
           kl_core_font_size(p->font, kl_core_ui_text_size(p->w, size)) ||
           kl_ellipsized_label(p, (kl_core_ui_box){box.x, box.y + heading, box.w, box.h - heading}, duration, 0, 20);
}

static kl_core_ui_box ranking_period(kl_core_ui_box area, int width, int all_time) {
    int w = kl_core_ui_unit(width, 174), gap = kl_core_ui_unit(width, 10);
    return (kl_core_ui_box){area.x + area.w - w - (all_time ? 0 : w + gap), area.y, w, kl_core_ui_unit(width, 49)};
}

static int draw_read_ranking(painter *p, kl_core_ui_box area, const library *ui) {
    kl_read_rank ranks[KL_READ_RANKS];
    size_t count;
    int w = p->w, inset = kl_core_ui_unit(w, 24), heading = kl_core_ui_unit(w, 64);
    int all_time = ui->statistics_all_time;
    if (app_row(p, ranking_period(area, w, 0), "近期", NULL, !all_time) ||
        app_row(p, ranking_period(area, w, 1), "全部", NULL, all_time) ||
        label(p, (kl_core_ui_box){area.x + inset, area.y, area.w / 2, heading}, "按阅读时长排列", 0, 74)) return -1;
    kl_core_ui_box notice = {area.x + inset, area.y + heading, area.w - inset, heading};
    if (ui->pending == READ_STATISTICS) return label(p, notice, "正在读取阅读排行", 0, 62);
    if (ui->reading_history.loaded > 0) {
        const statistics_ranks *list = all_time ? &ui->reading_history.all : &ui->reading_history.recent;
        count = list->count;
        memcpy(ranks, list->ranks, count * sizeof(ranks[0]));
    } else if (kl_read_ranking(ui->state, !all_time, ranks, &count)) {
        return label(p, notice, "阅读排行读取失败", 0, 62);
    }
    if (!count) return label(p, notice, all_time ? "暂无单本阅读记录" : "近期暂无单本阅读记录", 0, 75);
    int row = (p->h - area.y - heading - inset) / KL_READ_RANKS;
    int normal = kl_core_ui_unit(w, 82);
    if (row > normal) row = normal;
    int rank_w = kl_core_ui_unit(w, 64), duration_w = kl_core_ui_unit(w, 270);
    int title_w = area.w - inset * 2 - rank_w - duration_w;
    int bar_width = title_w + duration_w, bar_height = kl_core_ui_unit(w, 10), pad = kl_core_ui_unit(w, 10);
    for (size_t i = 0; i < count; ++i) {
        int y = area.y + heading + (int)i * row, x = area.x + inset;
        char number[12], duration[64];
        snprintf(number, sizeof(number), "%u", (unsigned)i + 1);
        app_duration(duration, ranks[i].seconds);
        int text_height = row - pad - bar_height;
        if (label(p, (kl_core_ui_box){x, y, rank_w, text_height}, number, 0, i < 3 ? 20 : 90) ||
            kl_ellipsized_label(p, (kl_core_ui_box){x + rank_w, y, title_w - inset, text_height}, ranks[i].title, 0, 20) ||
            kl_ellipsized_label(p, (kl_core_ui_box){x + rank_w + title_w, y, duration_w, text_height}, duration, 1, 70)) return -1;
        kl_core_ui_box track = {x + rank_w, y + text_height, bar_width, bar_height};
        rounded(p, track, bar_height / 2, 234);
        track.w = 1 + (int)((bar_width - 1) * ((double)ranks[i].seconds / (double)ranks[0].seconds));
        rounded(p, track, bar_height / 2, 55);
    }
    return 0;
}

typedef struct { char name[24]; uint64_t seconds; } read_column;

static int read_chart_columns(const kl_read_time *reading, bar_range range, read_column columns[31]) {
    int today = reading->calendar[reading->calendar_today].date;
    if (range == BARS_WEEK) {
        const char *const weekdays[] = {"周一", "周二", "周三", "周四", "周五", "周六", "周日"};
        for (int i = 0; i < 7; ++i) {
            strcpy(columns[i].name, weekdays[i]);
            columns[i].seconds = i <= reading->today_index ? reading->days[i].seconds : 0;
        }
        return 7;
    }
    if (range == BARS_MONTH) {
        int count = 0;
        for (int i = 0; i < reading->calendar_count; ++i) {
            kl_read_day day = reading->calendar[i];
            if (day.date / 100 != today / 100) continue;
            snprintf(columns[count].name, sizeof(columns[count].name), "%d日", day.date % 100);
            columns[count++].seconds = day.date <= today ? day.seconds : 0;
        }
        return count;
    }
    if (range == BARS_YEAR) {
        for (int i = 0; i < 12; ++i) {
            snprintf(columns[i].name, sizeof(columns[i].name), "%d月", i + 1);
            columns[i].seconds = 0;
        }
        for (int i = 0; i <= reading->calendar_today; ++i) {
            kl_read_day day = reading->calendar[i];
            columns[day.date / 100 % 100 - 1].seconds += day.seconds;
        }
        return 12;
    }
    for (int i = 0; i < KL_READ_YEARS; ++i) {
        snprintf(columns[i].name, sizeof(columns[i].name), "%d", reading->years[i].date);
        columns[i].seconds = reading->years[i].seconds;
    }
    return KL_READ_YEARS;
}

static kl_core_ui_box statistics_plot(kl_core_ui_box box, int width) {
    int inset = kl_core_ui_unit(width, 28), scale = kl_core_ui_unit(width, 86);
    int top = kl_core_ui_unit(width, 75), bottom = kl_core_ui_unit(width, 80);
    return (kl_core_ui_box){box.x + inset + scale, box.y + top, box.w - 2 * inset - scale, box.h - top - bottom};
}

static int draw_read_chart(painter *p, kl_core_ui_box box, const kl_read_time *reading, const library *ui) {
    read_column columns[31];
    bar_range range = ui->statistics_bars;
    int count = read_chart_columns(reading, range, columns);
    int w = p->w, inset = kl_core_ui_unit(w, 28), x = box.x + inset;
    rounded(p, box, kl_core_ui_unit(w, 18), 241);
    kl_core_ui_box header = {x, box.y + kl_core_ui_unit(w, 8), kl_core_ui_unit(w, 280), kl_core_ui_unit(w, 52)};
    if (kl_core_font_size(p->font, kl_core_ui_text_size(w, 31)) ||
        label(p, header, "阅读时长分布", 0, 20) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(w, 28)) ||
        draw_statistics_filters(p, box, bar_labels, BAR_FILTER_WIDTH, BARS_COUNT, range)) return -1;
    int largest = 0;
    for (int i = 1; i < count; ++i)
        if (columns[i].seconds > columns[largest].seconds) largest = i;
    int selected = ui->statistics_bar >= 0 && ui->statistics_bar < count ? ui->statistics_bar : largest;
    uint64_t desired = columns[largest].seconds / 3 + (columns[largest].seconds % 3 != 0);
    uint64_t unit = desired >= 3600 ? 3600 : desired >= 60 || !desired ? 60 : 1;
    uint64_t tick = desired ? (desired / unit + (desired % unit != 0)) * unit : unit;
    if (tick > UINT64_MAX / 3) tick = UINT64_MAX / 3;
    const char *suffix = unit == 3600 ? "h" : unit == 60 ? "m" : "s";
    kl_core_ui_box plot = statistics_plot(box, w);
    int bottom = plot.y + plot.h;
    for (int i = 0; i <= 3; ++i) {
        int y = bottom - i * plot.h / 3;
        char scale[48];
        if (i) snprintf(scale, sizeof(scale), "%" PRIu64 "%s", i * tick / unit, suffix);
        else strcpy(scale, "0");
        fill(p, (kl_core_ui_box){plot.x, y, plot.w, 1}, i ? 211 : 181);
        int h = kl_core_ui_unit(w, 29);
        if (kl_ellipsized_label(p, (kl_core_ui_box){x, y - h / 2, plot.x - x - kl_core_ui_unit(w, 8), h},
                               scale, 0, 76)) return -1;
    }
    for (int i = 0; i < count; ++i) {
        int left = plot.x + i * plot.w / count, right = plot.x + (i + 1) * plot.w / count;
        int bar = (right - left) * 2 / 3;
        uint64_t seconds = columns[i].seconds;
        double ratio = (double)seconds / (double)(3 * tick);
        int height = seconds ? 1 + (int)((plot.h - 1) * (ratio > 1 ? 1 : ratio)) : 0;
        rounded(p, (kl_core_ui_box){left + (right - left - bar) / 2, bottom - height, bar, height},
                kl_core_ui_unit(w, 6), i == selected ? 26 : 105);
        if (range != BARS_MONTH || i == 0 || (i + 1) % 5 == 0) {
            kl_core_ui_box category = {left, bottom + 2, right - left, kl_core_ui_unit(w, 36)};
            const char *name = columns[i].name;
            char day[12];
            if (range == BARS_MONTH) {
                snprintf(day, sizeof(day), "%d", i + 1);
                name = day;
            }
            if (range == BARS_MONTH && (i + 1) % 5 == 0) {
                category.x -= category.w / 2;
                category.w *= 2;
            }
            if (label(p, category, name, 1, i == selected ? 25 : 75)) return -1;
        }
    }
    int label_y = bottom + kl_core_ui_unit(w, 39);
    kl_core_ui_box detail = {x, label_y, box.w - 2 * inset, box.y + box.h - label_y - kl_core_ui_unit(w, 6)};
    if (ui->statistics_bar < 0 && !columns[largest].seconds) return label(p, detail, "暂无阅读记录", 0, 66);
    char duration[64], caption[112];
    app_duration(duration, columns[selected].seconds);
    snprintf(caption, sizeof(caption), "%s%s  ·  %s", columns[selected].name,
             ui->statistics_bar < 0 ? "阅读最久" : "", duration);
    return label(p, detail, caption, 0, 34);
}

static void draw_calendar_cell(painter *p, kl_core_ui_box box, int level, int known, int inactive, int selected) {
    static const uint8_t shades[] = {236, 205, 155, 96, 34};
    int radius = box.h / 5;
    rounded(p, box, radius, known ? shades[level] : inactive ? 230 : 204);
    if (!known && box.w > 2 && box.h > 2)
        rounded(p, (kl_core_ui_box){box.x + 1, box.y + 1, box.w - 2, box.h - 2}, radius, 247);
    if (selected) {
        int margin = kl_core_ui_unit(p->w, 2);
        kl_core_ui_box frame = {box.x - margin, box.y - margin, box.w + 2 * margin, box.h + 2 * margin};
        fill(p, (kl_core_ui_box){frame.x, frame.y, frame.w, 1}, 26);
        fill(p, (kl_core_ui_box){frame.x, frame.y + frame.h - 1, frame.w, 1}, 26);
        fill(p, (kl_core_ui_box){frame.x, frame.y, 1, frame.h}, 26);
        fill(p, (kl_core_ui_box){frame.x + frame.w - 1, frame.y, 1, frame.h}, 26);
    }
}

static int draw_heat_detail(painter *p, const statistics_geometry *stats, const char *detail) {
    static const char *const daily[] = {"0", "<10", "10–29", "30–59", "60+"};
    int w = p->w, inset = kl_core_ui_unit(w, 30), x = stats->calendar.x + inset;
    int width = stats->calendar.w - 2 * inset, key_w = kl_core_ui_unit(w, 150);
    int legend_y = stats->grid.y + stats->grid.h + kl_core_ui_unit(w, 5), legend_h = kl_core_ui_unit(w, 34);
    int legend_step = (width - key_w) / 5, swatch = kl_core_ui_unit(w, 14);
    if (label(p, (kl_core_ui_box){x, legend_y, key_w, legend_h}, "时长 / 分钟", 0, 75)) return -1;
    for (int i = 0; i < 5; ++i) {
        int left = x + key_w + i * legend_step, label_x = left + swatch + kl_core_ui_unit(w, 7);
        draw_calendar_cell(p, (kl_core_ui_box){left, legend_y + (legend_h - swatch) / 2, swatch, swatch}, i, 1, 0, 0);
        if (label(p, (kl_core_ui_box){label_x, legend_y, left + legend_step - label_x, legend_h}, daily[i], 0, 75)) return -1;
    }
    int rule = legend_y + legend_h + kl_core_ui_unit(w, 6);
    fill(p, (kl_core_ui_box){x, rule, width, 1}, 218);
    return label(p, (kl_core_ui_box){x, rule + 1, width, stats->calendar.y + stats->calendar.h - rule - 1}, detail, 0, 44);
}

static int draw_read_calendar(painter *p, const statistics_geometry *stats, const kl_read_time *reading, const library *ui) {
    kl_core_ui_box calendar = stats->calendar, grid = stats->grid;
    int w = p->w, inset = kl_core_ui_unit(w, 30), radius = kl_core_ui_unit(w, 18), pitch = stats->pitch;
    int x = calendar.x + inset;
    rounded(p, calendar, radius, 213);
    rounded(p, (kl_core_ui_box){calendar.x + 1, calendar.y + 1, calendar.w - 2, calendar.h - 2}, radius, 255);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(w, 32)) ||
        label(p, (kl_core_ui_box){x, calendar.y + kl_core_ui_unit(w, 8), calendar.w - 2 * inset, kl_core_ui_unit(w, 50)},
              "近半年阅读热力图", 0, 20) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(w, 28))) return -1;
    static const char *const weekdays[] = {"一", "三", "五", "日"};
    int month = -1, last_label = -3;
    int today = reading->half_year_count - 1;
    int selected = ui->statistics_day >= 0 && ui->statistics_day <= today ? ui->statistics_day : today;
    int gap = pitch >= 9 ? 4 : pitch > 3 ? 2 : 0;
    for (int row = 0; row < 7; row += 2) {
        if (pitch >= kl_core_ui_unit(w, 16) &&
            label(p, (kl_core_ui_box){x, grid.y + row * pitch, grid.x - x, pitch},
                  weekdays[row / 2], 0, 74)) return -1;
    }
    for (int col = 0; col < stats->columns; ++col) {
        int start = col * 7 - reading->half_year_weekday;
        int left = grid.x + col * grid.w / stats->columns;
        int right = grid.x + (col + 1) * grid.w / stats->columns;
        int last = start + 6 <= today ? start + 6 : today;
        int next_month = reading->half_year[last].date / 100;
        if (next_month != month && col - last_label >= 3) {
            char mark[16];
            snprintf(mark, sizeof(mark), "%d月", next_month % 100);
            int tick_width = 3 * grid.w / stats->columns;
            int tick_x = left;
            if (tick_x + tick_width > grid.x + grid.w) tick_x = grid.x + grid.w - tick_width;
            kl_core_ui_box tick = {tick_x, grid.y - stats->month_height, tick_width, stats->month_height};
            if (label(p, tick, mark, 0, 74)) return -1;
            last_label = col;
            month = next_month;
        }
        for (int row = 0; row < 7; ++row) {
            int index = start + row;
            int inactive = index < 0 || index > today;
            kl_read_day day = inactive ? (kl_read_day){0} : reading->half_year[index];
            int known = !inactive && reading->first_record && day.date >= reading->first_record;
            int level = day.seconds >= 3600 ? 4 : day.seconds >= 1800 ? 3 : day.seconds >= 600 ? 2 : day.seconds ? 1 : 0;
            kl_core_ui_box dot = {left + gap / 2, grid.y + row * pitch + gap / 2, right - left - gap, pitch - gap};
            draw_calendar_cell(p, dot, level, known, inactive, index == selected && gap >= 2);
        }
    }
    kl_read_day day = reading->half_year[selected];
    char duration[64], detail[112];
    if (reading->first_record && day.date >= reading->first_record) app_duration(duration, day.seconds);
    else strcpy(duration, "暂无记录");
    snprintf(detail, sizeof(detail), "%d 年 %d 月 %d 日%s  ·  %s",
             day.date / 10000, day.date / 100 % 100, day.date % 100,
             selected == today ? "（今天）" : "", duration);
    return draw_heat_detail(p, stats, detail);
}

static int draw_statistics(painter *p, geometry g, const app_geometry *panel, const library *ui) {
    kl_read_time reading;
    int has_reading = !ui->statistics_ranking && !kl_read_time_get(ui->state, &reading);
    statistics_geometry stats = arrange_statistics(g, panel, has_reading ? &reading : NULL);
    kl_core_ui_box tab = stats.tabs;
    int gap = kl_core_ui_unit(g.width, 10);
    tab.w = (tab.w - gap) / 2;
    if (app_row(p, tab, "概览", NULL, !ui->statistics_ranking)) return -1;
    tab.x += tab.w + gap;
    if (app_row(p, tab, "阅读排行", NULL, ui->statistics_ranking)) return -1;
    if (ui->statistics_ranking) return draw_read_ranking(p, stats.summary, ui);
    if (!has_reading) return label(p, panel->rows[0], "阅读时间读取失败", 0, 62);
    kl_core_ui_box summary = stats.summary;
    int w = g.width, inset = kl_core_ui_unit(w, 30), radius = kl_core_ui_unit(w, 18);
    int x = summary.x + inset, y = summary.y + kl_core_ui_unit(w, 12), width = summary.w - 2 * inset;
    int divider = summary.y + kl_core_ui_unit(w, 143);
    rounded(p, summary, radius, 242);
    if (statistic_value(p, (kl_core_ui_box){x, y, width, divider - y - kl_core_ui_unit(w, 8)}, "今日阅读", reading.today, 64))
        return -1;
    fill(p, (kl_core_ui_box){x, divider, width, 1}, 199);
    y = divider + kl_core_ui_unit(w, 5);
    int height = summary.y + summary.h - y - kl_core_ui_unit(w, 8);
    const char *periods[] = {"本周", "本月", "今年", "累计"};
    if (ui->reading_history.loaded > 0) {
        uint64_t imported = ui->reading_history.imported;
        reading.total = UINT64_MAX - imported < reading.total ? UINT64_MAX : reading.total + imported;
    }
    uint64_t durations[] = {reading.week, reading.month, reading.years[KL_READ_YEARS - 1].seconds, reading.total};
    for (int i = 0; i < 4; ++i) {
        int left = x + i * width / 4, right = x + (i + 1) * width / 4;
        if (statistic_value(p, (kl_core_ui_box){left, y, right - left - inset / 2, height}, periods[i], durations[i], 31))
            return -1;
    }

    return draw_read_calendar(p, &stats, &reading, ui) ||
           draw_read_chart(p, stats.chart, &reading, ui);
}

static void tap_statistics(library *ui, geometry g, const app_geometry *panel, int x, int y) {
    statistics_geometry stats = arrange_statistics(g, panel, NULL);
    if (hit(stats.tabs, x, y)) {
        ui->statistics_ranking = x >= stats.tabs.x + stats.tabs.w / 2;
        return;
    }
    if (ui->statistics_ranking) {
        for (int all_time = 0; all_time <= 1; ++all_time)
            if (hit(ranking_period(stats.summary, g.width, all_time), x, y)) ui->statistics_all_time = all_time;
        return;
    }
    kl_read_time reading;
    if (kl_read_time_get(ui->state, &reading)) return;
    stats = arrange_statistics(g, panel, &reading);
    for (int i = 0; i < BARS_COUNT; ++i) {
        if (!hit(statistics_filter(stats.chart, g.width, BAR_FILTER_WIDTH, BARS_COUNT, i), x, y)) continue;
        ui->statistics_bars = (bar_range)i;
        ui->statistics_bar = -1;
        return;
    }
    kl_core_ui_box plot = statistics_plot(stats.chart, g.width);
    plot.h += kl_core_ui_unit(g.width, 33);
    if (hit(plot, x, y)) {
        read_column columns[31];
        int count = read_chart_columns(&reading, ui->statistics_bars, columns);
        ui->statistics_bar = (x - plot.x) * count / plot.w;
        return;
    }
    kl_core_ui_box grid = stats.grid;
    if (!hit(grid, x, y)) return;
    int col = ((x - grid.x + 1) * stats.columns - 1) / grid.w;
    int day = col * 7 + (y - grid.y) / stats.pitch - reading.half_year_weekday;
    if (day >= 0 && day < reading.half_year_count) ui->statistics_day = day;
}

static const char *cloud_sync_status(const library *ui, char text[64]) {
    char address[KL_DAV_VALUE_MAX_BYTES + 1], automatic[2];
    if (kl_dav_get(ui->inbox, KL_DAV_URL, address, sizeof(address))) return "配置读取失败";
    if (!address[0]) return "请填写 WebDAV 地址";
    if (kl_dav_get(ui->inbox, KL_DAV_AUTO, automatic, sizeof(automatic))) return "配置读取失败";
    if (automatic[0] == '0') return "自动同步已关闭";
    if (!cloud_sync_enabled(ui->inbox, 1)) return "请选择同步内容";
    const kl_auto_sync *sync = ui->auto_sync;
    if (sync->worker.pid) return "正在同步";
    if (sync->retry_seconds) return "等待自动重试";
    if (!sync->last_synced) return "返回书架后自动同步";
    struct tm local;
    if (localtime_r(&sync->last_synced, &local) && strftime(text, 64, "最近同步 %H:%M", &local)) return text;
    return "已同步";
}

static int draw_app_settings(painter *p, geometry g, const library *ui) {
    static const char *const titles[] = {"", "应用设置", "休眠壁纸", "阅读统计", "云端同步", "选择自定义图片",
                                        "同步内容"};
    app_geometry panel = arrange_app(g);
    int show_back = ui->settings_page != APP_SETTINGS;
    if (show_back) rounded(p, panel.back, panel.back.h / 2, 231);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 46)) ||
        label(p, panel.title, ui->dav_field >= 0 ? dav_fields[ui->dav_field] : titles[ui->settings_page], 0, 17) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 31)) ||
        (show_back && label(p, panel.back, ui->dav_field >= 0 ? "取消" : "返回", 1, 32))) return -1;
    if (ui->settings_notice) {
        kl_core_ui_box notice = panel.title;
        notice.y += notice.h - kl_core_ui_unit(g.width, 4);
        notice.w = panel.rows[0].w;
        notice.h = kl_core_ui_unit(g.width, 35);
        if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 23)) ||
            label(p, notice, ui->settings_notice, 0, 62) ||
            kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 31))) return -1;
    }
    if (ui->settings_page == APP_SETTINGS) {
        arrange_settings_home(g, &panel);
        return settings_home_row(p, panel.rows[0], ICON_WALLPAPER, "休眠壁纸", 1) ||
               settings_home_row(p, panel.rows[1], ICON_STATISTICS, "阅读统计", 1) ||
               settings_home_row(p, panel.rows[2], ICON_DAV, "云端同步", 1) ||
               settings_home_row(p, panel.rows[3], ICON_SOURCES, "连载更新", 1) ||
               settings_home_row(p, panel.rows[4], ICON_MANAGE, "存储与备份", 1) ||
               settings_home_row(p, panel.rows[5], ICON_DICTIONARY, "词典与生词本", 1) ||
               settings_home_row(p, panel.rows[6], ICON_REFRESH, "在线升级", 1) ||
               settings_home_row(p, panel.rows[SETTINGS_ROWS], ICON_EXIT, "退出应用", 0);
    }
    if (ui->settings_page == APP_WALLPAPER || ui->settings_page == APP_WALLPAPER_PICK)
        return draw_wallpaper_settings(p, &panel, ui);
    if (ui->settings_page == APP_STATISTICS) return draw_statistics(p, g, &panel, ui);
    if (ui->dav_field >= 0) return draw_dav_editor(p, &panel, ui);
    int content = ui->settings_page == APP_DAV_CONTENT;
    if (!content) fit_dav_settings(g, &panel);
    int end, first = dav_settings_fields(ui->settings_page, &end);
    for (int i = first; i < end; i++) {
        char value[KL_DAV_VALUE_MAX_BYTES + 1] = "";
        const char *shown = value;
        int invalid = kl_dav_get(ui->inbox, (kl_dav_field)i, value, sizeof(value));
        if (invalid == KL_DAV_INVALID_VALUE) {
            shown = "可重新填写";
        } else if (invalid) {
            shown = "读取失败";
        } else if (kl_dav_is_toggle((kl_dav_field)i)) {
            shown = value[0] == '1' ? "开" : "关";
        } else if (i == KL_DAV_PASSWORD && *shown) shown = "••••••••";
        if (app_row(p, panel.rows[i - first], dav_fields[i], *shown ? shown : "未填写", 0)) return -1;
    }
    if (content) {
        kl_core_ui_box help = panel.rows[end - first];
        help.h /= 2;
        if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 28)) ||
            label(p, help, "打开应用时同步已选内容", 0, 68)) return -1;
        help.y += help.h;
        return label(p, help, "原书会在书架空闲时上传", 0, 68);
    }
    char status[64];
    return app_row(p, panel.rows[DAV_CONTENT_ROW], "同步内容", "›", 0) ||
           app_row(p, panel.rows[DAV_STATUS_ROW], "书架同步", cloud_sync_status(ui, status), 0) ||
           app_row(p, dav_action(&panel, g.width, 1), "测试连接", NULL, 0) ||
           app_row(p, dav_action(&panel, g.width, 0), "立即同步", NULL, 0);
}

static int draw_search_field(painter *p, kl_core_ui_box field, const char *text, const char *placeholder) {
    int margin = kl_core_ui_unit(p->w, 44);
    outline(p, field, kl_core_ui_unit(p->w, 12), 140);
    field.x += margin / 2;
    field.w -= margin;
    return *text ? kl_input_label(p, field, text) : kl_ellipsized_label(p, field, placeholder, 0, 98);
}

typedef struct { kl_core_ui_box title, query, clear, cancel; } shelf_search_geometry;

static shelf_search_geometry arrange_shelf_search(geometry g) {
    int x = kl_core_ui_unit(g.width, 48), y = kl_core_ui_unit(g.width, 72), h = kl_core_ui_unit(g.width, 68);
    int gap = kl_core_ui_unit(g.width, 14), button = kl_core_ui_unit(g.width, 132);
    int right = g.width - x - button;
    return (shelf_search_geometry){.title = {x, y, right - x, h},
        .query = {x, y + h + gap, right - x - gap, h},
        .clear = {right, y + h + gap, button, h}, .cancel = {right, y, button, h}};
}

static int draw_search_edit(int update, const library *ui, kl_core_eink *display, painter *p, geometry g) {
    search_geometry search = arrange_search(g, ui->source[0] != '\0');
    kl_core_ui_box field = ui->shelf_search ? arrange_shelf_search(g).query : search.query;
    const kl_core_text_input *entry = ui->shelf_search ? &ui->shelf_entry : &ui->entry;
    if (ui->group_panel == GROUP_EDITOR) {
        entry = &ui->group_entry;
        if (update == KL_KEYBOARD_FIELD) {
            field = arrange_groups(g).rows[0];
            fill(p, field, 255);
            if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 32)) ||
                kl_ellipsized_label(p, field, entry->text[0] ? entry->text : "输入分组名", 1, 32)) return -1;
        }
    } else if (update == KL_KEYBOARD_FIELD) {
        fill(p, field, 255);
        if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 30)) ||
            draw_search_field(p, field, entry->text, ui->shelf_search ? "输入书名或作者" : "输入书名")) return -1;
    }
    if (kl_core_text_keyboard_render_input(entry, p->font, p->c, p->w, p->h, p->s) ||
        kl_core_eink_present(display, KL_CORE_EINK_UI | KL_CORE_EINK_TEXT_ENTRY, 0)) return -1;
    puts("search_input=updated");
    return 0;
}

static int draw_shelf_search(painter *p, geometry g, const library *ui) {
    shelf_search_geometry panel = arrange_shelf_search(g);
    kl_core_ui_box hint = {panel.query.x, panel.query.y + panel.query.h, panel.query.w, panel.query.h};
    int radius = kl_core_ui_unit(g.width, 12);
    rounded(p, panel.clear, radius, 240);
    rounded(p, panel.cancel, radius, 240);
    return kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 39)) || label(p, panel.title, "书架内查找", 0, 22) ||
           kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 30)) || label(p, panel.clear, "清除", 1, 30) ||
           label(p, panel.cancel, "取消", 1, 30) || draw_search_field(p, panel.query, ui->shelf_entry.text, "输入书名或作者") ||
           label(p, hint, ui->notice, 0, 74) ||
           kl_core_text_keyboard_render(&ui->shelf_entry, p->font, p->c, p->w, p->h, p->s, "查找");
}

typedef struct {
    kl_core_ui_box back, title, manage, cover, name, author, source, read;
    kl_core_ui_box section, download, download_action, art, art_action, offline, intro, body;
} shelf_detail_geometry;

static kl_core_ui_box detail_button(kl_core_ui_box row, int w) {
    int width = kl_core_ui_unit(w, 182), h = kl_core_ui_unit(w, 66);
    return (kl_core_ui_box){row.x + row.w - width, row.y + (row.h - h) / 2, width, h};
}

static shelf_detail_geometry detail_panel(geometry g, int online, const library *ui) {
    int w = g.width, wide = w > g.height;
    int side = kl_core_ui_unit(w, wide ? 36 : 56);
    int width = w - 2 * side, gap = kl_core_ui_unit(w, wide ? 28 : 52);
    int top = g.header + kl_core_ui_unit(w, wide ? 30 : 56);
    int cover = kl_core_ui_unit(w, wide ? 156 : 254), hero = cover * 3 / 2;
    int left = side + cover + gap;
    int column = wide ? (width - gap) / 2 : width;
    int text = side + column - left, nav = kl_core_ui_unit(w, 164);
    int read_h = kl_core_ui_unit(w, wide ? 72 : 84);
    int info = wide ? top + hero + gap : top + hero - read_h;
    int rx = wide ? w - side - column : side;
    int ry = wide ? top : top + hero + gap;
    int head = kl_core_ui_unit(w, wide ? 66 : 82), row = kl_core_ui_unit(w, wide ? 122 : 126);
    shelf_detail_geometry panel = {
        .back = {side - gap / 2, 0, nav, g.header},
        .title = {0, 0, w, g.header}, .manage = {w - side + gap / 2 - nav, 0, nav, g.header},
        .cover = {side, top, cover, hero},
        .name = {left, top, text, kl_core_ui_unit(w, wide ? 130 : 174)},
        .author = {left, 0, text, kl_core_ui_unit(w, wide ? 50 : 58)},
        .source = {left, 0, text, kl_core_ui_unit(w, wide ? 46 : 52)},
        .read = {wide ? side : left, info, wide ? column : kl_core_ui_unit(w, 352), read_h},
        .section = {rx, ry, column, head},
        .download = {rx, ry + head, column, row},
    };
    int busy = repairing_art(ui->pending) || ui->pending == SHELF_DETAILS;
    if (online && !busy) panel.download_action = detail_button(panel.download, w);
    int end = ry + head + row;
    if (online && (ui->art.count || ui->art.partial || ui->art.notice)) {
        panel.art = (kl_core_ui_box){rx, end, column, row};
        if (repairing_art(ui->pending) || (!busy && (ui->art.count || ui->art.partial)))
            panel.art_action = detail_button(panel.art, w);
        end += row;
    }
    if (wide && end < info + read_h) end = info + read_h;
    if (online && !busy && !ui->detail_complete) {
        end += kl_core_ui_unit(w, 14);
        panel.offline = (kl_core_ui_box){side, end, width, kl_core_ui_unit(w, 70)};
        end += panel.offline.h;
    }
    end += kl_core_ui_unit(w, wide ? 18 : 44);
    panel.intro = (kl_core_ui_box){side, end, width, head};
    end += head + kl_core_ui_unit(w, 12);
    panel.body = (kl_core_ui_box){side, end, width, g.previous.y - end};
    return panel;
}

static int detail_heading(painter *p, kl_core_ui_box box, const char *text, int size, int center) {
    if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, size))) return -1;
    unsigned weight = kl_core_font_current_weight(p->font);
    if (kl_core_font_weight(p->font, 1)) return -1;
    int error = kl_ellipsized_label(p, box, text, center, 0);
    return kl_core_font_weight(p->font, weight) || error;
}

static int detail_pill(painter *p, kl_core_ui_box box, const char *text) {
    outline(p, box, box.h / 2, 32);
    return kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 29)) || label(p, box, text, 1, 0);
}

static int draw_detail_row(painter *p, kl_core_ui_box row, kl_core_ui_box button, library_icon icon,
                           const char *name, const char *state, const char *action) {
    int w = p->w, size = kl_core_ui_unit(w, 38), gap = kl_core_ui_unit(w, 20);
    draw_library_icon(p, (kl_core_ui_box){row.x, row.y + (row.h - size) / 2, size, size}, icon, 0);
    int x = row.x + size + gap;
    int right = action ? button.x - gap : row.x + row.w;
    int stack = right - x < kl_core_ui_unit(w, 480);
    int key = kl_core_ui_unit(w, 120);
    kl_core_ui_box title = {x, row.y, key, row.h};
    kl_core_ui_box value = {x + key, row.y, right - x - key, row.h};
    if (stack) {
        title.h = value.h = kl_core_ui_unit(w, 46);
        title.y += row.h / 2 - title.h;
        value.y = title.y + title.h;
        value.x = x;
        value.w = right - x;
    }
    fill(p, (kl_core_ui_box){row.x, row.y + row.h - 1, row.w, 1}, 195);
    return kl_core_font_size(p->font, kl_core_ui_text_size(w, 33)) || label(p, title, name, 0, 0) ||
           kl_core_font_size(p->font, kl_core_ui_text_size(w, 29)) || kl_ellipsized_label(p, value, state, 0, 0) ||
           (action && detail_pill(p, button, action));
}

static int draw_art_action(painter *p, const library *ui, shelf_detail_geometry panel) {
    if (!panel.art.h) return 0;
    const art_repair *art = &ui->art;
    const char *action = NULL;
    char text[96];
    if (repairing_art(ui->pending)) {
        action = "取消补图";
        if (ui->pending == SCAN_ART) strcpy(text, "正在核对…");
        else snprintf(text, sizeof(text), "正在补图 %zu/%zu", art->next + 1, art->count);
    } else if (art->count || art->partial) {
        if (panel.art_action.w) action = art->notice ? "重新补图" : art->partial ? "检查并补图" : "一键补图";
        if (ui->pending == SHELF_DETAILS) strcpy(text, "正在核对…");
        else if (!art->count) strcpy(text, "待检查");
        else if (art->partial) snprintf(text, sizeof(text), "至少缺 %zu 处", art->missing);
        else snprintf(text, sizeof(text), "%zu 章缺 %zu 处", art->count, art->missing);
    } else snprintf(text, sizeof(text), "%s", art->notice);
    if (art->notice && (art->count || art->partial)) {
        int left = panel.section.x + kl_core_ui_unit(p->w, 172);
        kl_core_ui_box notice = {left, panel.section.y, panel.section.x + panel.section.w - left, panel.section.h};
        if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 28)) ||
            kl_ellipsized_label(p, notice, art->notice, 0, 0)) return -1;
    }
    return draw_detail_row(p, panel.art, panel.art_action, ICON_WALLPAPER, "插图", text, action);
}

static int draw_shelf_detail_intro(painter *p, geometry g, library *ui, kl_core_ui_box body) {
    const char *content = ui->show_resume ? ui->resume_text : ui->detail_intro;
    if (!content[0]) {
        const char *message = ui->pending == SHELF_DETAILS || ui->pending == SHELF_DETAIL_INTRO ? "正在读取简介…" : "暂无简介";
        int size = kl_core_ui_unit(g.width, 42), gap = kl_core_ui_unit(g.width, 44);
        if (!ui->resume_text[0] && body.h >= 3 * size) {
            int center = g.width / 2, y = body.y + size / 2, rule = 2 * size;
            fill(p, (kl_core_ui_box){center - gap - rule, y, rule, 1}, 165);
            fill(p, (kl_core_ui_box){center + gap, y, rule, 1}, 165);
            draw_library_icon(p, (kl_core_ui_box){center - size / 2, body.y, size, size}, ICON_DICTIONARY, 0);
            body.y += size + kl_core_ui_unit(g.width, 14);
        }
        body.h = kl_core_ui_unit(g.width, 52);
        return label(p, body, message, 1, 0);
    }
    int height = kl_core_font_height(p->font), line_height = height + kl_core_ui_unit(g.width, 15);
    if (ui->show_resume) {
        int indent = kl_core_ui_unit(g.width, 23);
        int pad = body.h >= 3 * line_height ? kl_core_ui_unit(g.width, 24) : 0;
        body.x += indent;
        body.w -= indent;
        body.y += pad;
        body.h -= pad;
    }
    kl_core_layout_config config = {.width = body.w, .height = body.h, .text_height = height, .line_height = line_height,
                               .font_size = (int)kl_core_font_current_size(p->font)};
    kl_core_layout layout = {0};
    int result = kl_core_layout_build(content, strlen(content), &config, kl_core_font_advance, p->font, &layout);
    if (!result && layout.page_count) {
        ui->detail_pages = layout.page_count;
        if (ui->detail_page >= layout.page_count) ui->detail_page = layout.page_count - 1;
        const kl_core_text_page *page = &layout.pages[ui->detail_page];
        for (size_t i = 0; !result && i < page->line_count; i++) {
            const kl_core_text_line *line = &layout.lines[page->first_line + i];
            char text[sizeof(ui->detail_intro)];
            size_t bytes = line->end - line->start;
            memcpy(text, content + line->start, bytes);
            text[bytes] = '\0';
            if (ui->show_resume && bytes && (!line->start ||
                (line->start >= 2 && !memcmp(content + line->start - 2, "\n\n", 2)))) {
                fill(p, (kl_core_ui_box){body.x - kl_core_ui_unit(g.width, 23), body.y + line->y + height / 8,
                    kl_core_ui_unit(g.width, 6), 3 * height / 4}, 0);
            }
            result = label(p, (kl_core_ui_box){body.x + line->x, body.y + line->y, body.w - line->x, height}, text, 0, 34);
        }
        if (!result && layout.page_count > 1) {
            char page_number[48];
            snprintf(page_number, sizeof(page_number), "%zu / %zu", ui->detail_page + 1, layout.page_count);
            result = label(p, g.back, page_number, 1, 72) || (ui->detail_page && label(p, g.previous, "‹ 上一页", 1, 32)) ||
                     (ui->detail_page + 1 < layout.page_count && label(p, g.next, "下一页 ›", 1, 32));
        }
    }
    kl_core_layout_free(&layout);
    return result;
}

static int in_current_group(const library *ui, const item *book) {
    int group = shelf_group_index(ui, ui->shelf_cache->group_filter);
    return group >= 0 && (book->group_mask & (UINT64_C(1) << group));
}

typedef struct {
    kl_core_ui_box label, buttons[3];
    size_t counts[3], count;
    char title[96];
    int to_end;
} offline_choices;

static int show_download_task(const library *ui, const kl_download_task *task) {
    if (task && ui->detail_repair && task->state == KL_DOWNLOAD_PAUSED && task->verify) return 0;
    return task && (!kl_download_partial(task) || task->state == KL_DOWNLOAD_ACTIVE || task->state == KL_DOWNLOAD_QUEUED);
}

/* Use the same choices for drawing and touch. Short serials have a single
   end-of-book target, and a target already available offline is omitted. */
static offline_choices arrange_offline(const library *ui, geometry g, kl_core_ui_box row, const kl_download_task *task) {
    offline_choices choices = {.label = row};
    size_t first = ui->detail_first, remaining = first ? ui->detail_total - first + 1 : SIZE_MAX;
    int gap = kl_core_ui_unit(g.width, 10), inset = kl_core_ui_unit(g.width, 25);
    choices.label.x += inset;
    choices.label.w -= 2 * inset;
    if (task && (task->state == KL_DOWNLOAD_ACTIVE || task->state == KL_DOWNLOAD_QUEUED))
        strcpy(choices.title, task->updates ? "新章下载中，点「查看任务」可取消" :
                              task->window ? "正在补齐，点「查看任务」可取消" : "整本下载中，点「查看任务」可取消");
    else if (ui->pending == SHELF_DETAILS)
        strcpy(choices.title, "正在核对阅读位置…");
    else if (ui->detail_total && !first)
        strcpy(choices.title, "请先在正文中选择起始章节");
    else if (ui->detail_continuous == remaining)
        strcpy(choices.title, "从本章到末章均已缓存");
    else if (ui->detail_continuous >= 100)
        strcpy(choices.title, "从本章起已备足 100 章");
    else {
        const size_t targets[] = {10, 30, 100};
        if (first) snprintf(choices.title, sizeof(choices.title), "下载正文 · 第 %zu 章起", first);
        else strcpy(choices.title, "下载正文 · 当前章起");
        for (size_t i = 0; i < 3; ++i) {
            if (targets[i] <= ui->detail_continuous) continue;
            choices.to_end = targets[i] >= remaining;
            choices.counts[choices.count++] = choices.to_end ? remaining : targets[i];
            if (choices.to_end) break;
        }
        int x = row.x + row.w;
        for (size_t i = choices.count; i > 0; --i) {
            int width = kl_core_ui_unit(g.width, choices.to_end && i == choices.count ? 236 : 166);
            x -= width;
            choices.buttons[i - 1] = (kl_core_ui_box){x, row.y, width, row.h};
            x -= gap;
        }
        choices.label.w = x - choices.label.x;
    }
    return choices;
}

static int draw_offline(painter *p, offline_choices choices) {
    if (kl_ellipsized_label(p, choices.label, choices.title, 0, 24)) return -1;
    for (size_t i = 0; i < choices.count; ++i) {
        char text[48];
        snprintf(text, sizeof(text), choices.to_end && i + 1 == choices.count ?
                 "到末章 · %zu 章" : "%zu 章", choices.counts[i]);
        if (detail_pill(p, choices.buttons[i], text)) return -1;
    }
    return 0;
}

typedef struct { kl_core_ui_box resume, intro, action, notice; } detail_tabs;

static detail_tabs arrange_detail_tabs(kl_core_ui_box box, int w) {
    int gap = kl_core_ui_unit(w, 10), tab = kl_core_ui_unit(w, 154);
    int h = box.h - kl_core_ui_unit(w, 6), action = kl_core_ui_unit(w, 244);
    return (detail_tabs){
        .resume = {box.x, box.y, tab, h},
        .intro = {box.x + tab + gap, box.y, tab, h},
        .action = {box.x + box.w - action, box.y, action, h},
        .notice = {box.x + box.w / 2, box.y, box.w - box.w / 2, h},
    };
}

static int draw_detail_tabs(painter *p, const library *ui, kl_core_ui_box box) {
    detail_tabs tabs = arrange_detail_tabs(box, p->w);
    if (ui->resume_text[0]) {
        kl_core_ui_box current = ui->show_resume ? tabs.resume : tabs.intro;
        int bar = kl_core_ui_unit(p->w, 4);
        fill(p, (kl_core_ui_box){current.x, current.y + current.h - bar, current.w, bar}, 0);
        if (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 33)) ||
            label(p, tabs.resume, "续读", 1, 0) || label(p, tabs.intro, "简介", 1, 0)) return -1;
        if (ui->show_resume && ui->resume_token[0]) {
            const char *action = !ui->at_previous ? "回到本机位置" :
                                 ui->resume_continued ? "回到刚才位置" : "回到同步位置";
            if (detail_pill(p, tabs.action, action)) return -1;
            tabs.notice.x = tabs.intro.x + tabs.intro.w + kl_core_ui_unit(p->w, 10);
            tabs.notice.w = tabs.action.x - tabs.notice.x - kl_core_ui_unit(p->w, 10);
        }
    } else if (ui->detail_intro[0] && detail_heading(p, box, "内容简介", 36, 0)) return -1;
    const char *notice = ui->cover_notice;
    if (!ui->resume_text[0] && !ui->detail_intro[0]) tabs.notice = box;
    return notice && (kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 29)) ||
           kl_ellipsized_label(p, tabs.notice, notice, 1, 0));
}

typedef enum {
    DETAIL_REFRESH, DETAIL_BATCH, DETAIL_COVER, DETAIL_UNGROUP, DETAIL_SOURCE,
    DETAIL_EXPORT, DETAIL_UPLOAD, DETAIL_CLEAR, DETAIL_REMOVE, DETAIL_COUNT
} detail_action;

typedef struct { kl_core_ui_box name, rows[DETAIL_COUNT]; } detail_management;

static detail_management arrange_detail_management(geometry g, const library *ui) {
    const item *book = ui->detail_book;
    int online = catalog_eligible(book);
    int visible[DETAIL_COUNT] = {
        [DETAIL_REFRESH] = online, [DETAIL_BATCH] = online, [DETAIL_COVER] = 1,
        [DETAIL_UNGROUP] = in_current_group(ui, book), [DETAIL_SOURCE] = online, [DETAIL_EXPORT] = online,
        [DETAIL_UPLOAD] = ui->manual_original_upload, [DETAIL_CLEAR] = !book->remote_file,
        [DETAIL_REMOVE] = !book->remote_file || book->cloud_only,
    };
    int n = 0, side = kl_core_ui_unit(g.width, 56);
    for (int i = 0; i < DETAIL_COUNT; ++i) n += !!visible[i];
    detail_management panel = {.name = {side, g.header, g.width - 2 * side, kl_core_ui_unit(g.width, 108)}};
    int y = panel.name.y + panel.name.h;
    int step = (g.height - y - kl_core_ui_unit(g.width, 24)) / n;
    int cap = kl_core_ui_unit(g.width, 112);
    if (step > cap) step = cap;
    for (int i = 0; i < DETAIL_COUNT; ++i) {
        if (!visible[i]) continue;
        panel.rows[i] = (kl_core_ui_box){side, y, panel.name.w, step};
        y += step;
    }
    return panel;
}

static int draw_detail_management(painter *p, geometry g, const library *ui) {
    const item *book = ui->detail_book;
    detail_management panel = arrange_detail_management(g, ui);
    const char *titles[] = {"刷新目录", "参与整架刷新", "更换封面", "移出当前分组", "更换书源",
                            "导出离线正文", "上传原书到云端", !strcmp(book->source, KL_LOCAL_SOURCE) ?
                            "删除本地文件" : "清理正文缓存", "移出书架"};
    const library_icon icons[] = {ICON_REFRESH, ICON_SHELF, ICON_WALLPAPER, ICON_LAYOUT, ICON_SOURCES,
                                  ICON_IMPORT, ICON_DAV, ICON_TRASH, ICON_EXIT};
    int size = kl_core_ui_unit(g.width, 36), gap = kl_core_ui_unit(g.width, 24);
    if (detail_heading(p, panel.name, book->name, 38, 0) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 32))) return -1;
    for (int i = 0; i < DETAIL_COUNT; ++i) {
        kl_core_ui_box b = panel.rows[i];
        if (!b.h) continue;
        fill(p, (kl_core_ui_box){b.x, b.y, b.w, 1}, i == DETAIL_CLEAR ? 60 : 192);
        kl_core_ui_box icon = {b.x, b.y + (b.h - size) / 2, size, size};
        draw_library_icon(p, icon, icons[i], 0);
        if (i == DETAIL_BATCH) {
            draw_toggle(p, b, !book->skip_shelf_refresh);
            if (ui->cover_notice && kl_ellipsized_label(p, (kl_core_ui_box){b.x + b.w / 2, b.y,
                    b.w / 2 - kl_core_ui_unit(g.width, 114), b.h}, ui->cover_notice, 0, 0)) return -1;
        } else {
            icon.x = b.x + b.w - size - gap;
            draw_library_icon(p, icon, ICON_FORWARD, 0);
        }
        b.x += size + gap;
        b.w -= 2 * (size + gap);
        if (label(p, b, titles[i], 0, 0)) return -1;
    }
    return ui->managed_book && draw_book_actions(p, g, ui);
}

static int draw_detail_identity(painter *p, shelf_detail_geometry panel, const library *ui) {
    item *book = ui->detail_book;
    int w = p->w, wide = w > p->h;
    char source[300];
    if (book->remote_file) strcpy(source, "WebDAV 云端书库");
    else if (!strcmp(book->source, KL_LOCAL_SOURCE)) strcpy(source, "本地导入");
    else snprintf(source, sizeof(source), "书源  %s", ui->detail_source[0] ? ui->detail_source :
                  ui->pending == SHELF_DETAILS ? "正在读取…" : "不可用");
    if (draw_shelf_cover(p, panel.cover, ui, book)) return -1;
    /* Leave room for two title lines even with a tall fallback font. */
    unsigned px = kl_core_ui_text_size(w, wide ? 39 : 55);
    int line;
    do {
        if (kl_core_font_size(p->font, px)) return -1;
        line = kl_core_font_height(p->font) + kl_core_ui_unit(w, 8);
    } while (2 * line > panel.name.h && --px >= kl_core_ui_text_size(w, 28));
    unsigned weight = kl_core_font_current_weight(p->font);
    if (kl_core_font_weight(p->font, 2)) return -1;
    /* Use the reader's word and punctuation boundaries for the first break. */
    kl_core_layout_config config = {.width = panel.name.w, .height = panel.name.h, .line_height = line,
                                    .text_height = kl_core_font_height(p->font), .font_size = (int)px};
    kl_core_layout title = {0};
    int error = kl_core_layout_build(book->name, strlen(book->name), &config, kl_core_font_advance, p->font, &title);
    int multiline = !error && title.line_count > 1 && 2 * line <= panel.name.h;
    kl_core_ui_box row = panel.name;
    row.h = line;
    const char *last = book->name;
    if (multiline) {
        char first[256];
        snprintf(first, sizeof(first), "%.*s", (int)title.lines[0].end, book->name);
        error = label(p, row, first, 0, 0);
        row.y += line;
        last += title.lines[1].start;
    }
    kl_core_layout_free(&title);
    if (!multiline || !error) error = kl_ellipsized_label(p, row, last, 0, 0);
    if (kl_core_font_weight(p->font, weight) || error) return -1;
    panel.author.y = row.y + line + kl_core_ui_unit(w, wide || multiline ? 5 : 16);
    panel.source.y = panel.author.y + panel.author.h;
    rounded(p, panel.read, panel.read.h / 2, 0);
    const char *action = book->remote_file ? "在线阅读" : book->reading == READING_ACTIVE ? "继续阅读" :
                         book->reading == READING_FINISHED ? "打开阅读" : "开始阅读";
    return kl_core_font_size(p->font, kl_core_ui_text_size(w, 33)) ||
           kl_ellipsized_label(p, panel.author, book->author[0] ? book->author : "作者未标注", 0, 0) ||
           kl_core_font_size(p->font, kl_core_ui_text_size(w, 28)) || kl_ellipsized_label(p, panel.source, source, 0, 0) ||
           kl_core_font_size(p->font, kl_core_ui_text_size(w, 34)) ||
           icon_label(p, panel.read, ICON_DICTIONARY, kl_core_ui_unit(w, 39), action, 255);
}

static int draw_shelf_details(library *ui, painter *p, geometry g) {
    item *book = ui->detail_book;
    int online = catalog_eligible(book), w = g.width;
    shelf_detail_geometry panel = detail_panel(g, online, ui);
    fill(p, (kl_core_ui_box){0, g.header, w, 1}, 195);
    if (detail_heading(p, panel.title, ui->detail_manage ? "图书管理" : "图书详情", 35, 1) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(w, 31)) ||
        icon_label(p, panel.back, ICON_BACK, kl_core_ui_unit(w, 32), ui->detail_manage ? "详情" : "书架", 0)) return -1;
    if (ui->detail_manage) return draw_detail_management(p, g, ui);
    if (!repairing_art(ui->pending) &&
        icon_label(p, panel.manage, ICON_SETTINGS, kl_core_ui_unit(w, 34), "管理", 0)) return -1;
    const char *download = ui->detail_download[0] ? ui->detail_download :
                           ui->pending == SHELF_DETAILS ? "正在检查…" : "暂无法确认";
    const kl_download_task *task = kl_download_find(ui->downloads, book->id, book->binding);
    const char *action = !panel.download_action.w ? NULL : show_download_task(ui, task) ? "查看任务" :
                         ui->detail_repair ? "修复整本" : ui->detail_complete ? "检查整本" : "下载整本";
    char state[160];
    if (online && ui->detail_complete && !ui->detail_repair) {
        snprintf(state, sizeof(state), "已缓存全部 %zu 章", ui->detail_total);
        download = state;
    } else if (ui->detail_cached[0]) {
        if (w > g.height && panel.download.w < kl_core_ui_unit(w, 730))
            download = ui->detail_repair ? "需修复" : ui->detail_cached;
        else {
            snprintf(state, sizeof(state), "%s  ·  %s", ui->detail_cached, download);
            download = state;
        }
    }
    fill(p, (kl_core_ui_box){panel.section.x, panel.download.y, panel.section.w, 1}, 100);
    return draw_detail_identity(p, panel, ui) ||
           detail_heading(p, panel.section, "离线阅读", 36, 0) ||
           draw_detail_row(p, panel.download, panel.download_action, ICON_SOURCES, "正文", download, action) ||
           draw_art_action(p, ui, panel) ||
           (panel.offline.h && (kl_core_font_size(p->font, kl_core_ui_text_size(w, 30)) ||
                                draw_offline(p, arrange_offline(ui, g, panel.offline, task)))) ||
           draw_detail_tabs(p, ui, panel.intro) ||
           kl_core_font_size(p->font, kl_core_ui_text_size(w, 30)) || draw_shelf_detail_intro(p, g, ui, panel.body);
}

static kl_core_ui_box cover_reset_button(const library *ui, app_geometry panel, int width) {
    kl_core_ui_box row = panel.rows[ui->cover_files.count ? 6 : 1];
    int size = kl_core_ui_unit(width, 224);
    return (kl_core_ui_box){row.x + row.w - size, row.y, size, row.h};
}

static int draw_cover_picker(painter *p, geometry g, const library *ui) {
    app_geometry panel = arrange_app(g);
    int radius = kl_core_ui_unit(g.width, 12);
    rounded(p, panel.back, radius, 240);
    kl_core_ui_box hint = {panel.title.x, panel.title.y + panel.title.h, panel.rows[0].w, kl_core_ui_unit(g.width, 34)};
    if (kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 38)) || label(p, panel.title, "更换封面", 0, 22) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(g.width, 29)) || label(p, panel.back, "返回", 1, 30) ||
        label(p, hint, "从 inbox/covers 选择 PNG、JPG 或 JPEG", 0, 75)) return -1;
    size_t start = ui->cover_page * WALLPAPER_ROWS;
    for (size_t i = 0; i < WALLPAPER_ROWS && start + i < ui->cover_files.count; i++) {
        kl_core_ui_box row = panel.rows[i];
        int pad = kl_core_ui_unit(g.width, 24), action = kl_core_ui_unit(g.width, 132);
        rounded(p, row, radius, 243);
        if (kl_ellipsized_label(p, (kl_core_ui_box){row.x + pad, row.y, row.w - 2 * pad - action, row.h},
                                ui->cover_files.files[start + i].name, 0, 26) ||
            label(p, (kl_core_ui_box){row.x + row.w - action - pad, row.y, action, row.h}, "更换 ›", 1, 62)) return -1;
    }
    if (!ui->cover_files.count && label(p, panel.rows[0], "暂无图片。复制图片后，重新打开此页。", 0, 78)) return -1;
    kl_core_ui_box reset = cover_reset_button(ui, panel, g.width);
    int custom = kl_cover_is_custom(ui->detail_book->cover_file);
    kl_core_ui_box status = panel.rows[ui->cover_files.count ? 6 : 1];
    if (custom) status.w = reset.x - status.x - kl_core_ui_unit(g.width, 12);
    return wallpaper_pager(p, panel.rows[5], ui->cover_page, ui->cover_files.count) ||
           (custom && app_row(p, reset, "恢复原封面", NULL, 0)) || label(p, status, ui->cover_notice, 0, 54);
}

typedef struct {
    kl_core_ui_box back, title, list;
    int row;
    size_t capacity;
} shelf_list_panel;

static shelf_list_panel arrange_shelf_list(geometry g, int top_gap, int row_height) {
    int w = g.width, inset = kl_core_ui_unit(w, 48), top = g.header + kl_core_ui_unit(w, top_gap);
    int row = kl_core_ui_unit(w, row_height), height = g.previous.y - top - kl_core_ui_unit(w, 10);
    return (shelf_list_panel){
        .back = {inset, kl_core_ui_unit(w, 13), kl_core_ui_unit(w, 144), kl_core_ui_unit(w, 65)},
        .title = {0, 0, w, g.header},
        .list = {inset, top, w - 2 * inset, height},
        .row = row, .capacity = height >= row ? (size_t)(height / row) : 1,
    };
}

static shelf_list_panel arrange_android_books(geometry g) {
    shelf_list_panel panel = arrange_shelf_list(g, 86, 90);
    if (panel.capacity > ANDROID_BOOK_MAX_ROWS) panel.capacity = ANDROID_BOOK_MAX_ROWS;
    panel.row = panel.list.h / (int)panel.capacity;
    return panel;
}

static kl_core_ui_box android_books_reload(geometry g, shelf_list_panel panel) {
    return (kl_core_ui_box){g.width - panel.back.x - panel.back.w, panel.back.y, panel.back.w, panel.back.h};
}

static kl_core_ui_box android_books_download_all(geometry g, shelf_list_panel panel) {
    int width = kl_core_ui_unit(g.width, 176);
    return (kl_core_ui_box){panel.list.x + panel.list.w - width, g.header + kl_core_ui_unit(g.width, 13),
                       width, kl_core_ui_unit(g.width, 58)};
}

static kl_core_ui_box android_book_choice(geometry g, shelf_list_panel panel, size_t index) {
    return (kl_core_ui_box){panel.list.x, panel.list.y + (int)index * panel.row, panel.list.w, panel.row - kl_core_ui_unit(g.width, 8)};
}

static int draw_android_books(painter *p, geometry g, const library *ui) {
    const android_book_browser *browser = &ui->android_books;
    shelf_list_panel panel = arrange_android_books(g);
    int w = g.width, margin = kl_core_ui_unit(w, 24);
    int batch = ui->pending == CLOUD_BOOKS_DOWNLOAD_ALL;
    int transfer = cloud_download(ui->pending);
    char percent[16];
    if (browser->progress < 0) snprintf(percent, sizeof(percent), "下载中…");
    else snprintf(percent, sizeof(percent), "%d%%", browser->progress);
    fill(p, (kl_core_ui_box){0, g.header, w, 1}, 213);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(w, 36)) ||
        label(p, panel.title, "云端书库", 1, 24) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(w, 30)) ||
        app_row(p, panel.back, transfer ? "取消" : "‹ 返回", NULL, 0)) return -1;
    if (ui->pending == IDLE &&
        app_row(p, android_books_reload(g, panel), "刷新", NULL, 0)) return -1;
    kl_core_ui_box heading = {panel.list.x, g.header + kl_core_ui_unit(w, 13), panel.list.w, kl_core_ui_unit(w, 58)};
    if (batch || (ui->pending == IDLE && browser->count)) {
        kl_core_ui_box all = android_books_download_all(g, panel);
        if (app_row(p, all, batch ? percent : "全部下载", NULL, 1)) return -1;
        heading.w = all.x - heading.x - margin;
    }
    char count[32];
    snprintf(count, sizeof(count), "共 %zu 项", browser->total);
    const char *folder = browser->depth ? browser->folders[browser->depth - 1] : count;
    if (kl_ellipsized_label(p, heading, browser->notice ? browser->notice : folder, 0, 64)) return -1;
    for (size_t i = 0; i < browser->count; i++) {
        const android_book_row *entry = &browser->rows[i];
        kl_core_ui_box row = android_book_choice(g, panel, i);
        int action = kl_core_ui_unit(w, 138);
        rounded(p, row, kl_core_ui_unit(w, 12), 243);
        kl_core_ui_box caption = {row.x + margin, row.y, row.w - action - 2 * margin, row.h};
        kl_core_ui_box arrow = {row.x + row.w - action - margin, row.y, action, row.h};
        const char *status = entry->directory ? "打开 ›" :
                             ui->pending == ANDROID_BOOKS_IMPORT && browser->active == i + 1 ? percent :
                             entry->downloaded ? "已下载" : "下载";
        if (kl_ellipsized_label(p, caption, entry->name, 0, 24) ||
            label(p, arrow, status, 1, 73)) return -1;
    }
    if (browser->total > browser->page_size) {
        char counter[42];
        snprintf(counter, sizeof(counter), "%zu / %zu", browser->offset / browser->page_size + 1,
                 (browser->total + browser->page_size - 1) / browser->page_size);
        return label(p, g.back, counter, 1, 60) ||
               (browser->offset && label(p, g.previous, "‹ 上一页", 1, 34)) ||
               (browser->offset + browser->count < browser->total && label(p, g.next, "下一页 ›", 1, 34));
    }
    return 0;
}

static shelf_list_panel arrange_downloads(geometry g) {
    return arrange_shelf_list(g, 24, 150);
}

static shelf_list_panel arrange_batch_switch(geometry g) {
    return arrange_shelf_list(g, 146, 102);
}

static size_t batch_switch_rows(const shelf_switch *batch) {
    return batch->stage == BATCH_PICK ? batch->sources.count : batch->count;
}

static int draw_batch_switch(painter *p, geometry g, const library *ui) {
    const shelf_switch *batch = &ui->batch;
    shelf_list_panel panel = arrange_batch_switch(g);
    int w = g.width, picking = batch->stage == BATCH_PICK, running = batch->stage == BATCH_RUNNING;
    int inset = kl_core_ui_unit(w, 20), line_height = kl_core_ui_unit(w, 50);
    kl_core_ui_box banner = {panel.list.x, g.header + kl_core_ui_unit(w, 15), panel.list.w, kl_core_ui_unit(w, 110)};
    kl_core_ui_box line = {banner.x + inset, banner.y + kl_core_ui_unit(w, 5), banner.w - 2 * inset, line_height};
    char summary[156];
    const char *heading = batch->name;
    const char *notice = "当前书籍处理完成后停止";
    if (picking) {
        snprintf(summary, sizeof(summary), "已选 %zu 本 · 在线 %zu 本", batch->count, batch->online);
        heading = summary;
        notice = batch->notice ? batch->notice : !batch->online ? "请选择在线书籍" :
                 ui->pending == BATCH_SOURCES ? "正在读取书源…" :
                 !batch->sources.count ? "没有已启用的书源" : "点选书源后开始，逐本匹配书名、作者和章节";
    } else if (!batch->stopping || !running) {
        snprintf(summary, sizeof(summary), "%s %zu / %zu · 成功 %zu · 跳过 %zu · 失败 %zu",
                 running ? "已处理" : batch->next < batch->count ? "已停止" : "已完成", batch->next, batch->count,
                 batch->switched, batch->next - batch->switched - batch->failed, batch->failed);
        notice = summary;
    }
    fill(p, (kl_core_ui_box){0, g.header, w, 1}, 213);
    rounded(p, banner, kl_core_ui_unit(w, 14), 240);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(w, 36)) || label(p, panel.title, picking ? "选择目标书源" : "批量换源", 1, 24) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(w, 30)) ||
        app_row(p, panel.back, running ? "停止" : picking ? "‹ 返回" : "完成", NULL, 0) ||
        kl_ellipsized_label(p, line, heading, 0, 25)) return -1;
    line.y += line_height;
    if (kl_core_font_size(p->font, kl_core_ui_text_size(w, 27)) || kl_ellipsized_label(p, line, notice, 0, 60)) return -1;
    size_t count = batch_switch_rows(batch);
    size_t first = batch->page * panel.capacity;
    for (size_t i = 0; i < panel.capacity && first + i < count; i++) {
        size_t index = first + i;
        kl_core_ui_box row = {panel.list.x, panel.list.y + (int)i * panel.row, panel.list.w, panel.row - kl_core_ui_unit(w, 8)};
        rounded(p, row, kl_core_ui_unit(w, 12), index == batch->next && running ? 226 : 247);
        if (picking) {
            kl_core_ui_box arrow = {row.x + row.w - kl_core_ui_unit(w, 54), row.y, kl_core_ui_unit(w, 34), row.h};
            kl_core_ui_box name = {row.x + inset, row.y, arrow.x - row.x - 2 * inset, row.h};
            if (kl_core_font_size(p->font, kl_core_ui_text_size(w, 31)) ||
                kl_ellipsized_label(p, name, batch->sources.items[index].name, 0, 26) || label(p, arrow, "›", 1, 67))
                return -1;
        } else {
            const batch_book *book = &batch->books[index];
            kl_core_ui_box title = {row.x + inset, row.y + kl_core_ui_unit(w, 6), row.w - 2 * inset, row.h / 2};
            kl_core_ui_box detail = {title.x, title.y + title.h, title.w, row.h / 2 - kl_core_ui_unit(w, 7)};
            const char *status = book->result ? book->result : running && index == batch->next ? "正在换源…" :
                                 running ? "等待处理" : "未处理";
            if (kl_core_font_size(p->font, kl_core_ui_text_size(w, 31)) || kl_ellipsized_label(p, title, book->book->name, 0, 23) ||
                kl_core_font_size(p->font, kl_core_ui_text_size(w, 26)) || kl_ellipsized_label(p, detail, status, 0, 63)) return -1;
        }
    }
    size_t pages = count ? (count - 1) / panel.capacity + 1 : 1;
    if (pages == 1) return 0;
    char indicator[40];
    snprintf(indicator, sizeof(indicator), "%zu / %zu", batch->page + 1, pages);
    return label(p, g.back, indicator, 1, 63) ||
           (batch->page && label(p, g.previous, "上一页", 1, 25)) ||
           (batch->page + 1 < pages && label(p, g.next, "下一页", 1, 25));
}

static kl_core_ui_box download_action(shelf_list_panel panel, int w, size_t row) {
    int width = kl_core_ui_unit(w, 158), height = kl_core_ui_unit(w, 58), inset = kl_core_ui_unit(w, 22);
    return (kl_core_ui_box){panel.list.x + panel.list.w - width - inset,
                       panel.list.y + (int)row * panel.row + (panel.row - height) / 2 -
                       kl_core_ui_unit(w, 6), width, height};
}

static int draw_downloads(painter *p, geometry g, library *ui) {
    static const char *const states[] = {"已暂停", "等待下载", "下载中", "已取消", "下载失败", "已完成"};
    static const char *const actions[] = {"继续", "取消", "取消", "继续", "重试", "检查缓存"};
    shelf_list_panel panel = arrange_downloads(g);
    kl_downloads *queue = ui->downloads;
    int w = g.width, inset = kl_core_ui_unit(w, 22), radius = kl_core_ui_unit(w, 12);
    fill(p, (kl_core_ui_box){0, g.header, w, 1}, 213);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(w, 36)) || label(p, panel.title, "离线下载任务", 1, 24) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(w, 30)) || app_row(p, panel.back, "‹ 返回", NULL, 0)) return -1;
    if (!queue->count) {
        kl_core_ui_box empty = panel.list;
        empty.h = kl_core_ui_unit(w, 100);
        return label(p, empty, "暂无任务。点阅读菜单顶部的下载图标即可下载。", 1, 76);
    }
    size_t pages = (queue->count - 1) / panel.capacity + 1;
    if (ui->downloads_page >= pages) ui->downloads_page = pages - 1;
    size_t first = ui->downloads_page * panel.capacity;
    for (size_t i = 0; i < panel.capacity && first + i < queue->count; ++i) {
        const kl_download_task *task = &queue->tasks[first + i];
        kl_core_ui_box row = {panel.list.x, panel.list.y + (int)i * panel.row, panel.list.w,
                         panel.row - kl_core_ui_unit(w, 11)};
        kl_core_ui_box button = download_action(panel, w, i);
        kl_core_ui_box title = {row.x + inset, row.y + kl_core_ui_unit(w, 12), button.x - row.x - 2 * inset, kl_core_ui_unit(w, 50)};
        kl_core_ui_box status = {title.x, title.y + title.h, title.w, kl_core_ui_unit(w, 37)};
        char progress[160], notice[KL_DOWNLOAD_NOTICE];
        const char *state = kl_download_problem(task, notice);
        if (!state && task->verify && task->state == KL_DOWNLOAD_QUEUED) state = "排队中";
        if (task->verify && task->state == KL_DOWNLOAD_ACTIVE) state = "读取目录";
        if (!state) state = states[task->state];
        if (task->updates && task->total)
            snprintf(progress, sizeof(progress), "%s · 新章 %zu / %zu", state, task->done, task->total);
        else if (task->updates) snprintf(progress, sizeof(progress), "%s · %s", state,
                                         task->state == KL_DOWNLOAD_COMPLETE ? "暂无新章" : "下载新章");
        else if (task->window && task->total)
            snprintf(progress, sizeof(progress), "%s · 第 %zu–%zu 章 · %zu/%zu", state,
                     task->first + 1, task->first + task->total, task->done, task->total);
        else if (task->window) snprintf(progress, sizeof(progress), "%s · 补齐 %zu 章", state, task->window);
        else if (task->verify && task->total) snprintf(progress, sizeof(progress), "%s · 待检查 %zu 章", state, task->total);
        else if (task->total) snprintf(progress, sizeof(progress), "%s · %zu / %zu 章", state, task->done, task->total);
        else if (task->done) snprintf(progress, sizeof(progress), "%s · 已缓存 %zu 章", state, task->done);
        else snprintf(progress, sizeof(progress), "%s", state);
        rounded(p, row, radius, 245);
        if (kl_core_font_size(p->font, kl_core_ui_text_size(w, 32)) || kl_ellipsized_label(p, title, task->title, 0, 25) ||
            kl_core_font_size(p->font, kl_core_ui_text_size(w, 26)) || kl_ellipsized_label(p, status, progress, 0, 68)) return -1;
        int retry = task->state == KL_DOWNLOAD_FAILED;
        if (retry) rounded(p, button, radius, 39);
        else outline(p, button, radius, 166);
        const char *action = kl_download_partial(task) && task->state == KL_DOWNLOAD_COMPLETE ? "再次检查" : actions[task->state];
        if (label(p, button, action, 1, retry ? 255 : 28)) return -1;
        if (task->total) {
            int height = kl_core_ui_unit(w, 9);
            kl_core_ui_box bar = {status.x, row.y + row.h - kl_core_ui_unit(w, 18) - height, status.w, height};
            rounded(p, bar, height / 2, 219);
            bar.w = (int)((size_t)bar.w * task->done / task->total);
            if (bar.w) rounded(p, bar, height / 2, 58);
        }
    }
    if (pages == 1) return 0;
    char indicator[40];
    snprintf(indicator, sizeof(indicator), "%zu / %zu", ui->downloads_page + 1, pages);
    return label(p, g.back, indicator, 1, 63) ||
           (ui->downloads_page && label(p, g.previous, "上一页", 1, 25)) ||
           (ui->downloads_page + 1 < pages && label(p, g.next, "下一页", 1, 25));
}

static void close_downloads(library *ui) {
    ui->downloads_open = 0;
    if (!ui->detail_book) return;
    if (ui->pending == IDLE) request_shelf_details(ui);
    else ui->detail_needs_refresh = 1;
}

typedef struct { kl_core_ui_box back, title, field, paste, match, hint, add; } link_geometry;

static link_geometry arrange_link(geometry g) {
    int w = g.width, inset = kl_core_ui_unit(w, 48), top = g.header + kl_core_ui_unit(w, 40);
    int content = w - 2 * inset, height = kl_core_ui_unit(w, 64), gap = kl_core_ui_unit(w, 14);
    int field = kl_core_ui_unit(w, 82), actions = top + field + gap, half = (content - gap) / 2;
    return (link_geometry){
        .back = {inset, kl_core_ui_unit(w, 13), kl_core_ui_unit(w, 144), height},
        .title = {0, 0, w, g.header},
        .field = {inset, top, content, field},
        .paste = {inset, actions, half, height},
        .match = {w - inset - half, actions, half, height},
        .hint = {inset, actions + height + gap, content, height},
        .add = {inset, g.height - kl_core_ui_unit(w, 105), content, height},
    };
}

static int draw_link_header(painter *p, geometry g, link_geometry panel, const char *title) {
    fill(p, (kl_core_ui_box){0, g.header, g.width, 1}, 213);
    return kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 36)) || label(p, panel.title, title, 1, 24) ||
           kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 28)) || app_row(p, panel.back, "‹ 返回", NULL, 0);
}

static int draw_link_entry(painter *p, geometry g, const library *ui) {
    link_geometry panel = arrange_link(g);
    const char *tip = ui->notice ? ui->notice : "可从 inbox/book-link.txt 读取复制的链接";
    if (draw_link_header(p, g, panel, "书籍链接") ||
        kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 30)) ||
        draw_search_field(p, panel.field, ui->link.entry.text, "输入 HTTP 或 HTTPS 书籍链接") ||
        app_row(p, panel.paste, "粘贴链接", NULL, 0) ||
        app_row(p, panel.match, ui->pending == LINK_DETAIL ? "正在匹配…" : "匹配书源", NULL, ui->pending != LINK_DETAIL) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(p->w, 26)) ||
        kl_ellipsized_label(p, panel.hint, tip, 0, 63)) return -1;
    if (!ui->link.keyboard) return 0;
    return kl_core_text_keyboard_render_with_options(&ui->link.entry, p->font, p->c, p->w, p->h, p->s, "识别",
            KL_CORE_TEXT_KEYBOARD_DAV | (ui->link.upper ? KL_CORE_TEXT_KEYBOARD_UPPER : 0));
}

static int draw_link_preview(painter *p, geometry g, const library *ui) {
    link_geometry panel = arrange_link(g);
    int w = g.width, x = panel.field.x, y = panel.field.y, end = w - x;
    int cover_width = kl_core_ui_unit(w, 148);
    kl_core_ui_box cover = {x, y, cover_width, cover_width * 3 / 2};
    if (draw_link_header(p, g, panel, "图书详情")) return -1;
    int has_cover = ui->book_cover[0] && draw_cached_cover(p, cover, kl_core_ui_unit(w, 12), ui, ui->book_cover, 0);
    int title_x = has_cover ? cover.x + cover.w + kl_core_ui_unit(w, 27) : x;
    int title_h = kl_core_ui_unit(w, 116), meta_h = kl_core_ui_unit(w, 43);
    kl_core_ui_box title = {title_x, y, end - title_x, title_h};
    kl_core_ui_box author = {title_x, y + title_h, title.w, meta_h};
    kl_core_ui_box source = {title_x, author.y + meta_h, title.w, meta_h};
    char details[353];
    snprintf(details, sizeof(details), "%s · %ld 章", ui->book_source_name, ui->link.chapters);
    int intro_y = y + (has_cover ? cover.h : title_h + 2 * meta_h) + kl_core_ui_unit(w, 19);
    kl_core_ui_box intro = {x, intro_y, end - x, meta_h};
    int bottom = panel.add.y - kl_core_ui_unit(w, 55), intro_top = intro.y + intro.h;
    kl_core_ui_box body = {x, intro_top, intro.w, bottom - intro_top};
    kl_core_ui_box status = {x, bottom, intro.w, panel.add.y - bottom};
    const char *action = ui->pending == ADD ? "正在加入…" : ui->link.on_shelf ? "已在书架" : "加入书架";
    return kl_core_font_size(p->font, kl_core_ui_text_size(w, 44)) || wrapped(p, title, ui->book_title, 2, 24) ||
           kl_core_font_size(p->font, kl_core_ui_text_size(w, 29)) ||
           kl_ellipsized_label(p, author, ui->book_author[0] ? ui->book_author : "作者未标注", 0, 63) ||
           kl_ellipsized_label(p, source, details, 0, 69) ||
           label(p, intro, "简介", 0, 30) ||
           (body.h > 0 && wrapped(p, body, ui->book_intro[0] ? ui->book_intro : "暂无简介", 12, 50)) ||
           label(p, status, ui->pending == ADD ? NULL : ui->notice, 1, 58) ||
           app_row(p, panel.add, action, NULL, !ui->link.on_shelf && ui->pending == IDLE);
}

static kl_core_ui_box cancel_cloud_open_box(geometry g) {
    int width = kl_core_ui_unit(g.width, 236), height = kl_core_ui_unit(g.width, 62);
    return (kl_core_ui_box){(g.width - width) / 2, (g.height + kl_shelf_bar_height(g.width)) / 2 + height, width, height};
}

#include "library_tools.h"

void kl_confirm_app_update(void) {
    if (!getenv("KL_UPDATE_TRIAL")) return;
    if (!rename("/var/local/kindle-legado/update.testing", "/var/local/kindle-legado/update.passed"))
        unsetenv("KL_UPDATE_TRIAL");
}

/* All library pages share one content viewport. Only the controls and
   full-screen scenes use physical coordinates. Sleep may still reuse
   only an unobscured bookshelf, never settings or an input field. */
static int present_library(library *ui, kl_core_eink *display, painter *screen_page, unsigned intent) {
    return kl_shelf_controls_draw(&ui->controls, screen_page, time(NULL)) ||
           kl_core_eink_present(display, intent, 0) ? -1 : 0;
}

static int draw(library *ui, kl_core_font *font, kl_core_eink *display, geometry g, int scene) {
    ui->shelf_visible = ui->controls_visible = 0;
    ui->controls.panel_bottom = 0;
    if (ui->comments.active) return kl_comments_draw(&ui->comments, font, display, 0, 0);
    painter full = {kl_core_eink_draw_page(display), g.width, (int)display->yres, (int)display->line_length, font};
    if (!full.c) return -1;
    int search_edit = ui->search_edit;
    ui->search_edit = 0;
    unsigned intent = KL_CORE_EINK_UI | (scene ? KL_CORE_EINK_SCENE_UI : 0);
    if (opening_book(ui->pending))
        return kl_draw_loading(&full) ||
               app_row(&full, cancel_cloud_open_box(g), "取消", NULL, 0) ||
               kl_core_eink_present(display, intent, 0) ? -1 : 0;
    if (ui->pending == APPLY_SWITCH || (ui->pending == ADD && ui->open_after_add))
        return kl_draw_loading(&full) || kl_core_eink_present(display, intent, 0) ? -1 : 0;
    ui->controls_visible = 1;
    painter p = full;
    p.c += (size_t)kl_shelf_bar_height(g.width) * p.s;
    p.h = g.height;
    if ((search_edit == KL_KEYBOARD_STRIP || search_edit == KL_KEYBOARD_FIELD) &&
        !scene && !ui->controls.open && display->render_buffer && display->shown_buffer) {
        memcpy(full.c, kl_core_eink_show_page(display), (size_t)full.s * full.h);
        return draw_search_edit(search_edit, ui, display, &p, g);
    }
    fill(&p, (kl_core_ui_box){0, 0, g.width, g.height}, 255);
    if (ui->tools.page) return draw_tools(&p, g, ui) ||
        present_library(ui, display, &full, intent | (editing_tool(ui->tools.page) ? KL_CORE_EINK_TEXT_ENTRY : 0));
    if (ui->importing == IMPORT_LINK) return draw_link_entry(&p, g, ui) ||
        present_library(ui, display, &full, intent | (ui->link.keyboard ? KL_CORE_EINK_TEXT_ENTRY : 0));
    if (ui->importing == IMPORT_ANDROID_BOOKS) return draw_android_books(&p, g, ui) ||
        present_library(ui, display, &full, intent);
    if (ui->link.preview) return draw_link_preview(&p, g, ui) || present_library(ui, display, &full, intent);
    if (ui->batch.stage != BATCH_CLOSED) return draw_batch_switch(&p, g, ui) || present_library(ui, display, &full, intent);
    if (ui->downloads_open) return draw_downloads(&p, g, ui) || present_library(ui, display, &full, intent);
    if (ui->shelf_search) return draw_shelf_search(&p, g, ui) || present_library(ui, display, &full, intent | KL_CORE_EINK_TEXT_ENTRY);
    if (ui->detail_book) return (ui->cover_picker ? draw_cover_picker(&p, g, ui) : draw_shelf_details(ui, &p, g)) ||
                                (ui->catalog.visible && draw_catalog_refresh(&p, g, ui)) || present_library(ui, display, &full, intent);
    if (draw_library_tabs(&p, g, ui->view, ui->settings_page != APP_CLOSED)) return -1;
    if (ui->settings_page != APP_CLOSED) {
        if (ui->dav_refresh) intent |= KL_CORE_EINK_CLEAR_UI;
        else if (ui->dav_field >= 0) intent |= KL_CORE_EINK_TEXT_ENTRY;
        if (draw_app_settings(&p, g, ui) ||
            (ui->sync_message[0] && draw_sync_panel(&p, g, ui)) ||
            present_library(ui, display, &full, intent)) return -1;
        ui->dav_refresh = 0;
        printf("app_settings=%d\n", ui->settings_page);
        return 0;
    }
    int margin = kl_core_ui_unit(g.width, 44);
    kl_core_ui_box status = {margin, g.header, g.width - 2 * margin, g.status};
    if (can_retry_batch(ui)) {
        status.w = g.retry.x - 2 * margin;
        outline(&p, g.retry, g.retry.h / 2, 175);
    }
    if (kl_core_font_size(font, kl_core_ui_text_size(g.width, 30)) ||
        (ui->view != SHELF && label(&p, status, ui->notice, 0, 70)) ||
        (can_retry_batch(ui) && label(&p, g.retry, ui->search_remaining ? "搜索剩余书源" :
            ui->search_resume[0] ? "重试失败书源" : "重试本批", 1, 32))) return -1;
    if (ui->view == SHELF) {
        if (draw_shelf(ui, &p, g)) return -1;
        if (ui->importing != IMPORT_HIDDEN && draw_import_panel(&p, g, ui)) return -1;
        if (ui->choosing_columns && draw_column_panel(&p, g, ui->columns, ui->shelf_cache->list_view)) return -1;
        if (ui->shelf_panel != SHELF_PANEL_CLOSED && ui->group_panel == GROUP_CLOSED &&
            draw_shelf_panel(&p, g, ui)) return -1;
        if (ui->group_panel != GROUP_CLOSED && draw_group_panel(&p, g, ui)) return -1;
        if (ui->managed_book && draw_book_actions(&p, g, ui)) return -1;
        if (ui->catalog.visible && draw_catalog_refresh(&p, g, ui)) return -1;
        if ((ui->sync_book || ui->sync_message[0]) && draw_sync_panel(&p, g, ui)) return -1;
        ui->shelf_visible = ui->importing == IMPORT_HIDDEN && !ui->choosing_columns &&
            ui->shelf_panel == SHELF_PANEL_CLOSED && ui->group_panel == GROUP_CLOSED &&
            !ui->managed_book && !ui->catalog.visible && !ui->sync_book && !ui->sync_message[0];
    } else if (ui->view == SEARCH) {
        search_geometry search = arrange_search(g, ui->source[0] != '\0');
        int radius = kl_core_ui_unit(g.width, 12);
        rounded(&p, search.manage, radius, 234);
        rounded(&p, search.link, radius, 234);
        if (search.test.w) rounded(&p, search.test, radius, 234);
        if (draw_search_field(&p, search.query, ui->entry.text, "输入书名") ||
            kl_ellipsized_label(&p, search.scope, ui->source_name[0] ? ui->source_name : "全部启用书源", 0, 68) ||
            (search.reset.w && label(&p, search.reset, "搜全部", 1, 26)) ||
            (search.test.w && label(&p, search.test, ui->pending == TEST_SOURCE ? "取消测试" : "测试书源", 1, 26)) ||
            label(&p, search.link, "书籍链接", 1, 26) ||
            icon_label(&p, search.manage, ICON_SOURCES, kl_core_ui_unit(g.width, 28), "书源管理", 26)) return -1;
        if (!ui->keyboard && ui->source_test.visible && draw_source_test(&p, g, search, ui)) return -1;
        if (ui->keyboard && kl_core_text_keyboard_render(&ui->entry, font, p.c, p.w, p.h, p.s, "搜索")) return -1;
    } else if (ui->view == DETAIL) {
        char subtitle[528];
        book_subtitle(subtitle, sizeof(subtitle), ui->book_source_name, ui->book_author);
        if (label(&p, (kl_core_ui_box){margin, g.top, g.width - 2 * margin, g.row}, ui->book_title, 0, 0) ||
            label(&p, (kl_core_ui_box){margin, g.top + g.row, g.width - 2 * margin, g.row / 2}, subtitle, 0, 80) ||
            wrapped(&p, (kl_core_ui_box){margin, g.top + 2 * g.row, g.width - 2 * margin, g.height - g.top - 4 * g.row},
                    ui->book_intro, 12, 40) || label(&p, g.back, "返回结果", 1, 0)) return -1;
        if (ui->book_toc[0] && (label(&p, g.previous, "加入书架", 1, 0) ||
                               label(&p, g.next, "加入并阅读", 1, 0))) return -1;
        if (ui->pending == IDLE && kl_review_supported(ui->book_url)) {
            kl_core_ui_box reviews = book_review_button(g);
            outline(&p, reviews, reviews.h / 2, 178);
            if (label(&p, reviews, "查看书评", 1, 22)) return -1;
        }
    } else {
        int start = g.top;
        if (ui->view == SOURCES) {
            if (draw_source_toolbar(&p, g, ui, margin)) return -1;
            start += g.row;
        }
        size_t visible = ui->view == SOURCES ? ROWS_PER_PAGE - 1 : ROWS_PER_PAGE;
        for (size_t row = 0; row < visible && ui->page * visible + row < ui->rows.count; row++) {
            const item *entry = &ui->rows.items[ui->page * visible + row];
            int y = start + (int)row * g.row;
            int body = ui->view == SOURCES ? g.width * 3 / 4 : g.width;
            if (ui->view == SWITCH_TOC && ui->page * visible + row == ui->suggested)
                fill(&p, (kl_core_ui_box){margin / 2, y, g.width - margin, g.row}, 224);
            char subtitle[528];
            book_subtitle(subtitle, sizeof(subtitle), entry->source_name, entry->author);
            kl_core_ui_box subline = {margin, y + g.row / 2, body - 2 * margin, g.row / 2};
            kl_core_ui_box name = {margin, y, subline.w, g.row / 2};
            if (ui->view == SOURCES && (entry->source_rules & (SOURCE_PARAGRAPH | SOURCE_CHAPTER))) {
                unsigned normal = kl_core_font_current_size(p.font);
                int gap = kl_core_ui_unit(g.width, 10), width = kl_core_ui_unit(g.width, 84);
                if (kl_core_font_size(p.font, kl_core_ui_text_size(g.width, 26))) return -1;
                for (unsigned flag = SOURCE_CHAPTER; flag >= SOURCE_PARAGRAPH; flag >>= 1) {
                    if (!(entry->source_rules & flag)) continue;
                    kl_core_ui_box badge = {name.x + name.w - width, y + gap / 2, width, name.h - gap};
                    rounded(&p, badge, gap, 39);
                    if (label(&p, badge, flag == SOURCE_CHAPTER ? "章评" : "段评", 1, 255)) return -1;
                    name.w -= width + gap;
                }
                if (kl_core_font_size(p.font, normal)) return -1;
            }
            if (kl_ellipsized_label(&p, name, entry->name, 0, 0)) return -1;
            if (ui->view == SOURCES) {
                snprintf(subtitle,sizeof(subtitle),"%s%s%s · %s",entry->check ? entry->check : "",
                         entry->check ? " · " : "",entry->source_name,entry->author);
            }
            int detail = ui->view == SOURCES && !entry->source_name[0] ? draw_source_rules(&p, subline, entry->source_rules) :
                         label(&p, subline, subtitle, 0, 95);
            if (detail) return -1;
            if (ui->view == SOURCES) {
                kl_core_ui_box button = {body + margin / 4, subline.y, g.width - body - margin, subline.h - 3};
                if (ui->source_mode != SOURCE_BROWSE) {
                    int size = kl_core_ui_unit(g.width, 39);
                    kl_core_ui_box box = {button.x + (button.w - size) / 2, y + (g.row - size) / 2, size, size};
                    outline(&p, box, kl_core_ui_unit(g.width, 8), entry->selected ? 32 : 167);
                    if (entry->selected) {
                        rounded(&p, box, kl_core_ui_unit(g.width, 8), 32);
                        int inset = size / 5;
                        draw_library_icon(&p, (kl_core_ui_box){box.x + inset, box.y + inset, size - 2 * inset, size - 2 * inset},
                                          ICON_DONE, 255);
                    }
                } else {
                    outline(&p, button, button.h / 2, 185);
                    if (label(&p, (kl_core_ui_box){button.x, y, button.w, g.row / 2},
                          "编辑规则", 1, 42) ||
                        label(&p, button, entry->enabled ? "停用" : "启用", 1, 0)) return -1;
                }
            }
            fill(&p, (kl_core_ui_box){margin, y + g.row - 1, g.width - 2 * margin, 1}, 195);
        }
        if (ui->page && label(&p, g.previous, "上一页", 1, 0)) return -1;
        const char *next = (ui->page + 1) * visible < ui->rows.count ? "下一页" : can_search_more(ui) ?
                           (ui->search_retry > ui->search_page && !ui->search_preview ? "重试搜索" : "继续搜索") : NULL;
        if (next && label(&p, g.next, next, 1, 0)) return -1;
        if (ui->view == RESULTS) {
            const char *back = ui->pending != FIND ? "返回搜书" : ui->search_preview ? "停止搜索" :
                               ui->search_page || ui->search_remaining ? "取消加载" : "取消搜索";
            if (label(&p, g.back, back, 1, 0)) return -1;
        }
        if (ui->view == SOURCES && (label(&p, g.back, ui->source_mode == SOURCE_BROWSE ? "返回搜书" : "退出多选", 1, 0) ||
            (ui->source_mode == SOURCE_CONFIRM && draw_source_delete(&p, g, ui)))) return -1;
        if (ui->view >= SWITCH_SOURCES &&
            label(&p, g.back, ui->pending != IDLE ? "取消" : ui->view == SWITCH_TOC ? "返回选源" : "返回书架", 1, 0)) return -1;
        if (!ui->rows.count && !ui->notice &&
            label(&p, (kl_core_ui_box){margin, start, g.width - 2 * margin, g.row},
                  ui->view == SOURCES ? "暂无书源" :
                  ui->view == SWITCH_SOURCES ? "暂无可换用的书源" : "没有匹配的书", 0, 70)) return -1;
    }
    if (ui->view == SOURCES && ui->importing == IMPORT_WIFI && draw_import_panel(&p, g, ui)) return -1;
    if (ui->group_panel == GROUP_EDITOR || (ui->view == SEARCH && ui->keyboard)) intent |= KL_CORE_EINK_TEXT_ENTRY;
    if (present_library(ui, display, &full, intent)) return -1;
    if (ui->refresh_shelf_footer) {
        ui->refresh_shelf_footer = 0;
        if (ui->view == SHELF && display->driver == KL_CORE_DRIVER_MTK) {
            // The old switch-page label can linger after the fast waveform.
            kl_core_rect footer = {.top = kl_shelf_bar_height(g.width) + g.back.y, .left = g.back.x, .width = g.back.w, .height = g.back.h};
            if (kl_core_eink_refresh_now(display, &footer, KL_CORE_WF_GC16)) return -1;
        }
    }
    static const char *const names[] = {"shelf", "sources", "search", "results", "detail", "switch_sources", "switch_toc"};
    printf("library=%s rows=%zu pending=%d\n", names[ui->view], ui->rows.count, ui->pending != IDLE);
    if (ui->view == SHELF) printf("shelf columns=%d page=%zu layout=%s visible=%zu search=%d\n", ui->columns,
        ui->page + 1, ui->shelf_cache->list_view ? "list" : "grid", ui->visible_count, ui->shelf_cache->query[0] != '\0');
    return 0;
}

static void page(library *ui, geometry g, int direction) {
    if (ui->tools.page || ui->link.preview || ui->importing == IMPORT_LINK || ui->importing == IMPORT_WIFI) return;
    if (ui->importing == IMPORT_ANDROID_BOOKS) {
        android_book_browser *browser = &ui->android_books;
        if (ui->pending != IDLE) return;
        if (direction < 0 && browser->offset >= browser->page_size) {
            browser->offset -= browser->page_size;
        } else if (direction > 0 && browser->offset + browser->page_size < browser->total) {
            browser->offset += browser->page_size;
        } else return;
        request_android_books(ui, ANDROID_BOOKS_LIST);
        return;
    }
    if (ui->batch.stage != BATCH_CLOSED) {
        size_t capacity = arrange_batch_switch(g).capacity;
        if (direction < 0 && ui->batch.page) ui->batch.page--;
        if (direction > 0 && (ui->batch.page + 1) * capacity < batch_switch_rows(&ui->batch)) ui->batch.page++;
        return;
    }
    if (ui->downloads_open) {
        size_t capacity = arrange_downloads(g).capacity;
        if (direction < 0 && ui->downloads_page) ui->downloads_page--;
        if (direction > 0 && (ui->downloads_page + 1) * capacity < ui->downloads->count) ui->downloads_page++;
        return;
    }
    if (ui->catalog.visible) return;
    if (ui->shelf_search) return;
    if (ui->detail_book) {
        if (ui->cover_writing || (ui->detail_manage && !ui->cover_picker)) return;
        if (ui->cover_picker) {
            if (direction < 0 && ui->cover_page) ui->cover_page--;
            if (direction > 0 && (ui->cover_page + 1) * WALLPAPER_ROWS < ui->cover_files.count) ui->cover_page++;
        } else {
            if (direction < 0 && ui->detail_page) ui->detail_page--;
            if (direction > 0 && ui->detail_page + 1 < ui->detail_pages) ui->detail_page++;
        }
        return;
    }
    if (ui->settings_page == APP_WALLPAPER_PICK) {
        if (direction < 0 && ui->wallpaper_page) ui->wallpaper_page--;
        if (direction > 0 && (ui->wallpaper_page + 1) * WALLPAPER_ROWS < ui->wallpaper_files.count)
            ui->wallpaper_page++;
        return;
    }
    if (ui->settings_page != APP_CLOSED || ui->sync_book || ui->sync_message[0] || ui->managed_book ||
        ui->choosing_columns || ui->group_panel != GROUP_CLOSED || ui->shelf_panel != SHELF_PANEL_CLOSED ||
        ui->importing != IMPORT_HIDDEN ||
        ui->pending == REMOVE || ui->pending == CLEAR_OFFLINE || ui->pending == DELETE_SOURCES ||
        ui->source_mode == SOURCE_CONFIRM) return;
    if (direction < 0 && ui->page) ui->page--;
    if (direction <= 0) return;
    size_t visible = ui->view == SOURCES ? ROWS_PER_PAGE - 1 : ROWS_PER_PAGE;
    size_t end = (ui->page + 1) * visible;
    if (ui->view == SHELF) {
        shelf_grid grid = arrange_shelf(g, ui);
        if (grid.offset + grid.capacity < ui->visible_count) ui->page++;
        return;
    }
    if (end < ui->rows.count) ui->page++;
    else if (can_search_more(ui)) search_page(ui, ui->search_page + 1);
}


static void tap_shelf_search(library *ui, geometry g, int x, int y) {
    shelf_search_geometry panel = arrange_shelf_search(g);
    kl_core_text_keyboard_action action = kl_core_text_keyboard_hit(&ui->shelf_entry, g.width, g.height, x, y);
    int had_notice = ui->notice != NULL;
    ui->notice = NULL;
    if (hit(panel.cancel, x, y) || action.kind == KL_CORE_TEXT_KEYBOARD_HIDE) ui->shelf_search = 0;
    else if (hit(panel.clear, x, y)) kl_core_text_input_clear(&ui->shelf_entry);
    else if (action.kind == KL_CORE_TEXT_KEYBOARD_SUBMIT) {
        if (kl_core_text_input_confirm(&ui->shelf_entry) < 0) { ui->notice = "请先选择候选字"; return; }
        const char *query = kl_core_text_input_query(&ui->shelf_entry);
        query += strspn(query, " ");
        size_t length = strlen(query);
        while (length && query[length - 1] == ' ') length--;
        ui->shelf_search = 0;
        if (strlen(ui->shelf_cache->query) != length || memcmp(ui->shelf_cache->query, query, length)) {
            memcpy(ui->shelf_cache->query, query, length);
            ui->shelf_cache->query[length] = '\0';
            ui->page = 0;
            clear_shelf_selection(ui);
        }
    } else ui->search_edit = kl_core_text_keyboard_edit(&ui->shelf_entry, action);
    if (ui->search_edit < 0) ui->notice = "请检查拼音或字数";
    if (had_notice) ui->search_edit = 0;
}

static void close_cover_picker(library *ui) {
    ui->cover_picker = 0;
    ui->cover_notice = NULL;
    kl_wallpaper_list_close(&ui->cover_files);
}

static void tap_cover_picker(library *ui, geometry g, int x, int y) {
    if (ui->cover_writing) return;
    app_geometry panel = arrange_app(g);
    if (hit(panel.back, x, y)) close_cover_picker(ui);
    else if (kl_cover_is_custom(ui->detail_book->cover_file) && hit(cover_reset_button(ui, panel, g.width), x, y))
        edit_shelf_cover(ui, NULL);
    else if (hit(panel.rows[5], x, y)) {
        kl_core_ui_box pager = panel.rows[5];
        int third = pager.w / 3;
        if (x < pager.x + third) page(ui, g, -1);
        else if (x >= pager.x + 2 * third) page(ui, g, 1);
    } else {
        size_t offset = ui->cover_page * WALLPAPER_ROWS;
        for (size_t i = 0; i < WALLPAPER_ROWS && offset + i < ui->cover_files.count; i++) {
            if (!hit(panel.rows[i], x, y)) continue;
            edit_shelf_cover(ui, ui->cover_files.files[offset + i].name);
            break;
        }
    }
}

static void remove_from_group(library *ui, const item *single);

static void open_detail_cover(library *ui) {
    kl_cover_scan(ui->inbox, &ui->cover_files);
    ui->cover_notice = NULL;
    ui->cover_page = 0;
    ui->cover_picker = 1;
}

static void back_detail_management(library *ui) {
    if (ui->managed_book) {
        cancel_book_management(ui);
        ui->confirm_cache = ui->confirm_remove = 0;
    } else if (ui->pending != SET_SHELF_REFRESH) {
        ui->detail_manage = 0;
        if (!ui->show_resume && !ui->detail_intro_checked && ui->pending == IDLE)
            request_shelf_intro(ui);
    }
}

static void tap_detail_management(library *ui, geometry g, kl_core_ui_box back, int x, int y) {
    item *book = ui->detail_book;
    if (ui->managed_book) {
        book_action_panel modal = arrange_book_actions(g, ui);
        if (hit(modal.cancel, x, y) || hit(back, x, y)) back_detail_management(ui);
        else if (ui->exporting_cache) {
            if (ui->pending == IDLE && !ui->cache_export_file[0]) {
                if (hit(modal.clear, x, y)) export_cached_book(ui, "txt");
                else if (hit(modal.remove, x, y)) export_cached_book(ui, "epub");
            }
        } else if (hit(modal.clear, x, y)) {
            int remove = ui->confirm_remove;
            close_shelf_details(ui);
            ui->confirm_cache = !remove;
            if (remove) remove_book(ui, 0);
            else if (!strcmp(book->source, KL_LOCAL_SOURCE)) remove_book(ui, 1);
            else clear_offline_cache(ui);
        }
        return;
    }
    detail_management panel = arrange_detail_management(g, ui);
    if (hit(back, x, y)) back_detail_management(ui);
    else if (hit(panel.rows[DETAIL_COVER], x, y)) open_detail_cover(ui);
    else if (hit(panel.rows[DETAIL_REFRESH], x, y)) start_catalog_refresh(ui, book);
    else if (hit(panel.rows[DETAIL_BATCH], x, y)) {
        if (ui->pending != IDLE && ui->pending != SHELF_DETAIL_INTRO) return;
        char request[168];
        snprintf(request, sizeof(request), "{\"op\":\"set_shelf_refresh\",\"id\":\"%s\",\"binding\":\"%s\",\"skip\":%s}",
                 book->id, book->binding, book->skip_shelf_refresh ? "false" : "true");
        enqueue(ui, SET_SHELF_REFRESH, NULL, request);
        ui->cover_notice = ui->pending == SET_SHELF_REFRESH ? "正在保存…" : "保存失败，请重试";
    } else if (hit(panel.rows[DETAIL_UNGROUP], x, y)) {
        close_shelf_details(ui);
        remove_from_group(ui, book);
    } else if (hit(panel.rows[DETAIL_SOURCE], x, y)) {
        close_shelf_details(ui);
        begin_switch(ui, book->id);
    } else if (hit(panel.rows[DETAIL_UPLOAD], x, y)) {
        close_shelf_details(ui);
        transfer_book(ui, book);
    } else if (hit(panel.rows[DETAIL_EXPORT], x, y) || hit(panel.rows[DETAIL_CLEAR], x, y) ||
               hit(panel.rows[DETAIL_REMOVE], x, y)) {
        if (ui->pending == SHELF_DETAIL_INTRO) cancel(ui);
        ui->managed_book = book;
        snprintf(ui->managed_source, sizeof(ui->managed_source), "%s", ui->detail_source);
        ui->exporting_cache = hit(panel.rows[DETAIL_EXPORT], x, y);
        ui->cache_export_file[0] = ui->cache_export_message[0] = '\0';
        ui->confirm_remove = hit(panel.rows[DETAIL_REMOVE], x, y);
        ui->confirm_cache = !ui->exporting_cache;
    }
}

static void tap_shelf_details(library *ui, geometry g, int x, int y) {
    if (ui->pending == SET_SHELF_REFRESH || ui->pending == RESTORE_POSITION) return;
    item *book = ui->detail_book;
    int online = catalog_eligible(book);
    shelf_detail_geometry panel = detail_panel(g, online, ui);
    if (ui->detail_manage) {
        tap_detail_management(ui, g, panel.back, x, y);
        return;
    }
    if (hit(panel.back, x, y)) {
        close_shelf_details(ui);
        return;
    }
    if (hit(panel.read, x, y)) {
        close_shelf_details(ui);
        open_row(ui, book, 0);
        return;
    }
    if (repairing_art(ui->pending)) {
        if (hit(panel.art_action, x, y)) {
            ui->art.full = 0;
            finish_art_repair(ui, "已取消补图");
        }
        return;
    }
    if (hit(panel.art_action, x, y)) {
        if (ui->pending != IDLE && ui->pending != SHELF_DETAIL_INTRO) return;
        ui->art.next = 0;
        ui->art.changed = ui->art.failed = 0;
        ui->art.notice = ui->cover_notice = NULL;
        if (ui->art.partial) request_detail_scan(ui, 1);
        else next_art_target(ui);
        return;
    }
    if (ui->resume_text[0] && hit(panel.intro, x, y)) {
        detail_tabs tabs = arrange_detail_tabs(panel.intro, g.width);
        if (hit(tabs.resume, x, y) || hit(tabs.intro, x, y)) {
            ui->show_resume = hit(tabs.resume, x, y);
            ui->detail_page = ui->detail_pages = 0;
            ui->cover_notice = NULL;
            if (!ui->show_resume && !ui->detail_intro_checked && ui->pending == IDLE) request_shelf_intro(ui);
            if (ui->show_resume && ui->pending == SHELF_DETAIL_INTRO) cancel(ui);
        } else if (ui->show_resume && ui->resume_token[0] && ui->pending == IDLE &&
                   hit(tabs.action, x, y)) restore_position(ui);
    }
    else if (online && (hit(panel.download_action, x, y) || hit(panel.offline, x, y))) {
        kl_download_task *task = kl_download_track(ui->downloads, download_ref(book), 0);
        size_t chapters = 0;
        if (hit(panel.offline, x, y)) {
            offline_choices choices = arrange_offline(ui, g, panel.offline, task);
            for (size_t i = 0; i < choices.count; ++i) {
                if (hit(choices.buttons[i], x, y)) chapters = choices.counts[i];
            }
            if (!chapters) return;
        }
        if (chapters || !show_download_task(ui, task)) {
            int created = !task;
            if (!task) task = kl_download_track(ui->downloads, download_ref(book), 1);
            int result = kl_download_prepare(ui->downloads, task, chapters);
            if (result) {
                if (created && task) kl_download_forget(ui->downloads, (size_t)(task - ui->downloads->tasks));
                ui->cover_notice = result == KL_DOWNLOAD_NO_SPACE ? KL_DOWNLOAD_SPACE_NOTICE : "无法创建下载任务";
                return;
            }
        }
        size_t index = (size_t)(task - ui->downloads->tasks);
        ui->cover_notice = NULL;
        open_downloads(ui);
        ui->downloads_page = index / arrange_downloads(g).capacity;
    }
    else if (hit(panel.cover, x, y)) open_detail_cover(ui);
    else if (hit(panel.manage, x, y)) {
        ui->detail_manage = 1;
        ui->cover_notice = NULL;
        ui->manual_original_upload = !book->remote_file && !strcmp(book->source, KL_LOCAL_SOURCE) &&
                                     offer_manual_upload(ui->inbox);
    } else if (hit(g.previous, x, y)) page(ui, g, -1);
    else if (hit(g.next, x, y)) page(ui, g, 1);
}

static void key(library *ui, kl_core_text_keyboard_action action) {
    if (action.kind == KL_CORE_TEXT_KEYBOARD_HIDE) ui->keyboard = 0;
    if (action.kind == KL_CORE_TEXT_KEYBOARD_SUBMIT) search(ui);
    ui->search_edit = kl_core_text_keyboard_edit(&ui->entry, action);
    if (ui->search_edit > 0) {
        ui->source_test.visible = 0;
        if (ui->notice) {
            ui->notice = NULL;
            ui->search_edit = 0;
        }
    } else if (ui->search_edit < 0) ui->notice = "请检查拼音或字数";
}

static void submit_group_edit(library *ui, const char *fields, int include_books, const item *single) {
    size_t selected = single ? 1 : include_books ? ui->selected_count : 0;
    size_t capacity = 256 + strlen(fields) + selected * 92;
    if ((include_books && !selected) || capacity > KL_REQUEST_LIMIT) {
        ui->notice = "请分批选择书籍";
        return;
    }
    char *request = malloc(capacity);
    if (!request) { ui->notice = "任务无法启动"; return; }
    size_t offset = (size_t)snprintf(request, capacity, "{\"op\":\"shelf_edit\",\"edit\":{%s", fields);
    if (include_books) {
        offset += (size_t)snprintf(request + offset, capacity - offset, ",\"books\":[");
        size_t added = 0;
        for (size_t i = 0; i < ui->rows.count; i++) {
            const item *entry = &ui->rows.items[i];
            if (single ? entry != single : !entry->selected) continue;
            offset += (size_t)snprintf(request + offset, capacity - offset, "%s{\"id\":\"%s\",\"binding\":\"%s\"}",
                                       added++ ? "," : "", entry->id, entry->binding);
        }
        request[offset++] = ']';
    }
    memcpy(request + offset, "}}", 3);
    enqueue(ui, SHELF_EDIT, "正在保存", request);
    free(request);
}

static void apply_group_edit(library *ui, const char *fields, int include_books) {
    submit_group_edit(ui, fields, include_books, NULL);
}

static void remove_from_group(library *ui, const item *single) {
    const char *group = ui->shelf_cache->group_filter;
    if (shelf_group_index(ui, group) < 0) return;
    char fields[128];
    snprintf(fields, sizeof(fields), "\"action\":\"set_membership\",\"group\":\"%s\",\"present\":false", group);
    submit_group_edit(ui, fields, 1, single);
    if (ui->pending == SHELF_EDIT) ui->removing_from_group = 1;
}

static void edit_group_name(library *ui, int index) {
    kl_core_text_input_init_with_limit(&ui->group_entry, index < 0 ? "" : ui->groups[index].name, 96);
    ui->active_group[0] = '\0';
    if (index >= 0) strcpy(ui->active_group, ui->groups[index].id);
    ui->notice = NULL;
    ui->group_panel = GROUP_EDITOR;
}

static void tap_group_panel(library *ui, geometry g, int x, int y) {
    group_geometry panel = arrange_groups(g);
    if (ui->group_panel == GROUP_EDITOR) {
        kl_core_text_keyboard_action action = kl_core_text_keyboard_hit(&ui->group_entry, g.width, g.height, x, y);
        if (action.kind == KL_CORE_TEXT_KEYBOARD_SUBMIT) {
            const char *name = kl_core_text_input_query(&ui->group_entry);
            char quoted[6 * 97 + 3], fields[sizeof(quoted) + 96];
            if (kl_core_text_input_confirm(&ui->group_entry) < 0 || !*name || strlen(name) > 96 ||
                kl_core_json_quote(name, quoted, sizeof(quoted)) < 0) {
                ui->notice = "请输入分组名并确认候选字";
                return;
            }
            if (ui->active_group[0])
                snprintf(fields, sizeof(fields), "\"action\":\"rename\",\"group\":\"%s\",\"name\":%s", ui->active_group, quoted);
            else snprintf(fields, sizeof(fields), "\"action\":\"create\",\"name\":%s", quoted);
            apply_group_edit(ui, fields, ui->managing && !ui->active_group[0]);
        } else if (action.kind == KL_CORE_TEXT_KEYBOARD_HIDE ||
                   (hit(panel.title, x, y) && x > panel.title.x + panel.title.w - kl_core_ui_unit(g.width, 100))) {
            ui->notice = NULL;
            ui->group_panel = ui->managing ? GROUP_ASSIGN : GROUP_FILTER;
        } else {
            int update = kl_core_text_keyboard_edit(&ui->group_entry, action);
            if (!ui->notice) ui->search_edit = update;
            if (update) ui->notice = update < 0 ? "请检查拼音或字数" : NULL;
        }
        return;
    }
    if (hit(panel.controls[3], x, y) || !hit(panel.box, x, y)) {
        ui->group_panel = GROUP_CLOSED;
        ui->notice = NULL;
        return;
    }
    if (ui->group_panel == GROUP_ACTIONS) {
        int active = shelf_group_index(ui, ui->active_group);
        if (active < 0) ui->group_panel = GROUP_CLOSED;
        else if (hit(panel.rows[0], x, y)) {
            char fields[128];
            snprintf(fields, sizeof(fields), "\"action\":\"set_group_pinned\",\"group\":\"%s\",\"pinned\":%s",
                     ui->active_group, ui->groups[active].pinned ? "false" : "true");
            apply_group_edit(ui, fields, 0);
        } else if (hit(panel.rows[1], x, y)) edit_group_name(ui, active);
        else if (hit(panel.rows[2], x, y)) ui->group_panel = GROUP_DELETE;
        return;
    }
    if (ui->group_panel == GROUP_DELETE || ui->group_panel == GROUP_REMOVE) {
        if (hit(panel.controls[0], x, y)) {
            char fields[96];
            int remove_books = ui->group_panel == GROUP_REMOVE;
            if (remove_books) strcpy(fields, "\"action\":\"remove\"");
            else snprintf(fields, sizeof(fields), "\"action\":\"delete\",\"group\":\"%s\"", ui->active_group);
            apply_group_edit(ui, fields, remove_books);
        }
        return;
    }
    size_t count = ui->group_count + 1;
    size_t offset = ui->group_page * GROUP_ROWS;
    if (hit(panel.controls[0], x, y)) edit_group_name(ui, -1);
    else if (offset && hit(panel.controls[1], x, y)) ui->group_page--;
    else if (offset + GROUP_ROWS < count && hit(panel.controls[2], x, y)) ui->group_page++;
    else for (size_t i = 0; i < GROUP_ROWS && offset + i < count; i++) {
        if (!hit(panel.rows[i], x, y)) continue;
        size_t at = offset + i;
        const char *id = at ? ui->groups[at - 1].id : "";
        int secondary = hit(panel.secondary[i], x, y);
        if (ui->group_panel == GROUP_FILTER && *id && secondary) {
            strcpy(ui->active_group, id);
            ui->group_panel = GROUP_ACTIONS;
        } else if (ui->group_panel == GROUP_FILTER) {
            strcpy(ui->shelf_cache->group_filter, id);
            ui->shelf_panel = SHELF_PANEL_CLOSED;
            ui->page = 0;
            ui->group_panel = GROUP_CLOSED;
        } else if (!*id && ui->shelf_cache->group_filter[0]) {
            remove_from_group(ui, NULL);
        } else {
            char fields[128];
            if (*id) snprintf(fields, sizeof(fields), "\"action\":\"move_to_group\",\"group\":\"%s\"", id);
            else strcpy(fields, "\"action\":\"move_to_group\",\"group\":null");
            apply_group_edit(ui, fields, 1);
        }
        break;
    }
}

static void shelf_preference_path(const char *state, const char *name, char *path, size_t size) {
    int length = snprintf(path, size, "%s/%s", state, name);
    if (length < 0 || (size_t)length >= size) path[0] = '\0';
}

static void tap_shelf_action(library *ui, const shelf_grid *grid, int action) {
    ui->notice = NULL;
    if (action == 0) {
        size_t end = grid->offset + grid->capacity;
        if (end > ui->visible_count) end = ui->visible_count;
        int selected = 1;
        for (size_t i = grid->offset; i < end; i++)
            if ((!ui->tiles[i].book->remote_file || ui->tiles[i].book->cloud_only) &&
                !ui->tiles[i].book->selected) selected = 0;
        for (size_t i = grid->offset; i < end; i++)
            if (!ui->tiles[i].book->remote_file || ui->tiles[i].book->cloud_only)
                ui->tiles[i].book->selected = !selected;
    } else if (ui->selected_count && action == 1) {
        ui->group_page = 0;
        if (!ui->group_count) edit_group_name(ui, -1);
        else ui->group_panel = GROUP_ASSIGN;
    } else if (ui->selected_count && action == 2) {
        apply_group_edit(ui, shelf_all_pinned(ui) ? "\"action\":\"set_pinned\",\"pinned\":false" :
                         "\"action\":\"set_pinned\",\"pinned\":true", 1);
    } else if (ui->selected_count && action == 3) {
        if (ui->shelf_cache->group_filter[0]) remove_from_group(ui, NULL);
        else ui->group_panel = GROUP_REMOVE;
    }
}

static void tap_shelf_panel(library *ui, geometry g, int x, int y) {
    int more = ui->shelf_panel == SHELF_PANEL_MORE;
    group_geometry panel = arrange_group_rows(g, more ? SHELF_MORE_ROWS : GROUP_ROWS);
    if (hit(panel.controls[3], x, y) || !hit(panel.box, x, y)) {
        ui->shelf_panel = SHELF_PANEL_CLOSED;
        ui->notice = NULL;
        return;
    }
    if (more) {
        if (ui->pending != IDLE) return;
        for (int i = 0; i < SHELF_MORE_ROWS; i++) {
            if (!hit(panel.rows[i], x, y)) continue;
            ui->shelf_panel = SHELF_PANEL_CLOSED;
            if (i == 0) start_catalog_refresh(ui, NULL);
            else if (i == 1) open_downloads(ui);
            else if (i == 3) {
                char path[1024];
                shelf_preference_path(ui->state, "shelf-order", path, sizeof(path));
                if (!path[0] || kl_storage_replace_text(path, "manual\n")) { ui->notice = "排序保存失败"; return; }
                ui->shelf_cache->title_order = 2;
                ui->moving = 1;
                ui->move_id[0] = 0;
                ui->notice = "先点要移动的书或分组";
            }
            else if (!kl_core_text_input_init(&ui->shelf_entry, ui->shelf_cache->query)) {
                ui->shelf_search = 1;
                ui->notice = NULL;
                kl_worker_close(&ui->cover_worker);
            }
            break;
        }
        return;
    }
    kl_shelf_cache *cache = ui->shelf_cache;
    if (hit(panel.rows[0], x, y)) {
        ui->notice = NULL;
        ui->group_page = 0;
        ui->group_panel = GROUP_FILTER;
        return;
    }
    if (hit(panel.controls[0], x, y) && shelf_is_filtered(cache)) {
        reset_shelf_filters(ui);
        ui->shelf_panel = SHELF_PANEL_CLOSED;
        return;
    }
    for (int i = 0; i < 3; i++) for (int j = 0; j < shelf_filter_counts[i]; j++) {
        if (!hit(shelf_filter_choice(g, panel.rows[i + 1], i, j), x, y)) continue;
        ui->notice = NULL;
        ui->page = 0;
        if (i == 0) cache->origin_filter = j;
        else if (i == 1) cache->reading_filter = j;
        else if (cache->title_order != j) {
            char path[1024];
            shelf_preference_path(ui->state, "shelf-order", path, sizeof(path));
            if (path[0] && !kl_storage_replace_text(path, j == 2 ? "manual\n" : j ? "title\n" : "recent\n")) cache->title_order = j;
            else ui->notice = "排序保存失败";
        }
        return;
    }
}

static void back_settings(library *ui) {
    ui->settings_notice = NULL;
    if (ui->pending == READ_STATISTICS) cancel(ui);
    if (ui->dav_field >= 0) {
        ui->dav_entry = (kl_core_text_input){0};
        ui->dav_tail[0] = '\0';
        ui->dav_field = -1;
        ui->dav_refresh = 1;
        ui->dav_upper = 0;
        ui->dav_unreadable = 0;
    } else if (ui->settings_page == APP_WALLPAPER_PICK) {
        ui->settings_page = APP_WALLPAPER;
        kl_wallpaper_list_close(&ui->wallpaper_files);
    } else if (ui->settings_page == APP_DAV_CONTENT) {
        ui->settings_page = APP_WEBDAV;
    } else {
        ui->settings_page = ui->settings_page == APP_SETTINGS ? APP_CLOSED : APP_SETTINGS;
    }
}

static void save_wallpaper_settings(library *ui) {
    ui->settings_notice = NULL;
    if (!kl_wallpaper_save(ui->state, &ui->wallpaper)) return;
    kl_wallpaper_load(ui->state, &ui->wallpaper);
    ui->settings_notice = "保存失败";
}

static void tap_wallpaper_settings(library *ui, const app_geometry *panel, int x, int y) {
    kl_wallpaper_settings *settings = &ui->wallpaper;
    if (ui->settings_page == APP_WALLPAPER_PICK) {
        size_t offset = ui->wallpaper_page * WALLPAPER_ROWS;
        for (size_t i = 0; i < WALLPAPER_ROWS && offset + i < ui->wallpaper_files.count; i++) {
            if (!hit(panel->rows[i], x, y)) continue;
            const char *name = ui->wallpaper_files.files[offset + i].name;
            strcpy(settings->fixed, name);
            save_wallpaper_settings(ui);
            return;
        }
        kl_core_ui_box pages = panel->rows[5];
        if (hit(pages, x, y)) {
            int third = pages.w / 3;
            if (x < pages.x + third && ui->wallpaper_page) ui->wallpaper_page--;
            else if (x >= pages.x + 2 * third && offset + WALLPAPER_ROWS < ui->wallpaper_files.count) ui->wallpaper_page++;
        }
        return;
    }
    for (size_t i = 0; i < sizeof(wallpaper_modes) / sizeof(*wallpaper_modes); i++) {
        if (!hit(panel->rows[i], x, y)) continue;
        settings->mode = wallpaper_modes[i];
        save_wallpaper_settings(ui);
        return;
    }
    if (settings->mode != KL_WALLPAPER_COVER && hit(panel->rows[3], x, y)) {
        settings->rotate = !settings->rotate;
        save_wallpaper_settings(ui);
    } else if (settings->mode == KL_WALLPAPER_CUSTOM && !settings->rotate && hit(panel->rows[4], x, y)) {
        kl_wallpaper_scan(ui->inbox, 0, &ui->wallpaper_files);
        ui->wallpaper_page = 0;
        ui->settings_notice = NULL;
        ui->settings_page = APP_WALLPAPER_PICK;
    }
}

static int dav_finish_input(kl_core_text_input *entry, size_t tail) {
    // Credentials keep the literal letters unless the user has chosen a Chinese candidate.
    char literal[KL_CORE_TEXT_INPUT_COMPOSITION_BYTES];
    strcpy(literal, entry->composition);
    return (literal[0] && kl_core_text_input_commit_ascii(entry, literal) < 0) ||
           strlen(kl_core_text_input_query(entry)) + tail > KL_DAV_VALUE_MAX_BYTES;
}

static void dav_place_cursor(library *ui, char *value, size_t cursor) {
    if (strlen(value) > KL_DAV_VALUE_MAX_BYTES) {
        ui->settings_notice = "输入已达长度上限";
        return;
    }
    char saved = value[cursor];
    value[cursor] = '\0';
    int result = kl_core_text_input_set(&ui->dav_entry, value);
    value[cursor] = saved;
    if (result < 0) return;
    strcpy(ui->dav_tail, value + cursor);
    ui->settings_notice = NULL;
}

static void dav_move_cursor(library *ui, int direction) {
    kl_core_text_input next = ui->dav_entry;
    size_t tail = strlen(ui->dav_tail);
    if (direction > 0 && !tail) return;
    if (dav_finish_input(&next, tail)) {
        ui->settings_notice = "输入已达长度上限";
        return;
    }
    char value[KL_DAV_VALUE_MAX_BYTES + 1];
    strcpy(value, kl_core_text_input_query(&next));
    size_t cursor = strlen(value), length = cursor + tail;
    memcpy(value + cursor, ui->dav_tail, tail + 1);
    if (direction < 0) {
        if (!cursor) return;
        do cursor--; while (cursor && ((unsigned char)value[cursor] & 0xc0) == 0x80);
    } else {
        uint32_t character;
        if (kl_core_utf8_next(value, length, &cursor, &character)) return;
    }
    dav_place_cursor(ui, value, cursor);
}

static void dav_tap_preview(library *ui, const app_geometry *panel, kl_core_font *font, geometry g, int x, int y) {
    dav_preview preview;
    if (arrange_dav_preview(ui, panel, font, g.width, g.height, &preview) || !hit(preview.box, x, y)) return;
    size_t row = preview.first + (size_t)(y - preview.box.y) / (size_t)preview.line_height;
    if (row >= preview.rows) {
        dav_place_cursor(ui, preview.text, preview.start[preview.rows]);
        return;
    }
    size_t cursor = preview.start[row], end = preview.start[row + 1];
    int left = preview.box.x;
    while (cursor < end) {
        size_t next = cursor;
        uint32_t cp;
        if (kl_core_utf8_next(preview.text, end, &next, &cp)) return;
        int advance = kl_core_font_advance(font, cp);
        if (advance < 0) return;
        if (x < left + (advance + 1) / 2) break;
        left += advance;
        cursor = next;
    }
    dav_place_cursor(ui, preview.text, cursor);
}

static void dav_keyboard(library *ui, kl_core_text_keyboard_action action) {
    kl_core_text_input next = ui->dav_entry;
    kl_core_text_input *entry = &next;
    size_t tail = strlen(ui->dav_tail);
    int changed = 0;
    switch (action.kind) {
    case KL_CORE_TEXT_KEYBOARD_KEY:
        if (entry->mode == KL_CORE_TEXT_PINYIN &&
            (action.value == '.' || action.value == ',' || (action.value == '\'' && !entry->composition[0]))) {
            char literal[2] = {(char)action.value, '\0'};
            changed = dav_finish_input(entry, tail) ? -1 : kl_core_text_input_commit_ascii(entry, literal);
        } else {
            changed = kl_core_text_input_key(entry, (uint32_t)action.value);
        }
        break;
    case KL_CORE_TEXT_KEYBOARD_SHIFT: ui->dav_upper = !ui->dav_upper; return;
    case KL_CORE_TEXT_KEYBOARD_MODE:
        if (action.value == (size_t)entry->mode) return;
        if (dav_finish_input(entry, tail)) {
            changed = -1;
            break;
        }
        changed = kl_core_text_input_set_mode(entry, (kl_core_text_input_mode)action.value);
        /* Keep the half-width symbols printed on the keys after leaving Pinyin. */
        if (changed >= 0 && (entry->mode == KL_CORE_TEXT_NUMBER || entry->mode == KL_CORE_TEXT_SYMBOL))
            entry->language = KL_CORE_TEXT_ENGLISH;
        break;
    case KL_CORE_TEXT_KEYBOARD_SPACE:
        changed = dav_finish_input(entry, tail) ? -1 : kl_core_text_input_key(entry, ' ');
        break;
    case KL_CORE_TEXT_KEYBOARD_BACKSPACE: changed = kl_core_text_input_delete(entry); break;
    case KL_CORE_TEXT_KEYBOARD_CANDIDATE: changed = kl_core_text_input_choose(entry, action.value); break;
    case KL_CORE_TEXT_KEYBOARD_PREVIOUS: kl_core_text_input_candidate_page(entry, -1); break;
    case KL_CORE_TEXT_KEYBOARD_NEXT: kl_core_text_input_candidate_page(entry, 1); break;
    case KL_CORE_TEXT_KEYBOARD_PASTE: {
        const char *text = kl_core_clipboard_text();
        if (strpbrk(text, "\r\n\t") || strstr(text, "\xe2\x80\xa8") || strstr(text, "\xe2\x80\xa9")) {
            ui->settings_notice = "请粘贴单行文字";
            return;
        }
        changed = dav_finish_input(entry, tail) ? -1 : kl_core_text_input_paste(entry, text);
        break;
    }
    case KL_CORE_TEXT_KEYBOARD_HIDE: back_settings(ui); return;
    case KL_CORE_TEXT_KEYBOARD_SUBMIT: {
        if (dav_finish_input(entry, tail)) {
            ui->settings_notice = "输入已达长度上限";
        } else {
            char value[KL_DAV_VALUE_MAX_BYTES + 1];
            snprintf(value, sizeof(value), "%s%s", kl_core_text_input_query(entry), ui->dav_tail);
            if (ui->dav_unreadable && !value[0]) {
                ui->settings_notice = "请重新填写，或点「清空」后保存";
                return;
            }
            if (ui->dav_field == KL_DAV_USER && strchr(value, ':')) {
                ui->settings_notice = "账号不能包含英文冒号（:）";
                return;
            }
            if (kl_dav_set(ui->inbox, (kl_dav_field)ui->dav_field, value)) {
                ui->settings_notice = ui->dav_field == KL_DAV_URL ? "请检查服务器地址和 WebDAV 配置文件" :
                    "保存失败";
                return;
            }
            char allowed[2];
            int http_disabled = ui->dav_field == KL_DAV_URL && !strncasecmp(value, "http://", 7) &&
                                !kl_dav_get(ui->inbox, KL_DAV_ALLOW_HTTP, allowed, sizeof(allowed)) && allowed[0] != '1';
            ui->auto_sync->last_synced = 0;
            back_settings(ui);
            ui->settings_notice = http_disabled ? "已保存。连接前请打开「允许 HTTP」" : "已保存";
            cancel_background_sync(ui->auto_sync);
            ui->auto_sync->config_check = ui->auto_sync->retry_seconds = 0;
            ui->auto_sync->next = 0;
        }
        return;
    }
    default: return;
    }
    if (changed < 0 || strlen(kl_core_text_input_query(entry)) + tail > KL_DAV_VALUE_MAX_BYTES) {
        ui->settings_notice = "输入无效或已达长度上限";
        return;
    }
    ui->dav_entry = next;
    if (changed) ui->settings_notice = NULL;
}

static int tap_app_settings(library *ui, kl_core_font *font, geometry g, int x, int y) {
    app_geometry panel = arrange_app(g);
    if (ui->settings_page != APP_SETTINGS && hit(panel.back, x, y)) {
        back_settings(ui);
        return 1;
    }
    if (ui->dav_field >= 0) {
        if (y < g.header) return 1;
        for (int i = 0; i < 3; i++) {
            if (!hit(dav_edit_button(&panel, g.width, i), x, y)) continue;
            if (i < 2) dav_move_cursor(ui, i == 0 ? -1 : 1);
            else {
                kl_core_text_input_clear(&ui->dav_entry);
                ui->dav_tail[0] = '\0';
                ui->dav_unreadable = 0;
                ui->settings_notice = NULL;
            }
            return 1;
        }
        kl_core_text_keyboard_action action = kl_core_text_keyboard_hit_with_options(&ui->dav_entry, g.width, g.height, x, y,
                                                                           dav_keyboard_options(ui));
        if (action.kind == KL_CORE_TEXT_KEYBOARD_NONE) dav_tap_preview(ui, &panel, font, g, x, y);
        else dav_keyboard(ui, action);
        return 1;
    }
    if (y < g.header) {
        library_tab tab = tab_at(g, x);
        if (tab == NAV_SETTINGS) back_settings(ui);
        else open_tab(ui, tab);
        return 1;
    }
    if (ui->settings_page == APP_SETTINGS) {
        arrange_settings_home(g, &panel);
        if (hit(panel.rows[6], x, y)) {
            if (ui->pending == IDLE || ui->pending == GET_SHELF) upgrade_request(ui, 0);
            return 1;
        }
        if (hit(panel.rows[5], x, y)) {
            if (ui->pending == IDLE || ui->pending == GET_SHELF) open_words(ui);
            return 1;
        }
        if (hit(panel.rows[3], x, y) || hit(panel.rows[4], x, y)) {
            if (ui->pending != IDLE && ui->pending != GET_SHELF) return 1;
            if (hit(panel.rows[3], x, y)) open_schedule(ui, REFRESH_TIMER);
            else storage_request(ui, "info");
            return 1;
        }
        static const app_page pages[] = {
            APP_WALLPAPER, APP_STATISTICS, APP_WEBDAV,
        };
        for (size_t i = 0; i < sizeof(pages) / sizeof(*pages); i++) {
            if (!hit(panel.rows[i], x, y)) continue;
            ui->settings_page = pages[i];
            if (ui->settings_page == APP_STATISTICS) {
                ui->statistics_day = -1;
                ui->statistics_bar = -1;
                ui->statistics_ranking = 0;
                ui->statistics_all_time = 0;
                ui->statistics_bars = BARS_WEEK;
                refresh_reading_statistics(ui);
            }
            if (ui->settings_page == APP_WALLPAPER) kl_wallpaper_load(ui->state, &ui->wallpaper);
            if (ui->settings_page == APP_WEBDAV) cancel_background_sync(ui->auto_sync);
        }
        return !hit(panel.rows[SETTINGS_ROWS], x, y);
    }
    if (ui->settings_page == APP_STATISTICS) {
        tap_statistics(ui, g, &panel, x, y);
        return 1;
    }
    if (ui->settings_page == APP_WALLPAPER || ui->settings_page == APP_WALLPAPER_PICK)
        tap_wallpaper_settings(ui, &panel, x, y);
    if (ui->settings_page == APP_WEBDAV || ui->settings_page == APP_DAV_CONTENT) {
        int content = ui->settings_page == APP_DAV_CONTENT;
        if (!content) fit_dav_settings(g, &panel);
        int end, first = dav_settings_fields(ui->settings_page, &end);
        for (int i = first; i < end; i++) {
            if (!hit(panel.rows[i - first], x, y)) continue;
            char value[KL_DAV_VALUE_MAX_BYTES + 1] = "";
            int result = kl_dav_get(ui->inbox, (kl_dav_field)i, value, sizeof(value));
            if (result < 0) {
                ui->settings_notice = content ? "同步内容设置读取失败" : "配置读取失败，请检查 inbox/webdav.json";
            } else if (kl_dav_is_toggle((kl_dav_field)i)) {
                int updated = !kl_dav_set(ui->inbox, (kl_dav_field)i, value[0] == '1' ? "0" : "1");
                ui->settings_notice = updated ? NULL : "保存失败";
                if (updated) {
                    ui->auto_sync->last_synced = 0;
                    cancel_background_sync(ui->auto_sync);
                    ui->auto_sync->config_check = ui->auto_sync->retry_seconds = 0;
                    ui->auto_sync->next = 0;
                }
            } else {
                ui->dav_unreadable = result == KL_DAV_INVALID_VALUE ||
                                     kl_core_text_input_init_with_limit(&ui->dav_entry, value, KL_DAV_VALUE_MAX_BYTES);
                if (ui->dav_unreadable)
                    kl_core_text_input_init_with_limit(&ui->dav_entry, "", KL_DAV_VALUE_MAX_BYTES);
                kl_core_text_input_set_mode(&ui->dav_entry, KL_CORE_TEXT_ENGLISH);
                ui->dav_field = i;
                ui->dav_refresh = 1;
                ui->settings_notice = ui->dav_unreadable ? "旧值无法编辑，可重新填写" : NULL;
            }
            return 1;
        }
        if (content) return 1;
        if (hit(panel.rows[DAV_CONTENT_ROW], x, y)) {
            ui->settings_page = APP_DAV_CONTENT;
            ui->settings_notice = NULL;
        } else if (hit(dav_action(&panel, g.width, 1), x, y)) run_sync(ui, 1);
        else if (hit(dav_action(&panel, g.width, 0), x, y)) run_sync(ui, 0);
    }
    return 1;
}

static void tap_link_entry(library *ui, geometry g, int x, int y) {
    link_geometry panel = arrange_link(g);
    if (hit(panel.back, x, y)) { close_link_import(ui); return; }
    if (ui->pending == LINK_DETAIL) return;
    if (hit(panel.paste, x, y)) paste_book_link(ui);
    else if (hit(panel.match, x, y)) preview_book_link(ui, kl_core_text_input_query(&ui->link.entry));
    else if (hit(panel.field, x, y)) ui->link.keyboard = 1;
    else if (ui->link.keyboard) {
        unsigned options = KL_CORE_TEXT_KEYBOARD_DAV | (ui->link.upper ? KL_CORE_TEXT_KEYBOARD_UPPER : 0);
        kl_core_text_keyboard_action action = kl_core_text_keyboard_hit_with_options(&ui->link.entry, g.width, g.height, x, y, options);
        if (action.kind == KL_CORE_TEXT_KEYBOARD_PASTE) paste_book_link(ui);
        else if (action.kind == KL_CORE_TEXT_KEYBOARD_HIDE) ui->link.keyboard = 0;
        else if (action.kind == KL_CORE_TEXT_KEYBOARD_SHIFT) ui->link.upper = !ui->link.upper;
        else if (action.kind == KL_CORE_TEXT_KEYBOARD_SUBMIT) preview_book_link(ui, kl_core_text_input_query(&ui->link.entry));
        else if (kl_core_text_keyboard_edit(&ui->link.entry, action) > 0) ui->notice = NULL;
    }
}

static int tap(library *ui, kl_core_eink *display, kl_core_font *font, geometry g, int x, int y) {
    if (ui->tools.page == APP_UPGRADE && ui->pending == IDLE && !strcmp(ui->tools.upgrade.status, "ready") &&
        hit(tool_row(g, 5), x, y)) return 0;
    if (ui->tools.page) { tap_tools(ui, g, x, y); return 1; }
    if (opening_book(ui->pending)) {
        if (hit(cancel_cloud_open_box(g), x, y)) {
            *ui->selection = (kl_selection){0};
            cancel(ui);
        }
        return 1;
    }
    if (ui->comments.active) {
        kl_comments_tap(&ui->comments, ui->program, ui->state, display, x, y);
        return 1;
    }
    if (ui->importing == IMPORT_LINK) { tap_link_entry(ui, g, x, y); return 1; }
    if (ui->importing == IMPORT_ANDROID_BOOKS) {
        android_book_browser *browser = &ui->android_books;
        shelf_list_panel panel = arrange_android_books(g);
        if (hit(panel.back, x, y)) back_android_books(ui);
        else if (ui->pending != IDLE) return 1;
        else if (hit(android_books_reload(g, panel), x, y)) request_android_books(ui, ANDROID_BOOKS_LIST);
        else if (browser->count && hit(android_books_download_all(g, panel), x, y))
            request_android_books(ui, CLOUD_BOOKS_DOWNLOAD_ALL);
        else if (hit(g.previous, x, y)) page(ui, g, -1);
        else if (hit(g.next, x, y)) page(ui, g, 1);
        else for (size_t i = 0; i < browser->count; i++) {
            if (!hit(android_book_choice(g, panel, i), x, y)) continue;
            const android_book_row *row = &browser->rows[i];
            if (!row->directory) {
                if (!row->downloaded) {
                    browser->active = i + 1;
                    request_android_books(ui, ANDROID_BOOKS_IMPORT);
                }
            } else if (browser->depth < ANDROID_BOOK_DEPTH) {
                strcpy(browser->folders[browser->depth++], row->name);
                browser->offset = 0;
                request_android_books(ui, ANDROID_BOOKS_LIST);
            } else browser->notice = "目录层级过深";
            break;
        }
        return 1;
    }
    if (ui->link.preview) {
        link_geometry panel = arrange_link(g);
        if (hit(panel.back, x, y)) back(ui);
        else if (ui->pending == IDLE && !ui->link.on_shelf && hit(panel.add, x, y)) add_book(ui, 0);
        return 1;
    }
    if (ui->catalog.visible) {
        if (hit(arrange_groups(g).controls[3], x, y)) close_catalog_panel(ui);
        return 1;
    }
    if (ui->batch.stage != BATCH_CLOSED) {
        shelf_list_panel panel = arrange_batch_switch(g);
        if (hit(panel.back, x, y)) close_batch_switch(ui);
        else if (hit(g.previous, x, y)) page(ui, g, -1);
        else if (hit(g.next, x, y)) page(ui, g, 1);
        else if (ui->batch.stage == BATCH_PICK && ui->pending == IDLE && hit(panel.list, x, y)) {
            int within = (y - panel.list.y) % panel.row;
            size_t row = (size_t)((y - panel.list.y) / panel.row);
            size_t index = ui->batch.page * panel.capacity + row;
            if (within < panel.row - kl_core_ui_unit(g.width, 8) && row < panel.capacity && index < ui->batch.sources.count)
                start_batch_switch(ui, &ui->batch.sources.items[index]);
        }
        return 1;
    }
    if (ui->downloads_open) {
        shelf_list_panel panel = arrange_downloads(g);
        if (hit(panel.back, x, y)) close_downloads(ui);
        else if (hit(g.previous, x, y)) page(ui, g, -1);
        else if (hit(g.next, x, y)) page(ui, g, 1);
        else if (hit(panel.list, x, y)) {
            size_t row = (size_t)((y - panel.list.y) / panel.row);
            size_t index = ui->downloads_page * panel.capacity + row;
            if (row < panel.capacity && index < ui->downloads->count && hit(download_action(panel, g.width, row), x, y)) {
                kl_download_task *task = &ui->downloads->tasks[index];
                if (task->state == KL_DOWNLOAD_QUEUED || task->state == KL_DOWNLOAD_ACTIVE)
                    kl_download_cancel(ui->downloads, task);
                else (void)kl_download_start(ui->downloads, task);
            }
        }
        return 1;
    }
    if (ui->shelf_search) { tap_shelf_search(ui, g, x, y); return 1; }
    if (ui->detail_book) {
        if (ui->cover_picker) tap_cover_picker(ui, g, x, y);
        else tap_shelf_details(ui, g, x, y);
        return 1;
    }
    if (ui->sync_book || ui->sync_message[0]) {
        sync_panel panel = arrange_sync(g, ui);
        int close = hit(panel.close, x, y) || !hit(panel.box, x, y);
        if (ui->pending == SYNC || ui->pending == SYNC_CHECK || ui->pending == SYNC_FILE ||
            ui->pending == SYNC_POSITIONS || ui->pending == SYNC_PICK) return 1;
        if (close) {
            ui->sync_book = NULL;
            ui->sync_message[0] = '\0';
        } else if (ui->sync_book) {
            size_t offset = ui->sync_page * SYNC_PER_PAGE;
            for (size_t i = 0; i < SYNC_PER_PAGE && offset + i < ui->sync_count; i++) {
                if (hit(panel.rows[i], x, y)) {
                    const sync_choice *choice = &ui->sync_choices[offset + i];
                    if (!choice->missing) sync_positions(ui, ui->sync_book, choice->id);
                    return 1;
                }
            }
            if (ui->sync_page && hit(panel.prev, x, y)) ui->sync_page--;
            if (offset + SYNC_PER_PAGE < ui->sync_count && hit(panel.next, x, y)) ui->sync_page++;
        }
        return 1;
    }
    if (ui->importing != IMPORT_HIDDEN) {
        import_geometry panel = arrange_import(g, ui->importing == IMPORT_WIFI);
        if (ui->importing == IMPORT_WIFI) {
            if (hit(panel.close, x, y) || !hit(panel.box, x, y)) end_upload(ui);
        } else if (hit(panel.usb, x, y)) {
            ui->importing = IMPORT_HIDDEN;
            import_local_books(ui);
        } else if (hit(panel.wifi, x, y)) {
            start_upload(ui);
        } else if (hit(panel.cloud, x, y)) {
            open_android_books(ui, arrange_android_books(g).capacity);
        } else if (hit(panel.close, x, y) || !hit(panel.box, x, y)) {
            ui->importing = IMPORT_HIDDEN;
        }
        return 1;
    }
    if (ui->pending == REMOVE || ui->pending == CLEAR_OFFLINE || ui->pending == DELETE_SOURCES ||
        ui->pending == APPLY_SWITCH || ui->pending == SHELF_EDIT ||
        ui->pending == IMPORT_LOCAL ||
        (ui->pending == ADD && ui->open_after_add)) return 1;
    if (ui->view == SOURCES && ui->source_mode == SOURCE_CONFIRM) {
        sync_panel panel = arrange_sync(g, ui);
        if (hit(panel.next, x, y)) change_selected_sources(ui, NULL);
        else if (hit(panel.prev, x, y) || !hit(panel.box, x, y)) back(ui);
        return 1;
    }
    if (ui->group_panel != GROUP_CLOSED) {
        tap_group_panel(ui, g, x, y);
        return 1;
    }
    if (ui->shelf_panel != SHELF_PANEL_CLOSED) {
        tap_shelf_panel(ui, g, x, y);
        return 1;
    }
    if (ui->choosing_columns) {
        column_panel panel = arrange_column_panel(g);
        for (int i = 0; i < 4; i++) {
            if (!hit(panel.choices[i], x, y)) continue;
            ui->choosing_columns = 0;
            int list_view = i == 3;
            int columns = list_view ? ui->columns : KL_SHELF_MIN_COLUMNS + i;
            char path[1024];
            shelf_preference_path(ui->state, "shelf-view", path, sizeof(path));
            ui->notice = NULL;
            if (columns != ui->columns && kl_shelf_columns_save(ui->state, columns)) {
                ui->notice = "无法保存书架布局";
                return 1;
            }
            ui->columns = columns;
            ui->page = 0;
            if (list_view == ui->shelf_cache->list_view) return 1;
            if (!path[0] || kl_storage_replace_text(path, list_view ? "list\n" : "grid\n")) ui->notice = "无法保存书架布局";
            else ui->shelf_cache->list_view = list_view;
            return 1;
        }
        if (hit(panel.close, x, y) || !hit(panel.box, x, y)) ui->choosing_columns = 0;
        return 1;
    }
    if (ui->managed_book) {
        int local = !strcmp(ui->managed_book->source, KL_LOCAL_SOURCE);
        book_action_panel panel = arrange_book_actions(g, ui);
        if (hit(panel.cancel, x, y)) cancel_book_management(ui);
        else if (ui->exporting_cache) {
            if (ui->pending == IDLE && !ui->cache_export_file[0]) {
                if (hit(panel.clear, x, y)) export_cached_book(ui, "txt");
                else if (hit(panel.remove, x, y)) export_cached_book(ui, "epub");
            }
        }
        else if (ui->pending != MANAGED_SOURCE) {
            if (hit(panel.export, x, y)) {
                if (local) transfer_book(ui, ui->managed_book);
                else {
                    ui->exporting_cache = 1;
                    ui->cache_export_file[0] = ui->cache_export_message[0] = '\0';
                }
            } else if (hit(panel.change, x, y)) {
                begin_switch(ui, ui->managed_book->id);
            } else if (hit(panel.remove, x, y)) remove_book(ui, 0);
            else if (hit(panel.clear, x, y)) {
                if (!ui->confirm_cache) ui->confirm_cache = 1;
                else if (local) remove_book(ui, 1);
                else clear_offline_cache(ui);
            }
        }
        return 1;
    }
    if (ui->settings_page != APP_CLOSED) return tap_app_settings(ui, font, g, x, y);
    if (y < g.header) {
        open_tab(ui, tab_at(g, x));
    } else if (ui->view == SEARCH) {
        search_geometry search = arrange_search(g, ui->source[0] != '\0');
        kl_core_text_keyboard_action action = kl_core_text_keyboard_hit(&ui->entry, g.width, g.height, x, y);
        if (ui->keyboard && action.kind != KL_CORE_TEXT_KEYBOARD_NONE) key(ui, action);
        else if (hit(search.manage, x, y)) show(ui, SOURCES);
        else if (hit(search.link, x, y)) open_link_import(ui);
        else if (hit(search.test, x, y)) test_source(ui);
        else if (hit(search.reset, x, y)) {
            if (ui->pending == TEST_SOURCE) cancel(ui);
            ui->source[0] = ui->source_name[0] = 0;
            ui->source_test.visible = 0;
            ui->notice = NULL;
        } else if (ui->pending != TEST_SOURCE && hit(search.query, x, y)) ui->keyboard = 1;
    } else if (ui->view != SHELF && hit(g.back, x, y)) {
        back(ui);
    } else if (can_retry_batch(ui) && hit(g.retry, x, y)) {
        if (ui->view == SWITCH_SOURCES) find_switch_sources(ui);
        else search_page(ui, ui->search_retry);
    } else if (ui->pending == IDLE || (ui->view == SHELF && ui->pending == GET_SHELF && ui->rows.count) ||
               (ui->view == RESULTS && ui->pending == FIND && ui->rows.count)) {
        if (ui->view == DETAIL) {
            if (kl_review_supported(ui->book_url) && hit(book_review_button(g), x, y))
                kl_comments_open(&ui->comments, ui->program, ui->state, ui->book_url, "书评", NULL, NULL, NULL);
            else if (hit(g.previous, x, y)) add_book(ui, 0);
            if (hit(g.next, x, y)) add_book(ui, 1);
        } else if (ui->view == SOURCES && y >= g.top && y < g.top + g.row) {
            source_toolbar bar = arrange_source_toolbar(g);
            if (ui->source_mode == SOURCE_SELECT && hit(bar.group, x, y)) {
                if (ui->source_selected) tool_editor(ui, SOURCE_ASSIGN, "");
                else ui->notice = "先选择要修改分组的书源";
            } else if (hit(bar.manage, x, y) && ui->rows.count) {
                if (ui->source_mode == SOURCE_SELECT) tool_editor(ui, SOURCE_KEYWORD, "西游记");
                else {
                    ui->source_mode = SOURCE_SELECT;
                    select_all_sources(ui, 0);
                }
            } else if (hit(bar.primary, x, y)) {
                if (ui->source_mode == SOURCE_BROWSE) {
                    ui->tools.page = SOURCE_TOOLS;
                    ui->tools.offset = 0;
                    ui->notice = NULL;
                }
                else if (ui->source_selected) ui->source_mode = SOURCE_CONFIRM;
            } else if (hit(bar.all, x, y)) {
                if (ui->source_mode == SOURCE_SELECT) select_all_sources(ui, ui->source_selected != ui->rows.count);
                else if (ui->tools.filter[0]) { ui->tools.filter[0] = 0; show(ui,SOURCES); }
                else tool_editor(ui, SOURCE_FILTER, "");
            }
        } else if (hit(g.previous, x, y)) {
            page(ui, g, -1);
        } else if (hit(g.next, x, y)) {
            page(ui, g, 1);
        } else if (ui->view == SHELF) {
            shelf_grid grid = arrange_shelf(g, ui);
            if (hit(grid.batch_switch, x, y)) {
                if (ui->selected_online) open_batch_switch(ui);
                return 1;
            }
            if (ui->moving) {
                if (hit(grid.manage,x,y)) {
                    ui->moving = 0;
                    ui->move_id[0] = 0;
                    ui->notice = NULL;
                    ui->page = 0;
                } else for (size_t i = 0; i < grid.capacity && grid.offset + i < ui->visible_count; i++) {
                    if (!hit(card_at(grid, g.width, i).area, x, y)) continue;
                    const shelf_tile *tile = &ui->tiles[grid.offset + i];
                    const char *id = tile->group ? tile->group->id : tile->book->id;
                    if (!*ui->move_id) {
                        strcpy(ui->move_id,id);
                        ui->move_pin = pin_rank(tile);
                        ui->notice = "点目标移至它前面，再点原项取消";
                    } else if (!strcmp(id, ui->move_id)) {
                        ui->move_id[0] = 0;
                        ui->notice = "先点要移动的书或分组";
                    } else if (pin_rank(tile) != ui->move_pin) ui->notice = "仅可在相同置顶状态内移动";
                    else {
                        char request[180];
                        snprintf(request,sizeof(request),"{\"op\":\"shelf_edit\",\"edit\":{\"action\":\"move_before\",\"id\":\"%s\",\"before\":\"%s\"}}",ui->move_id,id);
                        ui->move_id[0] = 0;
                        enqueue(ui,SHELF_EDIT,"正在保存排序",request);
                    }
                    break;
                }
                return 1;
            }
            if (hit(grid.reset, x, y)) {
                reset_shelf_filters(ui);
                return 1;
            }
            if (hit(grid.layout, x, y)) {
                ui->choosing_columns = 1;
                return 1;
            }
            if (hit(grid.filter, x, y)) {
                ui->notice = NULL;
                ui->shelf_panel = SHELF_PANEL_FILTER;
                return 1;
            }
            if (hit(grid.import, x, y)) {
                ui->importing = IMPORT_METHODS;
                ui->upload_notice = NULL;
                return 1;
            }
            if (hit(grid.more, x, y)) {
                ui->notice = NULL;
                ui->shelf_panel = SHELF_PANEL_MORE;
                return 1;
            }
            if (ui->rows.count && hit(grid.manage, x, y)) {
                ui->managing = !ui->managing;
                ui->notice = NULL;
                clear_shelf_selection(ui);
                ui->page = 0;
                return 1;
            }
            for (int i = 0; i < 4; i++) if (hit(grid.actions[i], x, y)) {
                tap_shelf_action(ui, &grid, i);
                return 1;
            }
            if (hit(grid.recent, x, y)) {
                int action = hit(recent_action(grid.recent, g.width), x, y);
                if (action) open_shelf_details(ui, &ui->rows.items[0]);
                else open_row(ui, &ui->rows.items[0], 0);
                return 1;
            }
            for (size_t i = 0; i < grid.capacity && grid.offset + i < ui->visible_count; i++) {
                shelf_card card = card_at(grid, g.width, i);
                if (hit(card.area, x, y)) {
                    const shelf_tile *tile = &ui->tiles[grid.offset + i];
                    item *entry = tile->book;
                    int action = hit(shelf_more(card, g.width, grid.list_view, ui->managing), x, y);
                    if (tile->group) {
                        ui->notice = NULL;
                        if (action) {
                            strcpy(ui->active_group, tile->group->id);
                            ui->group_panel = GROUP_ACTIONS;
                        } else {
                            ui->shelf_cache->parent_page = ui->page;
                            strcpy(ui->shelf_cache->group_filter, tile->group->id);
                            ui->page = 0;
                        }
                        return 1;
                    }
                    if (ui->managing && !action) {
                        if (!entry->remote_file || entry->cloud_only) entry->selected = !entry->selected;
                    }
                    else if (!ui->managing && action) open_shelf_details(ui, entry);
                    else open_row(ui, entry, ui->managing);
                    break;
                }
            }
        } else {
            int top = g.top + (ui->view == SOURCES ? g.row : 0);
            size_t visible = ui->view == SOURCES ? ROWS_PER_PAGE - 1 : ROWS_PER_PAGE;
            if (y >= top && y < top + (int)visible * g.row) {
                size_t index = ui->page * visible + (size_t)((y - top) / g.row);
                if (index < ui->rows.count) {
                    item *entry = &ui->rows.items[index];
                    if (ui->view == SOURCES && ui->source_mode == SOURCE_SELECT) {
                        entry->selected = !entry->selected;
                        if (entry->selected) ui->source_selected++;
                        else ui->source_selected--;
                    } else if (ui->view == SOURCES && x >= 3*g.width/4 && (y-top)%g.row < g.row/2) {
                        strcpy(ui->tools.source, entry->source);
                        ui->tools.rules = entry->source_rules;
                        ui->tools.page = SOURCE_FIELDS;
                        ui->tools.offset = 0;
                        ui->notice = NULL;
                    } else open_row(ui, entry, x >= 3 * g.width / 4);
                }
            }
        }
    }
    return 1;
}

static int draw_launch_cover(kl_core_eink *display, kl_core_font *font) {
    painter p = {kl_core_eink_draw_page(display), display->xres, display->yres, (int)display->line_length, font};
    if (!p.c) return -1;
    fill(&p, (kl_core_ui_box){0, 0, p.w, p.h}, 255);
    int size = kl_core_ui_unit(p.w, 258), y = (p.h - size) / 2 - kl_core_ui_unit(p.w, 60);
    int x = (p.w - size) / 2;
    const char *path = getenv("KL_STARTUP_ICON");
    int w, h, channels;
    stbi_uc *mark = path ? stbi_load(path, &w, &h, &channels, 1) : NULL;
    if (mark && w == 256 && h == 256) {
        for (int row = 0; row < size; row++) {
            for (int col = 0; col < size; col++)
                p.c[(size_t)(y + row) * p.s + x + col] = mark[(row * h / size) * w + col * w / size];
        }
    }
    stbi_image_free(mark);
    int title_h = kl_core_ui_unit(p.w, 79);
    int title_y = y + size + kl_core_ui_unit(p.w, 13);
    return kl_core_font_size(font, kl_core_ui_text_size(p.w, 56)) ||
           label(&p, (kl_core_ui_box){0, title_y, p.w, title_h}, "开源阅读", 1, 23) ||
           kl_core_font_size(font, kl_core_ui_text_size(p.w, 29)) ||
           label(&p, (kl_core_ui_box){0, title_y + title_h, p.w, kl_core_ui_unit(p.w, 48)}, "正在打开书架", 1, 83) ||
           kl_core_eink_present(display, KL_CORE_EINK_UI, 0);
}

int kl_library_run(kl_core_eink *display, kl_core_input *input, const char *font_path, const char *menu_font,
                   const char *program, const char *state, const char *inbox, const char *progress,
                   volatile sig_atomic_t *stop, int cover, int opening, kl_auto_sync *sync, kl_power *power,
                   kl_shelf_cache *cache, kl_downloads *downloads, kl_selection *selection) {
    library ui = {.program = program, .state = state, .inbox = inbox, .progress = progress,
                  .auto_sync = sync, .shelf_cache = cache, .downloads = downloads, .selection = selection, .dav_field = -1,
                  .native_sleep = power->system.opened};
    kl_shelf_controls_init(&ui.controls);
    ui.columns = kl_shelf_columns_load(ui.state);
    ui.group_count = cache->group_count;
    memcpy(ui.groups, cache->groups, ui.group_count * sizeof(ui.groups[0]));
    char order_path[1024], order[16];
    shelf_preference_path(state, "shelf-order", order_path, sizeof(order_path));
    FILE *order_file = order_path[0] ? fopen(order_path, "r") : NULL;
    if (order_file) {
        if (fgets(order, sizeof(order), order_file))
            cache->title_order = !strcmp(order, "manual\n") ? 2 : !strcmp(order, "title\n");
        fclose(order_file);
    }
    shelf_preference_path(state, "shelf-view", order_path, sizeof(order_path));
    FILE *view_file = order_path[0] ? fopen(order_path, "r") : NULL;
    if (view_file) {
        cache->list_view = fgets(order, sizeof(order), view_file) && !strcmp(order, "list\n");
        fclose(view_file);
    }
    geometry g = layout(display);
    *selection = (kl_selection){0};
    kl_core_font *font = menu_font ? kl_core_font_open(menu_font, 38) : NULL;
    printf("menu_font=%s\n", font ? (strrchr(menu_font, '/') ? strrchr(menu_font, '/') + 1 : menu_font) : "reading-font");
    if (!font) font = kl_core_font_open(font_path, 38);
    if (!font) return -1;
    kl_core_text_input_init(&ui.entry, "");
    show(&ui, SHELF);
    int cover_visible = 0;
    if (opening && !*stop && !kl_cover_closed(cover)) {
        cover_visible = !draw_launch_cover(display, font);
        puts(cover_visible ? "startup_cover=presented" : "startup_cover=unavailable");
    }
    int redraw = 1, result = 0, touched = 0, x = 0, y = 0;
    int confirm_upgrade = getenv("KL_UPDATE_TRIAL") != NULL;
    int scene = !opening;
    screen shown_view = ui.view;
    app_page shown_settings = ui.settings_page;
    int shown_shelf_overlay = 0;
    unsigned pending_strip = 0;
    while (!*stop && ui.tools.page != RESTORED) {
        if (g.width != display->xres || g.height + kl_shelf_bar_height(g.width) != display->yres) g = layout(display);
        if (ui.importing == IMPORT_ANDROID_BOOKS &&
            (ui.pending == IDLE || ui.pending == ANDROID_BOOKS_LIST)) {
            size_t capacity = arrange_android_books(g).capacity;
            if (ui.android_books.page_size != capacity) {
                ui.android_books.page_size = capacity;
                request_android_books(&ui, ANDROID_BOOKS_LIST);
                redraw = 1;
            }
        }
        if (selection->id[0] && ui.pending == IDLE) {
            cancel_background_sync(sync);
            break;
        }
        if (redraw) {
            if (ui.search_edit == KL_KEYBOARD_STRIP && !scene) {
                if (!pending_strip) pending_strip = 1;
                ui.search_edit = 0;
                redraw = 0;
            } else pending_strip = 0;
        }
        if (pending_strip && !kl_more_typing(input, &pending_strip)) {
            ui.search_edit = KL_KEYBOARD_STRIP;
            redraw = 1;
        }
        if (!power->sleeping && redraw && (!cover_visible || ui.pending == IDLE)) {
            cover_visible = 0;
            int overlay = ui.tools.page ? 9 : ui.link.preview ? 8 : ui.importing == IMPORT_LINK ? 7 : ui.batch.stage != BATCH_CLOSED ? 6 :
                          ui.downloads_open ? 5 : ui.catalog.visible ? 4 : ui.cover_picker ? 3 : ui.detail_book ? 2 :
                          ui.shelf_search ? 1 : 0;
            int changed_scene = display->driver == KL_CORE_DRIVER_MTK &&
                                (scene || ui.view != shown_view || ui.settings_page != shown_settings || overlay != shown_shelf_overlay);
            if (draw(&ui, font, display, g, changed_scene)) { result = -1; break; }
            kl_shelf_controls_visible(&ui.controls, ui.controls_visible);
            if (confirm_upgrade && ui.shelf_loaded) {
                kl_confirm_app_update();
                confirm_upgrade = 0;
            }
            shown_view = ui.view;
            shown_settings = ui.settings_page;
            shown_shelf_overlay = overlay;
            scene = 0;
        }
        kl_core_event event;
        int work = ui.pending != IDLE || ui.worker.pid || ui.cover_worker.pid || ui.intro_worker.pid ||
                   ui.uploader.pid || ui.catalog.worker.pid || ui.batch.stage == BATCH_RUNNING ||
                   (ui.downloads && ui.downloads->active) || sync->worker.pid ||
                   ui.comments.list.worker.pid || ui.comments.thread.worker.pid;
        int timeout = power->sleeping ? (ui.closing_upload && ui.uploader.pid ? 1000 : 5000) :
                      (!touched && ui.controls.dirty) ? 1 : (work || (ui.controls.job && !touched)) ? 80 : 1000;
        int worker_fd = !touched && ui.worker.pid ? ui.worker.output : -1;
        int received = kl_power_wait(power, input, &event, pending_strip ? 0 : timeout, 0, worker_fd);
        if (*stop || kl_cover_closed(cover)) break;
        int power_event = kl_power_poll(power, received, &event);
        if (power_event < 0) { result = -1; break; }
        if (power_event) { pending_strip = 0; ui.search_edit = 0; }
        if (pending_strip && !received) continue;
        if (power_event == 3) break;
        if (power_event == 1) {
            if (ui.controls.open) ui.shelf_visible = 0;
            kl_shelf_controls_suspend(&ui.controls);
            touched = cover_visible = 0;
            if (opening_book(ui.pending)) {
                cancel(&ui);
                selection->id[0] = '\0';
            } else if (ui.pending == FIND) {
                suspend_search(&ui);
            } else if (repairing_art(ui.pending)) {
                cancel(&ui);
                ui.art.notice = "休眠已暂停补图";
                ui.detail_needs_refresh = 1;
            }
            end_upload(&ui);
            kl_auto_sync_suspend(sync);
            kl_worker_close(&ui.tools.timer);
            kl_download_suspend(ui.downloads);
            kl_comments_suspend(&ui.comments);
            if (ui.cover_worker.pid && !ui.cover_writing) {
                kl_worker_close(&ui.cover_worker);
                for (size_t i = 0; i < ui.rows.count; i++) {
                    item *entry = &ui.rows.items[i];
                    if (!strcmp(entry->id, ui.cover_id) && !strcmp(entry->binding, ui.cover_binding)) {
                        entry->cover_checked = 0;
                        break;
                    }
                }
            }
            if (ui.intro_worker.pid) {
                kl_worker_close(&ui.intro_worker);
                ui.intro_id[0] = '\0';
            }
            if (kl_power_wallpaper(power, display, font, ui.shelf_cache->recent_cover,
                                   ui.shelf_visible ? KL_SLEEP_SHELF : KL_SLEEP_PLAIN)) { result = -1; break; }
        }
        if (power->sleeping) {
            (void)poll_upload(&ui);
            continue;
        }
        if (power_event == 2) {
            touched = 0;
            kl_core_input_discard(input);
            kl_comments_resume(&ui.comments, ui.program);
            scene = 1;
            redraw = 1;
            continue;
        }
        if (received < 0) {
            if (!input->sync_lost || kl_core_input_recover(input)) { result = -1; break; }
            touched = 0;
        }
        redraw = 0;
        if (!touched) kl_shelf_controls_poll(&ui.controls);
        if (received <= 0) {
            /* Only the existing awake loop drives the clock. Reuse the shown
               page, avoid decoding covers and send just changed pixels. */
            if (!touched && ui.controls.visible) {
                time_t now = time(NULL);
                kl_shelf_controls_tick(&ui.controls, now);
                if (ui.controls.dirty || now/60 != ui.controls.minute) {
                    painter bar = {kl_core_eink_draw_page(display), g.width, (int)display->yres, (int)display->line_length, font};
                    uint8_t *shown = kl_core_eink_show_page(display);
                    if (!bar.c || !shown) { result = -1; break; }
                    if (bar.c != shown) memcpy(bar.c, shown, (size_t)bar.s * bar.h);
                    display->rgb_drawn = display->rgb_shown;
                    if (kl_shelf_controls_draw(&ui.controls, &bar, now) ||
                        kl_core_eink_present(display, KL_CORE_EINK_UI, 0)) { result = -1; break; }
                }
            }
            if (!touched) redraw = receipt(&ui);
            if (!touched && poll_cover_choice(&ui)) redraw = 1;
            if (!touched && poll_catalog_refresh(&ui)) redraw = 1;
            if (!touched && ui.downloads) {
                kl_download_task *active = ui.downloads->active ? &ui.downloads->tasks[ui.downloads->active - 1] : NULL;
                if (kl_download_poll(ui.downloads, !ui.tools.page && !ui.catalog.worker.pid && ui.batch.stage != BATCH_RUNNING &&
                                     ui.pending != CLEAR_OFFLINE && ui.pending != APPLY_SWITCH && !repairing_art(ui.pending))) {
                    if (ui.downloads_open) redraw = 1;
                    else if (ui.detail_book && active && (active->state == KL_DOWNLOAD_COMPLETE || active->state == KL_DOWNLOAD_FAILED) &&
                             !strcmp(active->id, ui.detail_book->id) && !strcmp(active->binding, ui.detail_book->binding))
                        ui.detail_needs_refresh = 1;
                }
                /* Refresh once on completion, even if the task list was closed
                   mid-download. Do not rescan the book after every chapter. */
                if (ui.detail_needs_refresh && ui.detail_book && ui.pending == IDLE && !ui.downloads_open && !ui.cover_picker) {
                    request_shelf_details(&ui);
                    redraw = 1;
                }
            }
            if (!touched && kl_comments_poll(&ui.comments)) redraw = 1;
            if (poll_upload(&ui)) redraw = 1;
            int idle = !ui.controls.open && !ui.tools.page && !ui.moving && !redraw && !touched && ui.pending == IDLE && ui.importing == IMPORT_HIDDEN && ui.group_panel == GROUP_CLOSED &&
                       ui.shelf_panel == SHELF_PANEL_CLOSED &&
                       ui.dav_field < 0 && !ui.sync_message[0] && !ui.shelf_search && !ui.detail_book &&
                       !ui.catalog.visible && !ui.downloads_open && !ui.link.preview && ui.batch.stage == BATCH_CLOSED;
            /* The individual WebDAV fields may be saved with only part of a new login. */
            time_t last_synced = sync->last_synced;
            unsigned retry_seconds = sync->retry_seconds;
            int syncing = sync->worker.pid != 0;
            kl_auto_sync_poll(sync, idle && ui.settings_page == APP_CLOSED && ui.view == SHELF &&
                              !ui.managing && !ui.choosing_columns && !ui.comments.active && !ui.managed_book);
            if (ui.settings_page == APP_WEBDAV && ui.dav_field < 0 && !ui.sync_message[0] &&
                (last_synced != sync->last_synced || retry_seconds != sync->retry_seconds ||
                 syncing != (sync->worker.pid != 0))) redraw = 1;
            if (idle && syncing && !sync->worker.pid && ui.settings_page == APP_STATISTICS) {
                refresh_reading_statistics(&ui);
                redraw = 1;
            }
            if (idle && sync->refresh && ui.view == SHELF && !ui.managing && !ui.choosing_columns &&
                ui.settings_page == APP_CLOSED && !ui.sync_book && !ui.sync_message[0]) {
                sync->refresh = 0;
                kl_worker_close(&ui.cover_worker);
                enqueue(&ui, GET_SHELF, NULL, "{\"op\":\"shelf_view\"}");
            }
            poll_scheduled_updates(&ui, idle && ui.view == SHELF && ui.settings_page == APP_CLOSED &&
                                   !ui.managing && !ui.managed_book && !ui.choosing_columns && !ui.comments.active);
            if (idle && shelf_cover_step(&ui, g)) redraw = 1;
            if (idle && shelf_intro_step(&ui)) redraw = 1;
            continue;
        }
        if (event.type == KL_CORE_EV_ORIENTATION) {
            int rotated = kl_rotate_portrait(display, input, (unsigned)event.value);
            if (rotated < 0) { result = -1; break; }
            if (rotated) {
                touched = 0;
                if (cover_visible && draw_launch_cover(display, font)) cover_visible = 0;
                redraw = 1;
            }
        } else if (event.type == KL_CORE_EV_KEY && event.value == 1) {
            if (ui.controls.open) {
                if (event.code == KEY_BACK) { kl_shelf_controls_back(&ui.controls); redraw = 1; }
                touched = 0;
                continue;
            }
            if (event.code == KEY_BACK) {
                if (opening_book(ui.pending)) {
                    cancel(&ui);
                    selection->id[0] = '\0';
                    redraw = 1;
                    continue;
                }
                if (ui.tools.page) { tools_back(&ui); redraw = 1; continue; }
                if (ui.moving && ui.pending == IDLE) { ui.moving = 0; ui.move_id[0] = 0; ui.notice = NULL; redraw = 1; continue; }
                if (ui.pending == REMOVE || ui.pending == CLEAR_OFFLINE || ui.pending == DELETE_SOURCES ||
                    ui.pending == SYNC || ui.pending == SYNC_CHECK || ui.pending == SYNC_FILE ||
                    ui.pending == SYNC_POSITIONS || ui.pending == SYNC_PICK ||
                    ui.pending == SHELF_EDIT) continue;
                if (ui.comments.active) kl_comments_back(&ui.comments);
                else if (ui.link.preview) back(&ui);
                else if (ui.importing == IMPORT_LINK) {
                    if (ui.link.keyboard) ui.link.keyboard = 0;
                    else close_link_import(&ui);
                }
                else if (ui.catalog.visible) close_catalog_panel(&ui);
                else if (ui.batch.stage != BATCH_CLOSED) close_batch_switch(&ui);
                else if (ui.downloads_open) close_downloads(&ui);
                else if (ui.shelf_search) { ui.shelf_search = 0; ui.notice = NULL; }
                else if (ui.cover_picker) { if (!ui.cover_writing) close_cover_picker(&ui); }
                else if (ui.detail_book && ui.detail_manage) back_detail_management(&ui);
                else if (ui.detail_book) close_shelf_details(&ui);
                else if (ui.importing == IMPORT_WIFI) end_upload(&ui);
                else if (ui.importing == IMPORT_ANDROID_BOOKS) back_android_books(&ui);
                else if (ui.importing == IMPORT_METHODS) ui.importing = IMPORT_HIDDEN;
                else if (ui.sync_book || ui.sync_message[0]) {
                    ui.sync_book = NULL;
                    ui.sync_message[0] = '\0';
                } else if (ui.managed_book) cancel_book_management(&ui);
                else if (ui.choosing_columns) ui.choosing_columns = 0;
                else if (ui.group_panel != GROUP_CLOSED) ui.group_panel = GROUP_CLOSED;
                else if (ui.shelf_panel != SHELF_PANEL_CLOSED) { ui.shelf_panel = SHELF_PANEL_CLOSED; ui.notice = NULL; }
                else if (ui.managing) {
                    ui.managing = 0;
                    clear_shelf_selection(&ui);
                    ui.page = 0;
                }
                else if (ui.settings_page != APP_CLOSED) back_settings(&ui);
                else if (ui.view == SHELF && shelf_is_filtered(ui.shelf_cache)) reset_shelf_filters(&ui);
                else {
                    if (ui.view == SHELF) continue;
                    back(&ui);
                }
                redraw = 1;
            }
            if (!cover_visible && (event.code == KEY_PAGEUP || event.code == KEY_PAGEDOWN)) {
                int direction = event.code == KEY_PAGEDOWN ? 1 : -1;
                if (ui.comments.active) kl_comments_turn(&ui.comments, ui.program, ui.state, direction);
                else page(&ui, g, direction);
                redraw = 1;
            }
        } else if (!cover_visible && event.type == KL_CORE_EV_TOUCH_DOWN) {
            x = event.x; y = event.y; touched = 1;
        } else if (event.type == KL_CORE_EV_TOUCH_CANCEL) {
            touched = 0;
        } else if (event.type == KL_CORE_EV_TOUCH_UP && touched) {
            touched = 0;
            int was_open = ui.controls.open, was_picker = !!ui.controls.picker;
            if (kl_shelf_controls_touch(&ui.controls, g.width, x, y, event.x, event.y)) {
                redraw = was_open != ui.controls.open || was_picker != !!ui.controls.picker;
            } else if (abs((int)event.x - x) < 30 && abs((int)event.y - y) < 30) {
                int content_y = y - (ui.controls_visible ? kl_shelf_bar_height(g.width) : 0);
                if (content_y >= 0 && !tap(&ui, display, font, g, x, content_y)) break;
                redraw = 1;
            }
        }
        if (!touched && receipt(&ui)) {
            ui.search_edit = 0;
            redraw = 1;
        }
        if (!touched && kl_comments_poll(&ui.comments)) redraw = 1;
    }
    kl_shelf_controls_suspend(&ui.controls);
    end_upload(&ui);
    for (unsigned attempt = 0; ui.uploader.pid && attempt < 25; attempt++) {
        if (kl_worker_poll(&ui.uploader)) break;
        nanosleep(&(struct timespec){.tv_nsec = 40000000}, NULL);
    }
    kl_worker_close(&ui.uploader);
    kl_wallpaper_list_close(&ui.wallpaper_files);
    kl_wallpaper_list_close(&ui.cover_files);
    if (opening_book(ui.pending)) selection->id[0] = '\0';
    cancel(&ui);
    kl_worker_close(&ui.cover_worker);
    kl_worker_close(&ui.catalog.worker);
    kl_worker_close(&ui.tools.timer);
    words_free(&ui.tools.words);
    release_batch_switch(&ui.batch);
    kl_worker_close(&ui.intro_worker);
    kl_comments_close(&ui.comments);
    if (selection->id[0]) retain_shelf(&ui);
    free_list(&ui.rows);
    free_list(&ui.switch_choices);
    clear_art(&ui.art);
    free(ui.tiles);
    kl_core_font_close(font);
    return result < 0 ? -1 : selection->id[0] ? 1 : 0;
}
