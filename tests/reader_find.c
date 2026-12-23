#include "reader_find.h"
#include "reader_script.h"
#include "reader_chrome.h"
#include "annotations.h"
#include "text_projection.h"
#include "ui/text_keyboard.h"
#include "ui/clipboard.h"
#include <assert.h>
#include <signal.h>
#include <sys/resource.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void test_keyboard(kl_core_font *font, int w, int h);
void test_themes(const char *font, const char *path, int w, int h, unsigned ppi);

static void lookup(kl_find *find, painter *p, const kl_book *book, const kl_core_reader *reader,
                   int text, const char *query, size_t count) {
    kl_find_open(find, text);
    assert(kl_core_text_input_set(&find->input, query) >= 0);
    kl_core_text_keyboard_layout kb;
    assert(!kl_core_text_keyboard_geometry(&find->input, p->w, p->h, &kb));
    assert(!kl_find_draw(find, p, book, reader));
    assert(kl_find_event(find, book, reader, p->w, p->h, kb.submit.x + 1, kb.submit.y + 1,
                         0, 0, NULL) == KL_FIND_REDRAW);
    assert(find->active && find->submitted && !find->keyboard && find->count == count);
    assert(!kl_find_draw(find, p, book, reader));
}

static void exercise(kl_core_font *font, int width, int height) {
    painter p = {calloc(width, height), width, height, width, font};
    assert(p.c);
    kl_toc_entry tree[] = {
        {.name = "上卷", .chapter = SIZE_MAX, .collapsed = 1, .subtree_end = 3},
        {.name = "第 2 部 起航", .depth = 1, .chapter = 0, .chapter_number = 1},
        {.name = "歸途", .display_name = "归途", .depth = 1, .chapter = 0, .chapter_number = 2, .fragment = "part2"},
        {.name = "The End", .chapter = 1, .chapter_number = 3}
    };
    kl_book book = {.navigation = tree, .navigation_count = 4, .count = 2};
    kl_core_layout_marker notes[] = {{.start = 3, .end = 6}};
    kl_core_layout_image image[] = {{.start = 9, .end = 12}};
    const char *body = "ABCABCabcABC航海归途。";
    kl_core_text_page pages[] = {{.start = 0, .line_count = 1}, {.start = 12, .line_count = 1}};
    kl_core_reader reader = {.width = width, .height = height, .text = body, .length = strlen(body),
        .layout = {.pages = pages, .page_count = 2}, .markers = notes, .marker_count = 1,
        .images = image, .image_count = 1};
    kl_find f = {0};
    lookup(&f, &p, &book, &reader, 0, " 2 ", 2);
    assert(f.result[0] == 2 && f.result[1] == 1);
    lookup(&f, &p, &book, NULL, 0, "归途", 1);
    assert(f.result[0] == 2 && tree[0].collapsed && !strcmp(tree[2].fragment, "part2"));
    lookup(&f, &p, &book, &reader, 0, "the end", 1);
    assert(f.result[0] == 3);
    lookup(&f, &p, &book, NULL, 0, "上卷", 0);
    lookup(&f, &p, &book, &reader, 1, "AbC", 2);
    assert(f.result[0] == 0 && f.result[1] == 6);
    lookup(&f, &p, &book, &reader, 1, "abcabc", 0);
    lookup(&f, &p, &book, &reader, 1, "航海", 1);
    assert(f.result[0] == 12 && f.bytes == 6 && !reader.anchor);
    int short_edge = width < height ? width : height;
    size_t hit;
    assert(kl_find_event(&f, &book, &reader, width, height, width / 2, kl_core_ui_unit(short_edge, 378),
                         0, 0, &hit) == KL_FIND_OPEN);
    assert(hit == 12 && f.match_end == 18 && !f.active);
    reader.text = "ABCABCabcABC燈塔歸途";
    reader.length = strlen(reader.text);
    lookup(&f, &p, &book, &reader, 1, "灯塔归途", 0);
    kl_set_simplified(1);
    lookup(&f, &p, &book, &reader, 1, "灯塔归途", 1);
    assert(f.result[0] == 12 && f.end[0] == reader.length);
    lookup(&f, &p, &book, NULL, 0, "歸途", 1);
    kl_set_simplified(0);
    kl_chapter chapters[] = {{.name = "甲"}, {.name = "乙"}};
    book = (kl_book){.chapters = chapters, .count = 2};
    lookup(&f, &p, &book, NULL, 0, "2", 1);
    assert(f.result[0] == 1);
    book.linear_count = book.count;
    lookup(&f, &p, &book, &reader, KL_FIND_BOOK, "归途", 0);
    assert(f.scan.running);
    assert(kl_find_event(&f, &book, &reader, width, height, -1, -1, 0, 1, NULL) == KL_FIND_CANCEL);
    assert(!f.scan.running && !f.active);
    kl_core_text_input query;
    assert(!kl_core_text_input_init(&query, "aa"));
    kl_find_from_selection(&f, &book, &reader, &query);
    assert(f.scan.running && !f.keyboard && f.submitted);
    f.count = f.rows + 2;
    f.scan.hits = calloc(f.count, sizeof(*f.scan.hits));
    assert(f.scan.hits);
    f.scan.scanned = 1;
    f.scan.hits[f.rows].chapter = 1;
    assert(kl_find_select(&f, f.rows) && f.page == 1 && !f.active && !f.scan.running);
    assert(!kl_find_select(&f, f.count) && f.selected.chapter == 1);
    book.toc_hash++;
    assert(!kl_find_resume(&f, &book, &reader));
    book.toc_hash--;
    assert(kl_find_resume(&f, &book, &reader) && f.scan.running && f.page == 1);
    assert(!kl_find_draw(&f, &p, &book, &reader));
    assert(kl_find_event(&f, &book, &reader, width, height, -1, -1, 0, 1, NULL) == KL_FIND_CANCEL);
    assert(f.scan.current == f.rows + 1 && f.scan.hits && !f.scan.running);
    kl_find_clear_scan(&f);
    char repeated[302];
    memset(repeated, 'a', 301);
    repeated[301] = 0;
    reader.text = repeated;
    reader.length = 301;
    reader.image_count = reader.marker_count = 0;
    lookup(&f, &p, &book, &reader, 1, "aa", 300);
    assert(kl_find_event(&f, &book, &reader, width, height, -1, -1, 1, 0, NULL) == KL_FIND_REDRAW);
    assert(f.page == 1 && f.result[0] == f.rows);
    assert(kl_find_event(&f, &book, &reader, width, height, -1, -1, -1, 0, NULL) == KL_FIND_REDRAW);
    assert(!f.page && !f.result[0]);
    assert(kl_find_event(&f, &book, &reader, width, height, -1, -1, 0, 1, NULL) == KL_FIND_CANCEL);
    assert(!f.active && !reader.anchor);
    for (int i = 0; i < 4; i++) {
        kl_menu_action actions[] = {KL_MENU_DIRECTORY, KL_MENU_FIND, KL_MENU_TYPE, KL_MENU_DEVICE};
        assert(kl_reader_menu_hit(&reader, width * (2*i+1) / 8, height - kl_core_ui_unit(width, 75),
                                  1, KL_OFFLINE_AVAILABLE) == actions[i]);
    }
    free(p.c);
}

