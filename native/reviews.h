#ifndef KINDLE_LEGADO_REVIEWS_H
#define KINDLE_LEGADO_REVIEWS_H

#include "book.h"
#include "eink/eink.h"
#include "protocol/json_util.h"
#include "ui/chrome.h"

enum { KL_REVIEW_MARK_LIMIT = 512, KL_REVIEW_LIST_LIMIT = 100, KL_COMMENT_ROWS_MAX = KL_REVIEW_LIST_LIMIT };
typedef struct { unsigned id, end, count; } kl_review_mark;
typedef struct {
    char url[KL_URL_CAP];
    uint64_t document;
    kl_worker worker;
    kl_review_mark marks[KL_REVIEW_MARK_LIMIT];
    size_t count;
    int attempted;
} kl_review_marks;

typedef struct {
    kl_core_json_span author, time, thread_parent, reply_to;
    char *body;
    size_t lines;
    unsigned id, replies;
    int truncated;
} kl_comment_item;
typedef struct kl_comment_emoji kl_comment_emoji;
typedef struct {
    unsigned page, requested_page;
    int more, failed, land_at_end, paused;
    size_t count, start, total, batch_size, screen, screens;
    int measured_width, measured_px;
    size_t detail, anchor, previous_anchor, next_anchor;
    kl_worker worker;
    char *reply;
    size_t snapshot_length;
    kl_comment_item items[KL_REVIEW_LIST_LIMIT];
    kl_comment_emoji *emoji;
    size_t emoji_count;
} kl_comment_list;
typedef struct {
    char url[KL_URL_CAP];
    const kl_book *book;
    char excerpt[512];
    const char *title;
    const char *state;
    unsigned paragraph, thread_comment;
    int active, top;
    size_t rows, parent;
    kl_core_ui_box read_more[KL_COMMENT_ROWS_MAX], reply_link[KL_COMMENT_ROWS_MAX], detail_link;
    kl_comment_list list, thread;
} kl_comments;

int kl_review_supported(const char *url);
int kl_review_update(kl_review_marks *marks, const kl_core_reader *reader, const char *url,
                     const char *program, const char *state, const kl_book *book, size_t index, int start);
int kl_review_draw_marks(const kl_review_marks *marks, kl_core_reader *reader, kl_core_eink *display);
const kl_review_mark *kl_review_mark_hit(const kl_review_marks *marks, const kl_core_reader *reader, int x, int y);
void kl_comments_open(kl_comments *comments, const char *program, const char *state,
                      const char *url, const char *title, const kl_review_mark *mark, const char *text, const kl_book *book);
void kl_comments_close(kl_comments *comments);
void kl_comments_suspend(kl_comments *comments);
void kl_comments_resume(kl_comments *comments, const char *program);
void kl_comments_back(kl_comments *comments);
int kl_comments_poll(kl_comments *comments);
void kl_comments_turn(kl_comments *comments, const char *program, const char *state, int direction);
void kl_comments_tap(kl_comments *comments, const char *program, const char *state,
                     const kl_core_eink *display, int x, int y);
int kl_comments_overlay_top(const kl_core_reader *reader);
int kl_comments_draw(kl_comments *comments, kl_core_font *font, kl_core_eink *display, int top, int clear_top);

#endif
