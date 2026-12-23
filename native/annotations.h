#ifndef KINDLE_LEGADO_ANNOTATIONS_H
#define KINDLE_LEGADO_ANNOTATIONS_H

#include "book.h"
#include "eink/eink.h"
#include "reader/selection.h"
#include "ui/text_input.h"

enum { KL_MARK_LIMIT = 2048, KL_ANNOTATION_QUOTE = 2049, KL_ANNOTATION_CONTEXT = 49 };
typedef struct {
    char *chapter;
    size_t start, end;
    uint64_t document;
    char quote[KL_ANNOTATION_QUOTE];
    char before[KL_ANNOTATION_CONTEXT], after[KL_ANNOTATION_CONTEXT];
    int contextual, unique_quote;
    char note[KL_CORE_TEXT_INPUT_MAX_BYTES + 1];
    char android_key[24], android_note[KL_CORE_TEXT_INPUT_MAX_BYTES + 1];
    char sync_nonce[33];
    /* Derived for the open chapter only. Never rewrite the synced quote. */
    uint64_t resolved_document;
    size_t resolved_start, resolved_end;
} kl_annotation;

typedef enum {
    KL_MARKS_SELECT, KL_MARKS_LIST, KL_MARKS_SEARCH, KL_MARKS_EDIT, KL_MARKS_ITEM, KL_MARKS_DELETE,
    KL_MARKS_RECOVER
} kl_marks_view;
typedef enum { KL_MARK_ALL, KL_MARK_BOOKMARK, KL_MARK_LINE, KL_MARK_NOTE, KL_MARK_KINDS } kl_mark_kind;
typedef enum {
    KL_MARKS_IDLE, KL_MARKS_DRAW, KL_MARKS_STRIP, KL_MARKS_CLOSE, KL_MARKS_OPEN, KL_MARKS_LOOKUP, KL_MARKS_FIND,
    KL_MARKS_EXPORT_MD, KL_MARKS_EXPORT_TXT
} kl_marks_action;

typedef struct {
    char path[1024];
    kl_annotation *entries;
    size_t count, capacity, list_page, item;
    unsigned saved_revision;
    int writable, keyboard;
    kl_marks_view view;
    kl_mark_kind filter;
    char query[KL_CORE_TEXT_INPUT_MAX_BYTES + 1];
    size_t totals[KL_MARK_KINDS], detail_page, detail_pages;
    uint16_t results[KL_MARK_LIMIT];
    int from_list, results_dirty, choosing_format;
    const char *export_notice;
    kl_core_selection selection;
    int selection_notice;
    kl_core_text_input input;
    const char *notice;
    char *android_imports, *webdav_observed;
    char *damaged_original;
    size_t invalid_entries;
    int incomplete;
} kl_annotations;

void kl_annotations_load(kl_annotations *marks, const char *position);
void kl_annotations_free(kl_annotations *marks);
void kl_annotations_capture_anchors(kl_annotations *marks, const kl_core_reader *reader, const char *chapter);
int kl_annotation_resolve(const kl_annotation *mark, const kl_core_reader *reader, size_t *offset);
int kl_annotations_bookmarked(const kl_annotations *marks, kl_core_reader *reader, const char *chapter);
int kl_annotations_toggle_bookmark(kl_annotations *marks, kl_core_reader *reader, const char *chapter);
int kl_annotations_draw_ink(const kl_annotations *marks, kl_core_reader *reader, const char *chapter,
                            uint8_t *canvas, int stride);
int kl_annotations_select(kl_annotations *marks, kl_core_reader *reader, int x, int y);
int kl_annotations_pick(kl_annotations *marks, kl_core_reader *reader, const char *chapter, int x, int y);
int kl_annotations_handle(const kl_annotations *marks, kl_core_reader *reader, int x, int y, int *dx, int *dy);
int kl_annotations_drag(kl_annotations *marks, kl_core_reader *reader, int handle, const kl_core_selection *word, int x, int y);
int kl_annotations_turn(kl_annotations *marks, kl_core_reader *reader, int direction, int handle);
void kl_annotations_list(kl_annotations *marks);
int kl_annotations_export(kl_annotations *marks, const kl_book *book, const char *inbox, int markdown);
kl_marks_action kl_annotations_back(kl_annotations *marks);
int kl_annotations_panel_top(const kl_annotations *marks, const kl_core_reader *reader);
int kl_annotations_draw(kl_annotations *marks, kl_core_reader *reader, kl_core_eink *display, const kl_book *book);
kl_marks_action kl_annotations_tap(kl_annotations *marks, kl_core_reader *reader, const char *chapter,
                                    int x, int y, int direction);

#endif
