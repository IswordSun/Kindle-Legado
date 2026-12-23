#include "reviews.h"
#include "text_projection.h"
#include "protocol/json_util.h"
#include "ui/painter.h"
#include "vendor/stb_image.h"

#include <inttypes.h>
#include <stdio.h>

static int hit(kl_core_ui_box box, int x, int y) {
    return x >= box.x && x < box.x + box.w && y >= box.y && y < box.y + box.h;
}

int kl_review_supported(const char *url) {
    if (!url) return 0;
    if (!strncmp(url, "https://", 8)) url += 8;
    else if (!strncmp(url, "http://", 7)) url += 7;
    else return 0;
    return !strncmp(url, "m.jjwxc.net/book2/", sizeof("m.jjwxc.net/book2/") - 1) ||
           !strncmp(url, "www.jjwxc.net/onebook.php?", sizeof("www.jjwxc.net/onebook.php?") - 1);
}

static int quote(const char *value, char *out, size_t capacity) {
    return kl_core_json_quote(value, out, capacity) < 0 ? -1 : 0;
}

static int reply_ok(const kl_worker *worker) {
    int ok = 0;
    return !kl_core_json_bool(worker->reply, worker->length, "ok", &ok) && ok;
}

static int add_mark(const char *json, size_t length, void *context) {
    kl_review_marks *marks = context;
    long id, end, count;
    if (kl_core_json_int(json, length, "id", &id) || kl_core_json_int(json, length, "end", &end) ||
        kl_core_json_int(json, length, "count", &count) || id < 1 || id > 2147483647 || end < 1 ||
        end > KL_CHAPTER_LIMIT || count < 1) return -1;
    if (marks->count < KL_REVIEW_MARK_LIMIT)
        marks->marks[marks->count++] = (kl_review_mark){(unsigned)id, (unsigned)end, count > 99 ? 100 : (unsigned)count};
    return 0;
}

int kl_review_update(kl_review_marks *marks, const kl_core_reader *reader, const char *url,
                     const char *program, const char *state, const kl_book *book, size_t index, int start) {
    if (!url || strlen(url) >= sizeof(marks->url)) url = "";
    uint64_t original_hash = kl_reader_original(reader).hash;
    if (strcmp(marks->url, url) || marks->document != original_hash) {
        kl_worker_close(&marks->worker);
        marks->document = original_hash;
        marks->count = 0;
        marks->attempted = 0;
        strcpy(marks->url, url);
    }
    if (marks->worker.pid) {
        int status = kl_worker_poll(&marks->worker);
        if (!status) return 0;
        char document[17], received[17];
        snprintf(document, sizeof(document), "%016" PRIx64, original_hash);
        kl_worker *worker = &marks->worker;
        if (status == 1 && reply_ok(worker) &&
            !kl_core_json_str(worker->reply, worker->length, "result.document", received, sizeof(received)) &&
            !strcmp(document, received) &&
            kl_core_json_array_view(worker->reply, worker->length, "result.marks", add_mark, marks)) marks->count = 0;
        kl_worker_close(worker);
        printf("review_marks=%zu\n", marks->count);
        return marks->count > 0;
    }
    if (!start || marks->attempted || !marks->url[0] || !book) return 0;
    marks->attempted = 1;
    char target[6 * KL_URL_CAP + 3], token[6 * sizeof(book->source) + 3];
    char book_url[sizeof(target)], toc_url[sizeof(target)];
    if (quote(url, target, sizeof(target)) || quote(book->source, token, sizeof(token)) ||
        quote(book->book_url, book_url, sizeof(book_url)) || quote(book->toc_url, toc_url, sizeof(toc_url))) return 0;
    char fields[KL_BOOK_FIELDS_CAP];
    if (index >= book->count || strcmp(book->chapters[index].url, url) ||
        kl_book_script_fields(book, index, fields)) return 0;
    char request[sizeof(target) + sizeof(token) + sizeof(book_url) + sizeof(toc_url) + sizeof(fields) + 96];
    int length = snprintf(request, sizeof(request),
                          "{\"op\":\"review_marks\",\"url\":%s,\"source\":%s,\"book_url\":%s,\"toc_url\":%s,%s}",
                          target, token, book_url, toc_url, fields);
    if (length > 0 && (size_t)length < sizeof(request))
        (void)kl_worker_start(&marks->worker, program, state, request, (size_t)length);
    return 0;
}

static int mark_box(const kl_core_reader *reader, const kl_review_mark *mark, kl_core_ui_box *box) {
    const kl_core_text_page *page = &reader->layout.pages[reader->page];
    size_t end = kl_text_to_display(reader, mark->end, KL_TEXT_END);
    if (end <= page->start || end > page->next) return 0;
    for (size_t i = 0; i < page->line_count; i++) {
        const kl_core_text_line *line = &reader->layout.lines[page->first_line + i];
        if (!line->text_right || end <= line->start || end > line->end) continue;
        int scale = reader->width < reader->height ? reader->width : reader->height;
        int right = reader->width - kl_core_ui_unit(scale, 6);
        int preferred = kl_core_ui_unit(scale, 62);
        int left = line->text_right + kl_core_ui_unit(scale, 12);
        if (right - left < preferred) left = line->text_right + kl_core_ui_unit(scale, 4);
        int w = right - left, h = kl_core_ui_unit(scale, 38);
        if (w > preferred) w = preferred;
        if (w < kl_core_ui_unit(scale, 5)) return 0;
        int y = reader->top + line->y + (line->height - h) / 2;
        *box = (kl_core_ui_box){left, y, w, h};
        return 1;
    }
    return 0;
}

