#include "reader_chrome.h"
#include "reader_bands.h"
#include "reader_controls.h"

#include <math.h>
#include <stdio.h>

enum { INK = 0, LINE = 212 };

typedef struct {
    kl_core_ui_box header, panel, dock, type, device, directory, find, leave;
    kl_core_ui_box bookmark, marks, script, reviews, download;
} menu_layout;

static int contains(kl_core_ui_box box, int x, int y) {
    return x >= box.x && x < box.x + box.w && y >= box.y && y < box.y + box.h;
}

static kl_core_ui_box header_reviews(const kl_core_reader *reader) {
    int width = kl_core_ui_unit(reader->width, 172);
    return (kl_core_ui_box){reader->width - reader->margin - width, kl_core_ui_unit(reader->width, KL_READER_HEADER_INSET),
                       width, kl_core_ui_unit(reader->width, KL_READER_HEADER_HEIGHT)};
}

int kl_reader_chapter_review_hit(const kl_core_reader *reader, int x, int y) {
    return contains(header_reviews(reader), x, y);
}

static menu_layout arrange_menu(const kl_core_reader *reader, int directory, kl_offline_state offline) {
    int w = reader->width, h = reader->height;
    int inset = kl_core_ui_unit(w, 46), gap = kl_core_ui_unit(w, 14);
    int bar = kl_core_ui_unit(w, 100);
    int top = kl_reader_top_spacing(h, reader->style.top_margin);
    int minimum = h * KL_CORE_READER_HEADER_BOTTOM / 1872;
    if (top < minimum) top = minimum;
    if (bar > top) bar = top;
    int nav = kl_core_ui_unit(w, 157), inside = w - 2 * inset;
    int tool = kl_core_ui_unit(w, 105), tool_x = w - inset - (offline ? 5 : 4) * tool;
    int button_height = kl_core_ui_unit(w, 117);
    int y = h - button_height - 2 * gap;
    int action = inside / 4, entry = y + gap;
    return (menu_layout){
        .header = {0, 0, w, bar},
        .bookmark = {tool_x, 0, tool, bar},
        .marks = {tool_x + tool, 0, tool, bar},
        .script = {tool_x + 2 * tool, 0, tool, bar},
        .reviews = {tool_x + 3 * tool, 0, tool, bar},
        .download = {tool_x + 4 * tool, 0, offline ? tool : 0, bar},
        .leave = {inset, 0, nav, bar},
        .panel = {0, y, w, h - y},
        .dock = {inset, entry, inside, button_height},
        .directory = {inset, entry, directory ? action : 0, button_height},
        .find = {inset + action, entry, action, button_height},
        .type = {inset + 2 * action, entry, action, button_height},
        .device = {inset + 3 * action, entry, inside - 3 * action, button_height},
    };
}

int kl_reader_overlay_top(const kl_core_reader *reader, int top) {
    if (!reader->layout.pages || reader->page >= reader->layout.page_count) return top;
    int limit = top - kl_core_ui_unit(reader->width, 16);
    const kl_core_text_page *page = &reader->layout.pages[reader->page];
    int notes = kl_core_footnotes_page_top(&reader->layout, reader->page);
    if (notes >= 0 && top < reader->height - reader->bottom)
        top = notes + reader->top < top ? notes + reader->top : top;
    for (size_t i = 0; i < page->line_count; i++) {
        const kl_core_text_line *line = &reader->layout.lines[page->first_line + i];
        int y = reader->top + line->y;
        if (y >= top) break;
        if (y + line->height > limit) return y;
    }
    return top;
}

int kl_reader_menu_top(const kl_core_reader *reader) {
    return kl_reader_overlay_top(reader, arrange_menu(reader, 0, KL_OFFLINE_NONE).panel.y);
}

int kl_reader_menu_header_bottom(const kl_core_reader *reader) {
    int bar = arrange_menu(reader, 0, KL_OFFLINE_NONE).header.h;
    int bottom = bar;
    if (reader->top >= bar || !reader->layout.page_count) return bottom;
    const kl_core_text_page *page = &reader->layout.pages[reader->page];
    for (size_t i = 0; i < page->line_count; ++i) {
        const kl_core_text_line *line = &reader->layout.lines[page->first_line + i];
        int y = reader->top + line->y;
        if (y >= bar) break;
        if (!line->image && y + line->height > bottom) bottom = y + line->height;
    }
    return bottom;
}

typedef struct {
    kl_core_ui_box panel, title, close, body, previous, count, next, save;
} note_layout;