/* Compare the whole antialiased mask, including the edges on gray cards. */
static void menu_text_contrast(kl_core_font *font) {
    enum { W = 216, H = 56 };
    uint8_t actual[W * H], reference[W * H];
    painter p = {actual, W, H, W, font};
    kl_core_ui_box box = {0, 0, W, H};
    const struct { const char *text; uint8_t size, shade, expected; } samples[] = {
        {"本地", 12, 28, 0}, {"书架", 24, 0, 0}, {"设置", 24, 22, 0},
        {"上次阅读", 24, 81, 0}, {"管理", 24, 145, 0}, {"继续阅读", 24, 255, 255}
    };
    for (size_t i = 0; i < sizeof(samples) / sizeof(*samples); i++) {
        const char *text = samples[i].text;
        uint8_t ink = samples[i].expected;
        assert(!kl_core_font_size(font, samples[i].size));
        int baseline = (H - kl_core_font_height(font)) / 2 + kl_core_font_ascender(font);
        memset(actual, ink ? 27 : 245, sizeof(actual));
        memcpy(reference, actual, sizeof(actual));
        assert(!label(&p, box, text, 0, samples[i].shade));
        size_t at = 0, len = strlen(text);
        int x = 0;
        while (at < len) {
            uint32_t cp;
            assert(!kl_core_utf8_next(text, len, &at, &cp));
            int step = kl_core_font_draw_gray(font, cp, reference, W, H, W, x, baseline, ink);
            assert(step > 0);
            x += step;
        }
        assert(!memcmp(actual, reference, sizeof(actual)));
        /* At 12 px a glyph can consist entirely of partially covered pixels. */
        if (samples[i].size >= 24) assert(memchr(actual, ink, sizeof(actual)));
    }
}

