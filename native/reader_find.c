#include "reader_find.h"
#include "display.h"
#include "epub.h"
#include "protocol/json_util.h"
#include "reader_match.h"
#include "ui/text_keyboard.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    kl_core_ui_box title, close, toc, text, whole, field, clear, info, list, previous, page, next;
    int scale, row;
    size_t rows;
} find_layout;

static find_layout arrange(int w, int h, int both) {
    int s = w < h ? w : h;
    int pad = kl_core_ui_unit(s, 44), gap = kl_core_ui_unit(s, 16);
    int bar = kl_core_ui_unit(s, 70), button = kl_core_ui_unit(s, 154);
    int inside = w - 2 * pad, third = (inside - 2 * gap) / 3;
    int tabs = bar + 2 * gap, field = tabs + (both ? bar + gap : 0);
    int info = field + bar + gap, top = info + bar, footer = h - bar - gap;
    int rows = (footer - gap - top) / kl_core_ui_unit(s, 86);
    if (rows < 1) rows = 1;
    if (rows > KL_FIND_ROWS) rows = KL_FIND_ROWS;
    int row = (footer - gap - top) / rows;
    return (find_layout){
        .scale = s, .rows = (size_t)rows, .row = row,
        .title = {pad, gap, inside - button, bar}, .close = {w - pad - button, gap, button, bar},
        .toc = {pad, tabs, third, both ? bar : 0}, .text = {pad + third + gap, tabs, third, both ? bar : 0},
        .whole = {w - pad - third, tabs, third, both ? bar : 0},
        .field = {pad, field, inside - button - gap, bar}, .clear = {w - pad - button, field, button, bar},
        .info = {pad, info, inside, bar}, .list = {pad, top, inside, rows * row},
        .previous = {pad, footer, inside / 4, bar}, .next = {w - pad - inside / 4, footer, inside / 4, bar},
        .page = {pad + inside / 4, footer, inside - 2 * (inside / 4), bar}
    };
}

static void record(kl_find *f, size_t offset, size_t end) {
    size_t first = f->page * f->rows;
    if (f->count >= first && f->count - first < f->rows) {
        f->result[f->count - first] = offset;
        f->end[f->count - first] = end;
    }
    f->count++;
}

static size_t number_at(const kl_book *book, size_t i) {
    return book->navigation_count ? book->navigation[i].chapter_number : i + 1;
}

static const char *title_at(const kl_book *book, size_t i) {
    return book->navigation_count ? kl_toc_label(&book->navigation[i]) : kl_chapter_label(&book->chapters[i]);
}

// A numeric query promotes the exact chapter number, then also lists title matches.
static void search_directory(kl_find *f, const kl_book *book, const kl_match_pattern *q) {
    size_t n = book->navigation_count ? book->navigation_count : book->count;
    const char *query = f->input.text;
    f->ordinal = 0;
    if (strspn(query, "0123456789") == f->bytes) {
        unsigned long number = strtoul(query, NULL, 10);
        if (number && number <= n) {
            f->ordinal = (size_t)number;
            for (size_t i = 0; i < n; ++i)
                if (number_at(book, i) == number) { record(f, i, 0); break; }
        }
    }
    for (size_t i = 0; i < n; i++) {
        if (book->navigation_count && book->navigation[i].chapter == SIZE_MAX) continue;
        if (f->ordinal && number_at(book, i) == f->ordinal) continue;
        if (kl_match_contains(q, title_at(book, i))) record(f, i, 0);
    }
}

static void excerpt(char *out, size_t capacity, const kl_core_reader *reader, size_t hit) {
    size_t start = hit;
    for (int i = 0; i < 5 && start && reader->text[start - 1] != '\n'; i++) {
        do { start--; } while (start && ((unsigned char)reader->text[start] & 0xc0) == 0x80);
    }
    size_t end = start;
    while (end < reader->length && end - start < capacity - 4 && reader->text[end] != '\n') end++;
    while (end < reader->length && end > start && ((unsigned char)reader->text[end] & 0xc0) == 0x80) end--;
    size_t prefix = start && reader->text[start - 1] != '\n' ? 3 : 0;
    if (prefix) memcpy(out, "…", 3);
    memcpy(out + prefix, reader->text + start, end - start);
    out[prefix + end - start] = 0;
}