static note_layout arrange_note(const kl_core_reader *reader, kl_note_kind kind) {
    int w = reader->width, h = reader->height, unit = w < h ? w : h;
    int compact = kind == KL_NOTE_FOOTNOTE;
    int y = compact ? h - h / 3 : h * 7 / 16;
    int inset = kl_core_ui_unit(w, 52);
    int gap = kl_core_ui_unit(compact ? unit : w, compact ? 12 : 20);
    int button = kl_core_ui_unit(compact ? unit : w, compact ? 58 : 66);
    int inner = w - 2 * inset, footer = h - gap - button;
    int label_top = compact ? y : y + 2 * gap;
    int body_top = label_top + button + gap;
    int save_width = kind >= KL_NOTE_ADD_WORD ? kl_core_ui_unit(w, 218) : 0;
    return (note_layout){
        .panel = {0, y, w, h - y},
        .title = {inset, label_top, compact ? inner - button : inner - save_width, button},
        .save = {w - inset - save_width, label_top, save_width, button},
        .close = compact ? (kl_core_ui_box){w - inset - button, y, button, button} :
                          (kl_core_ui_box){w / 2 - button, y, 2 * button, 2 * gap},
        .body = {inset, body_top, inner, footer - gap - body_top},
        .previous = {inset, footer, inner / 3, button},
        .count = {inset + inner / 3, footer, inner / 3, button},
        .next = {inset + 2 * inner / 3, footer, inner - 2 * (inner / 3), button},
    };
}

int kl_reader_note_top(const kl_core_reader *reader, kl_note_kind kind) {
    return kl_reader_overlay_top(reader, arrange_note(reader, kind).panel.y);
}

kl_note_action kl_reader_note_hit(const kl_core_reader *reader, kl_note_kind kind, int x, int y) {
    note_layout note = arrange_note(reader, kind);
    if (contains(note.close, x, y) || !contains(note.panel, x, y)) return KL_NOTE_CLOSE;
    if ((kind == KL_NOTE_ADD_WORD || kind == KL_NOTE_RETRY_WORD) && contains(note.save,x,y)) return KL_NOTE_SAVE;
    if (contains(note.previous, x, y)) return KL_NOTE_PREVIOUS;
    if (contains(note.next, x, y)) return KL_NOTE_NEXT;
    return KL_NOTE_NONE;
}

static int draw_note_lines(painter *p, kl_core_ui_box box, const kl_core_layout *layout, size_t page, const char *text) {
    const kl_core_text_page *visible = &layout->pages[page];
    for (size_t i = 0; i < visible->line_count; i++) {
        const kl_core_text_line *line = &layout->lines[visible->first_line + i];
        int x = box.x + line->x, baseline = box.y + line->y + kl_core_font_ascender(p->font);
        for (size_t at = line->start; at < line->end;) {
            uint32_t cp;
            if (kl_core_utf8_next(text, line->end, &at, &cp)) return -1;
            int advance = kl_core_font_draw_gray(p->font, cp, p->c, p->w, p->h, p->s, x, baseline, INK);
            if (advance < 0) return -1;
            x += advance;
        }
    }
    return 0;
}

int kl_reader_draw_text_page(painter *p, kl_core_ui_box box, const char *text, size_t *page, size_t *pages) {
    int height = kl_core_font_height(p->font);
    kl_core_layout_config config = {.width = box.w, .height = box.h, .text_height = height,
        .line_height = height + kl_core_ui_unit(p->w, 9), .font_size = (int)kl_core_font_current_size(p->font)};
    kl_core_layout layout = {0};
    int result = kl_core_layout_build(text, strlen(text), &config, kl_core_font_advance, p->font, &layout);
    if (!result && layout.page_count) {
        if (*page >= layout.page_count) *page = layout.page_count - 1;
        *pages = layout.page_count;
        result = draw_note_lines(p, box, &layout, *page, text);
    } else result = -1;
    kl_core_layout_free(&layout);
    return result;
}

