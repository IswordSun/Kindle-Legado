#include "text_projection.h"
#include "book.h"
#include "protocol/json_util.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { STAGE_LIMIT = 128, EDIT_LIMIT = 8192 };

static size_t spacing(const unsigned char *p) {
    if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') return 1;
    if (p[0] == 0xc2 && p[1] == 0xa0) return 2;
    if (p[0] == 0xe3 && p[1] == 0x80 && p[2] == 0x80) return 3;
    return 0;
}

/* Search the original prose, before inserting pictures or converting script.
   Keep a prefix table and a ring of byte offsets only as long as the pattern.
   Even an exact occurrence is ambiguous if a second one differs only in spacing. */
kl_passage kl_text_find_passage(const char *text, const char *before, const char *quote,
                                const char *after, size_t min_bytes) {
    typedef struct { size_t prefix, offset; unsigned char byte; } step;
    const kl_passage missing = {SIZE_MAX, SIZE_MAX};
    const char *parts[] = {before, quote, after};
    size_t capacity = strlen(before) + strlen(quote) + strlen(after);
    if (!*quote || capacity < min_bytes) return missing;
    step *pattern = malloc(capacity * sizeof(*pattern));
    if (!pattern) return missing;
    size_t n = 0, limits[3], leading = 0, quote_limit = 0;
    for (size_t part = 0; part < 3; ++part) {
        const unsigned char *p = (const unsigned char *)parts[part];
        while (*p) {
            size_t skip = spacing(p);
            if (skip) { p += skip; continue; }
            if (part == 1) {
                size_t at = (size_t)(p - (const unsigned char *)quote);
                if (n == limits[0]) leading = at;
                quote_limit = at + 1;
            }
            size_t k = n ? pattern[n-1].prefix : 0;
            while (k && pattern[k].byte != *p) k = pattern[k-1].prefix;
            pattern[n].prefix = k + (n && pattern[k].byte == *p);
            pattern[n++].byte = *p++;
        }
        limits[part] = n;
    }
    kl_passage result = missing;
    if (n < min_bytes || limits[0] == limits[1]) goto done;
    const unsigned char *body = (const unsigned char *)text;
    for (size_t i = 0, k = 0, slot = 0; body[i];) {
        size_t skip = spacing(body + i);
        if (skip) { i += skip; continue; }
        while (k && pattern[k].byte != body[i]) k = pattern[k-1].prefix;
        k += pattern[k].byte == body[i];
        pattern[slot].offset = i++;
        if (++slot == n) slot = 0;
        if (k != n) continue;
        if (result.start != SIZE_MAX) { result = missing; break; }
        result.start = pattern[(slot + limits[0]) % n].offset;
        result.end = pattern[(slot + limits[1] - 1) % n].offset + 1;
        /* A leading newline may represent the position of a block image. */
        if (leading <= result.start && !memcmp(text + result.start - leading, quote, leading))
            result.start -= leading;
        size_t trailing = strlen(quote + quote_limit);
        if (!strncmp(text + result.end, quote + quote_limit, trailing)) result.end += trailing;
        k = pattern[k-1].prefix;
    }
done:
    free(pattern);
    return result;
}

typedef struct { size_t start, end, first, last; } edit;
typedef struct { size_t first, count; } stage;
struct kl_text_projection {
    kl_text_view original;
    char *prose;
    kl_core_prose_gap gaps[KL_SOURCE_IMAGE_LIMIT];
    char *display;
    edit *edits;
    size_t edit_count, capacity, size, stage_count;
    stage stages[STAGE_LIMIT];
    size_t restored_original, restored_display;
};

static int offset(const char *json, size_t size, const char *key, size_t *out) {
    int64_t value;
    if (kl_core_json_int64(json, size, key, &value) || value < 0 || value > KL_CHAPTER_LIMIT) return -1;
    *out = (size_t)value;
    return 0;
}

static int take_edit(const char *json, size_t size, void *context) {
    kl_text_projection *p = context;
    stage *group = &p->stages[p->stage_count];
    edit span;
    if (offset(json, size, "start", &span.start) || offset(json, size, "end", &span.end) ||
        offset(json, size, "first", &span.first) || offset(json, size, "last", &span.last) ||
        span.start > span.end || span.end > p->size || span.first > span.last ||
        (span.start == span.end && span.first == span.last) || p->edit_count == EDIT_LIMIT) return -1;
    size_t previous_end = 0, previous_last = 0;
    if (group->count) {
        const edit *previous = &p->edits[p->edit_count - 1];
        previous_end = previous->end;
        previous_last = previous->last;
    }
    if (span.start < previous_end || span.first < previous_last ||
        span.start - previous_end != span.first - previous_last) return -1;
    if (p->edit_count == p->capacity) {
        size_t capacity = p->capacity ? p->capacity * 2 : 32;
        edit *edits = realloc(p->edits, capacity * sizeof(*edits));
        if (!edits) return -1;
        p->edits = edits;
        p->capacity = capacity;
    }
    p->edits[p->edit_count++] = span;
    group->count++;
    return 0;
}