static void record_hit(kl_find *f, const kl_core_reader *reader, size_t start, size_t end) {
    if (f->text != KL_FIND_BOOK) { record(f, start, end); return; }
    kl_find_scan *scan = &f->scan;
    scan->total++;
    if (f->count == KL_FIND_MAX_HITS || f->notice) return;
    if (f->count == scan->capacity) {
        size_t capacity = scan->capacity ? 2 * scan->capacity : 32;
        kl_find_hit *hits = realloc(scan->hits, capacity * sizeof(*hits));
        if (!hits) { f->notice = "内存不足，查找中断"; return; }
        scan->hits = hits;
        scan->capacity = capacity;
    }
    kl_find_hit *hit = &scan->hits[f->count++];
    *hit = (kl_find_hit){.chapter = scan->scanned - 1, .start = start, .end = end, .hash = reader->document_hash};
    excerpt(hit->snippet, sizeof(hit->snippet), reader, start);
}

// Keep original byte offsets even if the displayed glyph changes UTF-8 length.
// Replaced spans break a match, so a result never jumps inside an image or note.
static void search_text(kl_find *f, const kl_core_reader *reader, const kl_match_pattern *q) {
    size_t starts[KL_CORE_TEXT_INPUT_MAX_BYTES], next = 0;
    size_t marker = 0, image = 0;
    for (size_t i = 0, k = 0; i < reader->length;) {
        while (marker < reader->marker_count && reader->markers[marker].end <= i) marker++;
        while (image < reader->image_count && reader->images[image].end <= i) image++;
        if (marker < reader->marker_count && reader->markers[marker].start <= i) {
            i = reader->markers[marker].end;
            k = 0;
            continue;
        }
        if (image < reader->image_count && reader->images[image].start <= i) {
            i = reader->images[image].end;
            k = 0;
            continue;
        }
        uint32_t cp;
        starts[next] = i;
        if (++next == q->length) next = 0;
        if (kl_core_utf8_next(reader->text, reader->length, &i, &cp)) break;
        k = kl_match_advance(q, k, cp);
        if (k == q->length) {
            record_hit(f, reader, starts[next], i);
            k = q->prefix[k - 1];
        }
    }
}

void kl_find_clear_scan(kl_find *f) {
    kl_worker_close(&f->scan.worker);
    free(f->scan.hits);
    f->scan = (kl_find_scan){0};
}

static int start_batch(kl_find_scan *scan, const kl_book *book, const char *program, const char *state) {
    // Keep the request well below the worker's 1 MiB limit, even with escaped URLs.
    enum { CAP = 128 * 1024 };
    char *request = malloc(CAP);
    if (!request) return -1;
    const char *keys[] = {"source", "book_url", "toc_url"};
    const char *values[] = {book->source, book->book_url, book->toc_url};
    size_t n = (size_t)snprintf(request, CAP, "{\"op\":\"scan_cached\"");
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
    scan->batch_start = scan->batch_end = scan->scanned;
    scan->confirmed = 0;
    while (scan->batch_end < book->linear_count && scan->batch_end - scan->batch_start < 512) {
        size_t at = n + (scan->batch_end != scan->batch_start);
        if (at + 6 >= CAP || kl_core_json_quote(book->chapters[scan->batch_end].url, request + at, CAP - at - 2)) break;
        if (at > n) request[n] = ',';
        n = at + strlen(request + at);
        scan->batch_end++;
    }
    if (scan->batch_end == scan->batch_start) goto fail;
    memcpy(request + n, "]}", 2);
    int rc = kl_worker_start_background(&scan->worker, program, state, request, n + 2);
    free(request);
    return rc;
fail:
    free(request);
    return -1;
}

typedef struct {
    kl_find *find;
    kl_match_pattern pattern;
} scan_context;