static void illustrated_selection(const char *font, int w, int h, unsigned ppi) {
    const char *text = "开篇。\n风起了。\n〔插图〕\n船入港。\n结尾。";
    const char *prose = "开篇。\n风起了。\n船入港。\n结尾。";
    size_t first = strstr(text, "\n〔插图〕") - text, last = strstr(text, "船入港") - text;
    char json[256];
    snprintf(json, sizeof(json),
             "{\"result\":{\"imageEdits\":[{\"first\":%zu,\"last\":%zu,\"join\":\"\\n\"}]}}",
             first, last);
    kl_worker worker = {.reply = json, .length = strlen(json)};
    kl_text_projection *projection = NULL;
    kl_text_projection_illustrations(&projection, &worker, text, strlen(text));
    assert(projection);
    kl_core_reader_style style;
    kl_core_reader_style_default(&style, font, 36);
    style.ppi = ppi;
    uint8_t pixels[100 * 15] = {0};
    kl_core_layout_image im = {.start = first + 1, .end = last - 1, .width = 100, .height = 15,
                               .pixel_width = 100, .pixel_height = 15, .pixels = pixels};
    for (int decoded = 0; decoded <= 1; ++decoded) {
        kl_core_reader reader = {0};
        assert(!kl_core_reader_prepare(&reader, text, strlen(text), &style, w, h));
        if (decoded) assert(!kl_core_reader_set_images(&reader, &im, 1));
        assert(!kl_core_reader_initial_layout(&reader));
        kl_text_projection_bind(&reader, projection);
        kl_text_view raw = kl_reader_original(&reader);
        assert(!strcmp(raw.text, prose));
        size_t start = strstr(text, "风起") - text, end = strstr(text, "\n结尾") - text;
        kl_core_selection sel = {start, end, 0, reader.document_hash, 1};
        char quote[KL_CORE_SELECTION_QUOTE_BYTES];
        assert(!kl_core_selection_text(&reader, &sel, quote) && !strcmp(quote, "风起了。\n船入港。"));
        size_t count, offset;
        kl_core_selection_box a, b;
        assert(!kl_core_selection_geometry(&reader, &sel, NULL, 0, &count, &a, &b) && count == 2);
        kl_annotation mark = {.document = raw.hash, .start = start, .end = start + strlen(quote),
                              .chapter = "one", .quote = "风起了。\n船入港。"};
        assert(!kl_annotation_resolve(&mark, &reader, &offset) && offset == start);
        assert(kl_text_to_original(&reader, end, KL_TEXT_END) == mark.end);
        /* The synced note was taken on a device without the paragraph break
           or the picture. Compare the entire stroke, including its right end. */
        kl_annotation older = {.chapter="one", .quote="风起了。　 船入港。", .note="靠岸",
                               .contextual=1, .unique_quote=1, .before="开篇。", .after="结尾。"};
        older.end = strlen(older.quote);
        kl_annotations marks = {.entries=&older, .count=1};
        kl_annotations_capture_anchors(&marks, &reader, "one");
        assert(!kl_annotation_resolve(&older, &reader, &offset) && offset == start);
        assert(older.resolved_start == mark.start && older.resolved_end == mark.end);
        size_t size = (size_t)w*h;
        uint8_t *old_ink = calloc(1, size), *ink = calloc(1, size);
        assert(old_ink && ink);
        assert(!kl_annotations_draw_ink(&marks, &reader, "one", old_ink, w));
        marks.entries = &mark;
        assert(!kl_annotations_draw_ink(&marks, &reader, "one", ink, w));
        assert(memchr(ink, 90, size) && !memcmp(old_ink, ink, size));
        free(old_ink);
        free(ink);
        older.end = older.start;
        marks.entries = &older;
        assert(kl_annotations_bookmarked(&marks, &reader, "one"));
        assert(kl_reader_restore_original_anchor(&reader, first) == first + 1);
        kl_text_projection_bind(&reader, NULL);
        if (decoded) assert(kl_core_selection_text(&reader, &sel, quote));
        else assert(!kl_core_selection_text(&reader, &sel, quote) && strstr(quote, "〔插图〕"));
        kl_core_reader_close(&reader);
    }
    kl_text_projection_free(projection);
}

