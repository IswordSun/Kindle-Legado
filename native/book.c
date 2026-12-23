#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "book.h"
#include "text_projection.h"
#include "protocol/json_util.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef KL_DEVICE
#include <linux/magic.h>
#include <sys/vfs.h>
#endif

enum { CHAPTER_COUNT_LIMIT = 16384, BOOK_FILE_LIMIT = 64 * 1024 };

char *kl_read_text(const char *path, size_t limit, size_t *length) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    char *text = malloc(limit + 1);
    if (!text) {
        fclose(file);
        return NULL;
    }
    *length = fread(text, 1, limit + 1, file);
    int error = ferror(file) ? EIO : 0;
    fclose(file);
    if (error || !*length || *length > limit || memchr(text, 0, *length)) {
        free(text);
        errno = error ? error : *length > limit ? EFBIG : EINVAL;
        return NULL;
    }
    text[*length] = '\0';
    return text;
}

int kl_book_open(kl_book *book, const char *path) {
    size_t length;
    char *json = kl_read_text(path, BOOK_FILE_LIMIT, &length);
    if (!json) return -1;
    int invalid = kl_core_json_validate_object(json, length) ||
                  kl_core_json_str(json, length, "source", book->source, sizeof(book->source)) ||
                  kl_core_json_str(json, length, "tocUrl", book->toc_url, sizeof(book->toc_url)) ||
                  !book->source[0] || !book->toc_url[0];
    if (!invalid && kl_core_json_str(json, length, "bookUrl", book->book_url, sizeof(book->book_url)))
        book->book_url[0] = '\0';
    if (!invalid && kl_core_json_str(json, length, "name", book->reading_name, sizeof(book->reading_name)))
        book->reading_name[0] = '\0';
    if (!invalid && kl_core_json_str(json, length, "author", book->reading_author, sizeof(book->reading_author)))
        book->reading_author[0] = '\0';
    free(json);
    if (invalid) errno = EINVAL;
    return invalid ? -1 : 0;
}

void kl_book_close(kl_book *book) {
    for (size_t i = 0; i < book->count; i++) {
        free(book->chapters[i].url);
        free(book->chapters[i].name);
        free(book->chapters[i].display_name);
        free(book->chapters[i].volume_title);
        free(book->chapters[i].display_volume_title);
        free(book->chapters[i].opening_url);
    }
    free(book->chapters);
    /* Generated volume entries borrow the chapter and volume labels. */
    if (!book->grouped_volumes) {
        for (size_t i = 0; i < book->navigation_count; i++) {
            free(book->navigation[i].name);
            free(book->navigation[i].display_name);
            free(book->navigation[i].fragment);
        }
    }
    free(book->navigation);
    *book = (kl_book){0};
}

static int work_fields(const kl_book *book, char fields[KL_WORK_FIELDS_CAP]) {
    char name[6 * sizeof(book->reading_name) + 3], author[6 * sizeof(book->reading_author) + 3];
    if (kl_core_json_quote(book->reading_name, name, sizeof(name)) < 0 ||
        kl_core_json_quote(book->reading_author, author, sizeof(author)) < 0) return -1;
    int len = snprintf(fields, KL_WORK_FIELDS_CAP, "\"book_name\":%s,\"book_author\":%s", name, author);
    return len < 0 || len >= KL_WORK_FIELDS_CAP ? -1 : len;
}

int kl_book_script_fields(const kl_book *book, size_t index, char fields[KL_BOOK_FIELDS_CAP]) {
    int len = work_fields(book, fields);
    if (len < 0) return -1;
    char title[6 * 256 + 3];
    if (index >= book->count || kl_core_json_quote(book->chapters[index].name, title, sizeof(title)) < 0)
        return -1;
    size_t left = KL_BOOK_FIELDS_CAP - (size_t)len;
    int n = snprintf(fields + len, left, ",\"chapter_name\":%s,\"chapter_index\":%zu,\"chapter_vip\":%s,\"next\":",
                     title, index, book->chapters[index].is_vip ? "true" : "false");
    if (n < 0 || (size_t)n >= left) return -1;
    /* A final chapter may still have pages. Its catalog boundary wraps to the first chapter. */
    size_t following = kl_book_adjacent_chapter(book, index, 1);
    if (following == SIZE_MAX) following = 0;
    return kl_core_json_quote(book->chapters[following].url, fields + len + n, left - (size_t)n) < 0 ? -1 : 0;
}

static int request_toc(const kl_book *book, const char *options, int background, kl_worker *worker,
                       const char *program, const char *state) {
    char source[6 * sizeof(book->source) + 3], url[6 * KL_URL_CAP + 3], book_url[sizeof(url)];
    char fields[KL_WORK_FIELDS_CAP];
    if (kl_core_json_quote(book->source, source, sizeof(source)) < 0 ||
        kl_core_json_quote(book->toc_url, url, sizeof(url)) < 0 ||
        kl_core_json_quote(book->book_url, book_url, sizeof(book_url)) < 0 ||
        work_fields(book, fields) < 0) return -1;
    char request[sizeof(source) + sizeof(url) + sizeof(book_url) + sizeof(fields) + 6 * KL_URL_CAP + 192];
    int length = snprintf(request, sizeof(request),
                          "{\"op\":\"toc\",\"source\":%s,\"url\":%s,\"book_url\":%s,%s%s}",
                          source, url, book_url, fields, options);
    if (length < 0 || (size_t)length >= sizeof(request)) return -1;
    return background ? kl_worker_start_background(worker, program, state, request, (size_t)length) :
                        kl_worker_start(worker, program, state, request, (size_t)length);
}

int kl_book_request_toc(const kl_book *book, int refresh, int background, kl_worker *worker,
                        const char *program, const char *state) {
    const char *options = refresh ? ",\"refresh\":true" : "";
    if (!background && strcmp(book->source, KL_LOCAL_SOURCE) && book->book_url[0])
        options = refresh ? ",\"refresh\":true,\"include_updates\":true" : ",\"include_updates\":true";
    return request_toc(book, options, background, worker, program, state);
}

int kl_book_request_updates(const kl_book *book, kl_worker *worker, const char *program, const char *state) {
    return request_toc(book, ",\"offline_updates\":true", 1, worker, program, state);
}

static int request_batch(const kl_book *book, kl_batch_mode mode, size_t first, size_t hits,
                         kl_worker *worker, const char *program, const char *state) {
    // Keep the request well below the worker's 1 MiB limit, even with escaped URLs.
    enum { CAP = 128 * 1024 };
    char *request = malloc(CAP);
    if (!request) return -1;
    const char *keys[] = {"source", "book_url", "toc_url"};
    const char *values[] = {book->source, book->book_url, book->toc_url};
    size_t n = hits ? (size_t)snprintf(request, CAP, "{\"op\":\"list_cached\",\"limit\":%zu", hits) :
        (size_t)snprintf(request, CAP, "{\"op\":\"%s\"", mode == KL_BATCH_SEARCH ? "scan_cached" : "check_cached");
    for (int i = 0; i < 3; i++) {
        int prefix = snprintf(request + n, CAP - n, ",\"%s\":", keys[i]);
        if (prefix < 0 || (size_t)prefix >= CAP - n) goto fail;
        n += (size_t)prefix;
        if (kl_core_json_quote(values[i], request + n, CAP - n)) goto fail;
        n += strlen(request + n);
    }
    static const char urls[] = ",\"urls\":[";
    if (sizeof(urls) > CAP - n) goto fail;
    memcpy(request + n, urls, sizeof(urls) - 1);
    n += sizeof(urls) - 1;
    int count = 0, limit = mode == KL_BATCH_SEARCH ? 512 : KL_OFFLINE_BATCH;
    // Keep early and densely cached pages cheap to encode. A gap at the
    // end of the checked prefix warrants looking farther ahead.
    if (hits && first >= KL_OFFLINE_BATCH && first < book->linear_count &&
        !book->chapters[first - 1].offline_ready) limit = KL_DIRECTORY_BATCH;
    for (size_t i = first; i < book->linear_count && count < limit; ++i) {
        if (mode == KL_BATCH_UPDATES && !book->chapters[i].new_chapter) continue;
        size_t at = n + (count != 0);
        if (at + 6 >= CAP || kl_core_json_quote(book->chapters[i].url, request + at, CAP - at - 2)) break;
        if (at > n) request[n] = ',';
        n = at + strlen(request + at);
        ++count;
    }
    if (!count) goto fail;
    memcpy(request + n, "]}", 2);
    if (kl_worker_start_background(worker, program, state, request, n + 2)) goto fail;
    free(request);
    return count;
fail:
    free(request);
    return -1;
}