static int receive_chapter(const kl_worker *frame, void *context) {
    scan_context *ctx = context;
    kl_find *f = ctx->find;
    kl_find_scan *scan = &f->scan;
    int ok = 0;
    long count;
    if (kl_core_json_bool(frame->reply, frame->length, "ok", &ok) || scan->confirmed) return -1;
    if (!kl_core_json_int(frame->reply, frame->length, "result.scanned", &count)) {
        if (!ok || scan->scanned != scan->batch_end || (size_t)count != scan->batch_end - scan->batch_start) return -1;
        scan->confirmed = 1;
        return 0;
    }
    if (scan->scanned >= scan->batch_end) return -1;
    scan->scanned++;
    size_t length = 0;
    char *text = ok ? kl_book_take_content(frame, &length) : NULL;
    if (!text) { scan->skipped++; return 0; }
    kl_epub epub = {0};
    kl_book_notes notes = {0};
    kl_core_reader view = {.text = text, .length = length};
    if (kl_core_json_has(frame->reply, frame->length, "result.format")) {
        if (kl_epub_scan(&epub, frame, text, length)) {
            scan->skipped++;
            goto done;
        }
        view.text = epub.document.text;
        view.length = epub.document.length;
        view.images = epub.images;
        view.image_count = epub.image_count;
        kl_book_take_epub_notes(frame, &epub.document, &notes);
    } else kl_book_take_footnotes(frame, text, length, &notes);
    view.markers = notes.markers;
    view.marker_count = notes.marker_count;
    view.document_hash = kl_core_reader_text_hash(view.text, view.length);
    search_text(f, &view, &ctx->pattern);
done:
    kl_book_notes_close(&notes);
    kl_epub_close(&epub);
    free(text);
    return f->notice ? -1 : 0;
}

int kl_find_poll(kl_find *f, const kl_book *book, const char *program, const char *state, uint64_t now) {
    kl_find_scan *scan = &f->scan;
    if (!scan->running || !book) return 0;
    if (!scan->worker.pid && start_batch(scan, book, program, state)) goto failed;
    scan_context ctx = {.find = f};
    if (kl_match_prepare(&ctx.pattern, f->input.text) || !ctx.pattern.length) goto failed;
    int status = kl_worker_poll_frames(&scan->worker, receive_chapter, &ctx);
    if (status < 0 || (status && !scan->confirmed)) goto failed;
    if (status) {
        kl_worker_close(&scan->worker);
        if (scan->scanned == book->linear_count) {
            scan->running = 0;
            return 1;
        }
    }
    if (!scan->redraw_at) scan->redraw_at = now + 350;
    if (now < scan->redraw_at) return 0;
    scan->redraw_at = now + 600;
    return 1;
failed:
    kl_worker_close(&scan->worker);
    scan->running = 0;
    if (!f->notice) f->notice = "查找中断，点输入框重试";
    return 1;
}

static void search(kl_find *f, const kl_book *book, const kl_core_reader *reader, size_t rows) {
    f->rows = rows;
    if (f->text == KL_FIND_BOOK) return;
    f->count = 0;
    kl_match_pattern q;
    if (kl_match_prepare(&q, f->input.text) || !q.length) return;
    if (f->text && reader) search_text(f, reader, &q);
    if (!f->text && book) search_directory(f, book, &q);
}

void kl_find_open(kl_find *f, int text) {
    // Reopen the previous query within this book only. Always resolve against the current document.
    kl_find_clear_scan(f);
    *f = (kl_find){.active = 1, .text = text, .keyboard = 1, .input = f->input};
    if (!f->input.max_bytes) kl_core_text_input_init(&f->input, "");
    kl_core_text_input_cancel_composition(&f->input);
}

static int inside(kl_core_ui_box b, int x, int y) {
    return x >= b.x && y >= b.y && x < b.x + b.w && y < b.y + b.h;
}

static size_t pages(const kl_find *f) {
    return f->count ? (f->count - 1) / f->rows + 1 : 1;
}