const kl_review_mark *kl_review_mark_hit(const kl_review_marks *marks, const kl_core_reader *reader, int x, int y) {
    int scale = reader->width < reader->height ? reader->width : reader->height;
    if (x < 0 || x >= reader->width ||
        y < reader->top || y >= reader->height - reader->bottom) return 0;
    int nearest = kl_core_ui_unit(scale, 35) + 1;
    const kl_review_mark *match = NULL;
    for (size_t i = 0; i < marks->count; i++) {
        kl_core_ui_box box;
        if (mark_box(reader, &marks->marks[i], &box)) {
            int padding = (kl_core_ui_unit(scale, 94) - box.w) / 2;
            if (x < box.x - padding || x >= box.x + box.w + padding) continue;
            int distance = abs(y - box.y - box.h / 2);
            if (distance < nearest) {
                nearest = distance;
                match = &marks->marks[i];
            }
        }
    }
    return match;
}

int kl_review_draw_marks(const kl_review_marks *marks, kl_core_reader *reader, kl_core_eink *display) {
    if (!marks->count) return 0;
    painter p = {kl_core_eink_draw_page(display), reader->width, reader->height, (int)display->line_length, reader->chrome};
    int scale = p.w < p.h ? p.w : p.h;
    unsigned normal = kl_core_reader_scale_pixels(32, reader->style.ppi);
    if (normal < 12) normal = 12;
    int result = 0, sized = 0;
    for (size_t i = 0; i < marks->count; i++) {
        kl_core_ui_box box;
        if (!mark_box(reader, &marks->marks[i], &box)) continue;
        if (!sized && kl_core_font_size(p.font, (unsigned)kl_core_ui_unit(scale, 26))) return -1;
        sized = 1;
        int tail = kl_core_ui_unit(scale, 6);
        if (box.w < kl_core_ui_unit(scale, 50)) {
            int size = kl_core_ui_unit(scale, 29);
            if (size > box.w) size = box.w;
            box.x += box.w - size;
            box.y += (box.h - size) / 2;
            box.w = box.h = size;
            rounded(&p, box, box.w / 3, 75);
            int dot = kl_core_ui_unit(scale, 4);
            fill(&p, (kl_core_ui_box){box.x + (box.w - dot) / 2, box.y + (box.h - dot) / 2, dot, dot}, 255);
        } else {
            char count[8];
            if (marks->marks[i].count > 99) strcpy(count, "99+");
            else snprintf(count, sizeof(count), "%u", marks->marks[i].count);
            outline(&p, box, box.h / 3, 72);
            if (label(&p, box, count, 1, 24)) { result = -1; break; }
        }
        int stem = box.x + box.w / 3, bottom = box.y + box.h - 1;
        stroke(&p, stem, bottom - 1, stem - tail / 2, bottom + tail - 1, 72, 2);
        stroke(&p, stem - tail / 2, bottom + tail - 1, stem + tail, bottom - 1, 72, 2);
    }
    if (sized && kl_core_font_size(p.font, normal)) return -1;
    return result;
}

enum { KL_COMMENT_BATCH_SIZE = 20, KL_REPLY_BATCH_SIZE = 10 };
enum { KL_EMOJI_LIMIT = 128, KL_EMOJI_EDGE = 128, KL_EMOJI_TAG_CAP = 83 };

struct kl_comment_emoji {
    char tag[KL_EMOJI_TAG_CAP];
    size_t tag_size;
    unsigned width, height;
    uint8_t *pixels;
};

typedef struct { kl_core_ui_box title, close, left, middle, right, body; } comment_layout;

int kl_comments_overlay_top(const kl_core_reader *reader) {
    return reader->height * (reader->width < reader->height ? 30 : 22) / 100;
}

static comment_layout arrange(int w, int h, int origin) {
    int scale = w < h ? w : h;
    int inset = kl_core_ui_unit(scale, 44), bar = kl_core_ui_unit(scale, 92), foot = kl_core_ui_unit(scale, 100);
    int gap = kl_core_ui_unit(scale, 14), close = kl_core_ui_unit(scale, 156), width = w - 2 * inset;
    int button = width / 3, top = origin + bar + gap, bottom = h - foot;
    return (comment_layout){
        .title = {inset, origin, width - close - gap, bar},
        .close = {w - inset - close, origin + gap, close, bar - 2 * gap},
        .left = {inset, bottom, button, foot},
        .middle = {inset + button, bottom, width - 2 * button, foot},
        .right = {w - inset - button, bottom, button, foot},
        .body = {inset, top, width, bottom - top - gap},
    };
}

static kl_comment_list *visible_comments(kl_comments *comments) {
    return comments->thread_comment ? &comments->thread : &comments->list;
}

enum { KL_REPLY_TARGET_CAP = 2304 }; // Two escaped 512-byte keys and JSON field names.
static void local_replies(kl_comment_list *list, kl_core_json_span snapshot, const char *path);

static void request_comments(kl_comments *comments, const char *program, const char *state,
                             unsigned page, int land_at_end) {
    kl_comment_list *list = visible_comments(comments);
    kl_worker_close(&list->worker);
    list->requested_page = page;
    list->land_at_end = land_at_end;
    list->failed = 1;
    kl_core_json_span target = {0};
    if (comments->thread_comment) {
        const kl_comment_item *parent = &comments->list.items[comments->parent];
        if (parent->thread_parent.text) {
            local_replies(list, parent->thread_parent, "inlineReplies");
            return;
        }
        if (list->snapshot_length) {
            local_replies(list, (kl_core_json_span){list->reply, list->snapshot_length}, "result.items");
            return;
        }
        target = parent->reply_to;
    }
    char url[6 * KL_URL_CAP + 3], source[6 * sizeof(comments->book->source) + 3], book_url[sizeof(url)];
    char request[sizeof(url) + sizeof(source) + sizeof(book_url) + KL_REPLY_TARGET_CAP + 160];
    if (quote(comments->url, url, sizeof(url))) return;
    int length;
    if (comments->thread_comment && !target.text) {
        length = snprintf(request, sizeof(request),
                          "{\"op\":\"review_replies\",\"url\":%s,\"comment\":%u,\"page\":%u}",
                          url, comments->thread_comment, page);
    } else {
        if (quote(comments->book ? comments->book->source : "", source, sizeof(source)) ||
            quote(comments->book ? comments->book->book_url : "", book_url, sizeof(book_url))) return;
        length = snprintf(request, sizeof(request),
                          "{\"op\":\"reviews\",\"url\":%s,\"paragraph\":%u,\"page\":%u,\"source\":%s,\"book_url\":%s%s%.*s}",
                          url, comments->paragraph, page, source, book_url, target.text ? ",\"reply_to\":" : "",
                          (int)target.length, target.text ? target.text : "");
    }
    if (length > 0 && (size_t)length < sizeof(request))
        list->failed = kl_worker_start(&list->worker, program, state, request, (size_t)length) != 0;
}