int kl_book_request_batch(const kl_book *book, kl_batch_mode mode, size_t first, kl_worker *worker,
                          const char *program, const char *state) {
    return request_batch(book, mode, first, 0, worker, program, state);
}

int kl_book_request_cached_page(const kl_book *book, size_t first, size_t hits, kl_worker *worker,
                                const char *program, const char *state) {
    if (!hits || hits > KL_OFFLINE_BATCH) return -1;
    return request_batch(book, KL_BATCH_VERIFY, first, hits, worker, program, state);
}

int kl_book_request_window(const kl_book *book, const char *anchor, size_t count, kl_worker *worker,
                           const char *program, const char *state) {
    char quoted[6 * KL_URL_CAP + 3], options[sizeof(quoted) + 96];
    if (kl_core_json_quote(anchor, quoted, sizeof(quoted)) < 0) return -1;
    snprintf(options, sizeof(options), ",\"offline_window\":{\"anchor\":%s,\"count\":%zu}", quoted, count);
    return request_toc(book, options, 1, worker, program, state);
}

int kl_book_request(const kl_book *book, size_t index, kl_content_mode mode, kl_worker *worker,
                    const char *program, const char *state, int accept_body_base64) {
    if (index >= book->count) return -1;
    char source[6 * sizeof(book->source) + 3], url[6 * KL_URL_CAP + 3];
    if (kl_core_json_quote(book->source, source, sizeof(source)) < 0 ||
        kl_core_json_quote(book->chapters[index].url, url, sizeof(url)) < 0)
        return -1;
    char book_url[sizeof(url)], toc_url[sizeof(url)];
    if (kl_core_json_quote(book->book_url, book_url, sizeof(book_url)) < 0 ||
        kl_core_json_quote(book->toc_url, toc_url, sizeof(toc_url)) < 0) return -1;
    char fields[KL_BOOK_FIELDS_CAP];
    if (kl_book_script_fields(book, index, fields)) return -1;
    char request[sizeof(source) + sizeof(url) + sizeof(book_url) + sizeof(toc_url) +
                 sizeof(fields) + 192];
    const char *option = mode == KL_CONTENT_REFRESH ? ",\"refresh\":true" :
                         mode == KL_CONTENT_CACHE ? ",\"cache_only\":true" :
                         mode == KL_CONTENT_OFFLINE_OPEN ? ",\"offline_open\":true" :
                         mode == KL_CONTENT_CACHED_READ ? ",\"cached_read\":true" : ",\"mark_read\":true";
    int length = snprintf(request, sizeof(request),
                          "{\"op\":\"content\",\"source\":%s,\"url\":%s,\"book_url\":%s,\"toc_url\":%s,"
                          "\"accept_image_refs\":true,%s%s%s}",
                          source, url, book_url, toc_url, fields, option,
                          accept_body_base64 ? ",\"accept_body_base64\":true" : "");
    if (length < 0 || (size_t)length >= sizeof(request)) return -1;
    if (mode == KL_CONTENT_CACHE || mode == KL_CONTENT_CACHED_READ)
        return kl_worker_start_background(worker, program, state, request, (size_t)length);
    return kl_worker_start(worker, program, state, request, (size_t)length);
}

static char *display_label(kl_core_json_span field) {
    char value[256];
    if (kl_core_json_span_str(field, value, sizeof(value)) || !value[0]) return NULL;
    return strdup(value);
}

static int chapter(const char *json, size_t length, void *context) {
    kl_book *book = context;
    enum { URL, NAME, VOLUME, OPENING, LINEAR_BEFORE, FIXED_PAGE, FIXED_ORIENTATION,
           ORIENTATION, BYTES, HASH, DISPLAY_NAME, DISPLAY_VOLUME, IS_VIP, VIP, OFFLINE_READY, NEW_CHAPTER };
    kl_core_json_field fields[] = {
        [URL] = {.key = "url"},
        [NAME] = {.key = "name"},
        [VOLUME] = {.key = "volumeTitle"},
        [OPENING] = {.key = "openingUrl"},
        [LINEAR_BEFORE] = {.key = "linearBefore"},
        [FIXED_PAGE] = {.key = "fixedPage"},
        [FIXED_ORIENTATION] = {.key = "fixedOrientation"},
        [ORIENTATION] = {.key = "orientation"},
        [BYTES] = {.key = "readingBytes"},
        [HASH] = {.key = "catalogHash"},
        [DISPLAY_NAME] = {.key = "displayName"},
        [DISPLAY_VOLUME] = {.key = "displayVolumeTitle"},
        [IS_VIP] = {.key = "isVip"},
        [VIP] = {.key = "vip"},
        [OFFLINE_READY] = {.key = "offlineReady"},
        [NEW_CHAPTER] = {.key = "newChapter"},
    };
    if (kl_core_json_fields(json, length, fields, sizeof(fields) / sizeof(fields[0]))) return -1;
    char url[KL_URL_CAP], name[256], volume[256], opening[KL_URL_CAP];
    if (book->count >= CHAPTER_COUNT_LIMIT ||
        kl_core_json_span_str(fields[URL].value, url, sizeof(url)) || !url[0]) return -1;
    if (kl_core_json_span_str(fields[NAME].value, name, sizeof(name)) || !name[0])
        snprintf(name, sizeof(name), "第 %zu 章", book->count + 1);
    if (kl_core_json_span_str(fields[VOLUME].value, volume, sizeof(volume))) volume[0] = '\0';
    if (kl_core_json_span_str(fields[OPENING].value, opening, sizeof(opening))) opening[0] = '\0';
    if (book->count == book->capacity) {
        size_t capacity = book->capacity ? 2 * book->capacity : 16;
        kl_chapter *items = realloc(book->chapters, capacity * sizeof(*items));
        if (!items) return -1;
        book->chapters = items;
        book->capacity = capacity;
    }
    kl_chapter next = {.name = strdup(name), .url = strdup(url),
                       .volume_title = volume[0] ? strdup(volume) : NULL,
                       .opening_url = opening[0] ? strdup(opening) : NULL};
    long orientation = 0, before;
    next.linear_before = SIZE_MAX;
    if (!kl_core_json_span_int(fields[LINEAR_BEFORE].value, &before) && before >= 0) next.linear_before = (size_t)before;
    if (kl_core_json_span_bool(fields[IS_VIP].value, &next.is_vip))
        (void)kl_core_json_span_bool(fields[VIP].value, &next.is_vip);
    (void)kl_core_json_span_bool(fields[FIXED_PAGE].value, &next.fixed_page);
    (void)kl_core_json_span_bool(fields[OFFLINE_READY].value, &next.offline_ready);
    if (!kl_core_json_span_bool(fields[NEW_CHAPTER].value, &next.new_chapter) && next.new_chapter)
        book->new_count++;
    int read_orientation = kl_core_json_span_int(fields[FIXED_ORIENTATION].value, &orientation);
    if (read_orientation) read_orientation = kl_core_json_span_int(fields[ORIENTATION].value, &orientation);
    if (!read_orientation && orientation >= 1 && orientation <= 2)
        next.orientation = (unsigned)orientation;
    long reading_bytes;
    if (!kl_core_json_span_int(fields[BYTES].value, &reading_bytes) &&
        reading_bytes > 0 && reading_bytes <= KL_CHAPTER_LIMIT)
        next.reading_bytes = (size_t)reading_bytes;
    if (!next.name || !next.url || (volume[0] && !next.volume_title) || (opening[0] && !next.opening_url)) {
        free(next.name);
        free(next.url);
        free(next.volume_title);
        free(next.opening_url);
        return -1;
    }
    if (book->count == 0) {
        char hash[17];
        if (!kl_core_json_span_str(fields[HASH].value, hash, sizeof(hash)) &&
            strlen(hash) == 16 && strspn(hash, "0123456789abcdef") == 16)
            book->toc_hash = (uint64_t)strtoull(hash, NULL, 16);
    }
    next.display_name = display_label(fields[DISPLAY_NAME].value);
    if (next.volume_title) next.display_volume_title = display_label(fields[DISPLAY_VOLUME].value);
    book->chapters[book->count++] = next;
    return 0;
}