int kl_reader_note_draw(kl_core_reader *reader, uint8_t *pixels, int stride, const char *title,
                        const char *text, kl_note_kind kind, size_t *page, size_t *pages) {
    painter p = {pixels, reader->width, reader->height, stride, reader->chrome};
    note_layout note = arrange_note(reader, kind);
    // The UI face lacks several IPA symbols. Keep it for menu text and let
    // the bundled reading face supply missing glyphs only.
    if (kind != KL_NOTE_FOOTNOTE) (void)kl_core_font_add_fallback(p.font,getenv("KL_FONT"));
    int top = kl_reader_overlay_top(reader, note.panel.y);
    unsigned original_size = kl_core_font_current_size(p.font);
    unsigned px = kl_core_ui_text_size(p.w, 32);
    if (kl_core_font_size(p.font, px)) return -1;
    int result;
    fill(&p, (kl_core_ui_box){0, top, p.w, p.h - top}, 255);
    fill(&p, (kl_core_ui_box){0, note.panel.y, p.w, 2}, INK);
    int rule_y = kind == KL_NOTE_FOOTNOTE ? note.title.y + note.title.h : note.body.y - kl_core_ui_unit(p.w, 10);
    fill(&p, (kl_core_ui_box){0, rule_y, p.w, 1}, LINE);
    int x = note.close.x + note.close.w / 2, y = note.close.y + note.close.h / 2;
    int arm = kl_core_ui_unit(p.w, kind == KL_NOTE_FOOTNOTE ? 15 : 26), drop = kl_core_ui_unit(p.w, 6);
    stroke(&p, x - arm, y, x, y + drop, INK, 3);
    stroke(&p, x, y + drop, x + arm, y, INK, 3);
    result = label(&p, note.title, title, 0, INK) || kl_reader_draw_text_page(&p, note.body, text, page, pages);
    if (!result && note.save.w) {
        int saved = kind == KL_NOTE_SAVED_WORD;
        const char *caption = saved ? "已入生词本" : kind == KL_NOTE_RETRY_WORD ? "重试保存" : "加入生词本";
        rounded(&p,note.save,note.save.h/2,saved ? 238 : INK);
        result = kl_core_font_size(p.font,kl_core_ui_text_size(p.w,28)) ||
                 label(&p,note.save,caption,1,saved ? INK : 255) || kl_core_font_size(p.font,px);
    }
    if (!result && *pages > 1) {
        char count[48];
        snprintf(count, sizeof(count), "%zu / %zu", *page + 1, *pages);
        result = label(&p, note.count, count, 1, INK) ||
                 (*page && label(&p, note.previous, "‹ 上一页", 1, INK)) ||
                 (*page + 1 < *pages && label(&p, note.next, "下一页 ›", 1, INK));
    }
    return kl_core_font_size(p.font, original_size) || result ? -1 : 0;
}

// Only unhandled taps in the text area reach here. The caller applies RTL to all touch gestures.
int kl_reader_tap_direction(unsigned width, unsigned down, unsigned up, int left_next, int rtl) {
    if (down < width / 3 && up < width / 3) return left_next && !rtl ? 1 : -1;
    if (down >= 2 * width / 3 && up >= 2 * width / 3) return 1;
    return 0;
}

int kl_reader_menu_trigger(const kl_core_reader *reader, int x, int y) {
    if (y < reader->top) return 1;
    return x >= reader->width / 3 && x < 2 * reader->width / 3 && y < reader->height - reader->bottom;
}

kl_menu_action kl_reader_menu_hit(const kl_core_reader *reader, int x, int y, int directory, kl_offline_state offline) {
    menu_layout menu = arrange_menu(reader, directory, offline);
    if (contains(menu.leave, x, y)) return KL_MENU_LEAVE;
    if (contains(menu.bookmark, x, y)) return KL_MENU_BOOKMARK;
    if (contains(menu.marks, x, y)) return KL_MENU_MARKS;
    if (contains(menu.script, x, y)) return KL_MENU_SCRIPT;
    if (contains(menu.reviews, x, y)) return KL_MENU_REVIEW_MARKS;
    if (contains(menu.download, x, y)) return KL_MENU_DOWNLOAD;
    if (contains(menu.directory, x, y)) return KL_MENU_DIRECTORY;
    if (contains(menu.header, x, y)) return KL_MENU_NONE;
    if (!contains(menu.panel, x, y)) return KL_MENU_CLOSE;
    if (contains(menu.find, x, y)) return KL_MENU_FIND;
    if (contains(menu.type, x, y)) return KL_MENU_TYPE;
    if (contains(menu.device, x, y)) return KL_MENU_DEVICE;
    return KL_MENU_NONE;
}