void kl_comments_open(kl_comments *comments, const char *program, const char *state,
                      const char *url, const char *title, const kl_review_mark *mark, const char *text, const kl_book *book) {
    kl_comments_close(comments);
    *comments = (kl_comments){.active = 1, .title = title, .state = state, .book = book};
    if (strlen(url) >= sizeof(comments->url)) { comments->list.failed = 1; return; }
    if (mark) {
        comments->paragraph = mark->id;
        size_t start = mark->end, end = mark->end;
        while (start && text[start - 1] != '\n') start--;
        while (start < end) {
            size_t next = start;
            uint32_t cp;
            if (kl_core_utf8_next(text, end, &next, &cp) || (cp != ' ' && cp != '\t' && cp != 0x3000)) break;
            start = next;
        }
        if (end - start >= sizeof(comments->excerpt)) {
            end = start + sizeof(comments->excerpt) - sizeof("…");
            while (((unsigned char)text[end] & 0xc0) == 0x80) end--;
            memcpy(comments->excerpt + end - start, "…", sizeof("…"));
        }
        memcpy(comments->excerpt, text + start, end - start);
    }
    strcpy(comments->url, url);
    request_comments(comments, program, state, 1, 0);
}

static void clear_emoji(kl_comment_list *list) {
    for (size_t i = 0; i < list->emoji_count; i++) free(list->emoji[i].pixels);
    free(list->emoji);
    list->emoji = NULL;
    list->emoji_count = 0;
}

static void free_items(kl_comment_item *items, size_t count) {
    for (size_t i = 0; i < count; i++) free(items[i].body);
}

static void clear_list(kl_comment_list *list) {
    free_items(list->items, list->count);
    kl_worker_close(&list->worker);
    free(list->reply);
    clear_emoji(list);
    *list = (kl_comment_list){0};
}

void kl_comments_close(kl_comments *comments) {
    clear_list(&comments->list);
    clear_list(&comments->thread);
    *comments = (kl_comments){0};
}

void kl_comments_suspend(kl_comments *comments) {
    kl_comment_list *list = visible_comments(comments);
    if (!list->worker.pid) return;
    kl_worker_close(&list->worker);
    list->paused = 1;
}

void kl_comments_resume(kl_comments *comments, const char *program) {
    kl_comment_list *list = visible_comments(comments);
    if (!list->paused) return;
    list->paused = 0;
    request_comments(comments, program, comments->state, list->requested_page, list->land_at_end);
}

void kl_comments_back(kl_comments *comments) {
    kl_comment_list *list = visible_comments(comments);
    if (list->detail) list->detail = 0;
    else if (comments->thread_comment) {
        clear_list(&comments->thread);
        comments->thread_comment = 0;
    } else kl_comments_close(comments);
}

typedef struct {
    kl_comment_item items[KL_REVIEW_LIST_LIMIT];
    size_t count, skip, limit;
} comment_batch;

static unsigned comment_number(kl_core_json_span field) {
    int64_t value;
    return !kl_core_json_span_int64(field, &value) && value > 0 && value <= UINT32_MAX ? (unsigned)value : 0;
}

static int add_item(const char *json, size_t length, void *context) {
    comment_batch *batch = context;
    if (batch->skip) { batch->skip--; return 0; }
    if (batch->limit && batch->count >= batch->limit) return 0;
    if (batch->count == KL_REVIEW_LIST_LIMIT) return -1;
    // Extract metadata once. A short parent may contain a large reply tree.
    kl_core_json_field fields[] = {
        {.key="body"}, {.key="author"}, {.key="time"}, {.key="id"},
        {.key="replies"}, {.key="bodyTruncated"}, {.key="inlineReplies"}, {.key="replyTo"},
    };
    if (kl_core_json_fields(json, length, fields, sizeof(fields) / sizeof(fields[0]))) return -1;
    size_t capacity = fields[0].value.length + 1;
    char *body = malloc(capacity);
    if (!body || kl_core_json_span_str(fields[0].value, body, capacity)) {
        free(body);
        return -1;
    }
    kl_comment_item item = {.body = body, .author = fields[1].value, .time = fields[2].value,
                            .id = comment_number(fields[3].value), .replies = comment_number(fields[4].value)};
    (void)kl_core_json_span_bool(fields[5].value, &item.truncated);
    if (fields[6].value.text && fields[6].value.text[0] == '[')
        item.thread_parent = (kl_core_json_span){json, length};
    else if (fields[7].value.text && fields[7].value.text[0] == '{' && fields[7].value.length <= KL_REPLY_TARGET_CAP)
        item.reply_to = fields[7].value;
    batch->items[batch->count++] = item;
    return 0;
}

static void show_batch(kl_comment_list *list, const comment_batch *batch, unsigned batch_size, int more) {
    free_items(list->items, list->count);
    memcpy(list->items, batch->items, batch->count * sizeof(batch->items[0]));
    list->count = batch->count;
    list->start = list->screens = 0;
    list->screen = list->land_at_end ? SIZE_MAX : 0;
    list->batch_size = batch_size;
    list->measured_width = 0;
    list->page = list->requested_page;
    list->more = more;
    list->failed = 0;
}