static int valid_reply(const kl_worker *worker) {
    int ok = 0;
    return worker->reply && !kl_core_json_validate_object(worker->reply, worker->length) &&
           !kl_core_json_bool(worker->reply, worker->length, "ok", &ok) && ok;
}

int kl_book_cached(const kl_worker *worker) {
    int cached = 0;
    return valid_reply(worker) && !kl_core_json_bool(worker->reply, worker->length, "result.cached", &cached) && cached;
}

static int take_flags(kl_book *book, const kl_worker *worker, size_t first, size_t requested,
                      int updates, int partial) {
    char ready[KL_DIRECTORY_BATCH + 1];
    if (!requested || requested > (partial ? KL_DIRECTORY_BATCH : KL_OFFLINE_BATCH) ||
        !valid_reply(worker) ||
        kl_core_json_str(worker->reply, worker->length, "result.ready", ready, sizeof(ready))) return -1;
    size_t count = strlen(ready);
    if (!count || count > requested || (!partial && count != requested) || strspn(ready, "01") != count ||
        first >= book->linear_count || count > book->linear_count - first) return -1;
    size_t at = 0;
    for (size_t i = first; i < book->linear_count && at < count; ++i) {
        if (updates && !book->chapters[i].new_chapter) continue;
        book->chapters[i].offline_ready = ready[at++] == '1';
    }
    return at == count ? (int)count : -1;
}

int kl_book_take_checked(kl_book *book, const kl_worker *worker, size_t first, size_t count, int updates) {
    return take_flags(book, worker, first, count, updates, 0) < 0 ? -1 : 0;
}

int kl_book_take_cached_page(kl_book *book, const kl_worker *worker, size_t first, size_t requested) {
    return take_flags(book, worker, first, requested, 0, 1);
}

time_t kl_book_retry_at(const kl_worker *worker, time_t now) {
    long seconds;
    if (now < 0 || !worker->reply || kl_core_json_int(worker->reply, worker->length, "retryAfterSeconds", &seconds) ||
        seconds <= 0 || seconds > KL_SOURCE_WAIT_MAX) return 0;
    /* The worker rounds the remaining milliseconds up to seconds. The UI
       schedules at whole seconds, so skip the last partial second too. */
    return now + seconds + 1;
}

int kl_book_retry_stamp(time_t now, time_t retry, char stamp[KL_RETRY_STAMP]) {
    struct tm today, then;
    if (!localtime_r(&now, &today) || !localtime_r(&retry, &then)) return 0;
    int same_day = today.tm_year == then.tm_year && today.tm_yday == then.tm_yday;
    return strftime(stamp, KL_RETRY_STAMP, same_day ? "%H:%M:%S" : "%m-%d %H:%M:%S", &then) != 0;
}

const char *kl_book_rule_problem(const char *code) {
    if (!strcmp(code, "WEBVIEW_REQUIRED")) return "书源需要 WebView";
    if (!strcmp(code, "SCRIPT_TIMEOUT")) return "书源脚本超时";
    if (!strcmp(code, "SOURCE_SCRIPT_FAILED")) return "书源脚本执行出错";
    if (!strcmp(code, "SOURCE_LOGIN_REQUIRED")) return "书源要求登录";
    if (!strcmp(code, "SOURCE_VERIFICATION_REQUIRED")) return "书源需要验证码";
    if (!strcmp(code, "SOURCE_LOGIN_CHECK_FAILED")) return "书源登录检查失败";
    if (!strcmp(code, "SOURCE_PAGE_TOO_LARGE")) return "书源页面过大";
    if (!strcmp(code, "SOURCE_PAGE_INCOMPLETE")) return "书源页面不完整，请重试";
    if (!strcmp(code, "CHAPTER_ENCODING_REQUIRED")) return "章节无法读取";
    return NULL;
}

typedef struct {
    kl_book *book;
    size_t capacity;
} toc_entries;

static int toc_entry(const char *json, size_t length, void *context) {
    toc_entries *entries = context;
    kl_book *book = entries->book;
    enum { CHAPTER, DEPTH, NAME, NUMBER, FRAGMENT, DISPLAY_NAME };
    kl_core_json_field fields[] = {
        [CHAPTER] = {.key = "chapter"},
        [DEPTH] = {.key = "depth"},
        [NAME] = {.key = "name"},
        [NUMBER] = {.key = "chapterNumber"},
        [FRAGMENT] = {.key = "fragment"},
        [DISPLAY_NAME] = {.key = "displayName"},
    };
    if (kl_core_json_fields(json, length, fields, sizeof(fields) / sizeof(fields[0]))) return -1;
    kl_toc_entry entry = {0};
    char name[256];
    long index = 0, depth, number = (long)book->navigation_chapter_count + 1;
    int heading = kl_core_json_span_is_null(fields[CHAPTER].value);
    if (heading) number = 0;
    if (book->navigation_count >= CHAPTER_COUNT_LIMIT ||
        (!heading && (kl_core_json_span_int(fields[CHAPTER].value, &index) || index < 0 || (size_t)index >= book->count)) ||
        kl_core_json_span_int(fields[DEPTH].value, &depth) || depth < 0 || depth > 6 ||
        kl_core_json_span_str(fields[NAME].value, name, sizeof(name))) return -1;
    if (fields[NUMBER].value.text &&
        (kl_core_json_span_int(fields[NUMBER].value, &number) ||
         (number != 0 && (heading || number != (long)book->navigation_chapter_count + 1)))) return -1;
    if (book->navigation_count == entries->capacity) {
        size_t capacity = entries->capacity ? 2 * entries->capacity : 16;
        kl_toc_entry *items = realloc(book->navigation, capacity * sizeof(*items));
        if (!items) return -1;
        entries->capacity = capacity;
        book->navigation = items;
    }
    entry.name = strdup(name);
    if (!entry.name) return -1;
    /* The encoded directory entry bounds the size of its decoded fragment. */
    char *fragment = malloc(length + 1);
    if (!fragment || kl_core_json_span_str(fields[FRAGMENT].value, fragment, length + 1)) {
        free(fragment);
        free(entry.name);
        return -1;
    }
    if (*fragment) entry.fragment = fragment;
    else free(fragment);
    entry.display_name = display_label(fields[DISPLAY_NAME].value);
    entry.chapter = heading ? SIZE_MAX : (size_t)index;
    entry.chapter_number = (size_t)number;
    if (number) book->navigation_chapter_count++;
    entry.depth = (unsigned)depth;
    book->navigation[book->navigation_count++] = entry;
    return 0;
}

static int starts_volume(const kl_book *book, size_t i) {
    const char *volume = book->chapters[i].volume_title;
    const char *previous = i ? book->chapters[i - 1].volume_title : NULL;
    return volume && (!previous || strcmp(volume, previous));
}

static void build_volume_navigation(kl_book *book) {
    size_t groups = 0;
    for (size_t i = 0; i < book->count; i++) groups += starts_volume(book, i);
    if (!groups) return;
    kl_toc_entry *entries = calloc(book->count + groups, sizeof(*entries));
    if (!entries) return;
    size_t length = 0;
    for (size_t i = 0; i < book->count; i++) {
        const kl_chapter *chapter = &book->chapters[i];
        if (starts_volume(book, i))
            entries[length++] = (kl_toc_entry){.name = chapter->volume_title,
                                              .display_name = chapter->display_volume_title, .chapter = SIZE_MAX};
        entries[length++] = (kl_toc_entry){.name = chapter->name, .chapter = i, .chapter_number = i + 1,
                                          .display_name = chapter->display_name,
                                          .depth = chapter->volume_title != NULL};
    }
    book->navigation = entries;
    book->navigation_count = length;
    book->navigation_chapter_count = book->count;
    book->grouped_volumes = 1;
}