int kl_draw_reader_action(painter *p, kl_core_ui_box area, kl_menu_action action, const char *name, int enabled) {
    int width = kl_core_ui_unit(p->w, 40), half = width / 2;
    int x = area.x + area.w / 2 - half, y = area.y + kl_core_ui_unit(p->w, 18);
    int line = kl_core_ui_unit(p->w, 3);
    uint8_t ink = enabled ? INK : 157;
    if (action == KL_MENU_DIRECTORY) {
        for (int i = 0; i < 3; i++) {
            int row = y + i * (half - line);
            rounded(p, (kl_core_ui_box){x, row, 2 * line, 2 * line}, line, ink);
            rounded(p, (kl_core_ui_box){x + 4 * line, row + line / 2, width - 4 * line, line}, line, ink);
        }
    } else if (action == KL_MENU_FIND) {
        int d = width * 4 / 5;
        rounded(p, (kl_core_ui_box){x, y, d, d}, d / 2, ink);
        rounded(p, (kl_core_ui_box){x + line, y + line, d - 2 * line, d - 2 * line}, d / 2 - line, 242);
        stroke(p, x + d * 5 / 6, y + d * 5 / 6, x + width, y + width, ink, line);
    } else if (action == KL_MENU_TYPE) {
        int base = y + width - line;
        stroke(p, x, base, x + half, y, ink, line);
        stroke(p, x + half, y, x + width, base, ink, line);
        stroke(p, x + width / 5, y + width * 2 / 3, x + width * 4 / 5, y + width * 2 / 3, ink, line);
    } else if (action == KL_MENU_FIT) {
        int edge = width - line, length = width / 4;
        for (int i = 0; i < 4; ++i) {
            int rx = (i & 1) ? edge : 0, ry = (i & 2) ? edge : 0;
            stroke(p, x + rx, y + ry, x + rx + (rx ? -length : length), y + ry, ink, line);
            stroke(p, x + rx, y + ry, x + rx, y + ry + (ry ? -length : length), ink, line);
        }
    } else if (action == KL_MENU_CROP) {
        int inset = width / 5, edge = width - line, inner = edge - inset;
        stroke(p, x + inset, y, x + inset, y + inner, ink, line);
        stroke(p, x + inset, y + inner, x + edge, y + inner, ink, line);
        stroke(p, x, y + inset, x + inner, y + inset, ink, line);
        stroke(p, x + inner, y + inset, x + inner, y + edge, ink, line);
    } else {
        for (int i = 0; i < 3; i++) {
            int row = y + i * (half - line) + line;
            int knob = x + width * (i == 1 ? 1 : 3) / 4;
            rounded(p, (kl_core_ui_box){x, row, width, line}, line, ink);
            rounded(p, (kl_core_ui_box){knob - 2 * line, row - line, 4 * line, 3 * line}, line, ink);
        }
    }
    int icon_space = kl_core_ui_unit(p->w, 61);
    area.y += icon_space;
    area.h -= icon_space + kl_core_ui_unit(p->w, 6);
    return label(p, area, name, 1, ink);
}

static void bookmark_icon(painter *p, kl_core_ui_box box, int active) {
    int w = kl_core_ui_unit(p->w, 30), h = kl_core_ui_unit(p->w, 39), line = kl_core_ui_unit(p->w, 3);
    int x = box.x + (box.w - w) / 2, y = box.y + (box.h - h) / 2;
    int notch = kl_core_ui_unit(p->w, 10), middle = x + w / 2;
    if (active) {
        fill(p, (kl_core_ui_box){x, y, w, h - notch}, 0);
        for (int row = 0; row <= notch; row++) {
            int edge = w / 2 - row * (w / 2 - 1) / notch;
            fill(p, (kl_core_ui_box){x, y + h - notch + row, edge, 1}, 0);
            fill(p, (kl_core_ui_box){x + w - edge, y + h - notch + row, edge, 1}, 0);
        }
        return;
    }
    stroke(p, x, y, x + w, y, 0, line);
    stroke(p, x, y, x, y + h, 0, line);
    stroke(p, x + w, y, x + w, y + h, 0, line);
    stroke(p, x, y + h, middle, y + h - notch, 0, line);
    stroke(p, middle, y + h - notch, x + w, y + h, 0, line);
}

static void notes_icon(painter *p, kl_core_ui_box box) {
    int w = kl_core_ui_unit(p->w, 34), h = kl_core_ui_unit(p->w, 39), line = kl_core_ui_unit(p->w, 3);
    int fold = kl_core_ui_unit(p->w, 11), pad = kl_core_ui_unit(p->w, 7);
    int x = box.x + (box.w - w) / 2, y = box.y + (box.h - h) / 2;
    stroke(p, x, y, x + w - fold, y, 0, line);
    stroke(p, x, y, x, y + h, 0, line);
    stroke(p, x, y + h, x + w, y + h, 0, line);
    stroke(p, x + w, y + h, x + w, y + fold, 0, line);
    stroke(p, x + w - fold, y, x + w, y + fold, 0, line);
    stroke(p, x + w - fold, y, x + w - fold, y + fold, 0, line);
    stroke(p, x + w - fold, y + fold, x + w, y + fold, 0, line);
    stroke(p, x + pad, y + h / 2, x + w - pad, y + h / 2, 0, line);
    stroke(p, x + pad, y + h * 3 / 4, x + w - 2 * pad, y + h * 3 / 4, 0, line);
}

static int script_icon(painter *p, kl_core_ui_box box, int simplified) {
    int size = kl_core_ui_unit(p->w, 41), radius = kl_core_ui_unit(p->w, 5);
    kl_core_ui_box glyph = {box.x + (box.w - size) / 2, box.y + (box.h - size) / 2, size, size};
    outline(p, glyph, radius, 0);
    return label(p, glyph, simplified ? "原" : "简", 1, 0);
}

