#define _POSIX_C_SOURCE 200809L
#include "fixed_pages.h"
#include "fixed_page_limits.h"
#include "reader_chrome.h"
#include "protocol/json_util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { MAX_FIXED_PAN = 100000, RENDER_SECONDS = 30 };

typedef struct {
    int w, h, x, y, scale, crop;
} viewport;

#ifdef KL_DEVICE
typedef struct {
    int x0, y0, x1, y1;
    size_t target;
    char *fragment;
    int *coords;
    unsigned coord_count;
    char shape;
} fixed_link;
#endif

typedef struct {
    unsigned char *pixels;
    int w, h, max_x, max_y;
    size_t first, last;
#ifdef KL_DEVICE
    kl_fixed_view view;
    fixed_link *links;
    size_t link_count, link_capacity;
#endif
} frame;

static void size_view(viewport *v, const kl_book *book, int w, int h) {
    size_t limit = book->comic_layout ? KL_FIXED_NATIVE_PIXELS : KL_FIXED_DOCUMENT_PIXELS;
    while ((size_t)w * h > limit) {
        w = w * 9 / 10;
        h = h * 9 / 10;
    }
    v->w = w;
    v->h = h;
}

static int request(kl_worker *worker, const kl_fixed_book *book, size_t index, const viewport *v) {
    char url[6 * KL_URL_CAP + 3], payload[sizeof(url) + 256];
    if (kl_core_json_quote(book->book->toc_url, url, sizeof(url)) < 0) return -1;
    int n = snprintf(payload, sizeof(payload),
        "{\"op\":\"fixed_page\",\"url\":%s,\"index\":%zu,\"view\":{\"width\":%d,\"height\":%d,"
        "\"scale\":%d,\"crop\":%s,\"x\":%d,\"y\":%d},\"raw\":true}",
        url, index, v->w, v->h, v->scale, v->crop ? "true" : "false", v->x, v->y);
    if (n <= 0 || (size_t)n >= sizeof(payload)) return -1;
    return kl_worker_start_sidecar(worker, book->program, book->state, payload, (size_t)n);
}

static int read_pixels(kl_worker *worker, unsigned char *raster, size_t pixels) {
    long offset;
    return worker->sidecar && !kl_core_json_int(worker->reply, worker->length, "result.rasterOffset", &offset) &&
           offset > 0 && offset <= KL_FIXED_LINK_HEADER && !fseek(worker->sidecar, offset, SEEK_SET) &&
           fread(raster, 1, pixels, worker->sidecar) == pixels &&
           fgetc(worker->sidecar) == EOF && !ferror(worker->sidecar) ? 0 : -1;
}

#ifdef KL_DEVICE
typedef struct {
    frame *page;
    const kl_book *book;
} link_batch;

typedef struct {
    int values[KL_FIXED_AREA_COORDS];
    unsigned count;
} area_points;

static int read_area_point(const char *json, size_t length, void *context) {
    area_points *points = context;
    int32_t value;
    if (points->count == KL_FIXED_AREA_COORDS ||
        kl_core_json_truncated_int(json, length, &value) ||
        value < -KL_FIXED_AREA_LIMIT || value > KL_FIXED_AREA_LIMIT) return -1;
    points->values[points->count++] = (int)value;
    return 0;
}

static int load_fixed_link(const char *json, size_t length, void *context) {
    link_batch *batch = context;
    frame *page = batch->page;
    long x0, y0, x1, y1, spine;
    char fragment[KL_FIXED_LINK_HREF + 1], url[KL_URL_CAP], shape[2] = {0};
    if (page->link_count == KL_FIXED_LINKS ||
        kl_core_json_int(json, length, "x0", &x0) || kl_core_json_int(json, length, "y0", &y0) ||
        kl_core_json_int(json, length, "x1", &x1) || kl_core_json_int(json, length, "y1", &y1) ||
        x0 < 0 || x0 >= x1 || x1 > page->w || y0 < 0 || y0 >= y1 || y1 > page->h) return 0;
    if (kl_core_json_has(json, length, "shape") && kl_core_json_str(json, length, "shape", shape, sizeof(shape))) return 0;
    area_points points = {0};
    if (shape[0] == 'c' || shape[0] == 'p') {
        if (kl_core_json_array_view(json, length, "coords", read_area_point, &points)) return 0;
        if (shape[0] == 'c' ? points.count != 3 || points.values[2] <= 0 :
                              points.count < 6 || points.count % 2) return 0;
    } else if (shape[0] && shape[0] != 'r') return 0;
    size_t target = SIZE_MAX;
    if (kl_core_json_is_null(json, length, "spine") != 1) {
        if (kl_core_json_int(json, length, "spine", &spine) || spine < 0 ||
            kl_core_json_str(json, length, "fragment", fragment, sizeof(fragment))) return 0;
        int bytes = snprintf(url, sizeof(url), "%s/%ld", batch->book->toc_url, spine);
        if (bytes <= 0 || (size_t)bytes >= sizeof(url)) return 0;
        target = kl_book_find_chapter(batch->book, url);
    }
    if (target == SIZE_MAX && !shape[0]) return 0;
    if (page->link_count == page->link_capacity) {
        size_t capacity = page->link_capacity ? page->link_capacity * 2 : 8;
        fixed_link *links = realloc(page->links, capacity * sizeof(*links));
        if (!links) return -1;
        page->links = links;
        page->link_capacity = capacity;
    }
    char *copy = target == SIZE_MAX ? NULL : strdup(fragment);
    if (target != SIZE_MAX && !copy) return -1;
    int *coords = NULL;
    if (points.count) {
        size_t bytes = points.count * sizeof(*coords);
        coords = malloc(bytes);
        if (!coords) { free(copy); return -1; }
        memcpy(coords, points.values, bytes);
    }
    page->links[page->link_count++] = (fixed_link){.x0 = (int)x0, .y0 = (int)y0, .x1 = (int)x1, .y1 = (int)y1,
        .target = target, .fragment = copy, .coords = coords, .coord_count = points.count, .shape = shape[0]};
    return 0;
}
#endif