static void index_navigation(kl_book *book) {
    book->navigation_visible = book->navigation_count;
    book->navigation_tree = 0;
    for (size_t i = book->navigation_count; i > 0; i--) {
        kl_toc_entry *entry = &book->navigation[i - 1];
        size_t end = i;
        while (end < book->navigation_count && book->navigation[end].depth > entry->depth)
            end = book->navigation[end].subtree_end;
        entry->subtree_end = end;
        if (end > i) book->navigation_tree = 1;
    }
    (void)kl_toc_focus(book, SIZE_MAX);
}

int kl_book_take_toc(kl_book *book, const kl_worker *worker) {
    if (!valid_reply(worker)) return -1;
    kl_book toc = {0};
    toc_entries entries = {.book = &toc};
    int has_navigation = kl_core_json_has(worker->reply, worker->length, "result.chapters");
    if (!strcmp(book->source, KL_LOCAL_SOURCE)) {
        (void)kl_core_json_bool(worker->reply, worker->length, "result.fixedLayout", &toc.fixed_layout);
        if (toc.fixed_layout)
            (void)kl_core_json_bool(worker->reply, worker->length, "result.comicLayout", &toc.comic_layout);
        (void)kl_core_json_bool(worker->reply, worker->length, "result.fixedEpub", &toc.fixed_epub);
        if (toc.fixed_epub)
            (void)kl_core_json_bool(worker->reply, worker->length, "result.fixedRtl", &toc.fixed_rtl);
    }
    if (kl_core_json_array_view(worker->reply, worker->length,
                           has_navigation ? "result.chapters" : "result", chapter, &toc) ||
        !toc.count || (has_navigation && kl_core_json_array_view(worker->reply, worker->length,
                                                            "result.navigation", toc_entry, &entries))) {
        kl_book_close(&toc);
        return -1;
    }
    toc.linear_count = toc.count;
    if (!strcmp(book->source, KL_LOCAL_SOURCE) && kl_core_json_has(worker->reply, worker->length, "result.linearChapterCount")) {
        long count;
        if (kl_core_json_int(worker->reply, worker->length, "result.linearChapterCount", &count) ||
            count <= 0 || (size_t)count > toc.count) {
            kl_book_close(&toc);
            return -1;
        }
        toc.linear_count = (size_t)count;
        for (size_t i = toc.linear_count; i < toc.count; i++) {
            if (toc.chapters[i].linear_before <= toc.linear_count) continue;
            kl_book_close(&toc);
            return -1;
        }
    }
    book->chapters = toc.chapters;
    book->count = toc.count;
    book->new_count = toc.new_count;
    book->linear_count = toc.linear_count;
    book->capacity = toc.capacity;
    book->navigation = toc.navigation;
    book->navigation_count = toc.navigation_count;
    book->navigation_chapter_count = toc.navigation_chapter_count;
    book->grouped_volumes = 0;
    if (!book->navigation_count) build_volume_navigation(book);
    index_navigation(book);
    book->toc_hash = toc.toc_hash ? toc.toc_hash : kl_core_reader_text_hash(worker->reply, worker->length);
    book->fixed_layout = toc.fixed_layout;
    book->comic_layout = toc.comic_layout;
    book->fixed_epub = toc.fixed_epub;
    book->fixed_rtl = toc.fixed_rtl;
    return 0;
}

size_t kl_toc_count(const kl_book *book) {
    return book->navigation_count ? book->navigation_visible : book->linear_count;
}

int kl_toc_has_children(const kl_book *book, size_t entry) {
    return entry < book->navigation_count && book->navigation[entry].subtree_end > entry + 1;
}

size_t kl_toc_next(const kl_book *book, size_t entry) {
    if (entry < book->navigation_count && book->navigation[entry].collapsed)
        return book->navigation[entry].subtree_end;
    return entry + 1;
}

size_t kl_toc_at(const kl_book *book, size_t row) {
    if (row >= kl_toc_count(book)) return SIZE_MAX;
    if (book->navigation_visible == book->navigation_count) return row;
    size_t entry = 0;
    for (size_t i = 0; i < row; i++) entry = kl_toc_next(book, entry);
    return entry;
}

size_t kl_toc_visible_row(const kl_book *book, size_t entry) {
    size_t raw_count = book->navigation_count ? book->navigation_count : book->linear_count;
    if (entry >= raw_count) return SIZE_MAX;
    if (book->navigation_visible == book->navigation_count) return entry;
    size_t row = 0;
    for (size_t i = 0; i < raw_count; row++) {
        size_t next = kl_toc_next(book, i);
        if (entry < next) return row;
        i = next;
    }
    return SIZE_MAX;
}

static void recount_navigation(kl_book *book) {
    size_t visible = 0;
    for (size_t i = 0; i < book->navigation_count; i = kl_toc_next(book, i)) visible++;
    book->navigation_visible = visible;
}

size_t kl_toc_focus(kl_book *book, size_t entry) {
    if (book->navigation_tree) {
        for (size_t i = 0; i < book->navigation_count; i++) {
            kl_toc_entry *group = &book->navigation[i];
            if (group->subtree_end > i + 1 && !group->manual_fold)
                group->collapsed = !(i <= entry && entry < group->subtree_end);
        }
        recount_navigation(book);
    }
    return kl_toc_visible_row(book, entry);
}

void kl_toc_toggle(kl_book *book, size_t entry) {
    if (!kl_toc_has_children(book, entry)) return;
    kl_toc_entry *group = &book->navigation[entry];
    group->collapsed = !group->collapsed;
    group->manual_fold = 1;
    recount_navigation(book);
}

int kl_book_is_fixed(const kl_book *book, size_t index) {
    return book && index < book->count &&
           ((book->fixed_layout && index < book->linear_count) ||
            (book->fixed_epub && book->chapters[index].fixed_page));
}

size_t kl_book_adjacent_chapter(const kl_book *book, size_t index, int direction) {
    if (index >= book->count) return SIZE_MAX;
    size_t before = index < book->linear_count ? index + (direction > 0) : book->chapters[index].linear_before;
    if (direction < 0) return before ? before - 1 : SIZE_MAX;
    return before < book->linear_count ? before : SIZE_MAX;
}