static kl_find_action submit(kl_find *f, const kl_book *book, const kl_core_reader *reader, size_t rows) {
    if (kl_core_text_input_confirm(&f->input) < 0) {
        f->notice = "请先选择候选字";
        return KL_FIND_REDRAW;
    }
    char *q = f->input.text;
    size_t start = strspn(q, " "), len = strlen(q);
    while (len > start && q[len - 1] == ' ') len--;
    if (len == start) {
        f->notice = "请输入查找内容";
        return KL_FIND_REDRAW;
    }
    f->bytes = len - start;
    memmove(q, q + start, f->bytes);
    q[f->bytes] = 0;
    kl_find_clear_scan(f);
    f->count = 0;
    f->scan.running = f->text == KL_FIND_BOOK && book && book->linear_count;
    if (f->scan.running) f->scan.toc_hash = book->toc_hash;
    f->submitted = 1;
    f->page = 0;
    f->keyboard = 0;
    search(f, book, reader, rows);
    return KL_FIND_REDRAW;
}

void kl_find_from_selection(kl_find *f, const kl_book *book, const kl_core_reader *reader,
                            const kl_core_text_input *query) {
    kl_find_open(f, book && book->linear_count ? KL_FIND_BOOK : KL_FIND_CHAPTER);
    f->input = *query;
    submit(f, book, reader, arrange(reader->width, reader->height, book != NULL).rows);
}

static void pause_scan(kl_find *f) {
    // Release the file and worker while reading. Only complete chapter frames
    // advanced scanned, so resuming never appends a half-scanned chapter twice.
    kl_worker_close(&f->scan.worker);
    f->scan.running = 0;
}

int kl_find_select(kl_find *f, size_t index) {
    if (f->text != KL_FIND_BOOK || !f->scan.hits || index >= f->count || !f->rows) return 0;
    pause_scan(f);
    f->scan.current = index + 1;
    f->selected = f->scan.hits[index];
    f->match_end = f->selected.end;
    f->page = index / f->rows;
    f->active = 0;
    return 1;
}

int kl_find_resume(kl_find *f, const kl_book *book, const kl_core_reader *reader) {
    if (!book || !reader || !f->scan.current || f->scan.toc_hash != book->toc_hash) return 0;
    f->rows = arrange(reader->width, reader->height, 1).rows;
    f->page = (f->scan.current - 1) / f->rows;
    f->active = 1;
    f->scan.running = !f->notice && f->scan.scanned < book->linear_count;
    f->scan.redraw_at = 0;
    return 1;
}

