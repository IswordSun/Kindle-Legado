#ifndef KINDLE_LEGADO_LIBRARY_H
#define KINDLE_LEGADO_LIBRARY_H

#include "book.h"
#include "cover.h"
#include "downloads.h"
#include "eink/eink.h"
#include "input/input.h"
#include "power.h"
#include <arpa/inet.h>
#include <signal.h>
#include <time.h>

// Called only after the first successful screen refresh of a trial version.
void kl_confirm_app_update(void);

typedef struct {
    char id[33];
    char binding[33];
    char title[256], author[256];
    char source[256];
    char book_url[KL_URL_CAP];
    char toc[KL_URL_CAP];
    char cover_file[KL_COVER_FILE_CAP];
    int cloud, cached;
} kl_selection;

typedef struct {
    const char *program, *state, *inbox, *progress;
    kl_worker worker;
    kl_worker originals_worker;
    time_t next, config_check, wifi_check, deadline;
    time_t last_synced;
    unsigned retry_seconds;
    char wifi_address[INET_ADDRSTRLEN];
    int enabled, refresh, returned_to_shelf, publish_originals;
} kl_auto_sync;

void kl_auto_sync_poll(kl_auto_sync *sync, int idle);
void kl_auto_sync_suspend(kl_auto_sync *sync);
int kl_auto_sync_open(kl_auto_sync *sync, const kl_selection *book, kl_worker *worker);
/* 1 confirmed, 0 skipped, -1 attempted but incomplete. */
int kl_auto_sync_checkpoint(kl_auto_sync *sync, int power_fd);

typedef struct kl_shelf_cache kl_shelf_cache;
kl_shelf_cache *kl_shelf_cache_create(void);
void kl_shelf_cache_close(kl_shelf_cache *cache);
void kl_shelf_cache_mark_opened(kl_shelf_cache *cache, const kl_selection *book, size_t new_count);

/* Returns 1 with a book, 0 on exit, or -1 on a device error. */
int kl_library_run(kl_core_eink *display, kl_core_input *input, const char *font, const char *menu_font,
                   const char *program, const char *state, const char *inbox, const char *progress,
                   volatile sig_atomic_t *stop, int cover, int opening, kl_auto_sync *sync, kl_power *power,
                   kl_shelf_cache *cache, kl_downloads *downloads, kl_selection *selection);

#endif