static int take_stage(const char *json, size_t size, void *context) {
    kl_text_projection *p = context;
    if (p->stage_count == STAGE_LIMIT) return -1;
    stage *group = &p->stages[p->stage_count];
    group->first = p->edit_count;
    /* The JSON utility expects an object at the root. A stage contains
       a single edits array, keeping the borrowed parsing path allocation-free. */
    if (kl_core_json_array_view(json, size, "edits", take_edit, p) || !group->count) return -1;
    const edit *last = &p->edits[p->edit_count - 1];
    p->size = last->last + p->size - last->end;
    if (p->size > KL_CHAPTER_LIMIT) return -1;
    p->stage_count++;
    return 0;
}

kl_text_projection *kl_text_projection_load(const kl_worker *worker, const char *original, size_t length,
                                            const char **display, size_t *display_length) {
    if (!kl_core_json_has(worker->reply, worker->length, "result.presentation")) return NULL;
    uint64_t hash = kl_core_reader_text_hash(original, length);
    if (kl_core_json_has(worker->reply, worker->length, "result.presentation.originalDocument")) {
        char raw[17], expected[17];
        snprintf(expected, sizeof(expected), "%016" PRIx64, hash);
        if (kl_core_json_str(worker->reply, worker->length, "result.presentation.originalDocument", raw, sizeof(raw)) ||
            strcmp(raw, expected)) return NULL;
    }
    kl_text_projection *p = calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->size = length;
    if (kl_core_json_array_view(worker->reply, worker->length, "result.presentation.steps", take_stage, p) ||
        !p->stage_count || !p->size) goto invalid;
    p->display = malloc(p->size + 1);
    if (!p->display || kl_core_json_str(worker->reply, worker->length, "result.presentation.body", p->display, p->size + 1) ||
        strlen(p->display) != p->size) goto invalid;
    p->original = (kl_text_view){original, length, hash};
    p->restored_original = p->restored_display = SIZE_MAX;
    *display = p->display;
    *display_length = p->size;
    return p;

invalid:
    kl_text_projection_free(p);
    return NULL;
}

enum { JOIN_LIMIT = 48 };
typedef struct {
    const char *body;
    size_t length, count, from, to;
    edit edits[KL_SOURCE_IMAGE_LIMIT];
    char joins[KL_SOURCE_IMAGE_LIMIT][JOIN_LIMIT + 1];
} picture_map;

static int take_picture_gap(const char *json, size_t size, void *context) {
    picture_map *m = context;
    if (m->count == KL_SOURCE_IMAGE_LIMIT) return -1;
    edit *e = &m->edits[m->count];
    char *join = m->joins[m->count];
    if (offset(json, size, "first", &e->first) || offset(json, size, "last", &e->last) ||
        e->first < m->from || e->first >= e->last || e->last > m->length ||
        kl_core_json_str(json, size, "join", join, JOIN_LIMIT + 1)) return -1;

    /* A bad map must never remove prose. Only consume whole rows explicitly
       identified by the source parser, even if the same label occurs in text. */
    static const char label[] = "〔插图〕";
    size_t i = e->first;
    if (i && m->body[i++] != '\n') return -1;
    do {
        if (e->last - i < sizeof(label) - 1 || memcmp(m->body + i, label, sizeof(label) - 1)) return -1;
        i += sizeof(label) - 1;
        if (i < m->length && (i == e->last || m->body[i++] != '\n')) return -1;
    } while (i < e->last);
    e->start = m->to + (e->first - m->from);
    e->end = e->start + strlen(join);
    m->from = e->last;
    m->to = e->end;
    m->count++;
    return 0;
}

void kl_text_projection_illustrations(kl_text_projection **projection, const kl_worker *worker,
                                     const char *body, size_t length) {
    picture_map map = {.body = body, .length = length};
    if (kl_core_json_array_view(worker->reply, worker->length, "result.imageEdits", take_picture_gap, &map) ||
        !map.count) return;
    size_t size = map.to + (length - map.from);
    kl_text_projection *p = *projection;
    if (!size || size > KL_CHAPTER_LIMIT ||
        (p && (p->prose || p->stage_count == STAGE_LIMIT || p->edit_count > EDIT_LIMIT - map.count))) return;
    char *prose = malloc(size + 1);
    if (!prose) return;
    size_t from = 0, to = 0;
    for (size_t i = 0; i < map.count; i++) {
        const edit *e = &map.edits[i];
        memcpy(prose + to, body + from, e->first - from);
        memcpy(prose + e->start, map.joins[i], e->end - e->start);
        from = e->last;
        to = e->end;
    }
    memcpy(prose + to, body + from, length - from);
    prose[size] = '\0';
    if (!p) p = calloc(1, sizeof(*p));
    if (!p) { free(prose); return; }
    size_t count = p->edit_count + map.count;
    edit *edits = realloc(p->edits, count * sizeof(*edits));
    if (!edits) { if (!*projection) free(p); free(prose); return; }
    /* The prose -> image rows step precedes any existing display edits. */
    memcpy(edits + p->edit_count, map.edits, map.count * sizeof(*edits));
    memmove(p->stages + 1, p->stages, p->stage_count * sizeof(stage));
    p->stages[0] = (stage){p->edit_count, map.count};
    p->stage_count++;
    p->edits = edits;
    p->capacity = p->edit_count = count;
    p->prose = prose;
    p->original = (kl_text_view){prose, size, kl_core_reader_text_hash(prose, size)};
    p->restored_original = p->restored_display = SIZE_MAX;
    *projection = p;
}