static void drop_frame(frame *page) {
    free(page->pixels);
#ifdef KL_DEVICE
    for (size_t i = 0; i < page->link_count; i++) {
        free(page->links[i].fragment);
        free(page->links[i].coords);
    }
    free(page->links);
#endif
    *page = (frame){0};
}

static int take(kl_worker *worker, viewport *v, frame *page, const kl_fixed_book *book, size_t index) {
    size_t pixels = (size_t)v->w * v->h;
    long x, y, max_x, max_y;
    int ok = 0;
    if (kl_core_json_bool(worker->reply, worker->length, "ok", &ok) || !ok ||
        kl_core_json_int(worker->reply, worker->length, "result.x", &x) ||
        kl_core_json_int(worker->reply, worker->length, "result.y", &y) ||
        kl_core_json_int(worker->reply, worker->length, "result.maxX", &max_x) ||
        kl_core_json_int(worker->reply, worker->length, "result.maxY", &max_y) ||
        x < 0 || y < 0 || x > max_x || y > max_y || max_x > MAX_FIXED_PAN || max_y > MAX_FIXED_PAN)
        return -1;
    long first = (long)index, last = first;
    if (book->book->fixed_epub &&
        (kl_core_json_int(worker->reply, worker->length, "result.first", &first) ||
         kl_core_json_int(worker->reply, worker->length, "result.last", &last) ||
         first < 0 || last < first || (size_t)last >= book->book->count ||
         last - first > 1 || index < (size_t)first || index > (size_t)last)) return -1;
    unsigned char *raster = malloc(pixels);
    if (!raster) return -1;
    if (read_pixels(worker, raster, pixels)) { free(raster); return -1; }
    drop_frame(page);
    *page = (frame){.pixels = raster, .w = v->w, .h = v->h, .max_x = (int)max_x, .max_y = (int)max_y,
                    .first = (size_t)first, .last = (size_t)last};
    v->x = (int)x;
    v->y = (int)y;
#ifdef KL_DEVICE
    page->view = (kl_fixed_view){.scale = v->scale, .crop = v->crop, .x = v->x, .y = v->y};
    if (book->book->fixed_epub && kl_core_json_has(worker->reply, worker->length, "result.links")) {
        link_batch batch = {page, book->book};
        (void)kl_core_json_array_view(worker->reply, worker->length, "result.links", load_fixed_link, &batch);
    }
#endif
    return 0;
}

static void save(const kl_fixed_book *book, size_t page, int finished) {
    kl_core_reader location = {.px = 42,
        .document_hash = kl_core_reader_text_hash(book->book->toc_url, strlen(book->book->toc_url))};
    const char *end = book->book->chapters[book->book->linear_count - 1].url;
    (void)kl_book_save(book->book, page, &location, book->position, finished ? end : book->finished_chapter, NULL);
}

static void log_page(const kl_book *book, size_t index) {
    if (index < book->linear_count) printf("fixed page=%zu/%zu\n", index + 1, book->linear_count);
    else printf("fixed supplemental page=%zu\n", index + 1);
}

static long long milliseconds(void) {
    struct timespec clock;
    return clock_gettime(CLOCK_MONOTONIC, &clock) ? -1 : clock.tv_sec * 1000LL + clock.tv_nsec / 1000000;
}

int kl_fixed_preview(kl_fixed_book book, const char *output, int width, int height) {
    viewport v = {0};
    unsigned orientation = book.book->chapters[book.page].orientation;
    if ((orientation == 2 && width < height) || (orientation == 1 && width > height)) {
        int prior_width = width;
        width = height;
        height = prior_width;
    }
    size_view(&v, book.book, width, height);
    kl_worker worker = {0};
    frame page = {0};
    int result = -1;
    long long started = milliseconds();
    if (started >= 0 && !request(&worker, &book, book.page, &v)) {
        int ready;
        long long now;
        while (!(ready = kl_worker_poll(&worker)) && (now = milliseconds()) >= 0 &&
              now - started < RENDER_SECONDS * 1000)
            nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
        if (ready == 1 && !take(&worker, &v, &page, &book, book.page)) {
            FILE *file = fopen(output, "wb");
            if (file) {
                size_t bytes = (size_t)page.w * page.h;
                int good = fprintf(file, "P5\n%d %d\n255\n", page.w, page.h) > 0 &&
                           fwrite(page.pixels, 1, bytes, file) == bytes;
                result = fclose(file) || !good ? -1 : 0;
            }
        }
    }
    if (!result) {
        save(&book, book.page, page.last + 1 == book.book->linear_count);
        log_page(book.book, book.page);
    }
    kl_worker_close(&worker);
    drop_frame(&page);
    return result;
}

#ifdef KL_DEVICE
#include "cover.h"
#include "display.h"
#include "reader_controls.h"
#include "reader_find.h"
#include "ui/scale.h"
#include <linux/input.h>

typedef enum { RENDER_DIRECT, RENDER_AHEAD, RENDER_JOINED, RENDER_CACHED } render_mode;
typedef enum { FIXED_PAINT_PAGE, FIXED_PAINT_SCENE, FIXED_PAINT_MENU_CLOSE } paint_mode;

typedef struct {
    frame shown, ready;
    viewport v, render_view;
    kl_worker worker;
    size_t page, visible, render_page;
    long long started, requested;
    render_mode mode;
    int lookahead_attempted, lookahead_direction, finished;
    int menu, directory, failed;
    kl_find find;
    int animation_direction, position_pending;
    size_t directory_page;
    unsigned orientation;
    kl_core_ui_box progress;
} reader;

static int footer_height(int width) { return kl_core_ui_unit(width, 48); }
static int control_height(int width) { return kl_core_ui_unit(width, 68); }

static int content_height(const kl_book *book, int width, int height) {
    return book->comic_layout ? height : height - footer_height(width);
}

static int can_rotate_page(const kl_book *book) {
    return book->fixed_epub || book->comic_layout;
}

static int has_directory(const kl_book *book) {
    return book->fixed_epub || book->comic_layout || book->navigation_count;
}

typedef struct {
    kl_core_ui_box header, leave, rotation, download, panel, caption, seek, dock, directory, fit, crop, less, zoom, more;
} fixed_menu_layout;

