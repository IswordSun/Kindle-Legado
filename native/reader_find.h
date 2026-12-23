#ifndef KL_READER_FIND_H
#define KL_READER_FIND_H

#include "book.h"
#include "ui/text_input.h"
#include "ui/painter.h"

enum { KL_FIND_ROWS = 64, KL_FIND_MAX_HITS = 8192 };
enum { KL_FIND_TOC, KL_FIND_CHAPTER, KL_FIND_BOOK };
typedef struct {
    size_t chapter, start, end;
    uint64_t hash;
    char snippet[160];
} kl_find_hit;

typedef struct {
    kl_worker worker;
    kl_find_hit *hits;
    size_t capacity, scanned, skipped, total, batch_start, batch_end;
    size_t current; // One-based index while reading a match.
    uint64_t redraw_at, toc_hash;
    int running, confirmed, origin_saved;
} kl_find_scan;
typedef struct {
    kl_core_text_input input;
    int active, text, keyboard, submitted;
    const char *notice;
    size_t page, count, rows, bytes, ordinal;
    kl_find_scan scan;
    kl_find_hit selected;
    // Directory and current chapter only retain the visible page.
    size_t result[KL_FIND_ROWS], end[KL_FIND_ROWS], match_end;
} kl_find;

typedef enum { KL_FIND_IDLE, KL_FIND_REDRAW, KL_FIND_STRIP, KL_FIND_CANCEL, KL_FIND_OPEN } kl_find_action;

void kl_find_clear_scan(kl_find *find);
int kl_find_poll(kl_find *find, const kl_book *book, const char *program, const char *state, uint64_t now);
void kl_find_open(kl_find *find, int text);
void kl_find_from_selection(kl_find *find, const kl_book *book, const kl_core_reader *reader,
                            const kl_core_text_input *query);
int kl_find_select(kl_find *find, size_t index);
int kl_find_resume(kl_find *find, const kl_book *book, const kl_core_reader *reader);
int kl_find_draw(kl_find *find, painter *p, const kl_book *book, const kl_core_reader *reader);
kl_find_action kl_find_event(kl_find *find, const kl_book *book, const kl_core_reader *reader,
                             int w, int h, int x, int y, int direction, int back, size_t *target);

#endif