static int base64_digit(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

int kl_decode_base64(char *text, size_t limit, size_t *length) {
    size_t input = strlen(text), output = 0;
    if (!input || input % 4) return -1;
    size_t padding = (text[input - 1] == '=') + (text[input - 2] == '=');
    if (input / 4 * 3 - padding > limit) return -1;
    for (size_t at = 0; at < input; at += 4) {
        int a = base64_digit(text[at]), b = base64_digit(text[at + 1]);
        unsigned pad = at + 4 == input ? (unsigned)padding : 0;
        int c = pad == 2 ? 0 : base64_digit(text[at + 2]);
        int d = pad ? 0 : base64_digit(text[at + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0 ||
            (pad == 2 && (b & 15)) || (pad == 1 && (c & 3))) return -1;
        text[output++] = (char)((a << 2) | (b >> 4));
        if (pad < 2) text[output++] = (char)((b << 4) | (c >> 2));
        if (!pad) text[output++] = (char)((c << 6) | d);
    }
    text[output] = 0;
    *length = output;
    return 0;
}

static int decode_chapter(char *text, size_t *length) {
    if (kl_decode_base64(text, KL_CHAPTER_LIMIT, length)) return -1;
    for (size_t at = 0; at < *length;) {
        uint32_t cp;
        if (kl_core_utf8_next(text, *length, &at, &cp) || !cp) return -1;
    }
    return 0;
}

static char *take_encoded_content(const kl_worker *worker, size_t *length) {
    enum { BASE64_LIMIT = 4 * ((KL_CHAPTER_LIMIT + 2) / 3) };
    if (!kl_core_json_has(worker->reply, worker->length, "result.bodyBase64")) return NULL;
    size_t limit = worker->length < BASE64_LIMIT ? worker->length : BASE64_LIMIT;
    char *body = malloc(limit + 1);
    if (!body) return NULL;
    if (kl_core_json_str(worker->reply, worker->length, "result.bodyBase64", body, limit + 1) ||
        decode_chapter(body, length)) {
        free(body);
        return NULL;
    }
    return body;
}

char *kl_book_take_content(const kl_worker *worker, size_t *length) {
    if (!valid_reply(worker)) return NULL;
    size_t limit = worker->length < KL_CHAPTER_LIMIT ? worker->length : KL_CHAPTER_LIMIT;
    char *body = malloc(limit + 1);
    if (!body) return NULL;
    if (kl_core_json_str(worker->reply, worker->length, "result.body", body, limit + 1) || !body[0]) {
        free(body);
        return take_encoded_content(worker, length);
    }
    *length = strlen(body);
    return body;
}

enum { FOOTNOTE_LIMIT = 512, FOOTNOTE_TEXT_CAP = 2049, EPUB_NOTE_TEXT_CAP = 4097,
       FOOTNOTE_BYTES_LIMIT = 64 * 1024 };

typedef struct {
    const char *body;
    size_t length, bytes;
    kl_book_notes *notes;
} footnote_parse;

static int note_span(const char *json, size_t size, const footnote_parse *parse, size_t *start, size_t *end) {
    int64_t first, last;
    if (kl_core_json_int64(json, size, "start", &first) || kl_core_json_int64(json, size, "end", &last) ||
        first < 0 || last <= first || (uint64_t)last > parse->length ||
        !kl_core_utf8_boundary(parse->body, parse->length, (size_t)first) ||
        !kl_core_utf8_boundary(parse->body, parse->length, (size_t)last)) return -1;
    *start = (size_t)first;
    *end = (size_t)last;
    return 0;
}

static int append_reference(footnote_parse *parse, kl_core_reader_footnote note, const char *text, const char *label) {
    kl_book_notes *notes = parse->notes;
    note.text = strdup(text);
    char padded[8];
    size_t digits = strspn(label, "0123456789");
    if (digits && digits < sizeof(padded) - 2 && !label[digits]) {
        snprintf(padded, sizeof(padded), "[%s]", label);
        label = padded;
    }
    const char *marker = strdup(label);
    if (!note.text || !marker) {
        free((char *)note.text);
        free((char *)marker);
        return -1;
    }
    parse->bytes += strlen(text);
    notes->references[notes->reference_count++] = note;
    notes->markers[notes->marker_count++] = (kl_core_layout_marker){
        .start = note.start, .end = note.end, .label = marker, .keep_with_previous = 1,
    };
    return 0;
}

static int parse_reference(const char *json, size_t size, void *context) {
    footnote_parse *parse = context;
    kl_book_notes *notes = parse->notes;
    kl_core_reader_footnote note = {0};
    char text[FOOTNOTE_TEXT_CAP];
    if (notes->reference_count == FOOTNOTE_LIMIT ||
        note_span(json, size, parse, &note.start, &note.end) ||
        (notes->reference_count && notes->references[notes->reference_count - 1].end > note.start) ||
        kl_core_json_str(json, size, "text", text, sizeof(text)) || !text[0] ||
        parse->bytes + strlen(text) > FOOTNOTE_BYTES_LIMIT) return -1;
    char label[24];
    size_t used = 0;
    for (size_t i = note.start; i < note.end; i++) {
        unsigned char byte = (unsigned char)parse->body[i];
        if (byte == ' ' || byte == '\t') continue;
        if (used == sizeof(label) - 1) return -1;
        label[used++] = (char)byte;
    }
    if (!used) return -1;
    label[used] = '\0';
    return append_reference(parse, note, text, label);
}

static int parse_hidden_note(const char *json, size_t size, void *context) {
    footnote_parse *parse = context;
    kl_book_notes *notes = parse->notes;
    kl_core_layout_marker marker = {.label = ""};
    if (notes->marker_count == 2 * FOOTNOTE_LIMIT ||
        note_span(json, size, parse, &marker.start, &marker.end) ||
        (notes->marker_count > notes->reference_count &&
         notes->markers[notes->marker_count - 1].end > marker.start)) return -1;
    for (size_t i = 0; i < notes->reference_count; i++) {
        const kl_core_reader_footnote *note = &notes->references[i];
        if (note->start >= marker.end) break;
        if (note->end > marker.start) return -1;
    }
    notes->markers[notes->marker_count++] = marker;
    return 0;
}

static int compare_note_markers(const void *left, const void *right) {
    size_t a = ((const kl_core_layout_marker *)left)->start, b = ((const kl_core_layout_marker *)right)->start;
    return (a > b) - (a < b);
}

void kl_book_notes_close(kl_book_notes *notes) {
    for (size_t i = 0; i < notes->reference_count; i++) free((char *)notes->references[i].text);
    for (size_t i = 0; i < notes->marker_count; i++)
        if (notes->markers[i].label[0]) free((char *)notes->markers[i].label);
    free(notes->references);
    free(notes->markers);
    *notes = (kl_book_notes){0};
}

int kl_book_notes_project(kl_book_notes *notes, const kl_core_reader *view) {
    kl_text_view raw = kl_reader_original(view);
    for (size_t i = 0; i < notes->marker_count; i++) {
        const kl_core_layout_marker *marker = &notes->markers[i];
        size_t first = kl_text_to_display(view, marker->start, KL_TEXT_START);
        size_t last = kl_text_to_display(view, marker->end, KL_TEXT_END);
        if (first == SIZE_MAX || last == SIZE_MAX || last < first ||
            last - first != marker->end - marker->start ||
            memcmp(view->text + first, raw.text + marker->start, last - first)) return -1;
    }
    for (size_t i = 0; i < notes->marker_count; i++) {
        kl_core_layout_marker *marker = &notes->markers[i];
        marker->start = kl_text_to_display(view, marker->start, KL_TEXT_START);
        marker->end = kl_text_to_display(view, marker->end, KL_TEXT_END);
    }
    for (size_t i = 0; i < notes->reference_count; i++) {
        kl_core_reader_footnote *note = &notes->references[i];
        note->start = kl_text_to_display(view, note->start, KL_TEXT_START);
        note->end = kl_text_to_display(view, note->end, KL_TEXT_END);
    }
    return 0;
}

void kl_book_take_footnotes(const kl_worker *worker, const char *body, size_t length, kl_book_notes *notes) {
    if (!kl_core_json_has(worker->reply, worker->length, "result.footnotes")) return;
    notes->references = calloc(FOOTNOTE_LIMIT, sizeof(*notes->references));
    notes->markers = calloc(2 * FOOTNOTE_LIMIT, sizeof(*notes->markers));
    footnote_parse parse = {.body = body, .length = length, .notes = notes};
    if (!notes->references || !notes->markers ||
        kl_core_json_array_view(worker->reply, worker->length, "result.footnotes.references", parse_reference, &parse) ||
        !notes->reference_count ||
        kl_core_json_array_view(worker->reply, worker->length, "result.footnotes.hidden", parse_hidden_note, &parse))
        kl_book_notes_close(notes);
    else
        qsort(notes->markers, notes->marker_count, sizeof(*notes->markers), compare_note_markers);
}

typedef struct {
    footnote_parse parse;
    const kl_core_document *document;
} epub_note_parse;

static int epub_note_space(uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == 0xa0 || cp == 0x3000;
}

static int same_epub_label(const char *body, size_t start, size_t end, const char *label) {
    size_t at = 0, size = strlen(label);
    while (start < end) {
        size_t first = start;
        uint32_t cp;
        if (kl_core_utf8_next(body, end, &start, &cp)) return 0;
        if (epub_note_space(cp)) continue;
        size_t bytes = start - first;
        if (bytes > size - at || memcmp(body + first, label + at, bytes)) return 0;
        at += bytes;
    }
    return at == size;
}

static const kl_core_document_block *epub_note_block(const kl_core_document *doc, size_t position, const char *id,
                                               int allow_paragraph) {
    for (size_t i = 0; i < doc->block_count; i++) {
        const kl_core_document_block *block = &doc->blocks[i];
        if (!id && block->start > position) break;
        if ((block->kind != KL_CORE_BLOCK_NOTE && !(allow_paragraph && block->kind == KL_CORE_BLOCK_PARAGRAPH)) ||
            block->start >= block->end || block->end > doc->length) continue;
        if (id ? block->id && !strcmp(block->id, id) : position < block->end) return block;
    }
    return NULL;
}

static int parse_epub_reference(const char *json, size_t size, void *context) {
    epub_note_parse *batch = context;
    footnote_parse *parse = &batch->parse;
    kl_book_notes *notes = parse->notes;
    const kl_core_document *doc = batch->document;
    char target[1024], label[24], text[EPUB_NOTE_TEXT_CAP], id[96];
    if (kl_core_json_str(json, size, "target", target, sizeof(target)) || !target[0] ||
        kl_core_json_str(json, size, "label", label, sizeof(label)) || !label[0] ||
        kl_core_json_str(json, size, "text", text, sizeof(text)) || !text[0]) return -1;
    size_t before = notes->reference_count, bytes = strlen(text);
    for (size_t i = 0; i < doc->resource_count; i++) {
        const kl_core_document_resource *ref = &doc->resources[i];
        if (notes->reference_count == FOOTNOTE_LIMIT || notes->marker_count == 2 * FOOTNOTE_LIMIT ||
            bytes > FOOTNOTE_BYTES_LIMIT - parse->bytes) break;
        if ((ref->kind != KL_CORE_RESOURCE_NOTEREF && ref->kind != KL_CORE_RESOURCE_LINK) ||
            !ref->target || strcmp(ref->target, target) || ref->start >= ref->end || ref->end > doc->length ||
            !same_epub_label(doc->text, ref->start, ref->end, label) || epub_note_block(doc, ref->start, NULL, 0)) continue;
        kl_core_reader_footnote note = {.start = ref->start, .end = ref->end};
        if (append_reference(parse, note, text, label)) return -1;
    }
    if (notes->reference_count == before || notes->marker_count == 2 * FOOTNOTE_LIMIT ||
        kl_core_json_str(json, size, "localId", id, sizeof(id))) return 0;
    int paragraph = 0;
    (void)kl_core_json_bool(json, size, "localParagraph", &paragraph);
    const kl_core_document_block *definition = epub_note_block(doc, 0, id, paragraph);
    size_t anchor;
    if (!definition && !kl_core_document_find_anchor(doc, id, &anchor))
        definition = epub_note_block(doc, anchor, NULL, paragraph);
    if (!definition) return 0;
    /* Nested note containers can start before their paragraph separator.
       The layout consumes that separator before checking marker boundaries. */
    size_t start = definition->start;
    while (start < definition->end) {
        size_t next = start;
        uint32_t cp;
        if (kl_core_utf8_next(doc->text, definition->end, &next, &cp) || !epub_note_space(cp)) break;
        start = next;
    }
    if (start == definition->end) return 0;
    for (size_t i = 0; i < notes->marker_count; i++) {
        const kl_core_layout_marker *marker = &notes->markers[i];
        if (marker->start < definition->end && marker->end > start) return 0;
    }
    notes->markers[notes->marker_count++] = (kl_core_layout_marker){
        .start = start, .end = definition->end, .label = ""
    };
    return 0;
}

static int compare_note_references(const void *left, const void *right) {
    size_t a = ((const kl_core_reader_footnote *)left)->start, b = ((const kl_core_reader_footnote *)right)->start;
    return (a > b) - (a < b);
}

void kl_book_take_epub_notes(const kl_worker *worker, const kl_core_document *document, kl_book_notes *notes) {
    if (!document->resource_count || !kl_core_json_has(worker->reply, worker->length, "result.epubNotes")) return;
    notes->references = calloc(FOOTNOTE_LIMIT, sizeof(*notes->references));
    notes->markers = calloc(2 * FOOTNOTE_LIMIT, sizeof(*notes->markers));
    epub_note_parse batch = {.parse = {.notes = notes}, .document = document};
    if (!notes->references || !notes->markers ||
        kl_core_json_array_view(worker->reply, worker->length, "result.epubNotes", parse_epub_reference, &batch) ||
        !notes->reference_count) {
        kl_book_notes_close(notes);
        return;
    }
    qsort(notes->references, notes->reference_count, sizeof(*notes->references), compare_note_references);
    qsort(notes->markers, notes->marker_count, sizeof(*notes->markers), compare_note_markers);
}

size_t kl_book_find_chapter(const kl_book *book, const char *url) {
    for (size_t i = 0; i < book->count; i++) {
        if (!strcmp(book->chapters[i].url, url)) return i;
    }
    for (size_t i = 0; i < book->count; i++) {
        const char *opening = book->chapters[i].opening_url;
        if (opening && !strcmp(opening, url)) return i;
    }
    return SIZE_MAX;
}

int kl_book_position_path(char *path, size_t capacity, const char *progress, const char *id, const char *binding) {
    int original = !strcmp(id, binding);
    int length = snprintf(path, capacity, "%s/%s%s%s.json", progress, id,
                          original ? "" : ".", original ? "" : binding);
    return length < 0 || (size_t)length >= capacity ? -1 : 0;
}

static int valid_document(const char *document) {
    return strlen(document) == 16 && strspn(document, "0123456789abcdef") == 16;
}

static int at_destination(const kl_relocation *move, const char *document, size_t anchor) {
    return move->document[0] && move->at_anchor == anchor && !strcmp(move->at_document, document);
}

int kl_book_read_position(const char *path, const char *expected_source, const char *expected_toc, kl_position *position) {
    *position = (kl_position){.px = 42};
    size_t length;
    char *json = kl_read_text(path, BOOK_FILE_LIMIT, &length);
    if (!json) return -1;
    char source[sizeof(((kl_book *)0)->source)], toc[KL_URL_CAP];
    long version, px;
    int64_t offset;
    kl_position saved = {0};
    int valid = !kl_core_json_validate_object(json, length) &&
        !kl_core_json_int(json, length, "version", &version) && version == 1 &&
        !kl_core_json_str(json, length, "source", source, sizeof(source)) && !strcmp(source, expected_source) &&
        !kl_core_json_str(json, length, "toc", toc, sizeof(toc)) && !strcmp(toc, expected_toc) &&
        !kl_core_json_str(json, length, "chapter", saved.chapter, sizeof(saved.chapter)) && saved.chapter[0] &&
        !kl_core_json_str(json, length, "document", saved.document, sizeof(saved.document)) &&
        !kl_core_json_int64(json, length, "offset", &offset) && offset >= 0 && offset <= KL_CHAPTER_LIMIT;
    /* A legacy font size is cosmetic. Keep the chapter, anchor and completion. */
    if (!valid || kl_core_json_int(json, length, "px", &px) ||
        px < KL_CORE_READER_STYLE_MIN || px > KL_CORE_READER_SIZE_MAX) px = position->px;
    if (valid && offset && kl_core_json_str(json, length, "context", saved.context, sizeof(saved.context)))
        saved.context[0] = '\0';
    if (valid && kl_core_json_str(json, length, "finishedChapter", saved.finished_chapter, sizeof(saved.finished_chapter)))
        saved.finished_chapter[0] = '\0';
    if (valid && strstr(json, "\"relocated\"")) {
        kl_relocation move = {0};
        int64_t from, at;
        if (!kl_core_json_str(json, length, "relocated.document", move.document, sizeof(move.document)) &&
            valid_document(move.document) &&
            !kl_core_json_int64(json, length, "relocated.offset", &from) && from >= 0 && from <= KL_CHAPTER_LIMIT &&
            !kl_core_json_str(json, length, "relocated.atDocument", move.at_document, sizeof(move.at_document)) &&
            !strcmp(move.at_document, saved.document) &&
            !kl_core_json_int64(json, length, "relocated.atOffset", &at) && at == offset) {
            move.anchor = (size_t)from;
            move.at_anchor = (size_t)at;
            saved.relocated = move;
        }
    }
    free(json);
    if (!valid) return -1;
    saved.px = (unsigned)px;
    saved.anchor = (size_t)offset;
    *position = saved;
    return 0;
}

size_t kl_book_position(const kl_book *book, const char *path, kl_position *position) {
    if (kl_book_read_position(path, book->source, book->toc_url, position)) {
        /* Start at the beginning only on first open. For an unreadable or
           mismatched position let the user pick a chapter before saving. */
        struct stat info;
        if (stat(path, &info)) return errno == ENOENT ? 0 : SIZE_MAX;
        /* A directory at the save path blocks writes but contains no
           position to protect. Still allow reading in unsaved mode. */
        return S_ISDIR(info.st_mode) ? 0 : SIZE_MAX;
    }
    if (!book->linear_count || strcmp(position->finished_chapter, book->chapters[book->linear_count - 1].url))
        position->finished_chapter[0] = '\0';
    return kl_book_find_chapter(book, position->chapter);
}

static FILE *begin_save(const char *path, char *temp, size_t capacity) {
    int length = snprintf(temp, capacity, "%s.tmp.XXXXXX", path);
    if (length < 0 || (size_t)length >= capacity) return NULL;
    int fd = mkstemp(temp);
    if (fd < 0) return NULL;
    FILE *file = fdopen(fd, "w");
    if (!file) {
        int error = errno;
        close(fd);
        unlink(temp);
        errno = error;
    }
    return file;
}

static int sync_path(const char *path, int flags) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | flags);
    if (fd < 0) return -1;
    int result = fsync(fd);
    if (close(fd)) return -1;
    return result;
}