static fixed_menu_layout arrange_fixed_menu(int w, int h, int rotation) {
    int inset = kl_core_ui_unit(w, 46), gap = kl_core_ui_unit(w, 14), bar = kl_core_ui_unit(w, 100);
    int button = kl_core_ui_unit(w, 157), inner = w - 2 * inset;
    int caption = kl_core_ui_unit(w, 38), seek = kl_core_ui_unit(w, 54), dock = kl_core_ui_unit(w, 112);
    int y = h - 2 * gap - caption - seek - dock, row = y + gap + caption + seek;
    int dock_width = inner * 3 / 5, cell = dock_width / 3;
    int step_x = inset + dock_width + gap, step_width = w - inset - step_x;
    int step_height = kl_core_ui_unit(w, 63), step_y = row + (dock - step_height) / 2;
    int step = step_width / 4;
    int thumb_pad = kl_core_ui_unit(w, 15);
    int tool = kl_core_ui_unit(w, 105);
    return (fixed_menu_layout){
        .header = {0, 0, w, bar},
        .leave = {inset, 0, button, bar},
        .rotation = {w - inset - button, bar / 7, button, bar - 2 * (bar / 7)},
        .download = {w - inset - tool - (rotation ? button + gap : 0), 0, tool, bar},
        .panel = {0, y, w, h - y},
        .caption = {inset, y + gap, inner, caption},
        .seek = {inset + thumb_pad, y + gap + caption, inner - 2 * thumb_pad, seek},
        .dock = {inset, row, dock_width, dock},
        .directory = {inset, row, cell, dock},
        .fit = {inset + cell, row, cell, dock},
        .crop = {inset + 2 * cell, row, dock_width - 2 * cell, dock},
        .less = {step_x, step_y, step, step_height},
        .zoom = {step_x + step, step_y, step_width - 2 * step, step_height},
        .more = {w - inset - step, step_y, step, step_height},
    };
}

static int tapped_box(kl_core_ui_box box, int px, int py, int x, int y) {
    return px >= box.x && px < box.x + box.w && x >= box.x && x < box.x + box.w &&
           py >= box.y && py < box.y + box.h && y >= box.y && y < box.y + box.h;
}

static size_t directory_rows(int width, int height) {
    return (size_t)((height - 2 * control_height(width)) / control_height(width));
}

static size_t directory_entry_at_page(const kl_book *book, size_t page) {
    if (!book->navigation_count) return page;
    size_t row = SIZE_MAX;
    for (size_t i = 0; i < book->navigation_count; i++) {
        if (book->navigation[i].chapter <= page &&
            (row == SIZE_MAX || book->navigation[i].chapter > book->navigation[row].chapter ||
             (book->navigation[i].chapter == book->navigation[row].chapter &&
              book->navigation[i].depth > book->navigation[row].depth)))
            row = i;
    }
    return row;
}

static int draw_directory(painter *p, const kl_book *book, size_t page) {
    int row = control_height(p->w), margin = kl_core_ui_unit(p->w, 52);
    size_t rows = directory_rows(p->w, p->h), base = page * rows;
    if (label(p, (kl_core_ui_box){margin, 0, p->w / 3 - margin, row}, "目录", 0, 22) ||
        label(p, (kl_core_ui_box){p->w / 3, 0, p->w / 3, row}, "查找", 1, 22) ||
        label(p, (kl_core_ui_box){p->w * 2 / 3, 0, p->w / 3, row}, "‹ 返回正文", 1, 22)) return -1;
    size_t count = kl_toc_count(book);
    size_t raw = kl_toc_at(book, base);
    for (size_t i = base; i < count && i - base < rows; i++, raw = kl_toc_next(book, raw)) {
        const kl_toc_entry *entry = book->navigation_count ? &book->navigation[raw] : NULL;
        const char *name = entry ? entry->name : book->chapters[raw].name;
        size_t destination = entry ? entry->chapter : raw;
        int y = row * (int)(i - base + 1);
        int indent = entry ? kl_core_ui_unit(p->w, (int)entry->depth * 18) : 0;
        int number_width = book->fixed_epub ? 0 : kl_core_ui_unit(p->w, 112);
        int can_fold = kl_toc_has_children(book, raw);
        fill(p, (kl_core_ui_box){margin, y, p->w - 2 * margin, 1}, 218);
        if (book->navigation_tree) {
            int width = kl_toc_disclosure_width(p->w);
            if (can_fold)
                kl_draw_toc_disclosure(p, (kl_core_ui_box){margin + indent, y, width, row}, p->w, entry->collapsed);
            indent += width;
        }
        if (kl_ellipsized_label(p, (kl_core_ui_box){margin + indent, y, p->w - 2 * margin - indent - number_width, row},
                               name, 0, destination == SIZE_MAX && !can_fold ? 86 : 22)) return -1;
        if (number_width && destination != SIZE_MAX) {
            char number[16];
            snprintf(number, sizeof(number), "%u", (unsigned)(destination + 1));
            if (label(p, (kl_core_ui_box){p->w - margin - number_width, y, number_width, row}, number, 1, 65))
                return -1;
        }
    }
    int y = p->h - row;
    if (page && label(p, (kl_core_ui_box){0, y, p->w / 3, row}, "‹ 上一页", 1, 22)) return -1;
    if (base + rows < count && label(p, (kl_core_ui_box){p->w * 2 / 3, y, p->w / 3, row},
                                                      "下一页 ›", 1, 22)) return -1;
    if (count > rows) {
        char position[32];
        snprintf(position, sizeof(position), "%u / %u", (unsigned)(page + 1), (unsigned)((count - 1) / rows + 1));
        if (label(p, (kl_core_ui_box){p->w / 3, y, p->w / 3, row}, position, 1, 65)) return -1;
    }
    return 0;
}

static unsigned page_rotation(const reader *r, const kl_fixed_book *book, size_t page, unsigned current) {
    if (!can_rotate_page(book->book)) return current;
    unsigned orientation = r->orientation ? r->orientation : book->book->chapters[page].orientation;
    return orientation ? orientation - 1 : book->default_rotation;
}