static void reviews_icon(painter *p, kl_core_ui_box box, int hidden) {
    int w = kl_core_ui_unit(p->w, 40), h = kl_core_ui_unit(p->w, 33), line = kl_core_ui_unit(p->w, 3);
    int tail = kl_core_ui_unit(p->w, 7), radius = kl_core_ui_unit(p->w, 9);
    int x = box.x + (box.w - w) / 2, y = box.y + (box.h - h - tail) / 2;
    kl_core_ui_box bubble = {x, y, w, h};
    if (hidden) outline(p, bubble, radius, 0);
    else rounded(p, bubble, radius, 0);
    int base = y + h - 1, left = x + w / 4;
    for (int i = 0; i < tail; i++)
        fill(p, (kl_core_ui_box){left, base + i, tail - i, 1}, 0);
    if (hidden) {
        stroke(p, x, y + h + tail, x + w, y, 255, line * 3);
        stroke(p, x, y + h + tail, x + w, y, 0, line);
    } else {
        for (int i = 1; i <= 3; i++)
            rounded(p, (kl_core_ui_box){x + i * w / 4 - line, y + h / 2 - line, 2 * line, 2 * line}, line, 255);
    }
}

static int draw_menu(painter *p, const kl_core_reader *reader, kl_reader_chrome chrome) {
    menu_layout menu = arrange_menu(reader, chrome.directory, chrome.offline);
    int cover_top = kl_reader_menu_top(reader);
    fill(p, (kl_core_ui_box){0, 0, p->w, kl_reader_menu_header_bottom(reader)}, 255);
    fill(p, (kl_core_ui_box){0, cover_top, p->w, p->h - cover_top}, 255);
    fill(p, (kl_core_ui_box){0, menu.panel.y, p->w, 2}, LINE);
    if (kl_draw_reader_header(p, menu.header, menu.leave, chrome.from_shelf)) return -1;
    bookmark_icon(p, menu.bookmark, chrome.bookmarked);
    notes_icon(p, menu.marks);
    reviews_icon(p, menu.reviews, chrome.hide_review_marks);
    kl_reader_download_icon(p, menu.download, kl_core_ui_unit(p->w, KL_READER_DOWNLOAD_SIZE), chrome.offline);
    kl_core_ui_box dock = menu.dock;
    kl_draw_reader_dock(p, dock, 4);
    return script_icon(p, menu.script, chrome.simplified) ||
           kl_draw_reader_action(p, (kl_core_ui_box){dock.x, dock.y, menu.type.w, dock.h},
                       KL_MENU_DIRECTORY, "目录", chrome.directory) ||
           kl_draw_reader_action(p, menu.find, KL_MENU_FIND, "查找", 1) ||
           kl_draw_reader_action(p, menu.type, KL_MENU_TYPE, "排版", 1) ||
           kl_draw_reader_action(p, menu.device, KL_MENU_DEVICE, "设备", 1) ? -1 : 0;
}

typedef struct { float x, y; } icon_point;

static void download_icon_path(uint8_t *mask, int size, const icon_point *points, size_t count, float weight) {
    float scale = size / 24.0f, reach = weight * scale / 2 + 0.5f;
    for (size_t i = 1; i < count; i++) {
        float x0 = points[i - 1].x * scale, y0 = points[i - 1].y * scale;
        float x1 = points[i].x * scale, y1 = points[i].y * scale;
        float dx = x1 - x0, dy = y1 - y0;
        float inverse_length = 1.0f / (dx * dx + dy * dy);
        int left = (int)fmaxf(0, floorf(fminf(x0, x1) - reach));
        int right = (int)fminf(size, ceilf(fmaxf(x0, x1) + reach));
        int top = (int)fmaxf(0, floorf(fminf(y0, y1) - reach));
        int bottom = (int)fminf(size, ceilf(fmaxf(y0, y1) + reach));
        for (int y = top; y < bottom; y++) {
            for (int x = left; x < right; x++) {
                float px = x + 0.5f - x0, py = y + 0.5f - y0;
                float along = fminf(1, fmaxf(0, (px * dx + py * dy) * inverse_length));
                px -= along * dx;
                py -= along * dy;
                float distance = sqrtf(px * px + py * py);
                unsigned alpha = (unsigned)(255 * fminf(1, fmaxf(0, reach - distance)) + 0.5f);
                uint8_t *pixel = &mask[y * size + x];
                if (alpha > *pixel) *pixel = (uint8_t)alpha;
            }
        }
    }
}