static int sync_saved_file(const char *path) {
    char parent[1050];
    int size = snprintf(parent, sizeof(parent), "%s", path);
    if (size < 0 || (size_t)size >= sizeof(parent)) return -1;
    char *name = strrchr(parent, '/');
    if (name) {
        if (name == parent) name++;
        *name = '\0';
    }
    /* The Kindle USB filesystem must flush both the published file and its new name. */
    if (sync_path(path, 0)) return -1;
    if (sync_path(name ? parent : ".", O_DIRECTORY)) return -1;
#ifdef KL_DEVICE
    /* Flush the loop backing of the FAT USB volume as well as the FSP view. */
    struct statfs backing;
    if (!strncmp(path, "/mnt/us/", sizeof("/mnt/us/") - 1) &&
        !statfs("/mnt/base-us", &backing) && backing.f_type == MSDOS_SUPER_MAGIC)
        sync();
#endif
    return 0;
}

static int finish_save(FILE *file, const char *temp, const char *path, int ok) {
    ok = ok && fflush(file) == 0 && fsync(fileno(file)) == 0;
    /* Preserve the write failure through close and staging-file cleanup. */
    int error = ok ? 0 : errno;
    if (fclose(file) && ok) {
        error = errno;
        ok = 0;
    }
    if (!ok || rename(temp, path)) {
        if (ok) error = errno;
        unlink(temp);
        errno = error;
        return -1;
    }
    return sync_saved_file(path);
}