static int rotate_view(reader *r, const kl_fixed_book *book, kl_core_eink *display, kl_core_input *input) {
    unsigned next = page_rotation(r, book, book->page, display->landscape);
    if (display->landscape == next) return 0;
    if (kl_core_eink_buffered(display) || kl_core_eink_landscape(display, next) < 0) return -1;
    input->landscape = next;
    kl_core_input_discard(input);
    size_view(&r->v, book->book, (int)display->xres, content_height(book->book, display->xres, display->yres));
    r->v.x = r->v.y = 0;
    drop_frame(&r->shown);
    return 1;
}

static void draw_pixels(painter *p, const frame *page, int height) {
    if (!page->pixels) return;
    if (p->w == page->w && height == page->h) {
        for (int y = 0; y < height; y++)
            memcpy(p->c + (size_t)y * p->s, page->pixels + (size_t)y * page->w, (size_t)p->w);
        return;
    }
    for (int y = 0; y < height; y++) {
        const unsigned char *src = page->pixels + (size_t)(y * page->h / height) * page->w;
        unsigned char *dest = p->c + (size_t)y * p->s;
        for (int x = 0; x < p->w; x++) dest[x] = src[x * page->w / p->w];
    }
}

static int area_contains(const fixed_link *link, int x, int y) {
    if (!link->coords) return 1;
    int64_t px = x * KL_FIXED_AREA_SUBPIXELS + KL_FIXED_AREA_SUBPIXELS / 2;
    int64_t py = y * KL_FIXED_AREA_SUBPIXELS + KL_FIXED_AREA_SUBPIXELS / 2;
    const int *p = link->coords;
    if (link->shape == 'c') {
        int64_t dx = px - p[0], dy = py - p[1], radius = p[2];
        return dx * dx + dy * dy <= radius * radius;
    }
    int inside = 0;
    /* Even-odd containment, including points on the polygon boundary. */
    for (unsigned i = 0, j = link->coord_count - 2; i < link->coord_count; j = i, i += 2) {
        int64_t ax = p[j], ay = p[j + 1], bx = p[i], by = p[i + 1];
        int64_t cross = (px - ax) * (by - ay) - (py - ay) * (bx - ax);
        if (!cross && ((px >= ax && px <= bx) || (px >= bx && px <= ax)) &&
            ((py >= ay && py <= by) || (py >= by && py <= ay))) return 1;
        if ((ay > py) != (by > py) && (cross < 0) == (by > ay)) inside = !inside;
    }
    return inside;
}

static fixed_link *fixed_link_at(frame *page, int display_width, int body_height, int x, int y) {
    if (!page->pixels || x < 0 || x >= display_width || y < 0 || y >= body_height) return NULL;
    x = x * page->w / display_width;
    y = y * page->h / body_height;
    for (size_t i = 0; i < page->link_count; i++) {
        fixed_link *link = &page->links[i];
        if (x >= link->x0 && x < link->x1 && y >= link->y0 && y < link->y1 && area_contains(link, x, y))
            return link->target == SIZE_MAX ? NULL : link;
    }
    return NULL;
}

static int draw_fixed_menu(painter *p, const reader *r, const kl_book *book, fixed_menu_layout menu, int landscape) {
    if (can_rotate_page(book)) {
        rounded(p, menu.rotation, menu.rotation.h / 2, 241);
        if (label(p, menu.rotation, landscape ? "竖屏" : "横屏", 1, 22)) return -1;
    }
    fill(p, menu.panel, 255);
    fill(p, (kl_core_ui_box){0, menu.panel.y, p->w, 2}, 212);
    char position[64], zoom[16];
    size_t primary = r->page;
    if (primary < book->linear_count) {
        snprintf(position, sizeof(position), "%zu/%zu 页", r->page + 1, book->linear_count);
    } else {
        strcpy(position, "附页");
        primary = book->chapters[r->page].linear_before;
        if (primary == book->linear_count) primary--;
    }
    if (r->v.scale) snprintf(zoom, sizeof(zoom), "%d%%", r->v.scale);
    else strcpy(zoom, "适页");
    int width = kl_reader_text_width(p->font, position);
    if (width < 0 || label(p, menu.caption, "跳页", 0, 22) ||
        label(p, (kl_core_ui_box){menu.caption.x + menu.caption.w - width, menu.caption.y, width, menu.caption.h},
              position, 0, 22)) return -1;
    int span = menu.seek.w - 1;
    int offset = book->linear_count > 1 ? (int)(primary * (size_t)span / (book->linear_count - 1)) : 0;
    if (book->fixed_rtl) offset = span - offset;
    kl_draw_reader_slider(p, menu.seek.x, menu.seek.y + menu.seek.h / 2, menu.seek.w, offset);
    kl_draw_reader_dock(p, menu.dock, 3);
    return kl_draw_reader_action(p, menu.directory, KL_MENU_DIRECTORY, "目录", has_directory(book)) ||
           kl_draw_reader_action(p, menu.fit, KL_MENU_FIT, r->v.scale ? "适页" : "适宽", 1) ||
           kl_draw_reader_action(p, menu.crop, KL_MENU_CROP, r->v.crop ? "还原边距" : "裁白边", 1) ||
           kl_draw_stepper(p, menu.less, menu.zoom, menu.more, zoom, r->v.scale > 0, r->v.scale < 300) ? -1 : 0;
}

static int draw_progress(painter *p, reader *r, const kl_fixed_book *book, int body) {
    int primary = r->shown.first < book->book->linear_count;
    kl_page_progress pages = primary ?
        (kl_page_progress){.first = r->shown.first + 1, .last = r->shown.last + 1, .total = book->book->linear_count}
        : (kl_page_progress){.first = 1, .last = 1, .total = 1};
    kl_page_progress whole_book = pages;
    if (primary && book->whole_progress && kl_reader_whole_progress())
        whole_book = book->whole_progress(book->progress_context, r->shown.first, r->shown.last);
    char page[128];
    kl_reader_progress_text(page, 0, 0, pages, whole_book, !primary);
    int width = kl_reader_text_width(p->font, page);
    if (width < 0) return -1;
    if (book->book->comic_layout) {
        int margin = kl_core_ui_unit(p->w, 16), pad = kl_core_ui_unit(p->w, 14);
        int height = kl_core_ui_unit(p->w, 48), box_width = width + 2 * pad;
        r->progress = (kl_core_ui_box){p->w - margin - box_width, p->h - margin - height, box_width, height};
        rounded(p, r->progress, height / 2, 28);
        return label(p, r->progress, page, 1, 255);
    }
    return label(p, (kl_core_ui_box){p->w - kl_core_ui_unit(p->w, 52) - width, body, width, p->h - body}, page, 0, 0);
}

