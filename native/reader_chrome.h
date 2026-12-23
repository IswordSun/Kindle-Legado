#ifndef KINDLE_LEGADO_READER_CHROME_H
#define KINDLE_LEGADO_READER_CHROME_H

#include "reader/reader.h"
#include "ui/painter.h"
#ifdef KL_DEVICE
#include "device/status.h"
#endif
#include <time.h>

enum { KL_READER_MIN_SIZE = 30, KL_READER_MAX_SIZE = KL_CORE_READER_SIZE_MAX, KL_READER_DOWNLOAD_SIZE = 46 };

typedef enum {
    KL_MENU_NONE, KL_MENU_CLOSE, KL_MENU_TYPE, KL_MENU_DEVICE, KL_MENU_DIRECTORY, KL_MENU_LEAVE,
    KL_MENU_BOOKMARK, KL_MENU_MARKS, KL_MENU_SCRIPT, KL_MENU_REVIEW_MARKS, KL_MENU_FIT, KL_MENU_CROP,
    KL_MENU_DOWNLOAD, KL_MENU_FIND
} kl_menu_action;

typedef enum { KL_OFFLINE_NONE, KL_OFFLINE_AVAILABLE, KL_OFFLINE_DOWNLOADING, KL_OFFLINE_SAVED } kl_offline_state;

typedef enum { KL_NOTE_NONE, KL_NOTE_CLOSE, KL_NOTE_PREVIOUS, KL_NOTE_NEXT, KL_NOTE_SAVE } kl_note_action;
typedef enum { KL_NOTE_FOOTNOTE, KL_NOTE_DICTIONARY, KL_NOTE_ADD_WORD, KL_NOTE_SAVED_WORD, KL_NOTE_RETRY_WORD } kl_note_kind;
typedef enum {
    KL_MATCH_NONE, KL_MATCH_PREVIOUS, KL_MATCH_LIST, KL_MATCH_RETURN, KL_MATCH_NEXT
} kl_match_action;

typedef struct {
    size_t first, last, total;
    const char *notice;
    int estimated;
} kl_page_progress;

typedef struct {
    const char *chapter;
    size_t chapter_number, chapter_count;
    time_t clock;
    int directory;
    int supplemental;
    int link_back;
    size_t match_index, match_count;
    int match_pending;
    int from_shelf;
    int menu;
    int position_unsaved;
    int chapter_reviews, hide_review_marks;
    int bookmarked;
    int simplified;
    kl_offline_state offline;
    kl_page_progress whole_book;
#ifdef KL_DEVICE
    const kl_core_device_status *status;
#endif
} kl_reader_chrome;

int kl_reader_draw_chrome(kl_core_reader *reader, uint8_t *pixels, int stride, kl_reader_chrome chrome);
int kl_reader_overlay_top(const kl_core_reader *reader, int top);
int kl_reader_menu_top(const kl_core_reader *reader);
int kl_reader_menu_header_bottom(const kl_core_reader *reader);
void kl_reader_toggle_progress(void);
int kl_reader_whole_progress(void);
void kl_reader_progress_text(char text[128], size_t chapter, size_t chapters,
                             kl_page_progress pages, kl_page_progress whole_book, int supplemental);
int kl_reader_link_back_hit(int width, int height, int x, int y);
kl_match_action kl_reader_match_hit(int width, int height, int x, int y);
int kl_reader_draw_link_back(painter *p);
int kl_reader_text_width(kl_core_font *font, const char *text);
kl_menu_action kl_reader_menu_hit(const kl_core_reader *reader, int x, int y, int directory, kl_offline_state offline);
void kl_reader_download_icon(painter *p, kl_core_ui_box box, int size, kl_offline_state offline);
int kl_reader_tap_direction(unsigned width, unsigned down, unsigned up, int left_next, int rtl);
int kl_reader_menu_trigger(const kl_core_reader *reader, int x, int y);
int kl_reader_chapter_review_hit(const kl_core_reader *reader, int x, int y);
int kl_reader_note_top(const kl_core_reader *reader, kl_note_kind kind);
kl_note_action kl_reader_note_hit(const kl_core_reader *reader, kl_note_kind kind, int x, int y);
int kl_reader_draw_text_page(painter *p, kl_core_ui_box box, const char *text, size_t *page, size_t *pages);
int kl_reader_note_draw(kl_core_reader *reader, uint8_t *pixels, int stride, const char *title,
                        const char *text, kl_note_kind kind, size_t *page, size_t *pages);
#ifdef KL_DEVICE
int kl_reader_refresh_chrome(kl_core_reader *reader, uint8_t *pixels, const uint8_t *shown, int stride,
                             kl_reader_chrome chrome);
int kl_reader_status_draw(const kl_core_device_status *status, kl_core_font *font, uint8_t *canvas,
                          int width, int height, int stride, int center, int right);
#endif

#endif