// Inline and unpaged replies both stay in memory until the thread closes.
// Decode bodies only for the visible batch.
static void local_replies(kl_comment_list *list, kl_core_json_span snapshot, const char *path) {
    size_t start = (size_t)(list->requested_page - 1) * KL_REPLY_BATCH_SIZE;
    comment_batch batch = {.skip = start, .limit = KL_REPLY_BATCH_SIZE};
    if (kl_core_json_array_view(snapshot.text, snapshot.length, path, add_item, &batch) ||
        !batch.count) {
        free_items(batch.items, batch.count);
        return;
    }
    show_batch(list, &batch, KL_REPLY_BATCH_SIZE, start + batch.count < list->total);
}

typedef struct { kl_comment_list *list; const char *state; } emoji_batch;

static int add_emoji(const char *json, size_t length, void *context) {
    emoji_batch *batch = context;
    kl_comment_list *list = batch->list;
    kl_comment_emoji icon = {0};
    char name[64], path[1024];
    if (!batch->state || list->emoji_count == KL_EMOJI_LIMIT ||
        kl_core_json_str(json, length, "tag", icon.tag, sizeof(icon.tag)) ||
        kl_core_json_str(json, length, "file", name, sizeof(name))) return 0;
    icon.tag_size = strlen(icon.tag);
    if (icon.tag_size < 3 || icon.tag[0] != '[' || icon.tag[icon.tag_size - 1] != ']') return 0;
    size_t size = strlen(name);
    if (size < 5 || strcmp(name + size - 4, ".png") ||
        strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != size - 4) return 0;
    int n = snprintf(path, sizeof(path), "%s/review-emoji/%s", batch->state, name);
    if (n < 0 || (size_t)n >= sizeof(path)) return 0;
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    int w, h, channels;
    stbi_uc *pixels = NULL;
    if (stbi_info_from_file(file, &w, &h, &channels) && w > 0 && h > 0 && w <= KL_EMOJI_EDGE && h <= KL_EMOJI_EDGE)
        pixels = stbi_load_from_file(file, &w, &h, &channels, STBI_grey_alpha);
    fclose(file);
    if (!pixels) return 0;
    size_t area = (size_t)w * h;
    icon.pixels = malloc(2 * area);
    if (!list->emoji) list->emoji = calloc(KL_EMOJI_LIMIT, sizeof(*list->emoji));
    if (icon.pixels && list->emoji) {
        icon.width = (unsigned)w;
        icon.height = (unsigned)h;
        for (size_t i = 0; i < area; i++) {
            unsigned alpha = pixels[2 * i + 1];
            icon.pixels[i] = (uint8_t)alpha;
            icon.pixels[area + i] = (uint8_t)((pixels[2 * i] * alpha + 127) / 255);
        }
        list->emoji[list->emoji_count++] = icon;
    } else free(icon.pixels);
    stbi_image_free(pixels);
    return 0;
}

int kl_comments_poll(kl_comments *comments) {
    kl_comment_list *list = visible_comments(comments);
    kl_worker *worker = &list->worker;
    if (!worker->pid) return 0;
    int status = kl_worker_poll(worker);
    if (!status) return 0;
    comment_batch batch = {0};
    int more = 0, snapshot = 0;
    list->failed = status != 1 || !reply_ok(worker);
    if (!list->failed && comments->thread_comment && comments->list.items[comments->parent].reply_to.text)
        (void)kl_core_json_bool(worker->reply, worker->length, "result.snapshot", &snapshot);
    if (snapshot) batch.limit = KL_REPLY_BATCH_SIZE;
    list->failed = list->failed ||
        kl_core_json_bool(worker->reply, worker->length, "result.more", &more) ||
        kl_core_json_array_view(worker->reply, worker->length, "result.items", add_item, &batch);
    unsigned batch_size = comments->thread_comment ? KL_REPLY_BATCH_SIZE : KL_COMMENT_BATCH_SIZE;
    long declared_size = 0;
    if (!list->failed && !kl_core_json_int(worker->reply, worker->length, "result.batchSize", &declared_size) &&
        declared_size > 0 && declared_size <= KL_REVIEW_LIST_LIMIT) batch_size = (unsigned)declared_size;
    if (list->failed) free_items(batch.items, batch.count);
    if (!list->failed && !batch.count && list->count && list->requested_page > list->page) {
        list->more = 0;
        list->total = (size_t)(list->page - 1) * batch_size + list->count;
    } else if (!list->failed) {
        long total = 0;
        if (!kl_core_json_int(worker->reply, worker->length, "result.total", &total) && total >= 0)
            list->total = (size_t)total;
        size_t loaded = (size_t)(list->requested_page - 1) * batch_size + batch.count;
        if (snapshot) more = loaded < list->total;
        if (comments->thread_comment && list->total && loaded >= list->total) more = 0;
        if (!more) list->total = loaded;
        show_batch(list, &batch, batch_size, more);
        free(list->reply);
        list->reply = worker->reply;
        list->snapshot_length = snapshot ? worker->length : 0;
        worker->reply = NULL;
        clear_emoji(list);
        emoji_batch icons = {list, comments->state};
        (void)kl_core_json_array_view(list->reply, worker->length, "result.emoji", add_emoji, &icons);
        if (list->emoji_count) printf("review_emoji=%zu\n", list->emoji_count);
    }
    kl_worker_close(worker);
    printf("%s=%s %s=%u batch=%u rows=%zu start=%zu\n", comments->thread_comment ? "replies" : "reviews",
           list->failed ? "failed" : "ready", comments->thread_comment ? "comment" : "paragraph",
           comments->thread_comment ? comments->thread_comment : comments->paragraph, list->requested_page, list->count, list->start);
    return 1;
}

static int list_has_next(const kl_comment_list *list) {
    return list->screen + 1 < list->screens || (list->more && list->page < UINT32_MAX);
}

void kl_comments_turn(kl_comments *comments, const char *program, const char *state, int direction) {
    kl_comment_list *list = visible_comments(comments);
    if (list->worker.pid || !direction) return;
    if (list->detail) {
        size_t target = direction < 0 ? list->previous_anchor : list->next_anchor;
        if (target != SIZE_MAX) list->anchor = target;
    } else if (direction < 0 && list->screen) {
        list->screen--;
    } else if (direction > 0 && list->screen + 1 < list->screens) {
        list->screen++;
    } else if (direction < 0 && list->page > 1) {
        request_comments(comments, program, state, list->page - 1, 1);
    } else if (direction > 0 && list_has_next(list)) {
        request_comments(comments, program, state, list->page + 1, 0);
    }
}

