#include "text_projection.h"
#include "book.h"
#include "protocol/json_util.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { STAGE_LIMIT = 128, EDIT_LIMIT = 8192 };

typedef struct { size_t start, end, first, last; } edit;
typedef struct { size_t first, count; } stage;
struct kl_text_projection {
    kl_text_view original;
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

void kl_text_projection_free(kl_text_projection *p) {
    if (!p) return;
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

size_t kl_text_to_display(const kl_core_reader *reader, size_t original, kl_text_side side) {
    const kl_text_projection *p = reader->projection;
    if (!p) return original <= reader->length ? original : SIZE_MAX;
    if (!kl_core_utf8_boundary(p->original.text, p->original.length, original)) return SIZE_MAX;
    for (size_t i = 0; i < p->stage_count; i++) {
        const stage *group = &p->stages[i];
        original = map_offset(p->edits + group->first, group->count, original, side, 0);
    }
    return kl_core_utf8_boundary(reader->text, reader->length, original) ? original : SIZE_MAX;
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
    size_t visible = kl_text_to_display(reader, original, KL_TEXT_START);
    if (reader->projection && visible != SIZE_MAX) {
        reader->projection->restored_original = original;
        reader->projection->restored_display = visible;
    }
    return visible;
}