static void menu_preserves_ink(const char *font, int width, int height) {
    const char *text = "第一行。\n第二行。\n海风穿过港口。\n归航。";
    kl_core_reader reader = {0};
    assert(!kl_core_reader_open(&reader, text, strlen(text), font, width, height, 36));
    kl_annotation mark = {.chapter = "one", .document = reader.document_hash, .quote = "海风穿过港口"};
    mark.start = (size_t)(strstr(text, mark.quote) - text);
    mark.end = mark.start + strlen(mark.quote);
    kl_annotations marks = {.entries = &mark, .count = 1};
    size_t size = (size_t)width * height;
    uint8_t *canvas = malloc(size), *page = malloc(size);
    assert(canvas && page);
    int top = kl_reader_menu_header_bottom(&reader), bottom = kl_reader_menu_top(&reader);
    assert(top >= 0 && bottom > top && bottom <= height);
    size_t start = (size_t)top * width, bytes = (size_t)(bottom - top) * width;
    assert(!kl_core_reader_render_body(&reader, canvas, width));
    memcpy(page, canvas, size);
    assert(!kl_annotations_draw_ink(&marks, &reader, "one", canvas, width));
    assert(memcmp(page + start, canvas + start, bytes));
    memcpy(page, canvas, size);
    kl_reader_chrome chrome = {.chapter = "one", .chapter_number = 1, .chapter_count = 1,
                               .directory = 1, .menu = 1};
    assert(!kl_reader_draw_chrome(&reader, canvas, width, chrome));
    assert(memcmp(page, canvas, size));
    assert(!memcmp(page + start, canvas + start, bytes));
    chrome.menu = 0;
    chrome.match_index = 1;
    chrome.match_count = KL_FIND_MAX_HITS;
    assert(!kl_reader_draw_chrome(&reader, canvas, width, chrome));
    int unit = width < height ? width : height;
    int xs[] = {10,35,62,90};
    for (int i = 0; i < 4; ++i)
        assert(kl_reader_match_hit(width,height,width*xs[i]/100,height-kl_core_ui_unit(unit,35)) == KL_MATCH_PREVIOUS+i);
    assert(kl_reader_match_hit(width,height,width/2,0) == KL_MATCH_NONE);
    marks.view = KL_MARKS_SELECT;
    marks.selection = (kl_core_selection){0,3,0,reader.document_hash,1};
    kl_core_selection_box a, b;
    size_t count;
    assert(!kl_core_selection_geometry(&reader, &marks.selection, NULL, 0, &count, &a, &b));
    int y = reader.top + reader.layout.lines[0].y + reader.layout.lines[0].height;
    if (y < a.y+a.h) y = a.y+a.h;
    if (y < b.y+b.h) y = b.y+b.h;
    y += kl_core_ui_unit(unit,55);
    assert(kl_annotations_tap(&marks,&reader,"one",kl_core_ui_unit(unit,636),y,0) == KL_MARKS_DRAW);
    assert(!strcmp(kl_core_clipboard_text(),"第"));
    assert(kl_annotations_tap(&marks,&reader,"one",kl_core_ui_unit(unit,500),y,0) == KL_MARKS_FIND);
    assert(!strcmp(marks.input.text,"第"));
    kl_core_clipboard_clear();
    free(page);
    free(canvas);
    kl_core_reader_close(&reader);
}