int kl_storage_replace_text(const char *path, const char *text) {
    char temp[1050];
    FILE *file = begin_save(path, temp, sizeof(temp));
    return file ? finish_save(file, temp, path, fputs(text, file) >= 0) : -1;
}

static int matches_snapshot(const char *path, const char *original) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return 0;
    struct stat st;
    size_t left = strlen(original);
    int ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size == (off_t)left;
    char buffer[8192];
    while (ok && left) {
        ssize_t n = read(fd, buffer, left < sizeof(buffer) ? left : sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0 || memcmp(buffer, original, (size_t)n)) { ok = 0; break; }
        original += n;
        left -= (size_t)n;
    }
    close(fd);
    return ok;
}

/* The caller holds the reading lease. Keep a distinct, durable original on
   the USB volume before publishing repairs, even on filesystems without links. */
int kl_storage_repair_text(const char *path, const char *original, const char *replacement) {
    char backup[1050];
    int n = snprintf(backup, sizeof(backup), "%s.bak-XXXXXX", path);
    if (n < 0 || (size_t)n >= sizeof(backup) || !matches_snapshot(path, original)) return -1;
    int fd = mkstemp(backup);
    if (fd < 0) return -1;
    FILE *file = fdopen(fd, "w");
    int ok = file && fputs(original, file) >= 0 && !fflush(file) && !fsync(fd);
    if (file ? fclose(file) : close(fd)) ok = 0;
    if (!ok || sync_saved_file(backup) || !matches_snapshot(backup, original)) {
        unlink(backup);
        return -1;
    }
    if (!matches_snapshot(path, original)) return -1;
    return kl_storage_replace_text(path, replacement);
}

int kl_shelf_columns_load(const char *state) {
    char path[1024];
    int length = snprintf(path, sizeof(path), "%s/shelf-columns", state);
    if (length < 0 || (size_t)length >= sizeof(path)) return KL_SHELF_MIN_COLUMNS;
    FILE *file = fopen(path, "r");
    if (!file) return KL_SHELF_MIN_COLUMNS;
    int columns = fgetc(file) - '0';
    int end = fgetc(file);
    fclose(file);
    if (end != '\n' || columns < KL_SHELF_MIN_COLUMNS || columns > KL_SHELF_MAX_COLUMNS)
        return KL_SHELF_MIN_COLUMNS;
    return columns;
}

int kl_shelf_columns_save(const char *state, int columns) {
    char path[1024], temp[1050];
    int length = snprintf(path, sizeof(path), "%s/shelf-columns", state);
    if (length < 0 || (size_t)length >= sizeof(path) ||
        columns < KL_SHELF_MIN_COLUMNS || columns > KL_SHELF_MAX_COLUMNS) return -1;
    FILE *file = begin_save(path, temp, sizeof(temp));
    if (!file) return -1;
    return finish_save(file, temp, path, fprintf(file, "%d\n", columns) > 0);
}

int kl_review_marks_hidden(const char *path) {
    FILE *file = path ? fopen(path, "r") : NULL;
    if (!file) return 0;
    int hidden = fgetc(file) == '0' && fgetc(file) == '\n';
    fclose(file);
    return hidden;
}

int kl_review_marks_save(const char *path, int hidden) {
    char temp[1050];
    if (!path) return 0;
    FILE *file = begin_save(path, temp, sizeof(temp));
    if (!file) return -1;
    return finish_save(file, temp, path, fputs(hidden ? "0\n" : "1\n", file) >= 0);
}

int kl_plain_save(const kl_core_reader *reader, const char *path) {
    if (kl_core_reader_save(reader, path)) return -1;
    return sync_saved_file(path);
}

enum { MIN_POSITION_CONTEXT = 24 };

static void position_context(const kl_core_reader *reader, char context[KL_POSITION_CONTEXT + 1]) {
    context[0] = '\0';
    kl_text_view original = kl_reader_original(reader);
    size_t anchor = kl_reader_original_anchor(reader);
    if (!anchor || !kl_core_utf8_boundary(original.text, original.length, anchor)) return;
    size_t end = anchor + KL_POSITION_CONTEXT;
    if (end > original.length) end = original.length;
    while (!kl_core_utf8_boundary(original.text, original.length, end)) end--;
    size_t length = end - anchor;
    if (length < MIN_POSITION_CONTEXT) return;
    memcpy(context, original.text + anchor, length);
    context[length] = '\0';
}

