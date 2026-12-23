#define _POSIX_C_SOURCE 200809L
#include "app_settings.h"
#include "book.h"
#include "protocol/json_util.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

enum { CONFIG_LIMIT = 16 * 1024 };

static int path_to(char path[1024], const char *directory, const char *name) {
    if (!directory || !*directory) return -1;
    int size = snprintf(path, 1024, "%s/%s", directory, name);
    return size < 0 || size >= 1024 ? -1 : 0;
}

static int local_date(const struct tm *local) {
    return (local->tm_year + 1900) * 10000 + (local->tm_mon + 1) * 100 + local->tm_mday;
}

static int date_at(time_t now) {
    struct tm local;
    return now != (time_t)-1 && localtime_r(&now, &local) ? local_date(&local) : 0;
}

static int days_in_month(int year, int month) {
    static const int lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return lengths[month - 1] + (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
}

static void add_read_period(kl_read_day *periods, size_t *count, size_t capacity, int date, uint64_t seconds) {
    size_t index = *count;
    while (index && periods[index - 1].date > date) --index;
    if (index && periods[index - 1].date == date) {
        periods[index - 1].seconds += seconds;
        return;
    }
    if (*count == capacity) {
        if (!index) return;
        --index;
        --*count;
        memmove(periods, periods + 1, *count * sizeof(periods[0]));
    }
    memmove(periods + index + 1, periods + index, (*count - index) * sizeof(periods[0]));
    periods[index] = (kl_read_day){date, seconds};
    ++*count;
}

static void add_read_day(kl_read_time_pending *history, int date, uint64_t seconds) {
    add_read_period(history->days, &history->count, KL_READ_HISTORY_DAYS, date, seconds);
}

static void add_read_year(kl_read_time_pending *history, int year, uint64_t seconds) {
    add_read_period(history->years, &history->year_count, KL_READ_YEARS, year, seconds);
}

static int time_load_legacy(const char *state, kl_read_time_pending *history) {
    char path[1024], tail;
    if (path_to(path, state, "reading-time")) return -1;
    size_t size;
    char *text = kl_read_text(path, 128, &size);
    if (!text) return errno == ENOENT ? 0 : -1;
    kl_read_day day;
    uint64_t total;
    int count = sscanf(text, "%d %" SCNu64 " %" SCNu64 "%c", &day.date, &day.seconds, &total, &tail);
    free(text);
    if (count != 4 || tail != '\n' || day.date <= 0 || day.seconds > total) return -1;
    history->total = total;
    add_read_day(history, day.date, day.seconds);
    add_read_year(history, day.date / 10000, day.seconds);
    return 0;
}

enum { HISTORY_CAPACITY = 8 * 1024 * 1024 };

static int time_load(const char *path, const char *state, kl_read_time_pending *history,
                     char **buffer, const char **books) {
    *history = (kl_read_time_pending){0};
    size_t size;
    char *text = kl_read_text(path, HISTORY_CAPACITY, &size);
    if (!text) return errno == ENOENT ? (state ? time_load_legacy(state, history) : 0) : -1;
    int used = 0;
    char tail;
    int ok = sscanf(text, "1 %" SCNu64 "%c%n", &history->total, &tail, &used) == 2 && tail == '\n';
    const char *next = text + used;
    uint64_t available = history->total;
    int previous = 0, years = 0;
    while (ok && *next && strncmp(next, "books\n", 6)) {
        if (!years && !strncmp(next, "years\n", 6)) {
            next += 6;
            years = 1;
            previous = 0;
            available = history->total;
            continue;
        }
        size_t *count = years ? &history->year_count : &history->count;
        kl_read_day *periods = years ? history->years : history->days;
        kl_read_day day;
        ok = *count < (years ? KL_READ_YEARS : KL_READ_HISTORY_DAYS) &&
             sscanf(next, "%d %" SCNu64 "%c%n", &day.date, &day.seconds, &tail, &used) == 3 &&
             tail == '\n' && day.date > previous && day.seconds <= available;
        if (ok) {
            periods[(*count)++] = day;
            available -= day.seconds;
            previous = day.date;
            next += used;
        }
    }
    if (ok && !years) {
        for (size_t i = 0; i < history->count; ++i)
            add_read_year(history, history->days[i].date / 10000, history->days[i].seconds);
    }
    if (ok && buffer && books) {
        *buffer = text;
        *books = *next ? next + 6 : next;
    } else free(text);
    return ok ? 0 : -1;
}

static int read_days(const kl_read_time_pending *history, int start, int end, kl_read_day *days, int capacity) {
    int year = start / 10000, month = start / 100 % 100, day = start % 100;
    size_t index = 0;
    int count = 0;
    while (count < capacity) {
        int date = year * 10000 + month * 100 + day;
        if (date > end) break;
        while (index < history->count && history->days[index].date < date) ++index;
        uint64_t seconds = index < history->count && history->days[index].date == date ? history->days[index].seconds : 0;
        days[count++] = (kl_read_day){date, seconds};
        if (++day > days_in_month(year, month)) {
            day = 1;
            if (++month > 12) { month = 1; ++year; }
        }
    }
    return count;
}

int kl_read_time_get(const char *state, kl_read_time *reading) {
    char path[1024];
    time_t now = time(NULL);
    struct tm local;
    kl_read_time_pending history;
    if (!localtime_r(&now, &local) || now == (time_t)-1 || path_to(path, state, "reading-time-v2") ||
        time_load(path, state, &history, NULL, NULL)) return -1;
    kl_read_time_pending peers;
    if (!path_to(path, state, "reading-time-peers-v1") && !time_load(path, NULL, &peers, NULL, NULL) &&
        UINT64_MAX - history.total >= peers.total) {
        history.total += peers.total;
        for (size_t i = 0; i < peers.count; ++i)
            add_read_day(&history, peers.days[i].date, peers.days[i].seconds);
        for (size_t i = 0; i < peers.year_count; ++i)
            add_read_year(&history, peers.years[i].date, peers.years[i].seconds);
    }
    int weekday = (local.tm_wday + 6) % 7;
    int today = weekday;
    int date_today = local_date(&local), year = date_today / 10000;
    *reading = (kl_read_time){.total = history.total, .today_index = today,
                             .calendar_today = local.tm_yday,
                             .first_record = history.count ? history.days[0].date : 0};
    reading->calendar_count = 365 + days_in_month(year, 2) - 28;
    for (int i = 0; i < KL_READ_YEARS; ++i) reading->years[i].date = year - KL_READ_YEARS + 1 + i;
    for (size_t i = 0; i < history.year_count; ++i) {
        kl_read_day entry = history.years[i];
        int index = entry.date - reading->years[0].date;
        if (index >= 0 && index < KL_READ_YEARS) reading->years[index].seconds = entry.seconds;
    }
    local.tm_hour = 12;
    local.tm_min = local.tm_sec = 0;
    struct tm week = local;
    week.tm_mday -= today;
    week.tm_isdst = -1;
    if (mktime(&week) == (time_t)-1) return -1;
    read_days(&history, local_date(&week), 99991231, reading->days, KL_READ_DAYS);
    for (int i = 0; i <= today; ++i) reading->week += reading->days[i].seconds;
    reading->today = reading->days[today].seconds;
    read_days(&history, year * 10000 + 101, year * 10000 + 1231, reading->calendar, KL_READ_YEAR_DAYS);
    for (int i = local.tm_yday - local.tm_mday + 1; i <= local.tm_yday; ++i)
        reading->month += reading->calendar[i].seconds;

    struct tm half = local;
    half.tm_mon -= 6;
    half.tm_mday = 1;
    half.tm_isdst = -1;
    if (mktime(&half) == (time_t)-1) return -1;
    int limit = days_in_month(half.tm_year + 1900, half.tm_mon + 1);
    half.tm_mday = local.tm_mday < limit ? local.tm_mday : limit;
    half.tm_isdst = -1;
    if (mktime(&half) == (time_t)-1) return -1;
    reading->half_year_weekday = (half.tm_wday + 6) % 7;
    reading->half_year_count = read_days(&history, local_date(&half), date_today, reading->half_year, KL_READ_HALF_DAYS);

    return 0;
}

void kl_read_time_record(kl_read_time_pending *pending, time_t end, unsigned seconds) {
    pending->total += seconds;
    while (seconds && end != (time_t)-1) {
        // The interval includes the second before end, even when end is midnight.
        int date = date_at(end - 1);
        if (!date) break;
        unsigned span = 1, limit = seconds;
        while (span < limit) {
            unsigned middle = span + (limit - span + 1) / 2;
            if (date_at(end - (time_t)middle) == date) span = middle;
            else limit = middle - 1;
        }
        add_read_day(pending, date, span);
        add_read_year(pending, date / 10000, span);
        end -= span;
        seconds -= span;
    }
}

static int rank_id(const char *id) {
    return id && strlen(id) == 32 && strspn(id, "0123456789abcdef") == 32;
}

static const char *parse_rank(const char *line, kl_read_rank *book, const char **days) {
    int title = 0;
    const char *end = strchr(line, '\n');
    if (!end || sscanf(line, "%32[0-9a-f] %" SCNu64 " %n", book->id, &book->seconds, &title) != 2 ||
        !rank_id(book->id) || title <= 0 || line + title >= end || !book->seconds) return NULL;
    const char *tab = memchr(line + title, '\t', (size_t)(end - line - title));
    if (kl_core_json_string_value(line + title, (size_t)((tab ? tab : end) - line - title),
                             book->title, sizeof(book->title))) return NULL;
    *days = tab ? tab + 1 : end;
    return end + 1;
}

static int recent_dates(int *first, int *today) {
    time_t now = time(NULL);
    struct tm local;
    if (now == (time_t)-1 || !localtime_r(&now, &local)) return -1;
    *today = local_date(&local);
    local.tm_mday -= 29;
    local.tm_hour = 12;
    local.tm_min = local.tm_sec = 0;
    local.tm_isdst = -1;
    if (mktime(&local) == (time_t)-1) return -1;
    *first = local_date(&local);
    return 0;
}

static int rank_days(const char *text, const char *end, kl_read_time_pending *history) {
    int previous = 0;
    while (text < end) {
        kl_read_day day;
        int used = 0;
        if (history->count == KL_READ_HISTORY_DAYS || sscanf(text, "%d:%" SCNu64 "%n", &day.date, &day.seconds, &used) != 2 ||
            used <= 0 || used > end - text || day.date <= previous || !day.seconds ||
            UINT64_MAX - history->total < day.seconds) return -1;
        history->days[history->count++] = day;
        history->total += day.seconds;
        previous = day.date;
        text += used;
        if (text < end && *text++ != ',') return -1;
    }
    return 0;
}

int kl_read_ranking(const char *state, int recent, kl_read_rank ranks[KL_READ_RANKS], size_t *count) {
    char path[1024], *buffer = NULL;
    const char *next = "";
    kl_read_time_pending history;
    *count = 0;
    int first, today;
    if ((recent && recent_dates(&first, &today)) || path_to(path, state, "reading-time-v2") ||
        time_load(path, state, &history, &buffer, &next)) return -1;
    int result = 0;
    while (*next) {
        kl_read_rank book;
        const char *days;
        next = parse_rank(next, &book, &days);
        if (!next) { result = -1; break; }
        if (recent) {
            kl_read_time_pending daily = {0};
            if (rank_days(days, next - 1, &daily) || daily.total > book.seconds) { result = -1; break; }
            book.seconds = 0;
            for (size_t i = 0; i < daily.count; ++i) {
                kl_read_day day = daily.days[i];
                if (day.date >= first && day.date <= today) book.seconds += day.seconds;
            }
            if (!book.seconds) continue;
        }
        size_t index = 0;
        while (index < *count && (ranks[index].seconds > book.seconds ||
                (ranks[index].seconds == book.seconds && strcmp(ranks[index].id, book.id) < 0))) ++index;
        if (index == KL_READ_RANKS) continue;
        if (*count < KL_READ_RANKS) ++*count;
        memmove(ranks + index + 1, ranks + index, (*count - index - 1) * sizeof(ranks[0]));
        ranks[index] = book;
    }
    free(buffer);
    return result;
}

static int write_ranks(FILE *file, const char *next, const char *id, const char *title,
                       const kl_read_time_pending *pending) {
    int track = rank_id(id);
    if (!track && !*next) return 0;
    if (fputs("books\n", file) < 0) return -1;
    uint64_t duration = pending->total;
    kl_read_time_pending daily = {0};
    while (*next) {
        kl_read_rank book;
        const char *line = next;
        const char *days;
        next = parse_rank(line, &book, &days);
        if (!next) return -1;
        if (track && !strcmp(id, book.id)) {
            if (UINT64_MAX - duration < book.seconds || rank_days(days, next - 1, &daily) ||
                daily.total > book.seconds) return -1;
            duration += book.seconds;
        }
        else if (fwrite(line, 1, (size_t)(next - line), file) != (size_t)(next - line)) return -1;
    }
    if (!track) return 0;
    char quoted[6 * sizeof(((kl_read_rank *)0)->title) + 3];
    if (!title || !*title || kl_core_json_quote(title, quoted, sizeof(quoted)) < 0)
        strcpy(quoted, "\"未命名书籍\"");
    if (fprintf(file, "%s %" PRIu64 " %s", id, duration, quoted) < 0) return -1;
    for (size_t i = 0; i < pending->count; ++i)
        add_read_day(&daily, pending->days[i].date, pending->days[i].seconds);
    int first = 0, today;
    (void)recent_dates(&first, &today);
    char separator = '\t';
    for (size_t i = 0; i < daily.count; ++i) {
        kl_read_day day = daily.days[i];
        if (day.date < first) continue;
        if (fprintf(file, "%c%d:%" PRIu64, separator, day.date, day.seconds) < 0) return -1;
        separator = ',';
    }
    return fputc('\n', file) == EOF ? -1 : 0;
}

int kl_read_time_save(const char *state, kl_read_time_pending *pending, const char *book_id, const char *title) {
    if (!pending->total) return 0;
    char path[1024], *buffer = NULL, *text = NULL;
    const char *books = "";
    kl_read_time_pending history;
    if (path_to(path, state, "reading-time-v2") || time_load(path, state, &history, &buffer, &books)) return -1;
    size_t used = 0;
    FILE *file = UINT64_MAX - history.total >= pending->total ? open_memstream(&text, &used) : NULL;
    if (!file) { free(buffer); return -1; }
    for (size_t i = 0; i < pending->count; ++i)
        add_read_day(&history, pending->days[i].date, pending->days[i].seconds);
    for (size_t i = 0; i < pending->year_count; ++i)
        add_read_year(&history, pending->years[i].date, pending->years[i].seconds);
    int ok = fprintf(file, "1 %" PRIu64 "\n", history.total + pending->total) >= 0;
    for (size_t i = 0; ok && i < history.count; ++i) {
        kl_read_day day = history.days[i];
        ok = fprintf(file, "%d %" PRIu64 "\n", day.date, day.seconds) >= 0;
    }
    ok = ok && fputs("years\n", file) >= 0;
    for (size_t i = 0; ok && i < history.year_count; ++i) {
        kl_read_day year = history.years[i];
        ok = fprintf(file, "%d %" PRIu64 "\n", year.date, year.seconds) >= 0;
    }
    ok = ok && !write_ranks(file, books, book_id, title, pending);
    if (fclose(file) || used > HISTORY_CAPACITY) ok = 0;
    free(buffer);
    if (ok && kl_storage_replace_text(path, text)) {
        // A directory sync can report an error after the atomic rename.
        size_t size;
        char *published = kl_read_text(path, HISTORY_CAPACITY, &size);
        ok = published && size == used && !memcmp(published, text, size);
        free(published);
    }
    free(text);
    if (!ok) return -1;
    *pending = (kl_read_time_pending){0};
    return 0;
}

static const struct { const char *key, *fallback; int toggle; } dav_fields[KL_DAV_FIELD_COUNT] = {
    [KL_DAV_URL] = {"url", "", 0},
    [KL_DAV_USER] = {"username", "", 0},
    [KL_DAV_PASSWORD] = {"password", "", 0},
    [KL_DAV_AUTO] = {"autoSync", "1", 1},
    [KL_DAV_ALLOW_HTTP] = {"allowHttp", "0", 1},
    [KL_DAV_SYNC_LIBRARY] = {"library", "1", 1},
    [KL_DAV_SYNC_SHELF_DATA] = {"shelfData", "1", 1},
    [KL_DAV_SYNC_ANNOTATIONS] = {"annotations", "1", 1},
};

int kl_dav_is_toggle(kl_dav_field field) {
    return (unsigned)field < KL_DAV_FIELD_COUNT && dav_fields[field].toggle;
}

static char *dav_config(const char *path, size_t *size) {
    char *json = kl_read_text(path, CONFIG_LIMIT, size);
    if (!json && errno == ENOENT) {
        *size = 2;
        json = strdup("{}");
    }
    return json;
}

static const char *dav_config_filename(kl_dav_field field) {
    return field >= KL_DAV_SYNC_LIBRARY ? "webdav-sync.json" : "webdav.json";
}

int kl_dav_get(const char *inbox, kl_dav_field field, char *value, unsigned capacity) {
    char path[1024];
    if (!capacity || (unsigned)field >= KL_DAV_FIELD_COUNT || path_to(path, inbox, dav_config_filename(field))) return -1;
    size_t size;
    char *json = dav_config(path, &size);
    if (!json) return -1;
    *value = '\0';
    const char *key = dav_fields[field].key;
    int result = kl_core_json_validate_object(json, size);
    if (!result) {
        if (!kl_core_json_has(json, size, key)) {
            if (strlen(dav_fields[field].fallback) >= capacity) result = KL_DAV_INVALID_VALUE;
            else strcpy(value, dav_fields[field].fallback);
        } else if (kl_dav_is_toggle(field)) {
            int enabled;
            if (capacity < 2 || kl_core_json_bool(json, size, key, &enabled)) result = KL_DAV_INVALID_VALUE;
            else strcpy(value, enabled ? "1" : "0");
        } else if (kl_core_json_str(json, size, key, value, capacity)) {
            result = KL_DAV_INVALID_VALUE;
        }
    }
    free(json);
    return result;
}

typedef struct { FILE *file; const char *replaced; } keep_dav_fields;

static int keep_dav_field(const char *key, const char *value, size_t size, void *context) {
    keep_dav_fields *copy = context;
    if (!strcmp(key, copy->replaced)) return 0;
    char quoted[512];
    if (kl_core_json_quote(key, quoted, sizeof(quoted)) < 0) return -1;
    return fprintf(copy->file, ",%s:", quoted) < 0 ||
           fwrite(value, 1, size, copy->file) != size ? -1 : 0;
}

int kl_dav_set(const char *inbox, kl_dav_field field, const char *value) {
    char path[1024], quoted[6 * KL_DAV_VALUE_MAX_BYTES + 3];
    if ((unsigned)field >= KL_DAV_FIELD_COUNT || path_to(path, inbox, dav_config_filename(field))) return -1;
    size_t size;
    char *json = dav_config(path, &size);
    if (!json) return -1;
    int result = -1;
    if (kl_core_json_validate_object(json, size)) goto done;
    if (field == KL_DAV_URL && *value) {
        const char *host = !strncasecmp(value, "https://", 8) ? value + 8 :
                           !strncasecmp(value, "http://", 7) ? value + 7 : NULL;
        if (!host || !*host || *host == '/' || strpbrk(value, " \t\r\n?#") ||
            memchr(host, '@', strcspn(host, "/"))) goto done;
    }
    if (kl_dav_is_toggle(field)) strcpy(quoted, !strcmp(value, "1") ? "true" : "false");
    else if (kl_core_json_quote(value, quoted, sizeof(quoted)) < 0) goto done;
    char *output = NULL;
    size_t length = 0;
    FILE *file = open_memstream(&output, &length);
    if (!file) goto done;
    keep_dav_fields copy = {file, dav_fields[field].key};
    int ok = fprintf(file, "{\"%s\":%s", copy.replaced, quoted) >= 0;
    ok = ok && !kl_core_json_object_iter(json, size, NULL, keep_dav_field, &copy) && fputs("}\n", file) >= 0;
    if (!fclose(file) && ok && length <= CONFIG_LIMIT) result = kl_storage_replace_text(path, output);
    free(output);
done:
    free(json);
    return result;
}