void kl_reader_download_icon(painter *p, kl_core_ui_box box, int size, kl_offline_state offline) {
    static const icon_point cloud[] = {
        {7, 17.8f}, {5.45f, 17.55f}, {4.1f, 16.75f}, {3.15f, 15.5f}, {2.8f, 14},
        {3.1f, 12.45f}, {3.95f, 11.2f}, {5.1f, 10.35f}, {6.5f, 10},
        {6.85f, 8.2f}, {7.8f, 6.6f}, {9.1f, 5.45f}, {10.7f, 4.8f}, {12.45f, 4.65f},
        {14.15f, 5.05f}, {15.6f, 5.95f}, {16.65f, 7.25f}, {17.25f, 8.85f},
        {18.95f, 9.1f}, {20.45f, 9.95f}, {21.55f, 11.3f}, {22, 12.95f}, {21.85f, 14.6f},
        {21.1f, 16.1f}, {19.85f, 17.2f}, {18.35f, 17.7f}, {17, 17.8f},
    };
    static const icon_point base[] = {{7, 17.8f}, {17, 17.8f}};
    static const icon_point stem[] = {{12, 10.5f}, {12, 21.1f}};
    static const icon_point arrow[] = {{9, 17.9f}, {12, 21.1f}, {15, 17.9f}};
    static const icon_point check[] = {{8.9f, 12.55f}, {11.1f, 14.75f}, {15.6f, 10.2f}};
    static const icon_point badge_check[] = {{4.2f, 12.2f}, {9.6f, 17.6f}, {19.8f, 7.4f}};
    if (offline == KL_OFFLINE_NONE || size < 1 || size > KL_READER_DOWNLOAD_SIZE) return;
    int left = box.x + (box.w - size) / 2, top = box.y + (box.h - size) / 2;
    if (offline == KL_OFFLINE_DOWNLOADING) {
        int inset = size / 12, ring = size - 2 * inset, edge = (size + 6) / 13;
        int stop = ring / 3;
        rounded(p, (kl_core_ui_box){left + inset, top + inset, ring, ring}, ring / 2, 0);
        rounded(p, (kl_core_ui_box){left + inset + edge, top + inset + edge, ring - 2 * edge, ring - 2 * edge},
                (ring - 2 * edge) / 2, 255);
        rounded(p, (kl_core_ui_box){left + (size - stop) / 2, top + (size - stop) / 2, stop, stop}, edge, 0);
        return;
    }
    uint8_t mask[KL_READER_DOWNLOAD_SIZE * KL_READER_DOWNLOAD_SIZE] = {0};
#define DRAW_PATH(points, weight) download_icon_path(mask, size, points, sizeof(points) / sizeof(*points), weight)
    if (offline == KL_OFFLINE_SAVED && size <= 16) {
        DRAW_PATH(badge_check, 2.8f);
    } else {
        DRAW_PATH(cloud, 1.65f);
        if (offline == KL_OFFLINE_SAVED) {
            DRAW_PATH(base, 1.65f);
            DRAW_PATH(check, 1.8f);
        } else {
            DRAW_PATH(stem, 1.65f);
            DRAW_PATH(arrow, 1.65f);
        }
    }
#undef DRAW_PATH
    for (int y = 0; y < size; y++) {
        int py = top + y;
        if (py < 0 || py >= p->h) continue;
        for (int x = 0; x < size; x++) {
            int px = left + x;
            if (px < 0 || px >= p->w) continue;
            uint8_t *pixel = &p->c[(size_t)py * p->s + px];
            *pixel = (uint8_t)((*pixel * (255 - mask[y * size + x]) + 127) / 255);
        }
    }
}

int kl_reader_text_width(kl_core_font *font, const char *text) {
    int width = 0;
    size_t offset = 0, length = strlen(text);
    while (offset < length) {
        uint32_t cp;
        if (kl_core_utf8_next(text, length, &offset, &cp)) return -1;
        int advance = kl_core_font_advance(font, cp);
        if (advance < 0) return -1;
        width += advance;
    }
    return width;
}

static int progress_percent;

void kl_reader_toggle_progress(void) {
    progress_percent = !progress_percent;
    printf("reader_footer=%s\n", progress_percent ? "percent" : "chapter_page");
}

int kl_reader_whole_progress(void) {
    return progress_percent;
}

void kl_reader_progress_text(char text[128], size_t chapter, size_t chapters,
                             kl_page_progress pages, kl_page_progress whole_book, int supplemental) {
    int show_percent = progress_percent && !supplemental;
    if (show_percent && !whole_book.total) {
        snprintf(text, 128, "%s", whole_book.notice ? whole_book.notice : "计算全书页码…");
        return;
    }
    if (show_percent) pages = whole_book;
    char position[72];
    if (pages.first < pages.last)
        snprintf(position, sizeof(position), "%zu–%zu/%zu 页", pages.first, pages.last, pages.total);
    else snprintf(position, sizeof(position), "%zu/%zu 页", pages.last, pages.total);
    if (show_percent) {
        unsigned percent = pages.last >= pages.total ? 100 : (unsigned)(100.0 * (double)pages.last / (double)pages.total);
        snprintf(text, 128, "%s%s · %u%%", pages.estimated ? "约 " : "", position, percent);
    } else if (!supplemental && chapter && chapters) snprintf(text, 128, "%zu/%zu 章 · %s", chapter, chapters, position);
    else snprintf(text, 128, "%s", position);
}

