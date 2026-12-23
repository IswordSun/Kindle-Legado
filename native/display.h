#ifndef KINDLE_LEGADO_DISPLAY_H
#define KINDLE_LEGADO_DISPLAY_H

#include "eink/eink.h"
#include "input/input.h"
#include "ui/painter.h"
#include <stdlib.h>

int kl_eink_restore_reader_menu(kl_core_eink *display, uint32_t header, uint32_t footer);

/* Combine only pending composition frames, never discard input events.
   A single tap never waits for the next key. Bound the drain even if the
   touchscreen sends continuous motion or incomplete frames. */
static inline int kl_more_typing(const kl_core_input *input, unsigned *events) {
    if (*events && *events < 8 && kl_core_input_ready(input)) {
        ++*events;
        return 1;
    }
    *events = 0;
    return 0;
}

/* Both portrait orientations use the same layout, with a different panel mapping. */
static inline int kl_rotate_portrait(kl_core_eink *display, kl_core_input *input, unsigned rotation) {
    if ((rotation != 0 && rotation != 2) || (display->rotation != 0 && display->rotation != 2)) return 0;
    if ((rotation != display->rotation) == display->orientation_flip) return 0;
    if (kl_core_eink_buffered(display) || kl_core_eink_orientation(display, rotation) < 0) return -1;
    kl_core_input_orientation(input, getenv("KL_CORE_DEVICE_MODEL"), rotation);
    kl_core_input_discard(input);
    return 1;
}

/* While composing, show the last typed characters instead of truncating them. */
static inline int kl_input_label(painter *p, kl_core_ui_box box, const char *text) {
    size_t n = strlen(text), start = n;
    int width = 0;
    while (start) {
        size_t at = start;
        do { at--; } while (at && ((unsigned char)text[at] & 0xc0) == 0x80);
        size_t cursor = at;
        uint32_t cp;
        if (kl_core_utf8_next(text, n, &cursor, &cp)) return -1;
        int advance = kl_core_font_advance(p->font, cp);
        if (advance < 0) return -1;
        width += advance;
        if (width > box.w) break;
        start = at;
    }
    return label(p, box, text + start, 0, 16);
}

static inline int kl_ellipsized_label(painter *p, kl_core_ui_box box, const char *text, int center, uint8_t ink) {
    if (!text) return 0;
    char shortened[260];
    size_t length = strlen(text), at = 0, end = 0;
    int used = 0, ellipsis = kl_core_font_advance(p->font, 0x2026);
    while (at < length) {
        uint32_t cp;
        if (kl_core_utf8_next(text, length, &at, &cp)) return -1;
        int width = kl_core_font_advance(p->font, cp);
        if (width < 0) return -1;
        used += width;
        if (used > box.w) break;
        if (used + ellipsis <= box.w && at + sizeof("…") <= sizeof(shortened)) end = at;
    }
    if (used <= box.w) return label(p, box, text, center, ink);
    memcpy(shortened, text, end);
    memcpy(shortened + end, "…", sizeof("…"));
    return label(p, box, shortened, center, ink);
}

#endif
