#ifndef KINDLE_LEGADO_APP_SETTINGS_H
#define KINDLE_LEGADO_APP_SETTINGS_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

enum { KL_READ_DAYS = 7, KL_READ_RANKS = 10, KL_READ_YEARS = 5,
       KL_READ_YEAR_DAYS = 366, KL_READ_HALF_DAYS = 185, KL_READ_HISTORY_DAYS = 930 };
typedef struct { int date; uint64_t seconds; } kl_read_day;
typedef struct {
    uint64_t today, week, month, total;
    int today_index, first_record;
    int calendar_count, calendar_today;
    int half_year_count, half_year_weekday;
    kl_read_day days[KL_READ_DAYS];
    kl_read_day calendar[KL_READ_YEAR_DAYS];
    kl_read_day half_year[KL_READ_HALF_DAYS];
    kl_read_day years[KL_READ_YEARS];
} kl_read_time;
typedef struct {
    uint64_t total;
    size_t count, year_count;
    kl_read_day days[KL_READ_HISTORY_DAYS], years[KL_READ_YEARS];
} kl_read_time_pending;
typedef struct { char id[33], title[256]; uint64_t seconds; } kl_read_rank;
typedef enum {
    KL_DAV_URL, KL_DAV_USER, KL_DAV_PASSWORD, KL_DAV_AUTO, KL_DAV_ALLOW_HTTP,
    KL_DAV_SYNC_LIBRARY, KL_DAV_SYNC_SHELF_DATA, KL_DAV_SYNC_ANNOTATIONS,
    KL_DAV_FIELD_COUNT
} kl_dav_field;
enum { KL_DAV_INVALID_VALUE = 1, KL_DAV_VALUE_MAX_BYTES = 1024 };

int kl_read_time_get(const char *state, kl_read_time *reading);
void kl_read_time_record(kl_read_time_pending *pending, time_t end, unsigned seconds);
int kl_read_time_save(const char *state, kl_read_time_pending *pending, const char *book_id, const char *title);
int kl_read_ranking(const char *state, int recent, kl_read_rank ranks[KL_READ_RANKS], size_t *count);
int kl_dav_get(const char *inbox, kl_dav_field field, char *value, unsigned capacity);
int kl_dav_set(const char *inbox, kl_dav_field field, const char *value);
int kl_dav_is_toggle(kl_dav_field field);

#endif