static void notebook(kl_core_font *font, int w, int h, const char *inbox) {
    kl_core_reader r = {.width = w, .height = h, .chrome = font};
    kl_core_eink screen = {.line_length = w, .page_count = 1, .render_buffer = malloc((size_t)w*h)};
    assert(screen.render_buffer);
    kl_chapter chapters[] = {{.url = "a", .name = "序章"}, {.url = "b", .name = "歸途", .opening_url = "intro"}};
    kl_book book = {.chapters = chapters, .count = 2};
    kl_annotations marks = {.writable = 1, .count = 80};
    marks.entries = calloc(marks.count, sizeof(*marks.entries));
    assert(marks.entries);
    for (size_t i = 0; i < marks.count; ++i) {
        kl_annotation *entry = &marks.entries[i];
        entry->chapter = i == 79 ? "intro" : i == 6 ? "b" : "a";
        strcpy(entry->quote, "灯塔");
        if (i % 3) entry->end = strlen(entry->quote);
        if (i % 3 == 1) strcpy(entry->note, "记录");
    }
    strcpy(marks.entries[79].note, "Harbour 807");
    for (int i = 0; i < 290; ++i) strcat(marks.entries[79].quote, "夜航\n");
    marks.entries[79].end = strlen(marks.entries[79].quote);
    int s = w < h ? w : h;
    int row_y = kl_core_ui_unit(s, 352), tab_y = kl_core_ui_unit(s, 144);
    int input_y = kl_core_ui_unit(s, 240);
    unsigned original = kl_core_font_current_size(font);
    kl_annotations_list(&marks);
    assert(!kl_annotations_draw(&marks, &r, &screen, &book));
    strcpy(book.reading_name, "海岸/夜");
    if (inbox) {
        assert(!kl_annotations_export(&marks, &book, inbox, 1));
        assert(!kl_annotations_export(&marks, &book, inbox, 1));
    }
    assert(marks.totals[0] == 80 && marks.totals[1] == 27 && marks.totals[2] == 26 && marks.totals[3] == 27);
    assert(kl_annotations_tap(&marks, &r, "a", w*7/8, tab_y, 0) == KL_MARKS_DRAW);
    assert(marks.filter == KL_MARK_NOTE);
    assert(kl_annotations_tap(&marks, &r, "a", -1, -1, 1) == KL_MARKS_DRAW);
    assert(!kl_annotations_draw(&marks, &r, &screen, &book));
    assert(kl_annotations_tap(&marks, &r, "a", w/2, row_y, 0) == KL_MARKS_DRAW);
    assert(marks.item < 79 && marks.entries[marks.item].note[0]);
    assert(kl_annotations_back(&marks) == KL_MARKS_DRAW && marks.list_page == 1);
    assert(kl_annotations_tap(&marks, &r, "a", w/2, input_y, 0) == KL_MARKS_DRAW);
    assert(marks.view == KL_MARKS_SEARCH && !kl_annotations_draw(&marks, &r, &screen, &book));
    kl_core_text_keyboard_layout kb;
    assert(!kl_core_text_keyboard_geometry(&marks.input, w, h, &kb));
    assert(kl_core_text_input_set(&marks.input, "  HARBOUR  ") >= 0);
    assert(kl_annotations_tap(&marks, &r, "a", kb.submit.x+1, kb.submit.y+1, 0) == KL_MARKS_DRAW);
    assert(!kl_annotations_draw(&marks, &r, &screen, &book));
    assert(!marks.list_page && marks.totals[0] == 1 && marks.totals[3] == 1);
    int export_x = w-kl_core_ui_unit(s, 292), export_y = kl_core_ui_unit(s, 36);
    assert(kl_annotations_tap(&marks, &r, "a", export_x, export_y, 0) == KL_MARKS_DRAW);
    assert(marks.choosing_format && !kl_annotations_draw(&marks, &r, &screen, &book));
    assert(kl_annotations_tap(&marks, &r, "a", w-kl_core_ui_unit(s, 490), export_y, 0) == KL_MARKS_EXPORT_MD);
    assert(!marks.choosing_format && marks.filter == KL_MARK_NOTE);
    if (inbox) assert(!kl_annotations_export(&marks, &book, inbox, 0));
    assert(kl_annotations_tap(&marks, &r, "a", w/2, row_y, 0) == KL_MARKS_DRAW);
    assert(marks.item == 79 && marks.view == KL_MARKS_ITEM);
    assert(!kl_annotations_draw(&marks, &r, &screen, &book));
    assert(marks.detail_pages > 1);
    while (marks.detail_page + 1 < marks.detail_pages) {
        assert(kl_annotations_tap(&marks, &r, "a", -1, -1, 1) == KL_MARKS_DRAW);
        assert(!kl_annotations_draw(&marks, &r, &screen, &book));
    }
    assert(kl_annotations_tap(&marks, &r, "a", -1, -1, 1) == KL_MARKS_IDLE);
    assert(kl_annotations_tap(&marks, &r, "a", w/6, h-kl_core_ui_unit(s, 55), 0) == KL_MARKS_OPEN);
    assert(kl_annotations_tap(&marks, &r, "a", w*5/6, h-kl_core_ui_unit(s, 55), 0) == KL_MARKS_DRAW);
    assert(marks.view == KL_MARKS_DELETE);
    assert(kl_annotations_tap(&marks, &r, "a", w*5/6, h-kl_core_ui_unit(s, 55), 0) == KL_MARKS_DRAW);
    assert(marks.view == KL_MARKS_ITEM && marks.count == 80);
    assert(kl_annotations_back(&marks) == KL_MARKS_DRAW && marks.filter == KL_MARK_NOTE);
    assert(kl_annotations_tap(&marks, &r, "a", w/2, input_y, 0) == KL_MARKS_DRAW);
    assert(kl_core_text_input_set(&marks.input, "归途") >= 0);
    kl_set_simplified(1);
    assert(kl_annotations_tap(&marks, &r, "a", kb.submit.x+1, kb.submit.y+1, 0) == KL_MARKS_DRAW);
    assert(!kl_annotations_draw(&marks, &r, &screen, &book));
    assert(marks.totals[0] == 2 && marks.totals[1] == 1 && marks.totals[3] == 1);
    kl_set_simplified(0);
    assert(kl_annotations_tap(&marks, &r, "a", w-kl_core_ui_unit(s, 100), input_y, 0) == KL_MARKS_DRAW);
    assert(!kl_annotations_draw(&marks, &r, &screen, &book));
    assert(!marks.query[0] && marks.totals[0] == 80);
    assert(kl_core_font_current_size(font) == original);
    free(marks.entries);
    free(screen.render_buffer);
}