static void open_replies(kl_comments *comments, const char *program, const char *state, size_t parent) {
    if (comments->thread_comment || parent >= comments->list.count) return;
    const kl_comment_item *item = &comments->list.items[parent];
    int generic = item->thread_parent.text || item->reply_to.text;
    if (!item->replies || (!generic && !item->id)) return;
    comments->thread_comment = generic ? (unsigned)parent + 1 : item->id;
    comments->parent = parent;
    comments->thread.total = item->replies;
    request_comments(comments, program, state, 1, 0);
}

void kl_comments_tap(kl_comments *comments, const char *program, const char *state,
                     const kl_core_eink *display, int x, int y) {
    comment_layout layout = arrange(display->xres, display->yres, comments->top);
    kl_comment_list *list = visible_comments(comments);
    if (y < comments->top) kl_comments_close(comments);
    else if (hit(layout.close, x, y)) kl_comments_back(comments);
    else if (hit(layout.left, x, y)) kl_comments_turn(comments, program, state, -1);
    else if (hit(layout.right, x, y)) kl_comments_turn(comments, program, state, 1);
    else if (!list->detail && list->failed && hit(layout.middle, x, y) && list->requested_page)
        request_comments(comments, program, state, list->requested_page, list->land_at_end);
    else if (!comments->thread_comment && list->detail && hit(comments->detail_link, x, y))
        open_replies(comments, program, state, list->detail - 1);
    else if (!list->detail && !list->worker.pid) {
        for (size_t i = 0; i < comments->rows && list->start + i < list->count; i++) {
            if (hit(comments->reply_link[i], x, y)) {
                open_replies(comments, program, state, list->start + i);
                break;
            }
            if (!hit(comments->read_more[i], x, y)) continue;
            list->detail = list->start + i + 1;
            list->anchor = 0;
            list->previous_anchor = list->next_anchor = SIZE_MAX;
            break;
        }
    }
}

static const kl_comment_emoji *emoji_at(const kl_comment_list *list, const char *text, size_t length) {
    if (!list || !length || *text != '[') return NULL;
    for (size_t i = 0; i < list->emoji_count; i++) {
        const kl_comment_emoji *icon = &list->emoji[i];
        if (icon->tag_size <= length && !memcmp(text, icon->tag, icon->tag_size)) return icon;
    }
    return NULL;
}

static size_t emoji_markers(const kl_comment_list *list, const char *text, size_t length, kl_core_layout_marker *markers) {
    if (!list || !list->emoji_count) return 0;
    size_t at = 0, count = 0;
    while (at < length) {
        const char *tag = memchr(text + at, '[', length - at);
        if (!tag) break;
        at = (size_t)(tag - text);
        const kl_comment_emoji *icon = emoji_at(list, tag, length - at);
        if (!icon) { at++; continue; }
        size_t end = at + icon->tag_size;
        /* Use one ideograph's advance so the shortcode wraps as a single glyph. */
        if (markers) markers[count] = (kl_core_layout_marker){.start = at, .end = end, .label = "口"};
        count++;
        at = end;
    }
    return count;
}

static int layout_comment(painter *p, const kl_comment_list *list, const char *text,
                          const kl_core_layout_config *config, kl_core_layout *layout) {
    size_t length = strlen(text), count = emoji_markers(list, text, length, NULL);
    kl_core_layout_marker *markers = count ? malloc(count * sizeof(*markers)) : NULL;
    if (count && !markers) return -1;
    if (markers) emoji_markers(list, text, length, markers);
    int result = kl_core_layout_build_content(text, length, config, kl_core_font_advance, p->font,
                                         NULL, 0, markers, count, layout);
    free(markers);
    return result;
}

static void draw_emoji(painter *p, const kl_comment_emoji *icon, int x, int y, int size) {
    if (size < 1) return;
    unsigned edge = icon->width > icon->height ? icon->width : icon->height;
    unsigned w = (unsigned)size * icon->width / edge, h = (unsigned)size * icon->height / edge;
    x += (size - (int)w) / 2;
    y += (size - (int)h) / 2;
    const uint8_t *gray = icon->pixels + (size_t)icon->width * icon->height;
    for (unsigned row = 0; row < h; row++) for (unsigned col = 0; col < w; col++) {
        int px = x + (int)col, py = y + (int)row;
        if (px < 0 || px >= p->w || py < 0 || py >= p->h) continue;
        unsigned opacity = kl_core_ui_icon_alpha(icon->pixels, icon->width, icon->height, col, row, w, h);
        unsigned ink = kl_core_ui_icon_alpha(gray, icon->width, icon->height, col, row, w, h);
        uint8_t *pixel = p->c + (size_t)py * p->s + px;
        unsigned value = ink + (*pixel * (255 - opacity) + 127) / 255;
        *pixel = (uint8_t)(value < 255 ? value : 255);
    }
}