static kl_core_ui_box link_back_box(int width, int height) {
    int inset = kl_core_ui_unit(width, KL_READER_FOOTER_INSET);
    int bar = kl_core_ui_unit(width, KL_READER_FOOTER_HEIGHT);
    return (kl_core_ui_box){width / 3, height - inset - bar, width / 3, bar};
}

int kl_reader_link_back_hit(int width, int height, int x, int y) {
    kl_core_ui_box box = link_back_box(width, height);
    return x >= box.x && x < box.x + box.w && y >= box.y && y < height;
}

int kl_reader_draw_link_back(painter *p) {
    kl_core_ui_box box = link_back_box(p->w, p->h);
    int width = kl_core_ui_unit(p->w, 184);
    box.x = (p->w - width) / 2;
    box.w = width;
    rounded(p, box, box.h / 2, 241);
    return label(p, box, "‹ 返回跳转前", 1, 0);
}

static kl_core_ui_box match_button(int width, int height, kl_match_action action) {
    static const int edge[] = {0, 22, 49, 78, 100};
    int left = width * edge[action - 1] / 100, right = width * edge[action] / 100;
    int bar = kl_core_ui_unit(width, KL_READER_FOOTER_HEIGHT);
    return (kl_core_ui_box){left, height - kl_core_ui_unit(width, KL_READER_FOOTER_INSET) - bar, right-left, bar};
}

kl_match_action kl_reader_match_hit(int width, int height, int x, int y) {
    for (int i = KL_MATCH_PREVIOUS; i <= KL_MATCH_NEXT; i++) {
        kl_core_ui_box box = match_button(width, height, i);
        box.h = height - box.y;
        if (contains(box, x, y)) return i;
    }
    return KL_MATCH_NONE;
}

static int draw_match_bar(painter *p, kl_reader_chrome chrome) {
    char list[64];
    snprintf(list, sizeof(list), "列表 %zu/%zu%s", chrome.match_index, chrome.match_count,
             chrome.match_pending ? "+" : "");
    int more = chrome.match_pending && chrome.match_index == chrome.match_count;
    const char *captions[] = {NULL, "‹ 上一处", list, "返回原处", more ? "继续查找" : "下一处 ›"};
    for (int i = KL_MATCH_PREVIOUS; i <= KL_MATCH_NEXT; ++i) {
        kl_core_ui_box box = match_button(p->w, p->h, i);
        int disabled = (i == KL_MATCH_PREVIOUS && chrome.match_index <= 1) ||
                       (i == KL_MATCH_NEXT && !more && chrome.match_index >= chrome.match_count);
        if (i == KL_MATCH_LIST) rounded(p, box, box.h/2, 235);
        if (i == KL_MATCH_NEXT) fill(p, (kl_core_ui_box){box.x, box.y + box.h/4, 1, box.h/2}, 164);
        if (!disabled && label(p, box, captions[i], 1, INK)) return -1;
    }
    return 0;
}