/* Exercise the actual editor and reload the saved data after both delete choices. */
static void save_notebook(const char *position) {
    kl_core_reader reader = {.width = 1072, .height = 1448};
    kl_annotations marks = {0};
    kl_annotations_load(&marks, position);
    assert(marks.writable);
    marks.count = marks.capacity = 1;
    marks.entries = calloc(1, sizeof(*marks.entries));
    assert(marks.entries);
    kl_annotation *entry = marks.entries;
    entry->chapter = strdup("test");
    strcpy(entry->quote, "原文");
    strcpy(entry->note, "想法");
    entry->start = 4;
    entry->end = 10;
    marks.view = KL_MARKS_ITEM;
    marks.from_list = 1;
    assert(kl_annotations_tap(&marks, &reader, "test", 850, 1395, 0) == KL_MARKS_DRAW);
    assert(marks.view == KL_MARKS_DELETE);
    marks.writable = 0;
    assert(kl_annotations_tap(&marks, &reader, "test", 200, 1395, 0) == KL_MARKS_DRAW);
    assert(marks.view == KL_MARKS_ITEM && marks.notice && !strcmp(entry->note, "想法"));
    marks.writable = 1;
    assert(kl_annotations_tap(&marks, &reader, "test", 850, 1395, 0) == KL_MARKS_DRAW);
    assert(kl_annotations_tap(&marks, &reader, "test", 200, 1395, 0) == KL_MARKS_DRAW);
    assert(marks.view == KL_MARKS_LIST && marks.results_dirty);
    kl_annotations_free(&marks);
    kl_annotations_load(&marks, position);
    assert(marks.count == 1 && !marks.entries[0].note[0] && !strcmp(marks.entries[0].quote, "原文"));
    assert(marks.entries[0].start == 4 && marks.entries[0].end == 10);
    marks.view = KL_MARKS_ITEM;
    marks.from_list = 1;
    assert(kl_annotations_tap(&marks, &reader, "test", 536, 1395, 0) == KL_MARKS_DRAW);
    assert(marks.view == KL_MARKS_EDIT && kl_core_text_input_set(&marks.input, "新笔记") >= 0);
    kl_core_text_keyboard_layout kb;
    assert(!kl_core_text_keyboard_geometry(&marks.input, 1072, 1448, &kb));
    assert(kl_annotations_tap(&marks, &reader, "test", kb.submit.x+1, kb.submit.y+1, 0) == KL_MARKS_DRAW);
    assert(marks.view == KL_MARKS_ITEM && !strcmp(marks.entries[0].note, "新笔记"));
    assert(kl_annotations_tap(&marks, &reader, "test", 850, 1395, 0) == KL_MARKS_DRAW);
    assert(kl_annotations_tap(&marks, &reader, "test", 536, 1395, 0) == KL_MARKS_DRAW);
    kl_annotations_free(&marks);
    kl_annotations_load(&marks, position);
    assert(marks.writable && !marks.count);
    kl_annotations_free(&marks);
}

static const char damaged[] =
    "{\"version\":1,\"items\":["
    "{\"chapter\":\"a\",\"document\":\"0000000000000001\",\"start\":0,\"end\":0,\"quote\":\"海浪\",\"note\":\"\"},"
    "{\"chapter\":\"a\",\"document\":\"0000000000000001\",\"start\":1,\"end\":2,\"quote\":\"错误\",\"note\":\"\"},"
    "{\"chapter\":\"a\",\"document\":\"0000000000000002\",\"start\":2,\"end\":8,\"quote\":\"灯塔\",\"note\":\"完好的笔记\"}],"
    "\"androidImports\":[\"h:42\"],\"webdavObserved\":{\"account\":\"old\",\"ids\":[\"lost\"]}}";

/* Force a short backup write without changing filesystem permissions, even as root. */
static void backup_failure(kl_annotations *marks, kl_core_reader *reader, int x, int y) {
    struct rlimit original;
    assert(!getrlimit(RLIMIT_FSIZE, &original));
    struct rlimit full = original;
    full.rlim_cur = 16;
    void (*handler)(int) = signal(SIGXFSZ, SIG_IGN);
    assert(handler != SIG_ERR && !setrlimit(RLIMIT_FSIZE, &full));
    kl_marks_action result = kl_annotations_tap(marks, reader, "a", x, y, 0);
    assert(!setrlimit(RLIMIT_FSIZE, &original) && signal(SIGXFSZ, handler) != SIG_ERR);
    assert(result == KL_MARKS_DRAW && marks->view == KL_MARKS_LIST && marks->export_notice);
    assert(!marks->writable && !marks->saved_revision && marks->damaged_original);
    size_t size = 0;
    char *current = kl_read_text(marks->path, sizeof(damaged), &size);
    assert(current && !strcmp(current, damaged));
    free(current);
}