static int draw_comment_page(painter *p, const kl_comment_list *list, kl_core_ui_box area, const char *text,
                             const kl_core_layout *layout, size_t page, int ellipsis) {
    const kl_core_text_page *visible = &layout->pages[page];
    int height = kl_core_font_height(p->font);
    for (size_t i = 0; i < visible->line_count; i++) {
        const kl_core_text_line *line = &layout->lines[visible->first_line + i];
        int x = area.x + line->x, y = area.y + line->y, baseline = y + kl_core_font_ascender(p->font);
        int dots = ellipsis && i + 1 == visible->line_count ? kl_core_font_advance(p->font, 0x2026) : 0;
        if (dots < 0) return -1;
        int right = area.x + area.w - dots;
        for (size_t at = line->start; at < line->end;) {
            const kl_comment_emoji *icon = emoji_at(list, text + at, line->end - at);
            uint32_t cp = 0x53e3;
            if (icon) at += icon->tag_size;
            else if (kl_core_utf8_next(text, line->end, &at, &cp)) return -1;
            int advance = kl_core_font_advance(p->font, cp);
            if (advance < 0) return -1;
            if (dots && x + advance > right) break;
            if (icon) {
                int size = advance > 2 ? advance - 2 : advance;
                draw_emoji(p, icon, x + (advance - size) / 2, y + (height - size) / 2, size);
            } else if (kl_core_font_draw(p->font, cp, p->c, p->w, p->h, p->s, x, baseline) < 0) return -1;
            x += advance;
        }
        if (dots && kl_core_font_draw(p->font, 0x2026, p->c, p->w, p->h, p->s, x, baseline) < 0) return -1;
    }
    return 0;
}

typedef struct {
    char author[193], caption[175];
    const char *body;
    unsigned reply_link;
    int truncated;
} comment_text;

static int text_of(const kl_comment_item *item, comment_text *text) {
    char time[129] = "";
    unsigned replies = item->replies;
    (void)kl_core_json_span_str(item->author, text->author, sizeof(text->author));
    (void)kl_core_json_span_str(item->time, time, sizeof(time));
    text->body = item->body;
    text->truncated = item->truncated;
    if (item->id || item->thread_parent.text || item->reply_to.text) text->reply_link = replies;
    if (replies && !text->reply_link)
        snprintf(text->caption, sizeof(text->caption), "%s%s%u 条回复", time, time[0] ? "  ·  " : "", replies);
    else snprintf(text->caption, sizeof(text->caption), "%s", time);
    return 0;
}

static int reply_button(painter *p, kl_core_ui_box area, int scale, unsigned count, kl_core_ui_box *link) {
    char text[40];
    snprintf(text, sizeof(text), "%u 条回复 ›", count);
    *link = area;
    outline(p, area, kl_core_ui_unit(scale, 14), 155);
    return kl_core_font_size(p->font, kl_core_ui_text_size(scale, 28)) || label(p, area, text, 1, 45) ? -1 : 0;
}

static int comment_heading(painter *p, const comment_text *text, kl_core_ui_box *area, int scale, kl_core_ui_box *reply_link) {
    area->h = kl_core_ui_unit(scale, 43);
    kl_core_ui_box name = *area;
    if (text->reply_link) {
        int width = kl_core_ui_unit(scale, 226);
        kl_core_ui_box link = {name.x + name.w - width, name.y, width, name.h};
        name.w -= width + kl_core_ui_unit(scale, 16);
        if (reply_button(p, link, scale, text->reply_link, reply_link)) return -1;
    }
    if (kl_core_font_size(p->font, kl_core_ui_text_size(scale, 30)) ||
        label(p, name, text->author[0] ? text->author : "读者", 0, 24)) return -1;
    area->y += area->h;
    if (text->caption[0]) {
        area->h = kl_core_ui_unit(scale, 35);
        if (kl_core_font_size(p->font, kl_core_ui_text_size(scale, 22)) || label(p, *area, text->caption, 0, 95)) return -1;
        area->y += area->h;
    }
    return 0;
}

/* A network batch and a screen are independent. Measure once at the current
 * width. Keep line counts, not a full layout for every off-screen comment. */
typedef struct { size_t index, first, count; } comment_slice;
typedef struct {
    kl_core_layout_config config;
    int inset, head, height;
} comment_metrics;

static size_t comment_screens(const kl_comment_list *list, comment_metrics m,
                              size_t target, comment_slice *visible, size_t *rows) {
    int overhead = 2 * m.inset + m.head, pitch = m.config.line_height;
    int available = m.height;
    size_t page = 0;
    for (size_t i = 0; i < list->count; i++) {
        size_t line = 0, total = list->items[i].lines;
        while (line < total) {
            size_t capacity = available > overhead ? (size_t)((available - overhead) / pitch) : 0;
            size_t left = total - line;
            /* Keep short comments together, and avoid an isolated first line. */
            if (available < m.height && (!capacity || (left > capacity && (capacity < 2 || left <= 3)))) {
                page++;
                available = m.height;
                continue;
            }
            if (!capacity) return 0;
            size_t take = left < capacity ? left : capacity;
            if (take > 2 && left == take + 1) take--;
            if (page == target) {
                visible[(*rows)++] = (comment_slice){i, line, take};
            }
            line += take;
            available -= overhead + (int)take * pitch;
            if (line < total) {
                page++;
                available = m.height;
            }
        }
    }
    return list->count ? page + 1 : 0;
}

static int comment_row(painter *p, kl_core_ui_box row, const kl_comment_list *list, const kl_comment_item *item,
                       int scale, comment_metrics m, comment_slice slice,
                       kl_core_ui_box *more_hit, kl_core_ui_box *reply_link) {
    comment_text text = {0};
    if (text_of(item, &text)) return -1;
    kl_core_ui_box author = {row.x, row.y + m.inset, row.w / 3, m.head};
    kl_core_ui_box caption = {author.x + author.w, author.y, row.w - author.w, m.head};
    if (text.reply_link) {
        int width = kl_core_ui_unit(scale, 226);
        kl_core_ui_box link = {row.x + row.w - width, row.y + m.inset / 2, width, m.head + m.inset};
        caption.w -= width + m.inset;
        if (reply_button(p, link, scale, text.reply_link, reply_link)) return -1;
    }
    if (kl_core_font_size(p->font, kl_core_ui_text_size(scale, 30)) ||
        label(p, author, text.author[0] ? text.author : "读者", 0, 25) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(scale, 28)) ||
        label(p, caption, slice.first ? "接上页" : text.caption, 0, 100) ||
        kl_core_font_size(p->font, m.config.font_size)) return -1;
    kl_core_layout layout = {0};
    if (layout_comment(p, list, text.body, &m.config, &layout)) return -1;
    int result = -1;
    if (slice.first + slice.count <= layout.line_count) {
        kl_core_text_page fragment = {.first_line = slice.first, .line_count = slice.count};
        kl_core_layout view = layout;
        view.pages = &fragment;
        for (size_t i = 0; i < slice.count; i++)
            view.lines[slice.first + i].y = (int)i * m.config.line_height;
        kl_core_ui_box area = {row.x, author.y + m.head + (m.config.line_height - m.config.text_height) / 2,
                               row.w, (int)slice.count * m.config.line_height};
        result = draw_comment_page(p, list, area, text.body, &view, 0, 0);
    }
    kl_core_layout_free(&layout);
    if (slice.count < item->lines || text.truncated) *more_hit = row;
    return result;
}