static int draw_chrome(kl_core_reader *reader, painter p, kl_reader_chrome chrome) {
    int margin = reader->margin, gap = kl_core_ui_unit(p.w, 24);
    kl_core_ui_box header = {margin, kl_core_ui_unit(p.w, KL_READER_HEADER_INSET), p.w - 2 * margin,
                        kl_core_ui_unit(p.w, KL_READER_HEADER_HEIGHT)};
    char progress[128];
    kl_page_progress pages = {.first = reader->page + 1, .last = reader->page + 1,
                              .total = reader->layout.page_count};
    kl_page_progress whole_book = chrome.directory ? chrome.whole_book : pages;
    kl_reader_progress_text(progress, chrome.chapter_number, chrome.chapter_count, pages, whole_book, chrome.supplemental);
    if (chrome.chapter_reviews) {
        kl_core_ui_box reviews = header_reviews(reader);
        header.w = reviews.x - margin - gap;
        rounded(&p, reviews, reviews.h / 2, 241);
        if (label(&p, reviews, "本章评论", 1, 0)) return -1;
    }
#ifdef KL_DEVICE
    if (chrome.status) {
        int used = kl_reader_status_draw(chrome.status, p.font, p.c, p.w, p.h, p.s,
                                         header.y + header.h / 2, p.w - header.x - header.w);
        if (used > 0) header.w -= used;
    }
#endif
    if (chrome.bookmarked) {
        int width = kl_core_ui_unit(p.w, 25), height = kl_core_ui_unit(p.w, 39);
        int x = header.x + header.w - width, y = header.y + (header.h - height) / 2;
        fill(&p, (kl_core_ui_box){x, y, width, height - width / 2}, 0);
        for (int row = 0; row < width / 2; row++) {
            int inset = width / 2 - row;
            fill(&p, (kl_core_ui_box){x, y + height - width / 2 + row, inset, 1}, 0);
            fill(&p, (kl_core_ui_box){x + width - inset, y + height - width / 2 + row, inset, 1}, 0);
        }
        header.w -= width + gap;
    }
    if (!kl_core_reader_chapter_opening_visible(reader) && label(&p, header, chrome.chapter, 0, INK)) return -1;
    if (chrome.match_index) return draw_match_bar(&p, chrome);
    int height = kl_core_ui_unit(p.w, KL_READER_FOOTER_HEIGHT);
    int y = p.h - height - kl_core_ui_unit(p.w, KL_READER_FOOTER_INSET);
    char clock[8] = "";
    struct tm local;
    if (chrome.clock > 0 && localtime_r(&chrome.clock, &local)) strftime(clock, sizeof(clock), "%H:%M", &local);
    const char *notice = reader->status_message;
    if (!notice || (chrome.chapter && !strcmp(notice, chrome.chapter))) notice = "";
    if (chrome.position_unsaved) notice = "阅读进度未保存";
    char link_notice[160];
    if (chrome.link_back) {
        snprintf(link_notice, sizeof(link_notice), "‹ 返回跳转前%s%s", *notice ? " · " : "", notice);
        notice = link_notice;
    }
    unsigned footer_font = kl_core_font_current_size(p.font);
    char widest[128];
    pages.first = pages.last = pages.total;
    whole_book.first = whole_book.last = whole_book.total;
    kl_reader_progress_text(widest, chrome.chapter_count, chrome.chapter_count, pages, whole_book, chrome.supplemental);
    int time_limit = kl_reader_text_width(p.font, "00:00"), page_limit = kl_reader_text_width(p.font, widest);
    if (time_limit < 0 || page_limit < 0) return -1;
    int required = time_limit + page_limit, available = p.w - 2 * (margin + gap);
    if (available > 0 && required > available) {
        unsigned fitted = footer_font * (unsigned)available / (unsigned)required;
        if (kl_core_font_size(p.font, fitted < 12 ? 12 : fitted)) return -1;
    }
    int time_width = kl_reader_text_width(p.font, clock), page_width = kl_reader_text_width(p.font, progress);
    int notice_width = kl_reader_text_width(p.font, notice);
    int result = -1;
    if (time_width >= 0 && page_width >= 0 && notice_width >= 0) {
        kl_core_ui_box time_box = {margin, y, time_width, height};
        kl_core_ui_box page = {p.w - margin - page_width, y, page_width, height};
        int left = time_box.x + time_box.w + gap, right = page.x - gap;
        int centered = (p.w - notice_width) / 2;
        if (centered >= left && centered + notice_width <= right) {
            left = centered;
            right = centered + notice_width;
        }
        kl_core_ui_box center = {left, y, right > left ? right - left : 0, height};
        result = label(&p, time_box, clock, 0, 0) || label(&p, center, notice, 1, 0) ||
                 label(&p, page, progress, 0, 0) ? -1 : 0;
    }
    if (kl_core_font_current_size(p.font) != footer_font && kl_core_font_size(p.font, footer_font)) return -1;
    return result;
}

int kl_reader_draw_chrome(kl_core_reader *reader, uint8_t *pixels, int stride, kl_reader_chrome chrome) {
    painter p = {pixels, reader->width, reader->height, stride, reader->chrome};
    return chrome.menu ? draw_menu(&p, reader, chrome) : draw_chrome(reader, p, chrome);
}

#ifdef KL_DEVICE
int kl_reader_refresh_chrome(kl_core_reader *reader, uint8_t *pixels, const uint8_t *shown, int stride,
                             kl_reader_chrome chrome) {
    int w = reader->width, h = reader->height;
    int header = kl_core_ui_unit(w, KL_READER_HEADER_INSET) + kl_core_ui_unit(w, KL_READER_HEADER_HEIGHT);
    int footer = kl_core_ui_unit(w, KL_READER_FOOTER_INSET) + kl_core_ui_unit(w, KL_READER_FOOTER_HEIGHT);
    /* Compact landscape layouts can put the chrome within the body bounds. */
    if (header > reader->top || footer > reader->bottom) return 1;
    memcpy(pixels, shown, (size_t)stride * h);
    painter p = {pixels, w, h, stride, reader->chrome};
    fill(&p, (kl_core_ui_box){0, 0, w, reader->top}, 255);
    fill(&p, (kl_core_ui_box){0, h - reader->bottom, w, reader->bottom}, 255);
    return draw_chrome(reader, p, chrome);
}
#endif