static void recover_notebook(kl_core_font *font, int w, int h, const char *position, int commit) {
    kl_core_reader reader = {.width=w, .height=h, .chrome=font};
    kl_core_eink screen = {.line_length=w, .page_count=1, .render_buffer=malloc((size_t)w*h)};
    kl_chapter chapter = {.url="a", .name="序章"};
    kl_book book = {.chapters=&chapter, .count=1};
    strcpy(book.reading_name, "预览");
    char path[1024];
    snprintf(path, sizeof(path), "%s.annotations.json", position);
    assert(screen.render_buffer && !kl_storage_replace_text(path, damaged));
    kl_annotations marks = {0};
    kl_annotations_load(&marks, position);
    assert(marks.damaged_original && !marks.writable && marks.count == 2 && marks.invalid_entries == 1);
    assert(!marks.webdav_observed && marks.android_imports && !strcmp(marks.entries[1].note, "完好的笔记"));
    assert(kl_annotations_toggle_bookmark(&marks, &reader, "a") < 0 && !marks.saved_revision);
    kl_annotations_list(&marks);
    assert(!kl_annotations_draw(&marks, &reader, &screen, &book));
    if (commit) assert(!kl_annotations_export(&marks, &book, position, 1));
    int unit = w < h ? w : h;
    int y = kl_core_ui_unit(unit, 38), rx = w - kl_core_ui_unit(unit, 493);
    assert(kl_annotations_tap(&marks, &reader, "a", w/2, kl_core_ui_unit(unit, 352), 0) == KL_MARKS_DRAW);
    assert(marks.view == KL_MARKS_ITEM && !kl_annotations_draw(&marks, &reader, &screen, &book));
    assert(kl_annotations_tap(&marks, &reader, "a", w*4/5, h-y, 0) == KL_MARKS_IDLE);
    assert(kl_annotations_back(&marks) == KL_MARKS_DRAW);
    assert(kl_annotations_tap(&marks, &reader, "a", rx, y, 0) == KL_MARKS_DRAW);
    assert(marks.view == KL_MARKS_RECOVER && !kl_annotations_draw(&marks, &reader, &screen, &book));
    assert(kl_annotations_tap(&marks, &reader, "a", w/5, h-y, 0) == KL_MARKS_DRAW);
    assert(!marks.writable && marks.view == KL_MARKS_LIST && !marks.saved_revision);
    assert(kl_annotations_tap(&marks, &reader, "a", rx, y, 0) == KL_MARKS_DRAW);
    if (commit) {
        backup_failure(&marks, &reader, w*4/5, h-y);
        assert(kl_annotations_tap(&marks, &reader, "a", rx, y, 0) == KL_MARKS_DRAW);
    } else assert(!kl_storage_replace_text(path, "newer"));
    assert(kl_annotations_tap(&marks, &reader, "a", w*4/5, h-y, 0) == KL_MARKS_DRAW);
    assert(marks.view == KL_MARKS_LIST && marks.writable == commit && marks.saved_revision == (unsigned)commit);
    kl_annotations_free(&marks);
    if (commit) {
        kl_annotations_load(&marks, position);
        assert(marks.writable && marks.count == 2 && !marks.webdav_observed && marks.android_imports);
        kl_annotations_free(&marks);
    } else {
        size_t size = 0;
        char *current = kl_read_text(path, 128, &size);
        assert(current && !strcmp(current, "newer"));
        free(current);
    }
    free(screen.render_buffer);
}

static void truncated_notebook(const char *position) {
    char path[1024], raw[sizeof(damaged)];
    snprintf(path, sizeof(path), "%s.annotations.json", position);
    strcpy(raw, damaged);
    *strstr(raw, "完好") = 0;
    assert(!kl_storage_replace_text(path, raw));
    kl_annotations marks = {0};
    kl_annotations_load(&marks, position);
    assert(!marks.writable && marks.incomplete && marks.count == 1 && !strcmp(marks.entries[0].quote, "海浪"));
    kl_annotations_free(&marks);
    const char *bad[] = {"{\"version\":2,\"items\":[]}", "{\"version\":1,\"items\":[{}]}",
        "{\"version\":1,\"items\":[],\"items\":[]}", "{\"version\":1,\"version\":2,\"items\":[]}", "broken"};
    for (size_t i=0; i<sizeof(bad)/sizeof(*bad); ++i) {
        assert(!kl_storage_replace_text(path, bad[i]));
        kl_annotations_load(&marks, position);
        assert(!marks.writable && !marks.damaged_original && !marks.count);
        kl_annotations_free(&marks);
    }
}