static int draw_comment_list(kl_comments *comments, kl_comment_list *list, painter *p, kl_core_ui_box area, int scale) {
    comments->rows = 0;
    if (!list->count) return 0;
    int px = kl_core_ui_text_size(scale, 32);
    if (kl_core_font_size(p->font, px)) return -1;
    int ink = kl_core_font_height(p->font);
    comment_metrics m = {
        .inset = kl_core_ui_unit(scale, 12), .head = kl_core_ui_unit(scale, 42), .height = area.h,
        .config = {.width = area.w, .height = area.h, .text_height = ink,
                   .line_height = ink + kl_core_ui_unit(scale, 8), .font_size = px},
    };
    if (list->measured_width != area.w || list->measured_px != px) {
        for (size_t i = 0; i < list->count; i++) {
            kl_core_layout layout = {0};
            if (layout_comment(p, list, list->items[i].body, &m.config, &layout)) return -1;
            list->items[i].lines = layout.line_count;
            kl_core_layout_free(&layout);
        }
        list->measured_width = area.w;
        list->measured_px = px;
    }
    comment_slice slices[KL_REVIEW_LIST_LIMIT];
    list->screens = comment_screens(list, m, SIZE_MAX, NULL, NULL);
    if (!list->screens) return -1;
    if (list->screen >= list->screens) list->screen = list->screens - 1;
    comment_screens(list, m, list->screen, slices, &comments->rows);
    if (!comments->rows) return -1;
    list->start = slices[0].index;
    for (size_t i = 0; i < comments->rows; i++) {
        area.h = m.head + 2 * m.inset + (int)slices[i].count * m.config.line_height;
        if (i) fill(p, (kl_core_ui_box){area.x, area.y, area.w, 1}, 211);
        if (comment_row(p, area, list, &list->items[list->start + i], scale, m, slices[i],
                        &comments->read_more[i], &comments->reply_link[i])) return -1;
        area.y += area.h;
    }
    return 0;
}

static int comment_footer(painter *p, comment_layout layout, int scale, int previous, int next,
                          const char *progress, const char *status) {
    int gap = kl_core_ui_unit(scale, 17), radius = kl_core_ui_unit(scale, 18);
    kl_core_ui_box left = layout.left, right = layout.right, middle = layout.middle;
    left.y += gap;
    right.y += gap;
    left.h -= 2 * gap;
    right.h -= 2 * gap;
    outline(p, left, radius, previous ? 80 : 214);
    outline(p, right, radius, next ? 80 : 214);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(scale, 30)) ||
        label(p, left, "‹ 上一页", 1, 0) ||
        label(p, right, "下一页 ›", 1, 0)) return -1;
    if (!status) return label(p, middle, progress, 1, 52);
    if (*progress) {
        middle.h /= 2;
        if (label(p, middle, progress, 1, 52)) return -1;
        middle.y += middle.h;
    }
    return kl_core_font_size(p->font, kl_core_ui_text_size(scale, 28)) || label(p, middle, status, 1, 83) ? -1 : 0;
}

static int comment_detail(kl_comment_list *list, kl_core_ui_box *reply_link, painter *p, comment_layout layout, int scale) {
    comment_text text = {0};
    kl_core_ui_box body = layout.body;
    if (text_of(&list->items[list->detail - 1], &text) || comment_heading(p, &text, &body, scale, reply_link)) return -1;
    body.y += kl_core_ui_unit(scale, 18);
    body.h = layout.left.y - body.y - kl_core_ui_unit(scale, 12);
    unsigned px = kl_core_ui_text_size(scale, 32);
    if (kl_core_font_size(p->font, px)) return -1;
    int ink = kl_core_font_height(p->font);
    kl_core_layout_config config = {.width = body.w, .height = body.h, .text_height = ink,
        .line_height = ink + kl_core_ui_unit(scale, 11), .paragraph_gap = kl_core_ui_unit(scale, 8), .font_size = (int)px};
    kl_core_layout pages = {0};
    if (layout_comment(p, list, text.body, &config, &pages)) return -1;
    if (!pages.page_count) { kl_core_layout_free(&pages); return -1; }
    size_t page = kl_core_layout_page_at(&pages, list->anchor);
    int result = draw_comment_page(p, list, body, text.body, &pages, page, 0);
    list->previous_anchor = page ? pages.pages[page - 1].start : SIZE_MAX;
    list->next_anchor = page + 1 < pages.page_count ? pages.pages[page + 1].start : SIZE_MAX;
    size_t page_count = pages.page_count;
    kl_core_layout_free(&pages);
    char progress[64];
    snprintf(progress, sizeof(progress), "%zu / %zu 页", page + 1, page_count);
    const char *status = text.truncated && page + 1 == page_count ? "部分原文已省略" : NULL;
    if (result || comment_footer(p, layout, scale, page > 0, page + 1 < page_count, progress, status)) return -1;
    printf("review_detail=%zu page=%zu/%zu anchor=%zu next=%zu\n", list->detail,
           page + 1, page_count, list->anchor, list->next_anchor);
    return 0;
}

