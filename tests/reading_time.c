#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "app_settings.h"
#include "book.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static time_t clock_time;

time_t time(time_t *out) {
    if (out) *out = clock_time;
    return clock_time;
}

int main(void) {
    char directory[] = "/tmp/kindle-legado-reading-time.XXXXXX";
    assert(mkdtemp(directory));
    char record[128], history[128], missing[128];
    snprintf(record, sizeof(record), "%s/reading-time", directory);
    snprintf(history, sizeof(history), "%s/reading-time-v2", directory);
    snprintf(missing, sizeof(missing), "%s/missing", directory);
    assert(!setenv("TZ", "UTC0", 1));
    tzset();

    const time_t midnight = 1704153600; /* 2024-01-02 00:00:00 UTC */
    kl_read_time_pending pending = {0};
    kl_read_time saved;
    clock_time = midnight + 2;
    assert(!kl_read_time_get(directory, &saved) && saved.total == 0 && saved.first_record == 0);
    assert(!kl_storage_replace_text(record, "20240101 55 100\n"));
    assert(!kl_read_time_get(directory, &saved) && saved.today == 0 && saved.week == 55 && saved.total == 100);
    kl_read_time_record(&pending, clock_time, 3);
    assert(!kl_read_time_save(directory, &pending, NULL, NULL));
    assert(!kl_read_time_get(directory, &saved) && saved.today == 2 && saved.week == 58 && saved.total == 103);
    assert(saved.today_index == KL_READ_DAYS - 6 && saved.first_record == 20240101);
    assert(saved.calendar_count == 366 && saved.calendar_today == 1);
    assert(saved.calendar[0].date == 20240101 && saved.calendar[0].seconds == 56 && saved.calendar[365].date == 20241231);
    assert(saved.half_year[0].date == 20230702 && saved.half_year_weekday == 6);
    assert(saved.half_year[saved.half_year_count - 1].date == 20240102);
    assert(saved.days[0].date == 20240101);
    assert(saved.days[saved.today_index].date == 20240102 && saved.days[KL_READ_DAYS - 1].date == 20240107);
    assert(saved.days[saved.today_index - 1].date == 20240101 && saved.days[saved.today_index - 1].seconds == 56);

    kl_read_time_record(&pending, midnight, 3);
    assert(pending.count == 1 && pending.days[0].date == 20240101 && pending.days[0].seconds == 3);
    assert(kl_read_time_save(missing, &pending, NULL, NULL) && pending.total == 3);
    kl_read_time_record(&pending, midnight + 1, 1);
    assert(!kl_read_time_save(directory, &pending, NULL, NULL));
    assert(!kl_read_time_get(directory, &saved) && saved.today == 3 && saved.week == 62 && saved.total == 107);
    assert(saved.month == 62 && saved.years[KL_READ_YEARS - 1].seconds == 62);
    clock_time = midnight + 86400;
    assert(!kl_read_time_get(directory, &saved) && saved.today == 0 && saved.total == 107);

    assert(!setenv("TZ", "UTC-8", 1));
    tzset();
    kl_read_time_record(&pending, midnight - 8 * 3600 + 1, 3);
    assert(pending.count == 2 && pending.days[1].date == 20240102 && pending.days[1].seconds == 1 && pending.total == 3);
    assert(!setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1));
    tzset();
    clock_time = 1710133200; /* 2024-03-11 01:00 EDT, the day after the spring clock change. */
    assert(!kl_read_time_get(directory, &saved) && saved.today_index == KL_READ_DAYS - 7);
    assert(saved.half_year[saved.half_year_count - 3].date == 20240309);
    assert(saved.half_year[saved.half_year_count - 2].date == 20240310);

    assert(!setenv("TZ", "UTC0", 1));
    tzset();
    pending = (kl_read_time_pending){0};
    const int sample_days = 217;
    for (int i = sample_days; i >= 1; --i) {
        clock_time = midnight + (i + 10) * (time_t)86400 + 3;
        kl_read_time_record(&pending, clock_time, 3);
    }
    assert(pending.count == sample_days);
    assert(!kl_read_time_save(directory, &pending, NULL, NULL));
    clock_time = midnight + (sample_days + 10) * (time_t)86400 + 3;
    assert(!kl_read_time_get(directory, &saved) && saved.today == 3 && saved.total == 107 + sample_days * 3);
    assert(saved.days[0].seconds == 3 && saved.days[saved.today_index].seconds == 3);
    assert(saved.calendar[0].seconds == 59 && saved.calendar[12].seconds == 3);
    kl_read_rank ranks[KL_READ_RANKS];
    size_t count;
    assert(!kl_read_ranking(directory, 0, ranks, &count) && count == 0);
    for (int i = 0; i < 12; ++i) {
        char id[33];
        snprintf(id, sizeof(id), "%032x", i);
        kl_read_time_record(&pending, clock_time + 20, (unsigned)i + 1);
        assert(!kl_read_time_save(directory, &pending, id, "同名书"));
    }
    assert(!kl_read_ranking(directory, 0, ranks, &count) && count == KL_READ_RANKS);
    assert(ranks[0].seconds == 12 && ranks[9].seconds == 3);
    kl_read_time_record(&pending, clock_time + 30, 25);
    assert(!kl_read_time_save(directory, &pending, "00000000000000000000000000000000", "更名《示例》"));
    assert(!kl_read_ranking(directory, 0, ranks, &count) && count == KL_READ_RANKS);
    assert(ranks[0].seconds == 26 && !strcmp(ranks[0].title, "更名《示例》") && ranks[1].seconds == 12);
    kl_read_time_record(&pending, clock_time - 30 * (time_t)86400 + 120, 75);
    assert(!kl_read_time_save(directory, &pending, "00000000000000000000000000000000", "更名《示例》"));
    kl_read_time_record(&pending, clock_time - 29 * (time_t)86400 + 120, 40);
    assert(!kl_read_time_save(directory, &pending, "00000000000000000000000000000001", "同名书"));
    assert(!kl_read_ranking(directory, 1, ranks, &count) && count == KL_READ_RANKS);
    assert(ranks[0].seconds == 42 && ranks[1].seconds == 26);
    assert(!kl_read_ranking(directory, 0, ranks, &count) && ranks[0].seconds == 101);
    kl_read_time_record(&pending, midnight - 2 * (time_t)86400 + 30, 17);
    assert(!kl_read_time_save(directory, &pending, NULL, NULL));
    assert(!kl_read_time_get(directory, &saved));
    assert(saved.years[KL_READ_YEARS - 2].date == 2023 && saved.years[KL_READ_YEARS - 2].seconds == 17);
    assert(saved.years[KL_READ_YEARS - 1].seconds == saved.total - 45 - 17);
    clock_time = midnight + 363 * (time_t)86400 + 120; /* December 30, 2024. */
    assert(!kl_read_time_get(directory, &saved) && saved.calendar_today == 364);
    assert(saved.calendar[0].date == 20240101 && saved.calendar[365].date == 20241231);
    clock_time = midnight + 242 * (time_t)86400 + 120; /* August 31, 2024. */
    assert(!kl_read_time_get(directory, &saved) && saved.half_year[0].date == 20240229);
    assert(saved.half_year[saved.half_year_count - 1].date == 20240831);
    clock_time = midnight + 363 * (time_t)86400 + 120;
    clock_time += 3 * (time_t)86400;
    assert(!kl_read_time_get(directory, &saved) && saved.calendar_count == 365 && saved.calendar_today == 1);
    assert(saved.calendar[0].date == 20250101 && saved.calendar[364].date == 20251231);
    assert(!unlink(history) && !unlink(record));
    clock_time = midnight + 500 * (time_t)86400 + 2;
    for (int i = KL_READ_HISTORY_DAYS - 1; i >= 0; --i)
        kl_read_time_record(&pending, clock_time - i * (time_t)86400, 1);
    assert(!kl_read_time_save(directory, &pending, NULL, NULL));
    assert(!kl_read_time_get(directory, &saved) && saved.today == 1 && saved.total == KL_READ_HISTORY_DAYS);
    assert(saved.week == 5 && saved.month == 16 && saved.years[KL_READ_YEARS - 2].seconds == 366);
    assert(saved.days[0].date == 20250512 && saved.days[0].seconds == 1);
    assert(saved.days[saved.today_index].date == 20250516);
    assert(saved.days[KL_READ_DAYS - 1].date == 20250518 && saved.days[KL_READ_DAYS - 1].seconds == 0);
    char peers[128];
    snprintf(peers, sizeof(peers), "%s/reading-time-peers-v1", directory);
    assert(!kl_storage_replace_text(peers, "1 120\n20250516 120\nyears\n2025 120\nbooks\n"));
    assert(!kl_read_time_get(directory, &saved));
    assert(saved.today == 121 && saved.week == 125 && saved.month == 136);
    assert(saved.total == KL_READ_HISTORY_DAYS + 120 && saved.years[KL_READ_YEARS - 1].seconds == 256);
    assert(saved.half_year[saved.half_year_count - 1].seconds == 121);
    kl_read_time_record(&pending, clock_time + 10, 2);
    assert(!kl_read_time_save(directory, &pending, NULL, NULL));
    assert(!unlink(peers));
    assert(!kl_read_time_get(directory, &saved) && saved.today == 3 && saved.total == KL_READ_HISTORY_DAYS + 2);
    assert(!unlink(history) && !rmdir(directory));
    puts("Reading time rollover, migration, calendar ranges and both rankings passed");
    return 0;
}