// Called by reader_scan_replay.py with URLs from the real catalog.
static void scan_book(int argc, char **argv) {
    kl_book book = {.count = argc-10, .linear_count = argc-10};
    snprintf(book.source, sizeof(book.source), "%s", argv[3]);
    snprintf(book.book_url, sizeof(book.book_url), "%s", argv[4]);
    snprintf(book.toc_url, sizeof(book.toc_url), "%s", argv[5]);
    book.chapters = calloc(book.count, sizeof(*book.chapters));
    assert(book.chapters);
    for (size_t i = 0; i < book.count; i++) book.chapters[i].url = argv[i+10];
    size_t expected = strtoul(argv[7], NULL, 10);
    kl_find f = {0};
    kl_core_reader r = {.width = 1072, .height = 1448};
    for (int attempt = 0; attempt < 2; attempt++) {
        kl_find_open(&f, KL_FIND_BOOK);
        assert(kl_core_text_input_set(&f.input, argv[6]) >= 0);
        kl_core_text_keyboard_layout kb;
        assert(!kl_core_text_keyboard_geometry(&f.input, r.width, r.height, &kb));
        assert(kl_find_event(&f, &book, &r, r.width, r.height, kb.submit.x+1, kb.submit.y+1,
                             0, 0, NULL) == KL_FIND_REDRAW && f.scan.running);
        kl_find_poll(&f, &book, argv[1], argv[2], 0);
        if (!attempt) {
            assert(kl_find_event(&f, &book, &r, r.width, r.height, -1, -1, 0, 1, NULL) == KL_FIND_CANCEL);
            assert(!f.scan.worker.pid && !f.scan.running && !f.scan.hits);
        }
    }
    int resumed = 0;
    for (unsigned i = 1; i <= 15000 && f.scan.running; i++) {
        usleep(1000);
        kl_find_poll(&f, &book, argv[1], argv[2], i);
        if (!resumed && book.count == 520 && f.count && f.scan.scanned < book.count) {
            assert(kl_find_select(&f,0) && !f.scan.worker.pid && !f.scan.running);
            assert(kl_find_resume(&f,&book,&r) && f.scan.running && f.count == 1);
            resumed = 1;
        }
    }
    if (book.count == 520) assert(resumed && f.count == 2 && f.scan.hits[1].chapter == 516);
    assert(!f.notice && !f.scan.running && !f.scan.worker.pid);
    assert(f.scan.scanned == book.count && f.scan.skipped == strtoul(argv[9], NULL, 10));
    assert(f.scan.total == expected && f.count == (expected > KL_FIND_MAX_HITS ? KL_FIND_MAX_HITS : expected));
    if (expected) {
        size_t target;
        assert(kl_find_event(&f, &book, &r, r.width, r.height, 500, 380, 0, 0, &target) == KL_FIND_OPEN);
        assert(f.selected.chapter == strtoul(argv[8], NULL, 10) && f.selected.hash && *f.selected.snippet);
        assert(target == f.selected.start && f.match_end == target + strlen(argv[6]));
    }
    if (expected > KL_FIND_MAX_HITS) {
        assert(kl_find_select(&f, f.rows+1) && kl_find_resume(&f,&book,&r));
        assert(f.page == 1 && !f.scan.running && f.scan.current == f.rows+2);
    }
    kl_find_clear_scan(&f);
    free(book.chapters);
}

int main(int argc, char **argv) {
    if (argc > 10) { scan_book(argc, argv); return 0; }
    assert(argc == 3);
    if (!strcmp(argv[1], "--repair-notes")) {
        kl_annotations marks = {0};
        kl_core_reader reader = {.width=1072, .height=1448};
        kl_annotations_load(&marks, argv[2]);
        assert(marks.damaged_original && !marks.writable);
        kl_annotations_list(&marks);
        assert(kl_annotations_tap(&marks, &reader, NULL, 570, 42, 0) == KL_MARKS_DRAW);
        assert(marks.view == KL_MARKS_RECOVER);
        assert(kl_annotations_tap(&marks, &reader, NULL, 872, 1394, 0) == KL_MARKS_DRAW);
        assert(marks.writable && marks.saved_revision == 1);
        kl_annotations_free(&marks);
        return 0;
    }
    save_notebook(argv[2]);
    truncated_notebook(argv[2]);
    kl_core_font *font = kl_core_font_open_plain(argv[1], 24);
    assert(font);
    menu_text_contrast(font);
    /* Library viewport below the status bar on the smallest panel. */
    test_keyboard(font, 600, 800 - kl_core_ui_unit(600, 64));
    test_keyboard(font, 800, 600 - kl_core_ui_unit(800, 64));
    int profiles[][2] = {{600,800}, {758,1024}, {1072,1448}, {1236,1648}, {1264,1680},
                         {1272,1696}, {1404,1872}, {1860,2480}, {1986,2648}};
    for (size_t i = 0; i < sizeof(profiles)/sizeof(profiles[0]); ++i) {
        unsigned ppi = i == 0 ? 167 : i == 1 ? 212 : 300;
        test_themes(argv[1], argv[2], profiles[i][0], profiles[i][1], ppi);
        test_themes(argv[1], argv[2], profiles[i][1], profiles[i][0], ppi);
        illustrated_selection(argv[1], profiles[i][0], profiles[i][1], ppi);
        illustrated_selection(argv[1], profiles[i][1], profiles[i][0], ppi);
        test_keyboard(font, profiles[i][0], profiles[i][1]);
        test_keyboard(font, profiles[i][1], profiles[i][0]);
        exercise(font, profiles[i][0], profiles[i][1]);
        exercise(font, profiles[i][1], profiles[i][0]);
        menu_preserves_ink(argv[1], profiles[i][0], profiles[i][1]);
        menu_preserves_ink(argv[1], profiles[i][1], profiles[i][0]);
        notebook(font, profiles[i][0], profiles[i][1], i ? NULL : argv[2]);
        notebook(font, profiles[i][1], profiles[i][0], NULL);
        recover_notebook(font, profiles[i][0], profiles[i][1], argv[2], i == 0);
        recover_notebook(font, profiles[i][1], profiles[i][0], argv[2], 0);
        printf("%d x %d portrait and landscape OK\n", profiles[i][0], profiles[i][1]);
    }
    kl_core_font_close(font);
}