void kl_text_projection_bind(kl_core_reader *reader, kl_text_projection *p) {
    reader->projection = p;
    reader->prose_gaps = NULL;
    reader->prose_gap_count = 0;
    if (!p || !p->prose) return;
    const stage *pictures = &p->stages[0];
    for (size_t i = 0; i < pictures->count; i++) {
        const edit *e = &p->edits[pictures->first + i];
        size_t first = kl_text_to_display(reader, e->start, KL_TEXT_END);
        size_t last = kl_text_to_display(reader, e->end, KL_TEXT_START);
        if (first >= last || last > reader->length) continue;
        p->gaps[reader->prose_gap_count++] = (kl_core_prose_gap){
            first, last, p->prose + e->start, e->end - e->start
        };
    }
    reader->prose_gaps = p->gaps;
}

void kl_text_projection_free(kl_text_projection *p) {
    if (!p) return;
    free(p->prose);
    free(p->display);
    free(p->edits);
    free(p);
}

static size_t map_offset(const edit *edits, size_t count, size_t point, kl_text_side side, int reverse) {
    size_t low = 0, high = count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        size_t end = reverse ? edits[mid].last : edits[mid].end;
        if (end < point || (end == point && side == KL_TEXT_START)) low = mid + 1;
        else high = mid;
    }
    if (low < count) {
        const edit *next = &edits[low];
        size_t start = reverse ? next->first : next->start;
        size_t end = reverse ? next->last : next->end;
        if (point >= start) {
            size_t left = reverse ? next->start : next->first;
            size_t right = reverse ? next->end : next->last;
            if (point == start) return left;
            return side == KL_TEXT_END || point == end ? right : left;
        }
    }
    if (!low) return point;
    const edit *previous = &edits[low - 1];
    return reverse ? previous->end + point - previous->last : previous->last + point - previous->end;
}

kl_text_view kl_reader_original(const kl_core_reader *reader) {
    if (reader->projection) return reader->projection->original;
    return (kl_text_view){reader->text, reader->length, reader->document_hash};
}

static size_t to_display(const kl_core_reader *reader, size_t original, kl_text_side side, int anchor) {
    const kl_text_projection *p = reader->projection;
    if (!p) return original <= reader->length ? original : SIZE_MAX;
    if (!kl_core_utf8_boundary(p->original.text, p->original.length, original)) return SIZE_MAX;
    for (size_t i = 0; i < p->stage_count; i++) {
        const stage *group = &p->stages[i];
        const edit *edits = p->edits + group->first;
        size_t next = map_offset(edits, group->count, original, side, 0);
        /* A page starting at a block picture maps back to the paragraph
           break. Reopen on the picture, not the preceding line of text. */
        if (anchor && !i && p->prose) {
            for (size_t j = 0; j < group->count; j++) {
                if (original == edits[j].start && (!original || p->original.text[original] == '\n')) {
                    next = edits[j].first + (original != 0);
                    break;
                }
            }
        }
        original = next;
    }
    return kl_core_utf8_boundary(reader->text, reader->length, original) ? original : SIZE_MAX;
}

size_t kl_text_to_display(const kl_core_reader *reader, size_t original, kl_text_side side) {
    return to_display(reader, original, side, 0);
}

size_t kl_text_to_display_anchor(const kl_core_reader *reader, size_t original) {
    return to_display(reader, original, KL_TEXT_START, 1);
}

size_t kl_text_to_original(const kl_core_reader *reader, size_t display, kl_text_side side) {
    const kl_text_projection *p = reader->projection;
    if (display > reader->length) return SIZE_MAX;
    if (!p) return display;
    if (!kl_core_utf8_boundary(reader->text, reader->length, display)) return SIZE_MAX;
    for (size_t i = p->stage_count; i > 0; i--) {
        const stage *group = &p->stages[i - 1];
        display = map_offset(p->edits + group->first, group->count, display, side, 1);
    }
    return kl_core_utf8_boundary(p->original.text, p->original.length, display) ? display : SIZE_MAX;
}

size_t kl_reader_original_anchor(const kl_core_reader *reader) {
    const kl_text_projection *p = reader->projection;
    if (p && p->restored_display == reader->anchor) return p->restored_original;
    return kl_text_to_original(reader, reader->anchor, KL_TEXT_START);
}

size_t kl_reader_restore_original_anchor(kl_core_reader *reader, size_t original) {
    size_t visible = kl_text_to_display_anchor(reader, original);
    if (reader->projection && visible != SIZE_MAX) {
        reader->projection->restored_original = original;
        reader->projection->restored_display = visible;
    }
    return visible;
}