kl_find_action kl_find_event(kl_find *f, const kl_book *book, const kl_core_reader *reader,
                             int w, int h, int x, int y, int direction, int back, size_t *target) {
    find_layout g = arrange(w, h, book && reader);
    if (back || inside(g.close, x, y)) {
        if (f->scan.current) pause_scan(f);
        else kl_find_clear_scan(f);
        f->active = 0;
        return KL_FIND_CANCEL;
    }
    int scope = inside(g.whole, x, y) ? KL_FIND_BOOK : inside(g.text, x, y) ? KL_FIND_CHAPTER :
                inside(g.toc, x, y) ? KL_FIND_TOC : -1;
    if (f->text == scope) return KL_FIND_IDLE;
    int had_notice = f->notice != NULL;
    if (scope >= 0 || f->keyboard || inside(g.clear, x, y) || inside(g.field, x, y)) f->notice = NULL;
    if (scope >= 0) {
        f->text = scope;
        if (f->submitted) return submit(f, book, reader, g.rows);
        f->keyboard = 1;
    } else if (inside(g.clear, x, y)) {
        kl_find_clear_scan(f);
        kl_core_text_input_clear(&f->input);
        f->submitted = 0;
        f->keyboard = 1;
    } else if (inside(g.field, x, y)) {
        kl_find_clear_scan(f);
        f->submitted = 0;
        f->keyboard = 1;
    } else if (f->keyboard) {
        kl_core_text_input *input = &f->input;
        kl_core_text_keyboard_action hit = kl_core_text_keyboard_hit(input, w, h, x, y);
        switch (hit.kind) {
        case KL_CORE_TEXT_KEYBOARD_HIDE:
            if (!input->text[0] && !input->composition[0]) {
                f->active = 0;
                return KL_FIND_CANCEL;
            }
            // Hide with a query also reveals its results.
            /* fall through */
        case KL_CORE_TEXT_KEYBOARD_SUBMIT: return submit(f, book, reader, g.rows);
        default: {
            int update = kl_core_text_keyboard_edit(input, hit);
            if (!update) return KL_FIND_IDLE;
            if (update == KL_KEYBOARD_STRIP && !had_notice) return KL_FIND_STRIP;
            if (update < 0) f->notice = "请检查拼音或字数";
            break;
        }
        }
        f->submitted = 0;
    } else if (inside(g.list, x, y)) {
        size_t row = (size_t)((y - g.list.y) / g.row);
        if (f->page * g.rows + row >= f->count) return KL_FIND_IDLE;
        if (f->text == KL_FIND_BOOK) {
            if (!kl_find_select(f, f->page * g.rows + row)) return KL_FIND_IDLE;
            *target = f->selected.start;
        } else {
            *target = f->result[row];
            f->match_end = f->end[row];
        }
        f->active = 0;
        return KL_FIND_OPEN;
    } else {
        if (inside(g.previous, x, y)) direction = -1;
        if (inside(g.next, x, y)) direction = 1;
        if (direction < 0 && f->page) f->page--;
        else if (direction > 0 && f->page + 1 < pages(f)) f->page++;
        else return KL_FIND_IDLE;
        search(f, book, reader, g.rows);
    }
    return KL_FIND_REDRAW;
}

static int button(painter *p, kl_core_ui_box box, const char *text, int selected) {
    rounded(p, box, box.h / 4, selected ? 28 : 239);
    return label(p, box, text, 1, selected ? 255 : 22);
}

static int draw_results(kl_find *f, painter *p, const find_layout *g,
                        const kl_book *book, const kl_core_reader *reader) {
    if (g->rows != f->rows) {
        f->page = f->page * f->rows / g->rows;
        search(f, book, reader, g->rows);
    }
    if (!f->count && f->text != KL_FIND_BOOK)
        return label(p, g->info, "未找到匹配内容，点输入框重新查找", 0, 64);
    char caption[144];
    if (f->text == KL_FIND_BOOK) {
        kl_find_scan *scan = &f->scan;
        if (f->notice) snprintf(caption, sizeof(caption), "%s", f->notice);
        else if (scan->running) snprintf(caption, sizeof(caption), "已查 %zu / %zu 章   ·   %zu 处", scan->scanned, book->linear_count, scan->total);
        else if (scan->total > f->count) snprintf(caption, sizeof(caption), "共 %zu 处，显示前 %zu 处，跳过 %zu 章", scan->total, f->count, scan->skipped);
        else if (scan->skipped) snprintf(caption, sizeof(caption), "共 %zu 处，跳过 %zu 章未缓存或不可读的正文", f->count, scan->skipped);
        else snprintf(caption, sizeof(caption), "全书 %zu 章   ·   %zu 处", scan->scanned, f->count);
    } else snprintf(caption, sizeof(caption), f->text ? "本章共 %zu 处" : "共 %zu 项", f->count);
    if (kl_ellipsized_label(p, g->info, caption, 0, 73)) return -1;
    if (!f->count) return label(p, g->list, f->scan.running ? "正在查找…" :
        f->notice ? "" : "未找到匹配内容，点输入框重新查找", 1, 88);
    int left = f->text == KL_FIND_BOOK ? g->list.w / 3 : kl_core_ui_unit(g->scale, 162);
    size_t first = f->page * g->rows;
    for (size_t i = 0; i < g->rows && first + i < f->count; ++i) {
        size_t hit = f->result[i];
        int y = g->list.y + (int)i * g->row;
        kl_core_ui_box number = {g->list.x, y, left, g->row};
        kl_core_ui_box body = {number.x + left, y, g->list.w - left, g->row};
        char snippet[260];
        const char *name;
        const char *prefix = caption;
        if (f->text == KL_FIND_BOOK) {
            const kl_find_hit *match = &f->scan.hits[first + i];
            prefix = kl_chapter_label(&book->chapters[match->chapter]);
            name = match->snippet;
            if (first + i + 1 == f->scan.current) {
                int width = kl_core_ui_unit(g->scale, 6);
                fill(p, (kl_core_ui_box){number.x - 3*width, y + g->row/5, width, 3*g->row/5}, 0);
            }
        } else if (f->text) {
            snprintf(caption, sizeof(caption), "%zu 页", kl_core_layout_page_at(&reader->layout, hit) + 1);
            excerpt(snippet, sizeof(snippet), reader, hit);
            name = snippet;
        } else {
            size_t n = number_at(book, hit);
            if (n) snprintf(caption, sizeof(caption), "%zu", n);
            else snprintf(caption, sizeof(caption), "目录");
            name = title_at(book, hit);
        }
        fill(p, (kl_core_ui_box){number.x, y, g->list.w, 1}, 210);
        if (kl_core_font_size(p->font, kl_core_ui_text_size(g->scale, 29)) ||
            kl_ellipsized_label(p, number, prefix, 0, 76) ||
            kl_core_font_size(p->font, kl_core_ui_text_size(g->scale, 33)) ||
            kl_ellipsized_label(p, body, name, 0, 16)) return -1;
    }
    snprintf(caption, sizeof(caption), "%zu / %zu 页", f->page + 1, pages(f));
    return kl_core_font_size(p->font, kl_core_ui_text_size(g->scale, 30)) ||
           (f->page && label(p, g->previous, "‹ 上一页", 1, 0)) ||
           label(p, g->page, caption, 1, 55) ||
           (f->page + 1 < pages(f) && label(p, g->next, "下一页 ›", 1, 0));
}

