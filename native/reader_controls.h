#ifndef KINDLE_LEGADO_READER_CONTROLS_H
#define KINDLE_LEGADO_READER_CONTROLS_H

#include "reader_chrome.h"
#include "ui/painter.h"

int kl_draw_reader_action(painter *p, kl_core_ui_box area, kl_menu_action action, const char *name, int enabled);

static inline int kl_draw_reader_header(painter *p, kl_core_ui_box bar, kl_core_ui_box leave, int from_shelf) {
    fill(p, bar, 255);
    fill(p, (kl_core_ui_box){bar.x, bar.y + bar.h - 1, bar.w, 1}, 212);
    int inset = bar.h / 7;
    leave.y += inset;
    leave.h -= 2 * inset;
    rounded(p, leave, leave.h / 2, 241);
    return label(p, leave, from_shelf ? "书架" : "退出", 1, 22);
}

static inline void kl_draw_reader_dock(painter *p, kl_core_ui_box dock, int columns) {
    rounded(p, dock, kl_core_ui_unit(p->w, 26), 242);
    int gap = kl_core_ui_unit(p->w, 14), cell = dock.w / columns;
    for (int i = 1; i < columns; ++i)
        fill(p, (kl_core_ui_box){dock.x + i * cell, dock.y + 2 * gap, 1, dock.h - 4 * gap}, 207);
}

static inline void kl_stepper_boxes(kl_core_ui_box row, int w, kl_core_ui_box *less,
                                    kl_core_ui_box *value, kl_core_ui_box *more) {
    int button = kl_core_ui_unit(w, 96);
    int right = row.x + row.w, gap = kl_core_ui_unit(w, 12);
    *more = (kl_core_ui_box){right - button, row.y + gap, button, row.h - 2 * gap};
    *value = (kl_core_ui_box){right - 2 * button, row.y + gap, button, row.h - 2 * gap};
    *less = (kl_core_ui_box){right - 3 * button, row.y + gap, button, row.h - 2 * gap};
}

static inline kl_core_ui_box kl_switch_box(kl_core_ui_box row, int w) {
    int height = row.h - 2 * kl_core_ui_unit(w, 15), max = kl_core_ui_unit(w, 52);
    if (height > max) height = max;
    return (kl_core_ui_box){row.x + row.w - 2 * height, row.y + (row.h - height) / 2, 2 * height, height};
}

static inline kl_core_ui_box kl_slider_box(kl_core_ui_box row, int w) {
    int left = row.x + kl_core_ui_unit(w, 200);
    int right = row.x + row.w - kl_core_ui_unit(w, 324);
    return (kl_core_ui_box){left, row.y, right - left, row.h};
}

static inline void kl_draw_switch(painter *p, kl_core_ui_box track, int value) {
    int inset = kl_core_ui_unit(p->w, 7), thumb = track.h - 2 * inset;
    if (value >= 0) {
        rounded(p, track, track.h / 2, value ? 22 : 223);
        int x = track.x + (value ? track.w - thumb - inset : inset);
        kl_core_ui_box knob = {x, track.y + inset, thumb, thumb};
        if (value) rounded(p, knob, thumb / 2, 255);
        else outline(p, knob, thumb / 2, 188);
    } else {
        outline(p, track, track.h / 2, 218);
        int dot = kl_core_ui_unit(p->w, 9), center = track.x + track.w / 2;
        rounded(p, (kl_core_ui_box){center - dot / 2, track.y + (track.h - dot) / 2, dot, dot}, dot / 2, 169);
    }
}

static inline void kl_draw_reader_slider(painter *p, int x, int y, int width, int filled) {
    int height = kl_core_ui_unit(p->w, 8), thumb = kl_core_ui_unit(p->w, 29);
    rounded(p, (kl_core_ui_box){x, y - height / 2, width, height}, height / 2, 211);
    rounded(p, (kl_core_ui_box){x, y - height / 2, filled, height}, height / 2, 22);
    outline(p, (kl_core_ui_box){x + filled - thumb / 2, y - thumb / 2, thumb, thumb}, thumb / 2, 22);
}

static inline int kl_draw_loading(painter *p) {
    if (!p->c) return -1;
    kl_core_ui_box screen = {0, 0, p->w, p->h};
    unsigned current = kl_core_font_current_size(p->font);
    int scale = p->w < p->h ? p->w : p->h;
    fill(p, screen, 255);
    int failed = kl_core_font_size(p->font, kl_core_ui_text_size(scale, 36)) || label(p, screen, "加载中", 1, 42);
    return kl_core_font_size(p->font, current) || failed ? -1 : 0;
}

static inline int kl_draw_stepper(painter *p, kl_core_ui_box less, kl_core_ui_box value, kl_core_ui_box more,
                                  const char *number, int can_decrease, int can_increase) {
    kl_core_ui_box group = {less.x, less.y, more.x + more.w - less.x, less.h};
    rounded(p, group, group.h / 2, 234);
    int inset = kl_core_ui_unit(p->w, 5);
    kl_core_ui_box field = {value.x, group.y + inset, value.w, group.h - 2 * inset};
    rounded(p, field, kl_core_ui_unit(p->w, 12), 255);
    return (can_decrease && label(p, less, "−", 1, 0)) ||
           label(p, value, number, 1, 22) ||
           (can_increase && label(p, more, "+", 1, 0));
}

static inline int kl_toc_disclosure_width(int scale) { return kl_core_ui_unit(scale, 64); }

static inline void kl_draw_toc_disclosure(painter *p, kl_core_ui_box cell, int scale, int collapsed) {
    int x = cell.x + cell.w / 2, y = cell.y + cell.h / 2;
    int radius = kl_core_ui_unit(scale, 9), half = kl_core_ui_unit(scale, 5), line = kl_core_ui_unit(scale, 3);
    if (collapsed) {
        stroke(p, x - half, y - radius, x + half, y, 45, line);
        stroke(p, x + half, y, x - half, y + radius, 45, line);
    } else {
        stroke(p, x - radius, y - half, x, y + half, 45, line);
        stroke(p, x, y + half, x + radius, y - half, 45, line);
    }
}

#endif