int kl_book_save(const kl_book *book, size_t index, const kl_core_reader *reader, const char *path,
                 const char *finished_chapter, kl_relocation *relocated) {
    char source[6 * sizeof(book->source) + 3], toc[6 * KL_URL_CAP + 3], url[6 * KL_URL_CAP + 3];
    char finished[6 * KL_URL_CAP + 3];
    char context[KL_POSITION_CONTEXT + 1], quoted_context[6 * KL_POSITION_CONTEXT + 3];
    size_t anchor = kl_reader_original_anchor(reader);
    if (anchor == SIZE_MAX) return -1;
    char document[17];
    snprintf(document, sizeof(document), "%016" PRIx64, kl_reader_original(reader).hash);
    if (relocated && !at_destination(relocated, document, anchor)) *relocated = (kl_relocation){0};
    position_context(reader, context);
    if (index >= book->count || kl_core_json_quote(book->source, source, sizeof(source)) < 0 ||
        kl_core_json_quote(book->toc_url, toc, sizeof(toc)) < 0 ||
        kl_core_json_quote(book->chapters[index].url, url, sizeof(url)) < 0 ||
        kl_core_json_quote(context, quoted_context, sizeof(quoted_context)) < 0) return -1;
    int complete = finished_chapter && !strcmp(finished_chapter, book->chapters[book->linear_count - 1].url);
    if (complete && kl_core_json_quote(finished_chapter, finished, sizeof(finished)) < 0) return -1;
    char temp[1024];
    FILE *file = begin_save(path, temp, sizeof(temp));
    if (!file) return -1;
    int ok = fprintf(file, "{\"version\":1,\"source\":%s,\"toc\":%s,\"chapter\":%s,"
                    "\"document\":\"%s\",\"offset\":%zu,\"px\":%u,\"context\":%s",
                    source, toc, url, document, anchor, reader->px, quoted_context) > 0;
    if (ok && relocated && relocated->document[0])
        ok = fprintf(file, ",\"relocated\":{\"document\":\"%s\",\"offset\":%zu,"
                     "\"atDocument\":\"%s\",\"atOffset\":%zu}",
                     relocated->document, relocated->anchor, document, anchor) > 0;
    if (ok && complete) ok = fprintf(file, ",\"finishedChapter\":%s", finished) > 0;
    if (ok) ok = fputs("}\n", file) != EOF;
    return finish_save(file, temp, path, ok);
}

static int download_path(const char *position, char *path, size_t capacity) {
    int length = snprintf(path, capacity, "%s.download", position);
    return length < 0 || (size_t)length >= capacity ? -1 : 0;
}

typedef struct {
    char first[KL_URL_CAP], catalog[17];
    size_t next, total;
} download_checkpoint;

static int load_download(const char *source, const char *toc, const char *position,
                         download_checkpoint *checkpoint) {
    char path[1024];
    if (download_path(position, path, sizeof(path))) return -1;
    size_t length;
    char *json = kl_read_text(path, BOOK_FILE_LIMIT, &length);
    if (!json) return -1;
    char saved_source[256], saved_toc[KL_URL_CAP];
    long version, saved_next, total = 0;
    int cache_synced = 0;
    int valid = !kl_core_json_validate_object(json, length) &&
        !kl_core_json_int(json, length, "version", &version) && (version == 1 || version == 2) &&
        !kl_core_json_str(json, length, "source", saved_source, sizeof(saved_source)) && !strcmp(saved_source, source) &&
        !kl_core_json_str(json, length, "toc", saved_toc, sizeof(saved_toc)) && !strcmp(saved_toc, toc) &&
        !kl_core_json_str(json, length, "first", checkpoint->first, sizeof(checkpoint->first)) &&
        !kl_core_json_str(json, length, "catalog", checkpoint->catalog, sizeof(checkpoint->catalog)) &&
        !kl_core_json_int(json, length, "next", &saved_next) && saved_next >= 0 && saved_next <= CHAPTER_COUNT_LIMIT;
    if (valid) {
        (void)kl_core_json_bool(json, length, "cacheSynced", &cache_synced);
        (void)kl_core_json_int(json, length, "total", &total);
    }
    free(json);
    if (!valid) return -1;
    checkpoint->next = cache_synced ? (size_t)saved_next : 0;
    checkpoint->total = total >= saved_next && total <= CHAPTER_COUNT_LIMIT ? (size_t)total : 0;
    return 0;
}

int kl_book_download_progress(const char *source, const char *toc, const char *position,
                              size_t *next, size_t *total) {
    download_checkpoint checkpoint;
    if (load_download(source, toc, position, &checkpoint)) return -1;
    *next = checkpoint.next;
    *total = checkpoint.total;
    return 0;
}

int kl_book_download_load(const kl_book *book, const char *position, size_t *next) {
    download_checkpoint checkpoint;
    if (!book->linear_count || load_download(book->source, book->toc_url, position, &checkpoint)) return -1;
    char hash[17];
    snprintf(hash, sizeof(hash), "%016" PRIx64, book->toc_hash);
    /* Recheck old checkpoints: they may have been saved before the cache rename reached disk. */
    int same_catalog = !strcmp(checkpoint.first, book->chapters[0].url) && !strcmp(checkpoint.catalog, hash);
    *next = same_catalog && checkpoint.next <= book->linear_count ? checkpoint.next : 0;
    return 0;
}

int kl_book_download_save(const kl_book *book, const char *position, size_t next) {
    char path[1024], temp[1024];
    char source[6 * sizeof(book->source) + 3], toc[6 * KL_URL_CAP + 3], first[6 * KL_URL_CAP + 3];
    if (!book->linear_count || next > book->linear_count ||
        download_path(position, path, sizeof(path)) ||
        kl_core_json_quote(book->source, source, sizeof(source)) < 0 ||
        kl_core_json_quote(book->toc_url, toc, sizeof(toc)) < 0 ||
        kl_core_json_quote(book->chapters[0].url, first, sizeof(first)) < 0) return -1;
    FILE *file = begin_save(path, temp, sizeof(temp));
    if (!file) return -1;
    /* Older readers only see address-keyed chapters and must recheck the cache. */
    int version = book->book_url[0] ? 2 : 1;
    int ok = fprintf(file, "{\"version\":%d,\"source\":%s,\"toc\":%s,\"first\":%s,"
                     "\"catalog\":\"%016" PRIx64 "\",\"next\":%zu,\"total\":%zu,\"cacheSynced\":true}\n",
                     version, source, toc, first, book->toc_hash, next, book->linear_count) > 0;
    return finish_save(file, temp, path, ok);
}

static int restore_anchor(kl_core_reader *reader, size_t anchor) {
    anchor = kl_reader_restore_original_anchor(reader, anchor);
    if (!kl_core_utf8_boundary(reader->text, reader->length, anchor)) return -1;
    reader->anchor = anchor;
    reader->page = kl_core_layout_page_at(&reader->layout, anchor);
    return 0;
}

static int restore_context(kl_core_reader *reader, const char *context) {
    kl_text_view original = kl_reader_original(reader);
    kl_passage match = kl_text_find_passage(original.text, "", context, "", MIN_POSITION_CONTEXT);
    return match.start == SIZE_MAX ? -1 : restore_anchor(reader, match.start);
}

/* Keep the original endpoint across repeated opens and chapter refreshes.
   A failed lookup or an explicit navigation must never acquire this hint. */
static void track_relocation(kl_relocation *move, const char *document, size_t anchor,
                             const kl_core_reader *reader) {
    if (!at_destination(move, document, anchor)) {
        *move = (kl_relocation){0};
        if (!valid_document(document) || anchor == SIZE_MAX) return;
        memcpy(move->document, document, sizeof(move->document));
        move->anchor = anchor;
    }
    snprintf(move->at_document, sizeof(move->at_document), "%016" PRIx64, kl_reader_original(reader).hash);
    move->at_anchor = kl_reader_original_anchor(reader);
    if (!strcmp(move->document, move->at_document) || move->at_anchor == SIZE_MAX)
        *move = (kl_relocation){0};
}

int kl_book_restore(const kl_position *position, kl_core_reader *reader, kl_relocation *relocated) {
    char document[17];
    snprintf(document, sizeof(document), "%016" PRIx64, kl_reader_original(reader).hash);
    if (position->anchor && (!strcmp(document, position->document) ?
        restore_anchor(reader, position->anchor) : restore_context(reader, position->context))) return -1;
    *relocated = position->relocated;
    track_relocation(relocated, position->document, position->anchor, reader);
    return 0;
}

int kl_book_relocate(const kl_core_reader *previous, kl_core_reader *reader, kl_relocation *relocated) {
    kl_text_view before = kl_reader_original(previous), after = kl_reader_original(reader);
    size_t anchor = kl_reader_original_anchor(previous);
    if (previous->anchor) {
        if (before.length <= after.length && !memcmp(before.text, after.text, before.length)) {
            if (restore_anchor(reader, anchor)) return -1;
        } else {
            char context[KL_POSITION_CONTEXT + 1];
            position_context(previous, context);
            if (restore_context(reader, context)) return -1;
        }
    }
    char document[17];
    snprintf(document, sizeof(document), "%016" PRIx64, before.hash);
    track_relocation(relocated, document, anchor, reader);
    return 0;
}