int kl_find_draw(kl_find *f, painter *p, const kl_book *book, const kl_core_reader *reader) {
    find_layout g = arrange(p->w, p->h, book && reader);
    fill(p, (kl_core_ui_box){0, 0, p->w, p->h}, 255);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(g.scale, 42)) ||
        label(p, g.title, book && reader ? "书内查找" : book ? "查找目录" : "查找本章", 0, 20) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(g.scale, 31)) ||
        button(p, g.close, f->scan.current ? "返回" : "取消", 0) || button(p, g.clear, "清空", 0)) return -1;
    if (g.toc.h && (button(p, g.toc, "目录", !f->text) || button(p, g.text, "本章正文", f->text == KL_FIND_CHAPTER) ||
                     button(p, g.whole, "全书正文", f->text == KL_FIND_BOOK))) return -1;
    outline(p, g.field, g.field.h / 4, f->keyboard ? 36 : 150);
    int pad = kl_core_ui_unit(g.scale, 20);
    g.field.x += pad;
    g.field.w -= 2 * pad;
    const char *prompt = f->text == KL_FIND_BOOK ? "输入要查找的文字" : f->text ? "输入本章中的文字" : "输入目录名称或序号";
    const char *query = f->input.text;
    if (f->keyboard && *query) {
        if (kl_input_label(p, g.field, query)) return -1;
    } else if (kl_ellipsized_label(p, g.field, *query ? query : prompt, 0, *query ? 18 : 112)) return -1;
    if (f->keyboard) {
        const char *hint = f->text == KL_FIND_BOOK ?
            (!strcmp(book->source, KL_LOCAL_SOURCE) ? "查找全书正文，点结果跳到对应段落" : "仅查找已缓存的章节，不会联网下载") :
            f->text ? "仅查找当前章节，点结果跳到对应段落" : "包含已折叠的章节，输入数字可按序号定位";
        return label(p, g.info, f->notice ? f->notice : hint, 0, 74) ||
               kl_core_text_keyboard_render(&f->input, p->font, p->c, p->w, p->h, p->s, "查找");
    }
    return draw_results(f, p, &g, book, reader);
}