static int paint(reader *r, const kl_fixed_book *book, kl_core_eink *display, kl_core_font *font, int from_shelf,
                 paint_mode mode, int turn) {
    unsigned char *canvas = kl_core_eink_draw_page(display);
    if (!canvas) return -1;
    painter p = {canvas, (int)display->xres, (int)display->yres, (int)display->line_length, font};
    int body = content_height(book->book, p.w, p.h);
    r->progress = (kl_core_ui_box){0};
    fill(&p, (kl_core_ui_box){0, 0, p.w, p.h}, 255);
    if (kl_core_font_size(font, kl_core_ui_text_size(p.w, 29))) return -1;
    if (r->find.active) {
        int intent = KL_CORE_EINK_UI | (r->find.keyboard ? KL_CORE_EINK_TEXT_ENTRY : 0);
        if (kl_find_draw(&r->find, &p, book->book, NULL) || kl_core_eink_present(display, intent, 0)) return -1;
        return 0;
    }
    if (r->directory) {
        size_t count = kl_toc_count(book->book), rows = directory_rows(p.w, p.h);
        size_t last = count ? (count - 1) / rows : 0;
        if (r->directory_page > last) r->directory_page = last;
        if (draw_directory(&p, book->book, r->directory_page) || kl_core_eink_present(display, KL_CORE_EINK_UI, 0)) return -1;
        printf("fixed directory page=%zu visible=%zu\n", r->directory_page + 1, count);
        return 0;
    }
    draw_pixels(&p, &r->shown, body);
    if (!r->shown.pixels && !r->failed && !r->menu)
        return kl_draw_loading(&p) || kl_core_eink_present(display, KL_CORE_EINK_UI, 0) ? -1 : 0;
    if (r->failed) {
        int controls = control_height(p.w), width = p.w * 2 / 3;
        kl_core_ui_box retry = {(p.w - width) / 2, (body - controls) / 2, width, controls};
        rounded(&p, retry, controls / 2, 248);
        if (label(&p, retry, "页面读取失败，点此重试", 1, 30)) return -1;
    }
    fixed_menu_layout menu = arrange_fixed_menu(p.w, p.h, can_rotate_page(book->book));
    if ((r->menu || r->failed) && kl_draw_reader_header(&p, menu.header, menu.leave, from_shelf)) return -1;
    if (r->menu) kl_reader_download_icon(&p, menu.download, kl_core_ui_unit(p.w, KL_READER_DOWNLOAD_SIZE), book->offline);
    if (r->menu && draw_fixed_menu(&p, r, book->book, menu, display->landscape)) return -1;
    if (!r->menu && r->shown.pixels && draw_progress(&p, r, book, body)) return -1;
    if (!r->menu && book->link_back && kl_reader_draw_link_back(&p)) return -1;
    if (mode == FIXED_PAINT_MENU_CLOSE && !r->failed)
        return kl_eink_restore_reader_menu(display, (uint32_t)menu.header.h, (uint32_t)menu.panel.y);
    int intent = mode == FIXED_PAINT_SCENE ? KL_CORE_EINK_SCENE_UI : r->menu ? KL_CORE_EINK_UI : KL_CORE_EINK_READER_TEXT;
    if (turn && !r->menu && mode == FIXED_PAINT_PAGE) intent |= KL_CORE_EINK_PAGE_TURN;
    return kl_core_eink_present_area(display, intent, 0, (uint32_t)body);
}

static void discard_render(reader *r) {
    kl_worker_close(&r->worker);
    drop_frame(&r->ready);
}

static int start(reader *r, const kl_fixed_book *book, size_t index, viewport view, render_mode mode) {
    discard_render(r);
    r->started = milliseconds();
    r->requested = r->started;
    r->render_page = index;
    r->render_view = view;
    r->mode = mode;
    if (r->started >= 0 && !request(&r->worker, book, index, &view)) return 0;
    fprintf(stderr, "fixed render start failed page=%zu\n", index + 1);
    return 1;
}

static void preload_next(reader *r, const kl_fixed_book *book, unsigned rotation) {
    if (r->lookahead_attempted || r->failed || r->visible != book->page ||
        r->v.scale > (book->book->comic_layout ? 100 : 0)) return;
    r->lookahead_attempted = 1;
    int direction = r->lookahead_direction < 0 ? -1 : 1;
    size_t edge = direction < 0 ? r->shown.first : r->shown.last;
    size_t index = kl_book_adjacent_chapter(book->book, edge, direction);
    if (!kl_book_is_fixed(book->book, index) || page_rotation(r, book, index, rotation) != rotation) return;
    viewport view = r->v;
    view.x = view.y = 0;
    if (!start(r, book, index, view, RENDER_AHEAD))
        printf("fixed preload=started page=%zu\n", index + 1);
}

static int can_reuse(const reader *r, size_t index) {
    const viewport *v = &r->v, *prior = &r->render_view;
    return r->mode == RENDER_AHEAD && (r->worker.pid || r->ready.pixels) && r->render_page == index &&
           v->w == prior->w && v->h == prior->h && v->scale == prior->scale &&
           v->crop == prior->crop && v->x == prior->x && v->y == prior->y;
}

static void save_visible(reader *r, const kl_fixed_book *book) {
    if (!r->position_pending) return;
    r->position_pending = 0;
    save(book, r->visible, r->finished);
}

