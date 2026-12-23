#ifndef KINDLE_LEGADO_FIXED_PAGES_H
#define KINDLE_LEGADO_FIXED_PAGES_H

#include "book.h"
#ifdef KL_DEVICE
#include "library.h"
#include "reader_chrome.h"

typedef struct {
    int scale, crop, x, y;
    unsigned orientation;
} kl_fixed_view;
#endif

typedef struct {
    kl_book *book;
    const char *program, *state, *position;
    const char *finished_chapter;
    size_t page;
    unsigned default_rotation;
    int page_animation;
    size_t next;
    int direction;
    const kl_toc_entry *entry;
#ifdef KL_DEVICE
    int link_back;
    kl_offline_state offline;
    kl_offline_state (*download)(void *context);
    void (*sync_sleep)(void *context, const kl_power *power);
    char *link_fragment;
    kl_fixed_view link_view;
    void *progress_context;
    int (*poll_progress)(void *context, int width, int height);
    kl_page_progress (*whole_progress)(void *context, size_t first, size_t last);
#endif
} kl_fixed_book;

int kl_fixed_preview(kl_fixed_book book, const char *output, int width, int height);

#ifdef KL_DEVICE
enum { KL_FIXED_OPEN_FLOW = 1, KL_FIXED_RETURN_LINK, KL_FIXED_FOLLOW_LINK };

int kl_fixed_reader(kl_fixed_book *book, kl_core_font *font, kl_core_eink *display, kl_core_input *input,
                    kl_power *power, kl_auto_sync *sync, volatile sig_atomic_t *stop,
                    int cover, int from_shelf, const char *wallpaper,
                    unsigned clean_interval, void (*tick)(void *, int active, int checkpoint), void *context);
#endif

#endif