static int draw_excerpt(painter *p, const kl_comment_list *list, kl_core_ui_box *body, int scale,
                        const char *text, const char *author) {
    unsigned px = kl_core_ui_text_size(scale, 30);
    if (kl_core_font_size(p->font, px)) return -1;
    int inset = kl_core_ui_unit(scale, 16), padding = kl_core_ui_unit(scale, 9);
    int ink = kl_core_font_height(p->font), line_height = ink + kl_core_ui_unit(p->w, 8);
    kl_core_layout_config config = {.width = body->w - 2 * inset, .height = 2 * line_height,
                               .text_height = ink, .line_height = line_height, .font_size = (int)px};
    kl_core_layout layout = {0};
    if (layout_comment(p, list, text, &config, &layout)) return -1;
    if (!layout.page_count) { kl_core_layout_free(&layout); return -1; }
    int lines = (int)layout.pages[0].line_count;
    int heading = author ? kl_core_ui_unit(scale, 36) : 0;
    kl_core_ui_box quote = *body;
    quote.h = lines * line_height + 2 * padding + heading;
    rounded(p, quote, kl_core_ui_unit(scale, 10), 241);
    fill(p, (kl_core_ui_box){quote.x, quote.y + padding, kl_core_ui_unit(scale, 3), quote.h - 2 * padding}, 99);
    if (author) {
        kl_core_ui_box name = {quote.x + inset, quote.y + padding, quote.w - 2 * inset, heading};
        if (label(p, name, author[0] ? author : "读者", 0, 50)) { kl_core_layout_free(&layout); return -1; }
    }
    kl_core_ui_box excerpt = {quote.x + inset, quote.y + padding + heading + (line_height - ink) / 2,
                         config.width, lines * line_height};
    int result = draw_comment_page(p, list, excerpt, text, &layout, 0, layout.page_count > 1);
    kl_core_layout_free(&layout);
    if (result) return -1;
    body->y += quote.h + padding;
    body->h -= quote.h + padding;
    return 0;
}

int kl_comments_draw(kl_comments *comments, kl_core_font *font, kl_core_eink *display, int top, int clear_top) {
    const char *emoji_font = getenv("KL_EMOJI_FONT");
    if (emoji_font && *emoji_font) (void)kl_core_font_add_fallback(font, emoji_font);
    painter p = {kl_core_eink_draw_page(display), (int)display->xres, (int)display->yres, (int)display->line_length, font};
    comment_layout layout = arrange(p.w, p.h, top);
    kl_comment_list *list = visible_comments(comments);
    int thread = comments->thread_comment != 0;
    int scale = p.w < p.h ? p.w : p.h;
    comments->top = top;
    memset(comments->read_more, 0, sizeof(comments->read_more));
    memset(comments->reply_link, 0, sizeof(comments->reply_link));
    comments->detail_link = (kl_core_ui_box){0};
    fill(&p, (kl_core_ui_box){0, clear_top, p.w, p.h - clear_top}, 255);
    if (top) fill(&p, (kl_core_ui_box){0, top, p.w, 2}, 169);
    int header_bottom = layout.title.y + layout.title.h;
    fill(&p, (kl_core_ui_box){0, header_bottom - 1, p.w, 1}, 214);
    fill(&p, (kl_core_ui_box){layout.left.x, layout.left.y, p.w - 2 * layout.left.x, 1}, 205);
    rounded(&p, layout.close, layout.close.h / 2, 235);
    const char *title = thread ? (list->detail ? "回复详情" : "回复") :
                        list->detail ? "评论详情" : comments->paragraph ? "段评" : comments->title;
    const char *back = comments->paragraph ? "‹ 段评" : "‹ 章评";
    const char *close = thread ? (list->detail ? "‹ 回复" : comments->list.detail ? "‹ 详情" : back) :
                        list->detail ? "‹ 评论" : "关闭";
    if (kl_core_font_size(font, kl_core_ui_text_size(scale, 36)) || label(&p, layout.title, title, 0, 23) ||
        kl_core_font_size(font, kl_core_ui_text_size(scale, 30)) || label(&p, layout.close, close, 1, 23)) return -1;
    if (list->detail) {
        if (comment_detail(list, &comments->detail_link, &p, layout, scale)) return -1;
    } else {
        if (thread) {
            comment_text parent = {0};
            if (text_of(&comments->list.items[comments->parent], &parent) ||
                draw_excerpt(&p, &comments->list, &layout.body, scale, parent.body, parent.author)) return -1;
        } else if (comments->excerpt[0] && draw_excerpt(&p, NULL, &layout.body, scale, comments->excerpt, NULL)) {
            return -1;
        }
        if (!list->count) {
            const char *notice = list->worker.pid ? (thread ? "正在加载回复…" : "正在加载评论…") :
                                 list->failed ? (thread ? "暂时无法读取回复" : "暂时无法读取评论") :
                                                thread ? "暂无回复" : "暂无评论";
            if (label(&p, layout.body, notice, 1, 85)) return -1;
        }
        if (draw_comment_list(comments, list, &p, layout.body, scale)) return -1;
        size_t first = list->count ? (list->page - 1) * list->batch_size + list->start + 1 : 0;
        size_t last = first ? first + comments->rows - 1 : 0;
        char progress[64] = "";
        if (first && list->page == 1 && !list->more)
            snprintf(progress, sizeof(progress), "%zu / %zu 页", list->screen + 1, list->screens);
        else if (first && list->total)
            snprintf(progress, sizeof(progress), "%zu–%zu / %zu 条", first, last, list->total);
        else if (first) snprintf(progress, sizeof(progress), "%zu–%zu 条", first, last);
        const char *status = list->failed ? "点此重试" : list->worker.pid && first ? "正在加载…" : NULL;
        if (comment_footer(&p, layout, scale, !list->worker.pid && (list->screen || list->page > 1),
                           !list->worker.pid && list_has_next(list), progress, status)) return -1;
        if (first) printf("%s_list=%zu/%zu visible=%zu first=%zu last=%zu\n", thread ? "reply" : "review",
                          list->screen + 1, list->screens, comments->rows, first, last);
    }
    return kl_core_eink_present(display, KL_CORE_EINK_UI, 0);
}