static int present_render(reader *r, const kl_fixed_book *book, kl_core_eink *display, kl_core_font *font, int from_shelf) {
    int turn = !r->failed && r->visible != SIZE_MAX && r->visible != book->page;
    if (!r->failed) r->page = book->page;
    if (turn && !r->menu && book->page_animation && r->animation_direction)
        kl_core_eink_animation_request(display, r->animation_direction);
    r->animation_direction = 0;
    if (paint(r, book, display, font, from_shelf, FIXED_PAINT_PAGE, turn)) return -1;
    if (r->failed) return 0;
    printf("fixed rendered page=%zu zoom=%d crop=%d x=%d y=%d ms=%lld raster=%dx%d\n",
           book->page + 1, r->v.scale, r->v.crop, r->v.x, r->v.y, milliseconds() - r->requested,
           r->shown.w, r->shown.h);
    if (r->mode == RENDER_JOINED || r->mode == RENDER_CACHED)
        printf("fixed preload=%s page=%zu\n", r->mode == RENDER_CACHED ? "hit" : "joined", book->page + 1);
    if (r->visible != book->page) {
        r->visible = book->page;
        r->lookahead_attempted = 0;
        r->finished |= r->shown.last + 1 == book->book->linear_count;
        r->position_pending = 1;
        if (!display->animation.active) save_visible(r, book);
        log_page(book->book, r->visible);
    }
    if (book->book->fixed_epub)
        printf("epub viewport=%ux%u pages=%zu–%zu\n", display->xres, display->yres,
               r->shown.first + 1, r->shown.last + 1);
    return 0;
}

static int clamp_pan(int x, int limit) { return x < 0 ? 0 : x > limit ? limit : x; }

int kl_fixed_reader(kl_fixed_book *book, kl_core_font *font, kl_core_eink *display, kl_core_input *input,
                    kl_power *power, kl_auto_sync *sync, volatile sig_atomic_t *stop,
                    int cover, int from_shelf, const char *wallpaper,
                    unsigned clean_interval, void (*tick)(void *, int active, int checkpoint), void *context) {
    reader r = {.page = book->page, .visible = SIZE_MAX};
    r.orientation = book->link_view.orientation;
    size_view(&r.v, book->book, (int)display->xres, content_height(book->book, display->xres, display->yres));
    int result = -1, pressed = 0, px = 0, py = 0;
    long long pressed_at = -1;
    if (kl_core_eink_reading_mode(display, 0, 1) || kl_core_eink_clean_interval(display, clean_interval)) goto done;
    if (rotate_view(&r, book, display, input) < 0) goto done;
    r.v.scale = book->link_view.scale;
    r.v.crop = book->link_view.crop;
    r.v.x = book->link_view.x;
    r.v.y = book->link_view.y;
    r.failed = start(&r, book, book->page, r.v, RENDER_DIRECT);
    if (paint(&r, book, display, font, from_shelf, FIXED_PAINT_SCENE, 0)) goto done;
    while (!*stop) {
        kl_core_event event = {0};
        int work = r.worker.pid || (!r.lookahead_attempted && !r.menu && !r.directory && !r.failed &&
                   r.v.scale <= (book->book->comic_layout ? 100 : 0)) ||
                   (sync && sync->worker.pid);
        int timeout = power->sleeping ? 5000 : work ? 75 : 1000;
        if (!power->sleeping && display->animation.active) {
            long long now = milliseconds();
            if (now < 0) goto done;
            uint64_t due = display->animation.due_ms;
            timeout = due > (uint64_t)now ? (int)(due - (uint64_t)now) : 0;
        }
        int received = kl_power_wait(power, input, &event, timeout, 0, -1);
        if (kl_cover_closed(cover)) *stop = 1;
        int power_event = kl_power_poll(power, received, &event);
        if (power_event < 0) goto done;
        if (power_event == 3) {
            save_visible(&r, book);
            if (book->sync_sleep) book->sync_sleep(context, power);
            *stop = 1;
        }
        if (*stop) break;
        if (tick && (power_event || !display->animation.active))
            tick(context, !power_event && !power->sleeping && r.visible != SIZE_MAX &&
                 !r.menu && !r.directory, power_event == 1);
        if (power_event == 1) {
            pressed = 0;
            save_visible(&r, book);
            if (r.mode == RENDER_AHEAD) {
                discard_render(&r);
                r.lookahead_attempted = 0;
            }
            if (book->sync_sleep) book->sync_sleep(context, power);
            else kl_auto_sync_suspend(sync);
            int reading_page_visible = r.shown.pixels && !r.failed && !r.menu && !r.directory;
            if (kl_power_wallpaper(power, display, font, wallpaper,
                                   reading_page_visible ? KL_SLEEP_READING : KL_SLEEP_PLAIN)) goto done;
        }
        if (power->sleeping) continue;
        if (power_event == 2) {
            kl_core_input_discard(input);
            if (paint(&r, book, display, font, from_shelf, FIXED_PAINT_SCENE, 0)) goto done;
            continue;
        }
        if (received < 0) {
            if (!input->sync_lost || kl_core_input_recover(input)) goto done;
            pressed = 0;
            continue;
        }
        if (received && event.type == KL_CORE_EV_ORIENTATION) {
            int rotated = kl_rotate_portrait(display, input, (unsigned)event.value);
            if (rotated < 0 || (rotated && paint(&r, book, display, font, from_shelf, FIXED_PAINT_SCENE, 0))) goto done;
            pressed = 0;
            continue;
        }
        if (!received && display->animation.active) {
            long long now = milliseconds();
            if (now < 0 || kl_core_eink_animation_tick(display, (uint64_t)now) < 0) goto done;
        }
        if (!display->animation.active) save_visible(&r, book);
        if (!display->animation.active && r.worker.pid && (r.mode != RENDER_AHEAD || (!received && !pressed))) {
            int status = kl_worker_poll(&r.worker);
            long long now = milliseconds();
            int expired = now < 0 || now - r.started >= RENDER_SECONDS * 1000 ||
                          (r.mode != RENDER_AHEAD && now - r.requested >= RENDER_SECONDS * 1000);
            if (status || expired) {
                int ahead = r.mode == RENDER_AHEAD;
                frame *destination = ahead ? &r.ready : &r.shown;
                int failed = status != 1 || take(&r.worker, &r.render_view, destination, book, r.render_page);
                if (failed) {
                    char code[96] = "";
                    if (status == 1)
                        (void)kl_core_json_str(r.worker.reply, r.worker.length, "error", code, sizeof(code));
                    fprintf(stderr, "fixed render failed page=%zu status=%d message=%s\n",
                            r.render_page + 1, status, code);
                }
                kl_worker_close(&r.worker);
                if (ahead) {
                    printf("fixed preload=%s page=%zu\n", failed ? "failed" : "ready", r.render_page + 1);
                } else {
                    int retrying = 0;
                    if (failed && r.mode == RENDER_JOINED && now >= 0 && now - r.requested < RENDER_SECONDS * 1000) {
                        long long requested = r.requested;
                        retrying = !start(&r, book, book->page, r.v, RENDER_DIRECT);
                        r.requested = requested;
                        if (retrying) printf("fixed preload=retry page=%zu\n", book->page + 1);
                    }
                    if (!retrying) {
                        r.failed = failed;
                        if (!failed) r.v = r.render_view;
                        if (present_render(&r, book, display, font, from_shelf)) goto done;
                    }
                }
            }
        }
        if (sync && sync->worker.pid && !display->animation.active) kl_auto_sync_poll(sync, 0);
        if (!received) {
            if (!display->animation.active && !pressed && !r.menu && !r.directory && !r.worker.pid &&
                (!sync || !sync->worker.pid)) {
                if (book->poll_progress && r.shown.pixels && r.page < book->book->linear_count &&
                    book->poll_progress(book->progress_context, display->xres, display->yres) &&
                    paint(&r, book, display, font, from_shelf, FIXED_PAINT_PAGE, 0)) goto done;
                preload_next(&r, book, display->landscape);
            }
            continue;
        }
        const int w = (int)display->xres, h = (int)display->yres;
        int direction = 0, change = 0, redraw = 0, had_menu = r.menu;
        size_t page = book->page;
        const kl_toc_entry *entry = NULL;
        if (event.type == KL_CORE_EV_KEY && event.value == 1) {
            if (r.find.active) {
                int turn = event.code == KEY_PAGEDOWN ? 1 : event.code == KEY_PAGEUP ? -1 : 0;
                redraw = kl_find_event(&r.find, book->book, NULL, w, h, -1, -1, turn,
                                       event.code == KEY_BACK, NULL) != KL_FIND_IDLE;
            } else if ((r.directory || r.menu) && event.code == KEY_BACK) {
                r.directory = 0;
                r.menu = 0;
                redraw = 1;
            } else if (!r.directory) {
                if (event.code == KEY_BACK) {
                    if (book->link_back) { result = KL_FIXED_RETURN_LINK; goto done; }
                    break;
                }
                if (event.code == KEY_PAGEDOWN) direction = 1;
                if (event.code == KEY_PAGEUP) direction = -1;
            }
        } else if (event.type == KL_CORE_EV_TOUCH_DOWN) {
            pressed = 1;
            pressed_at = milliseconds();
            px = (int)event.x;
            py = (int)event.y;
        } else if (event.type == KL_CORE_EV_TOUCH_CANCEL) pressed = 0;
        else if (event.type == KL_CORE_EV_TOUCH_UP && pressed) {
            pressed = 0;
            int x = (int)event.x, y = (int)event.y;
            int dx = x - px, dy = y - py, slop = kl_core_ui_unit(w, 34);
            int controls = control_height(w), bottom = content_height(book->book, w, h);
            fixed_menu_layout menu = arrange_fixed_menu(w, h, can_rotate_page(book->book));
            int seek = r.menu && tapped_box(menu.seek, px, py, x, y);
            fixed_link *link = !r.failed && r.visible == book->page ?
                               fixed_link_at(&r.shown, w, bottom, x, y) : NULL;
            if (r.find.active) {
                int tap = abs(dx) <= slop && abs(dy) <= slop;
                int swipe = !tap && abs(dx) > 2 * abs(dy) ? (dx < 0 ? 1 : -1) : 0;
                size_t hit;
                kl_find_action action = kl_find_event(&r.find, book->book, NULL, w, h,
                    tap ? px : -1, tap ? py : -1, swipe, 0, &hit);
                if (action == KL_FIND_OPEN) {
                    entry = book->book->navigation_count ? &book->book->navigation[hit] : NULL;
                    page = entry ? entry->chapter : hit;
                    if (page != book->page && r.visible == book->page && r.shown.pixels) {
                        book->next = page;
                        book->entry = entry;
                        book->link_view = r.shown.view;
                        book->link_view.orientation = r.orientation;
                        result = KL_FIXED_FOLLOW_LINK;
                        goto done;
                    }
                    r.directory = 0;
                }
                redraw = action != KL_FIND_IDLE;
            } else if (!seek && (abs(dx) > slop || abs(dy) > slop)) {
                if (r.menu || r.directory) continue;
                if (r.shown.max_x || (r.shown.max_y && abs(dy) > abs(dx))) {
                    r.v.x = clamp_pan(r.v.x - dx * r.v.w / w, r.shown.max_x);
                    r.v.y = clamp_pan(r.v.y - dy * r.v.h / bottom, r.shown.max_y);
                    change = 1;
                } else if (abs(dx) > abs(dy)) direction = dx < 0 ? 1 : -1;
            } else if (r.directory) {
                size_t rows = directory_rows(w, h), count = kl_toc_count(book->book);
                if (y < controls && x >= w * 2 / 3) r.directory = 0;
                else if (y < controls && x >= w / 3) kl_find_open(&r.find, 0);
                else if (y >= h - controls) {
                    if (x < w / 3 && r.directory_page) r.directory_page--;
                    if (x >= w * 2 / 3 && (r.directory_page + 1) * rows < count) r.directory_page++;
                } else if (y >= controls) {
                    size_t row = r.directory_page * rows + (size_t)(y / controls - 1);
                    size_t raw = kl_toc_at(book->book, row);
                    if (raw != SIZE_MAX) {
                        entry = book->book->navigation_count ? &book->book->navigation[raw] : NULL;
                        size_t destination = entry ? entry->chapter : raw;
                        int edge = entry ? kl_core_ui_unit(w, 52) + kl_core_ui_unit(w, (int)entry->depth * 18) +
                                           kl_toc_disclosure_width(w) : 0;
                        if (kl_toc_has_children(book->book, raw) && (destination == SIZE_MAX || x < edge)) {
                            kl_toc_toggle(book->book, raw);
                        } else if (destination != SIZE_MAX) {
                            page = destination;
                            r.directory = 0;
                        }
                    }
                }
                redraw = 1;
            } else if (r.menu) {
                if (tapped_box(menu.leave, px, py, x, y)) break;
                if (book->offline == KL_OFFLINE_AVAILABLE && book->download &&
                    tapped_box(menu.download, px, py, x, y)) {
                    book->offline = book->download(context);
                    redraw = 1;
                } else if (seek) {
                    int span = menu.seek.w - 1;
                    int at = clamp_pan(x - menu.seek.x, span);
                    if (book->book->fixed_rtl) at = span - at;
                    page = ((book->book->linear_count - 1) * (size_t)at + (size_t)span / 2) / (size_t)span;
                    r.menu = 0;
                    redraw = 1;
                } else if (can_rotate_page(book->book) && tapped_box(menu.rotation, px, py, x, y)) {
                    r.orientation = display->landscape % 2 ? 1 : 2;
                    r.menu = 0;
                    redraw = change = 1;
                } else if (has_directory(book->book) && tapped_box(menu.directory, px, py, x, y)) {
                    r.directory = 1;
                    size_t current = directory_entry_at_page(book->book, r.page);
                    size_t row = kl_toc_focus(book->book, current);
                    r.directory_page = row == SIZE_MAX ? 0 : row / directory_rows(w, h);
                    r.menu = 0;
                    redraw = 1;
                } else {
                    if (tapped_box(menu.fit, px, py, x, y)) {
                        r.v.scale = r.v.scale ? 0 : 100;
                        change = 1;
                    } else if (tapped_box(menu.crop, px, py, x, y)) {
                        r.v.crop = !r.v.crop;
                        change = 1;
                    } else if (r.v.scale && tapped_box(menu.less, px, py, x, y)) {
                        r.v.scale = r.v.scale <= 100 ? 0 : r.v.scale - 50;
                        change = 1;
                    } else if (r.v.scale < 300 && tapped_box(menu.more, px, py, x, y)) {
                        r.v.scale = r.v.scale ? r.v.scale + 50 : 100;
                        change = 1;
                    } else if (py >= menu.header.h && py < menu.panel.y &&
                               y >= menu.header.h && y < menu.panel.y) {
                        r.menu = 0;
                        redraw = 1;
                    }
                    if (change) {
                        r.v.x = r.v.y = 0;
                        redraw = 1;
                    }
                }
            } else if (book->link_back && kl_reader_link_back_hit(w, h, px, py) &&
                       kl_reader_link_back_hit(w, h, x, y)) {
                result = KL_FIXED_RETURN_LINK;
                goto done;
            } else if (r.failed && tapped_box(menu.leave, px, py, x, y)) break;
            else if (r.failed && x >= w / 3 && x < 2 * w / 3) change = 1;
            else if (r.shown.pixels &&
                     (book->book->comic_layout ? tapped_box(r.progress, px, py, x, y) :
                      y >= bottom && py >= bottom && x >= 2 * w / 3 && px >= 2 * w / 3)) {
                if (r.page < book->book->linear_count) {
                    kl_reader_toggle_progress();
                    redraw = 1;
                }
            }
            else if (link && link == fixed_link_at(&r.shown, w, bottom, px, py)) {
                if (pressed_at >= 0 && milliseconds() - pressed_at >= 500) {
                    // Even a fully linked page needs a way to open its controls.
                    r.menu = 1;
                    if (paint(&r, book, display, font, from_shelf, FIXED_PAINT_PAGE, 0)) goto done;
                    continue;
                }
                book->next = link->target;
                book->link_fragment = link->fragment;
                link->fragment = NULL;
                book->link_view = r.shown.view;
                book->link_view.orientation = r.orientation;
                result = KL_FIXED_FOLLOW_LINK;
                goto done;
            }
            else if (x < w / 3) direction = -1;
            else if (x >= 2 * w / 3) direction = 1;
            else {
                r.menu = 1;
                redraw = 1;
            }
            if (book->book->fixed_rtl) direction = -direction;
        }
        if (direction) {
            size_t edge = page;
            if (r.shown.pixels && page >= r.shown.first && page <= r.shown.last)
                edge = direction > 0 ? r.shown.last : r.shown.first;
            size_t next = kl_book_adjacent_chapter(book->book, edge, direction);
            if (next != SIZE_MAX) page = next;
        }
        if (page != book->page) {
            if (!kl_book_is_fixed(book->book, page)) {
                book->next = page;
                book->direction = direction;
                book->entry = entry;
                result = KL_FIXED_OPEN_FLOW;
                goto done;
            }
            book->page = page;
            r.animation_direction = book->book->fixed_rtl ? -direction : direction;
            if (book->book->comic_layout) r.lookahead_direction = direction;
            r.v.x = r.v.y = 0;
            change = 1;
        }
        if (change) {
            int rotated = rotate_view(&r, book, display, input);
            if (rotated < 0) goto done;
            r.lookahead_attempted = 0;
            if (!rotated && can_reuse(&r, book->page)) {
                r.requested = milliseconds();
                r.mode = r.ready.pixels ? RENDER_CACHED : RENDER_JOINED;
                if (r.mode == RENDER_CACHED) {
                    drop_frame(&r.shown);
                    r.shown = r.ready;
                    r.ready = (frame){0};
                    r.failed = 0;
                    if (present_render(&r, book, display, font, from_shelf)) goto done;
                    redraw = 0;
                }
            } else {
                r.failed = start(&r, book, book->page, r.v, RENDER_DIRECT);
                if (r.failed || rotated) redraw = 1;
            }
        }
        paint_mode mode = had_menu && !r.menu && !r.directory ? FIXED_PAINT_MENU_CLOSE : FIXED_PAINT_PAGE;
        if (redraw && paint(&r, book, display, font, from_shelf, mode, 0)) goto done;
    }
    result = 0;
done:
    if (result >= 0 && kl_core_eink_animation_finish(display)) result = -1;
    save_visible(&r, book);
    if (tick) tick(context, 0, 0);
    book->page = r.visible;
    discard_render(&r);
    drop_frame(&r.shown);
    return result;
}
#endif
