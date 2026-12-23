#define _POSIX_C_SOURCE 200809L
#include "annotations.h"
#include "protocol/json_util.h"
#include "reader_match.h"
#include "reader_chrome.h"
#include "text_projection.h"
#include "display.h"
#include "ui/clipboard.h"
#include "ui/text_keyboard.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum { MARK_FILE_LIMIT = 4 * 1024 * 1024, MIN_CONTEXT_SIDE = 8 };

static int reserve_entry(kl_annotations *marks) {
    if (marks->count >= KL_MARK_LIMIT) return -1;
    if (marks->count < marks->capacity) return 0;
    size_t capacity = marks->capacity ? marks->capacity * 2 : 16;
    kl_annotation *entries = realloc(marks->entries, capacity * sizeof(*entries));
    if (!entries) return -1;
    marks->entries = entries;
    marks->capacity = capacity;
    return 0;
}

static int read_entry(const char *json, size_t size, void *context) {
    kl_annotations *marks = context;
    /* Capacity and allocation failures are never evidence of corrupt data. */
    if (marks->count + marks->invalid_entries >= KL_MARK_LIMIT) return -1;
    kl_annotation entry = {0};
    char chapter[KL_URL_CAP], document[17];
    int64_t start, end;
    if (kl_core_json_str(json, size, "chapter", chapter, sizeof(chapter)) ||
        kl_core_json_str(json, size, "document", document, sizeof(document)) ||
        strlen(document) != 16 || strspn(document, "0123456789abcdef") != 16 ||
        kl_core_json_int64(json, size, "start", &start) || kl_core_json_int64(json, size, "end", &end) ||
        start < 0 || end < start || end > KL_CHAPTER_LIMIT ||
        kl_core_json_str(json, size, "quote", entry.quote, sizeof(entry.quote)) ||
        kl_core_json_str(json, size, "note", entry.note, sizeof(entry.note)) ||
        (start != end && (uint64_t)(end - start) != strlen(entry.quote))) goto invalid;
    if (kl_core_json_has(json, size, "uniqueQuote")) {
        if (kl_core_json_bool(json, size, "uniqueQuote", &entry.unique_quote) ||
            kl_core_json_str(json, size, "before", entry.before, sizeof(entry.before)) ||
            kl_core_json_str(json, size, "after", entry.after, sizeof(entry.after))) goto invalid;
        entry.contextual = 1;
    }
    if (kl_core_json_has(json, size, "androidKey") &&
        (kl_core_json_str(json, size, "androidKey", entry.android_key, sizeof(entry.android_key)) ||
         kl_core_json_str(json, size, "androidNote", entry.android_note, sizeof(entry.android_note)))) goto invalid;
    if (kl_core_json_has(json, size, "syncNonce") &&
        (kl_core_json_str(json, size, "syncNonce", entry.sync_nonce, sizeof(entry.sync_nonce)) ||
         strspn(entry.sync_nonce, "0123456789abcdef") != sizeof(entry.sync_nonce) - 1)) goto invalid;
    if (reserve_entry(marks)) return -1;
    entry.chapter = strdup(chapter);
    if (!entry.chapter) return -1;
    entry.document = strtoull(document, NULL, 16);
    entry.start = (size_t)start;
    entry.end = (size_t)end;
    marks->entries[marks->count++] = entry;
    return 0;
invalid:
    marks->invalid_entries++;
    return 0;
}

typedef struct {
    kl_annotations *marks;
    int version_seen, items_seen;
} annotation_header;

static int retain_sync_history(const char *key, const char *value, size_t size, void *context) {
    annotation_header *header = context;
    kl_annotations *marks = header->marks;
    if (!strcmp(key, "version")) return header->version_seen++ ? -1 : 0;
    if (!strcmp(key, "items")) return header->items_seen++ ? -1 : 0;
    char **field;
    char prefix;
    if (!strcmp(key, "androidImports")) {
        field = &marks->android_imports;
        prefix = '[';
    } else if (!strcmp(key, "webdavObserved")) {
        field = &marks->webdav_observed;
        prefix = '{';
    } else return 0;
    if (!size || value[0] != prefix || *field) return -1;
    *field = strndup(value, size);
    return *field ? 0 : -1;
}

void kl_annotations_load(kl_annotations *marks, const char *position) {
    if (!position) return;
    int written = snprintf(marks->path, sizeof(marks->path), "%s.annotations.json", position);
    if (written <= 0 || (size_t)written >= sizeof(marks->path)) return;
    if (access(marks->path, F_OK) && errno == ENOENT) {
        marks->writable = 1;
        return;
    }
    size_t length = 0;
    char *json = kl_read_text(marks->path, MARK_FILE_LIMIT, &length);
    int64_t version;
    int parsed = 0;
    if (json && !kl_core_json_validate_object(json, length)) {
        annotation_header header = {.marks = marks};
        parsed = !kl_core_json_int64(json, length, "version", &version) && version == 1 &&
                 !kl_core_json_object_iter(json, length, NULL, retain_sync_history, &header) &&
                 !kl_core_json_array_view(json, length, "items", read_entry, marks);
    } else if (json) {
        /* Only accept the known v1 writer prefix. Never scan for arbitrary
           nested objects in user text or guess the version of a broken file. */
        int offset = 0;
        sscanf(json, " { \"version\" : 1 , \"items\" : %n", &offset);
        marks->incomplete = 1;
        parsed = offset > 0 && !kl_core_json_array_prefix(json + offset, length - offset, read_entry, marks);
    }
    if (parsed && !marks->invalid_entries && !marks->incomplete) {
        marks->writable = 1;
    } else if (parsed && marks->count) {
        /* Keep the exact original for the eventual backup and stale-file
           check. Unreadable entries must never become WebDAV deletions. */
        free(marks->webdav_observed);
        marks->webdav_observed = NULL;
        char *snapshot = realloc(json, length + 1);
        marks->damaged_original = snapshot ? snapshot : json;
        return;
    } else {
        kl_annotations_free(marks);
        marks->notice = "无法读取标记文件";
    }
    free(json);
}

void kl_annotations_free(kl_annotations *marks) {
    for (size_t i = 0; i < marks->count; i++) free(marks->entries[i].chapter);
    free(marks->entries);
    free(marks->damaged_original);
    free(marks->android_imports);
    free(marks->webdav_observed);
    *marks = (kl_annotations){0};
}

static int write_marks(kl_annotations *marks, int repair) {
    if (repair ? !marks->damaged_original || !marks->count : !marks->writable) return -1;
    char *json = NULL;
    size_t size = 0;
    FILE *file = open_memstream(&json, &size);
    if (!file) return -1;
    int bad = fputs("{\"version\":1,\"items\":[", file) < 0;
    for (size_t i = 0; !bad && i < marks->count; i++) {
        const kl_annotation *entry = &marks->entries[i];
        char chapter[6 * KL_URL_CAP + 3], quote[6 * KL_ANNOTATION_QUOTE + 3];
        char note[6 * (KL_CORE_TEXT_INPUT_MAX_BYTES + 1) + 3];
        bad = kl_core_json_quote(entry->chapter, chapter, sizeof(chapter)) < 0 ||
              kl_core_json_quote(entry->quote, quote, sizeof(quote)) < 0 ||
              kl_core_json_quote(entry->note, note, sizeof(note)) < 0 ||
              fprintf(file, "%s{\"chapter\":%s,\"document\":\"%016" PRIx64 "\",\"start\":%zu,"
                            "\"end\":%zu,\"quote\":%s,\"note\":%s",
                      i ? "," : "", chapter, entry->document, entry->start, entry->end, quote, note) < 0;
        if (!bad && entry->contextual) {
            char before[6 * KL_ANNOTATION_CONTEXT + 3], after[sizeof(before)];
            bad = kl_core_json_quote(entry->before, before, sizeof(before)) < 0 ||
                  kl_core_json_quote(entry->after, after, sizeof(after)) < 0 ||
                  fprintf(file, ",\"before\":%s,\"after\":%s,\"uniqueQuote\":%s",
                          before, after, entry->unique_quote ? "true" : "false") < 0;
        }
        if (!bad && entry->android_key[0]) {
            char key[6 * sizeof(entry->android_key) + 3], previous[sizeof(note)];
            bad = kl_core_json_quote(entry->android_key, key, sizeof(key)) < 0 ||
                  kl_core_json_quote(entry->android_note, previous, sizeof(previous)) < 0 ||
                  fprintf(file, ",\"androidKey\":%s,\"androidNote\":%s", key, previous) < 0;
        }
        if (!bad && entry->sync_nonce[0]) bad = fprintf(file, ",\"syncNonce\":\"%s\"", entry->sync_nonce) < 0;
        if (!bad) bad = fputc('}', file) == EOF;
    }
    if (!bad && fputc(']', file) == EOF) bad = 1;
    if (!bad && marks->android_imports && fprintf(file, ",\"androidImports\":%s", marks->android_imports) < 0) bad = 1;
    if (!bad && marks->webdav_observed && fprintf(file, ",\"webdavObserved\":%s", marks->webdav_observed) < 0) bad = 1;
    if (!bad && fputs("}\n", file) < 0) bad = 1;
    if (fclose(file)) bad = 1;
    int result = -1;
    if (!bad && size <= MARK_FILE_LIMIT)
        result = repair ? kl_storage_repair_text(marks->path, marks->damaged_original, json)
                        : kl_storage_replace_text(marks->path, json);
    if (!result) ++marks->saved_revision;
    free(json);
    return result;
}

static int save(kl_annotations *marks) {
    return write_marks(marks, 0);
}

static int original_match(const kl_annotation *mark, kl_text_view original, size_t length) {
    return mark->document == original.hash &&
           kl_core_utf8_boundary(original.text, original.length, mark->start) &&
           length <= original.length - mark->start &&
           !memcmp(original.text + mark->start, mark->quote, length);
}

static void capture_anchor(kl_annotation *mark, kl_text_view original, size_t length) {
    size_t first = mark->start > sizeof(mark->before) - 1 ? mark->start - (sizeof(mark->before) - 1) : 0;
    while (!kl_core_utf8_boundary(original.text, original.length, first)) first++;
    memcpy(mark->before, original.text + first, mark->start - first);
    mark->before[mark->start - first] = '\0';
    size_t end = mark->start + length;
    size_t last = original.length - end >= sizeof(mark->after) ? end + sizeof(mark->after) - 1 : original.length;
    while (!kl_core_utf8_boundary(original.text, original.length, last)) last--;
    memcpy(mark->after, original.text + end, last - end);
    mark->after[last - end] = '\0';
    mark->contextual = 1;
    mark->unique_quote = length && kl_text_find_passage(original.text, "", mark->quote, "", 1).start != SIZE_MAX;
}

static kl_passage locate_context(const kl_annotation *mark, const char *text) {
    const kl_passage missing = {SIZE_MAX, SIZE_MAX};
    if (!mark->quote[0]) return missing;
    if (!mark->contextual) return kl_text_find_passage(text, "", mark->quote, "", 1);

    kl_passage full = kl_text_find_passage(text, mark->before, mark->quote, mark->after, 1);
    if (full.start != SIZE_MAX) return full;
    kl_passage left = missing, right = missing;
    if (strlen(mark->before) >= MIN_CONTEXT_SIDE)
        left = kl_text_find_passage(text, mark->before, mark->quote, "", 1);
    if (strlen(mark->after) >= MIN_CONTEXT_SIDE)
        right = kl_text_find_passage(text, "", mark->quote, mark->after, 1);
    if (left.start != SIZE_MAX && right.start != SIZE_MAX && left.start != right.start) return missing;
    if (left.start != SIZE_MAX) return left;
    if (right.start != SIZE_MAX) return right;
    return mark->unique_quote ? kl_text_find_passage(text, "", mark->quote, "", 1) : missing;
}

static kl_passage original_range(const kl_annotation *mark, kl_text_view original) {
    if (original_match(mark, original, strlen(mark->quote)))
        return (kl_passage){mark->start, mark->end};
    if (original.hash && mark->resolved_document == original.hash)
        return (kl_passage){mark->resolved_start, mark->resolved_end};
    return locate_context(mark, original.text);
}

int kl_annotation_resolve(const kl_annotation *mark, const kl_core_reader *reader, size_t *offset) {
    if (!reader->text || !reader->layout.page_count) return -1;
    size_t start = original_range(mark, kl_reader_original(reader)).start;
    *offset = mark->start == mark->end ? kl_text_to_display_anchor(reader, start)
                                       : kl_text_to_display(reader, start, KL_TEXT_START);
    return *offset == SIZE_MAX ? -1 : 0;
}

static int matches(const kl_annotation *entry, const char *chapter) {
    return !strcmp(entry->chapter, chapter ? chapter : "");
}

void kl_annotations_capture_anchors(kl_annotations *marks, const kl_core_reader *reader, const char *chapter) {
    if (!marks->count || !reader->text) return;
    unsigned char captured[KL_MARK_LIMIT] = {0};
    int changed = 0;
    kl_text_view original = kl_reader_original(reader);
    for (size_t i = 0; i < marks->count; i++) {
        kl_annotation *entry = &marks->entries[i];
        if (!matches(entry, chapter)) continue;
        if (entry->document != original.hash) {
            /* Resolve once per revision, including failures. Page turns and
               touch hit testing must not re-scan a whole chapter per mark. */
            kl_passage range = original_range(entry, original);
            entry->resolved_document = original.hash;
            entry->resolved_start = range.start;
            entry->resolved_end = range.end;
            continue;
        }
        if (!marks->writable || entry->contextual) continue;
        size_t length = strlen(entry->quote);
        if (!length || !original_match(entry, original, length)) continue;
        capture_anchor(entry, original, length);
        captured[i] = 1;
        changed = 1;
    }
    if (changed && save(marks)) {
        for (size_t i = 0; i < marks->count; i++) {
            if (captured[i]) marks->entries[i].contextual = 0;
        }
        puts("reader annotation=anchors_unsaved");
    }
}

static size_t bookmark_at(const kl_annotations *marks, kl_core_reader *reader, const char *chapter) {
    for (size_t i = 0; i < marks->count; i++) {
        const kl_annotation *entry = &marks->entries[i];
        size_t offset;
        if (entry->start == entry->end && matches(entry, chapter) &&
            !kl_annotation_resolve(entry, reader, &offset) &&
            kl_core_layout_page_at(&reader->layout, offset) == reader->page) return i;
    }
    return SIZE_MAX;
}

int kl_annotations_bookmarked(const kl_annotations *marks, kl_core_reader *reader, const char *chapter) {
    return bookmark_at(marks, reader, chapter) != SIZE_MAX;
}

static int remove_entry(kl_annotations *marks, size_t index) {
    kl_annotation entry = marks->entries[index];
    size_t trailing = --marks->count - index;
    memmove(marks->entries + index, marks->entries + index + 1, trailing * sizeof(entry));
    if (save(marks)) {
        memmove(marks->entries + index + 1, marks->entries + index, trailing * sizeof(entry));
        marks->entries[index] = entry;
        marks->count++;
        return -1;
    }
    free(entry.chapter);
    return 0;
}

static void renew_annotation_nonce(kl_annotation *entry) {
    unsigned char bytes[16];
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t length;
    do length = read(fd, bytes, sizeof(bytes)); while (length < 0 && errno == EINTR);
    close(fd);
    if (length != sizeof(bytes)) return;
    const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(bytes); i++) {
        entry->sync_nonce[2*i] = hex[bytes[i] >> 4];
        entry->sync_nonce[2*i + 1] = hex[bytes[i] & 15];
    }
    entry->sync_nonce[32] = '\0';
}

static int set_note(kl_annotations *marks, kl_annotation *entry, const char *note) {
    if (!strcmp(note, entry->note)) return 0;
    kl_annotation previous = *entry;
    snprintf(entry->note, sizeof(entry->note), "%s", note);
    renew_annotation_nonce(entry);
    if (!save(marks)) return 0;
    *entry = previous;
    return -1;
}

static int add_entry(kl_annotations *marks, kl_core_reader *reader, const char *chapter,
                     size_t start, size_t end, const char *note) {
    if (start > end || end > reader->length || end - start >= KL_ANNOTATION_QUOTE ||
        !kl_core_utf8_boundary(reader->text, reader->length, start) ||
        !kl_core_utf8_boundary(reader->text, reader->length, end) || !marks->writable) return -1;
    int bookmark = start == end;
    kl_text_view original = kl_reader_original(reader);
    start = kl_text_to_original(reader, start, KL_TEXT_START);
    end = bookmark ? start : kl_text_to_original(reader, end, KL_TEXT_END);
    if (start == SIZE_MAX || end == SIZE_MAX || end < start || (!bookmark && end == start) ||
        end - start >= KL_ANNOTATION_QUOTE) return -1;
    for (size_t i = 0; start < end && i < marks->count; i++) {
        kl_annotation *entry = &marks->entries[i];
        if (!matches(entry, chapter) || entry->start == entry->end) continue;
        kl_passage existing = original_range(entry, original);
        if (existing.start != start || existing.end != end) continue;
        return note ? set_note(marks, entry, note) : 0;
    }
    if (reserve_entry(marks)) return -1;
    kl_annotation entry = {.start=start, .end=end, .document=original.hash};
    renew_annotation_nonce(&entry);
    entry.chapter = strdup(chapter ? chapter : "");
    if (!entry.chapter) return -1;
    size_t limit = end;
    if (start == end) {
        limit = original.length - start > 96 ? start + 96 : original.length;
        while (!kl_core_utf8_boundary(original.text, original.length, limit)) limit--;
    }
    memcpy(entry.quote, original.text + start, limit - start);
    capture_anchor(&entry, original, limit - start);
    if (note) snprintf(entry.note, sizeof(entry.note), "%s", note);
    marks->entries[marks->count++] = entry;
    if (save(marks)) {
        marks->count--;
        free(entry.chapter);
        return -1;
    }
    return 0;
}

int kl_annotations_toggle_bookmark(kl_annotations *marks, kl_core_reader *reader, const char *chapter) {
    if (!marks->writable) return -1;
    size_t found = bookmark_at(marks, reader, chapter);
    if (found != SIZE_MAX) return remove_entry(marks, found);
    size_t anchor = reader->layout.pages[reader->page].start;
    return add_entry(marks, reader, chapter, anchor, anchor, NULL);
}

static int visible_range(const kl_annotation *entry, kl_core_reader *reader, const char *chapter,
                         kl_core_selection *range) {
    if (entry->start == entry->end || !matches(entry, chapter)) return 0;
    kl_text_view original = kl_reader_original(reader);
    kl_passage hit = original_range(entry, original);
    if (hit.start == SIZE_MAX || hit.end > original.length) return 0;
    size_t start = kl_text_to_display(reader, hit.start, KL_TEXT_START);
    size_t end = kl_text_to_display(reader, hit.end, KL_TEXT_END);
    if (start == SIZE_MAX || end == SIZE_MAX || start >= end) return 0;
    *range = (kl_core_selection){start, end, reader->page, reader->document_hash, 1};
    const kl_core_text_page *page = &reader->layout.pages[reader->page];
    return range->start < page->next && range->end > page->start;
}

int kl_annotations_draw_ink(const kl_annotations *marks, kl_core_reader *reader, const char *chapter,
                            uint8_t *canvas, int stride) {
    painter p = {canvas, reader->width, reader->height, stride, reader->chrome};
    size_t lines = reader->layout.pages[reader->page].line_count;
    kl_core_selection_box *boxes = NULL;
    for (size_t i = 0; i < marks->count; i++) {
        kl_core_selection range;
        if (!visible_range(&marks->entries[i], reader, chapter, &range)) continue;
        if (!boxes) boxes = calloc(lines ? lines : 1, sizeof(*boxes));
        if (!boxes) return -1;
        kl_core_selection_box first, last;
        size_t count;
        if (kl_core_selection_geometry(reader, &range, boxes, lines, &count, &first, &last)) continue;
        for (size_t j = 0; j < count; j++)
            fill(&p, (kl_core_ui_box){boxes[j].x, boxes[j].y + boxes[j].h - 2, boxes[j].w, 2}, 90);
    }
    free(boxes);
    return 0;
}

int kl_annotations_select(kl_annotations *marks, kl_core_reader *reader, int x, int y) {
    if (kl_core_selection_initial_word(reader, x, y, &marks->selection)) return 0;
    marks->from_list = 0;
    marks->view = KL_MARKS_SELECT;
    marks->notice = NULL;
    marks->selection_notice = 0;
    return 1;
}

int kl_annotations_pick(kl_annotations *marks, kl_core_reader *reader, const char *chapter, int x, int y) {
    size_t from, to;
    if (kl_core_selection_hit(reader, x, y, &from, &to)) return 0;
    for (size_t i = marks->count; i > 0; i--) {
        kl_core_selection range;
        if (!visible_range(&marks->entries[i-1], reader, chapter, &range) ||
            from < range.start || to > range.end) continue;
        marks->from_list = 0;
        marks->detail_page = 0;
        marks->item = i - 1;
        marks->view = KL_MARKS_ITEM;
        marks->notice = NULL;
        return 1;
    }
    return 0;
}

static int contains(kl_core_ui_box box, int x, int y) {
    return x >= box.x && y >= box.y && x < box.x + box.w && y < box.y + box.h;
}

static kl_core_ui_box selection_menu(const kl_annotations *marks, kl_core_reader *reader, int *tip_x, int *tip_side);

int kl_annotations_handle(const kl_annotations *marks, kl_core_reader *reader, int x, int y, int *dx, int *dy) {
    if (marks->view != KL_MARKS_SELECT) return 0;
    kl_core_selection_box handles[2];
    size_t count;
    if (kl_core_selection_geometry(reader, &marks->selection, NULL, 0, &count, &handles[0], &handles[1])) return 0;
    int radius = kl_core_ui_unit(reader->width, 42), best = 0, nearest = 0;
    for (int i = 0; i < 2; i++) {
        kl_core_selection_box box = handles[i];
        if (!box.w || !box.h) continue;
        int horizontal = x - box.x - box.w / 2, vertical = y - box.y - box.h / 2;
        if (abs(horizontal) > radius || abs(vertical) > radius) continue;
        int distance = horizontal * horizontal + vertical * vertical;
        if (best && distance >= nearest) continue;
        best = i + 1;
        nearest = distance;
        *dx = box.x + (i == 0 ? box.w : 0) - x;
        *dy = box.y - 3 - y;
    }
    int tip, side;
    if (best && contains(selection_menu(marks, reader, &tip, &side), x, y)) return 0;
    return best;
}

int kl_annotations_drag(kl_annotations *marks, kl_core_reader *reader, int handle, const kl_core_selection *word, int x, int y) {
    kl_core_selection selection = word->active ? *word : marks->selection;
    if (word->active) {
        /* Keep the original word selected while the finger moves to either side. */
        kl_core_selection_drag_update(reader, &selection, 0, x, y);
        if (selection.end <= word->end) {
            selection = *word;
            kl_core_selection_drag_update(reader, &selection, 1, x, y);
            if (selection.start > word->start) selection = *word;
        }
    } else if (kl_core_selection_drag_update(reader, &selection, handle == 1, x, y) <= 0) return 0;
    if (selection.end - selection.start >= KL_ANNOTATION_QUOTE ||
        (selection.start == marks->selection.start && selection.end == marks->selection.end)) return 0;
    marks->selection = selection;
    marks->notice = NULL;
    return 1;
}

int kl_annotations_turn(kl_annotations *marks, kl_core_reader *reader, int direction, int handle) {
    kl_core_selection selection = marks->selection;
    size_t page = reader->page, anchor = reader->anchor;
    if (kl_core_selection_turn(reader, &selection, direction, handle == 1) <= 0) return 0;
    if (selection.end - selection.start >= KL_ANNOTATION_QUOTE) {
        reader->page = page;
        reader->anchor = anchor;
        return 0;
    }
    marks->selection = selection;
    marks->notice = NULL;
    printf("reader selection page=%zu\n", reader->page + 1);
    return 1;
}

void kl_annotations_list(kl_annotations *marks) {
    marks->choosing_format = 0;
    marks->export_notice = NULL;
    marks->view = KL_MARKS_LIST;
    marks->from_list = 1;
    marks->results_dirty = 1;
    marks->notice = marks->writable || marks->damaged_original ? NULL : "标记存储不可用";
}

typedef struct {
    kl_core_ui_box panel, title, close, rows, previous, next, page, quote, note, buttons[3];
    kl_core_ui_box tabs[KL_MARK_KINDS], field, clear, detail, export, markdown;
    size_t row_count;
    int row_height, unit;
} marks_layout;

enum { SELECT_LINE, SELECT_NOTE, SELECT_DICTIONARY, SELECT_FIND, SELECT_COPY, SELECT_COUNT };

static kl_core_ui_box selection_menu(const kl_annotations *marks, kl_core_reader *reader, int *tip_x, int *tip_side) {
    kl_core_selection_box start, end;
    size_t count;
    *tip_side = 0;
    if (kl_core_selection_geometry(reader, &marks->selection, NULL, 0, &count, &start, &end)) return (kl_core_ui_box){0};
    const kl_core_text_page *page = &reader->layout.pages[reader->page];
    int first = reader->height, last = 0;
    for (size_t i = page->first_line; i < page->first_line + page->line_count; i++) {
        const kl_core_text_line *line = &reader->layout.lines[i];
        if (line->end <= marks->selection.start || line->start >= marks->selection.end) continue;
        int y = reader->top + line->y;
        if (first > y) first = y;
        if (last < y + line->height) last = y + line->height;
    }
    if (last < end.y + end.h) last = end.y + end.h;
    if (last < start.y + start.h) last = start.y + start.h;
    int unit = reader->width < reader->height ? reader->width : reader->height;
    int width = kl_core_ui_unit(unit, SELECT_COUNT * 136), height = kl_core_ui_unit(unit, 74), gap = kl_core_ui_unit(unit, 18);
    int edge = kl_core_ui_unit(unit, 24), anchor = (start.x + start.w + end.x) / 2;
    int x = anchor - width / 2;
    if (x < edge) x = edge;
    if (x + width > reader->width - edge) x = reader->width - edge - width;
    int y = first - gap - height, bottom = reader->height - reader->bottom;
    if (y >= reader->top) *tip_side = 1;
    else if (last + gap + height <= bottom) { y = last + gap; *tip_side = -1; }
    else y = end.h && end.y < reader->height / 2 ? bottom - height : reader->top;
    *tip_x = anchor < x + edge ? x + edge : anchor > x + width - edge ? x + width - edge : anchor;
    return (kl_core_ui_box){x, y, width, height};
}

static kl_core_ui_box selection_button(kl_core_ui_box menu, int i) {
    int start = menu.w * i / SELECT_COUNT, end = menu.w * (i + 1) / SELECT_COUNT;
    return (kl_core_ui_box){menu.x + start, menu.y, end - start, menu.h};
}

typedef struct { int x0, y0, x1, y1; } selection_icon_line;

static int draw_selection_action(painter *p, kl_core_ui_box button, int action, const char *notice) {
    static const struct {
        const char *caption;
        selection_icon_line lines[11];
        size_t count;
    } actions[] = {
        [SELECT_LINE] = {"划线", {{5, 15, 12, 3}, {12, 3, 19, 15}, {8, 11, 16, 11}, {3, 21, 21, 21}}, 4},
        [SELECT_NOTE] = {"笔记", {{4, 20, 5, 14}, {5, 14, 16, 3}, {16, 3, 21, 8}, {21, 8, 10, 19},
                 {10, 19, 4, 20}, {13, 6, 18, 11}}, 6},
        [SELECT_DICTIONARY] = {"词典", {{3, 5, 3, 18}, {21, 5, 21, 18}, {3, 5, 7, 4}, {7, 4, 12, 7},
                 {12, 7, 17, 4}, {17, 4, 21, 5}, {3, 18, 7, 17}, {7, 17, 12, 20},
                 {21, 18, 17, 17}, {17, 17, 12, 20}, {12, 7, 12, 20}}, 11},
        [SELECT_FIND] = {"查找", {{15, 15, 22, 22}}, 1},
        [SELECT_COPY] = {"复制", {{8, 8, 21, 8}, {21, 8, 21, 22}, {21, 22, 8, 22}, {8, 22, 8, 8},
                         {5, 16, 3, 16}, {3, 16, 3, 3}, {3, 3, 16, 3}, {16, 3, 16, 5}}, 8},
    };
    if (notice) return kl_ellipsized_label(p, button, notice, 1, 22);
    const char *caption = actions[action].caption;
    int width = 0;
    for (size_t at = 0, length = strlen(caption); at < length;) {
        uint32_t codepoint;
        if (kl_core_utf8_next(caption, length, &at, &codepoint)) return -1;
        int advance = kl_core_font_advance(p->font, codepoint);
        if (advance < 0) return -1;
        width += advance;
    }
    int size = button.h * 28 / 74, gap = button.h * 10 / 74;
    int inset = (button.w - size - gap - width) / 2;
    if (inset < 0) return label(p, button, caption, 1, 22);
    int x = button.x + inset, y = button.y + (button.h - size) / 2;
    int thickness = (size + 6) / 12;
    if (thickness < 1) thickness = 1;
    if (action == SELECT_FIND) {
        int d = 3 * size / 4, inner = d - 2 * thickness;
        rounded(p, (kl_core_ui_box){x, y, d, d}, d/2, 22);
        rounded(p, (kl_core_ui_box){x + thickness, y + thickness, inner, inner}, inner/2, 255);
    }
    for (size_t i = 0; i < actions[action].count; i++) {
        selection_icon_line line = actions[action].lines[i];
        stroke(p, x + line.x0 * size / 24, y + line.y0 * size / 24,
               x + line.x1 * size / 24, y + line.y1 * size / 24, 22, thickness);
    }
    return label(p, (kl_core_ui_box){x + size + gap, button.y, width, button.h}, caption, 0, 22);
}

static int draw_selection_menu(painter *p, const kl_annotations *marks, kl_core_reader *reader) {
    int tip, side;
    kl_core_ui_box menu = selection_menu(marks, reader, &tip, &side);
    if (!menu.w) return -1;
    outline(p, menu, menu.h / 4, 62);
    int arrow = menu.h / 8, edge = side > 0 ? menu.y + menu.h - 1 : menu.y;
    if (side) {
        for (int i = 0; i < arrow; i++)
            fill(p, (kl_core_ui_box){tip - arrow + i, edge + side*i, 2*(arrow - i) + 1, 1}, 255);
        stroke(p, tip - arrow, edge, tip, edge + side*arrow, 62, 2);
        stroke(p, tip + arrow, edge, tip, edge + side*arrow, 62, 2);
    }
    for (int i = 0; i < SELECT_COUNT; i++) {
        kl_core_ui_box button = selection_button(menu, i);
        if (i) fill(p, (kl_core_ui_box){button.x, menu.y + menu.h / 4, 1, menu.h / 2}, 206);
        if (draw_selection_action(p, button, i, i == marks->selection_notice ? marks->notice : NULL)) return -1;
    }
    return 0;
}

static marks_layout arrange(const kl_annotations *marks, const kl_core_reader *reader) {
    int w = reader->width, h = reader->height, unit = w < h ? w : h;
    int margin = kl_core_ui_unit(unit, 45), button = kl_core_ui_unit(unit, 78), gap = kl_core_ui_unit(unit, 15);
    int top = h / 3, footer = h - button - gap, inner = w - 2 * margin;
    int list = marks->view == KL_MARKS_LIST || marks->view == KL_MARKS_SEARCH;
    if (list || (marks->from_list && marks->view != KL_MARKS_EDIT)) top = 0;
    if (marks->view == KL_MARKS_RECOVER) top = h - 5 * button - 4 * gap;
    kl_core_text_keyboard_layout keyboard;
    if (marks->view == KL_MARKS_EDIT && marks->keyboard &&
        !kl_core_text_keyboard_geometry(&marks->input, w, h, &keyboard)) {
        footer = keyboard.panel.y;
        top = footer - 3 * button - 3 * gap;
    }
    if (top < 0) top = 0;
    int start = top + 3 * button + 4 * gap;
    int available = footer - start - gap;
    int rows = available / kl_core_ui_unit(unit, 158);
    if (rows < 1) rows = 1;
    int row_height = available / rows;
    int pager = list ? footer : footer - button - gap;
    marks_layout layout = {
        .panel = {0, top, w, h - top},
        .title = {margin, top, inner - 2 * button, button},
        .close = {w - margin - 2 * button, top + gap / 2, 2 * button, button - gap},
        .export = {w - margin - 4*button - gap, top + gap/2, 2*button, button - gap},
        .markdown = {w - margin - 7*button - 2*gap, top + gap/2, 3*button, button - gap},
        .unit = unit, .row_count = (size_t)rows,
        .field = {margin, top + 2 * button + 3 * gap, inner - gap - 2 * button, button},
        .clear = {w - margin - 2 * button, top + 2 * button + 3 * gap, 2 * button, button},
        .rows = {margin, start, inner, row_height * rows},
        .detail = {margin, top + button + gap, inner, pager - top - button - 2 * gap},
        .row_height = row_height,
        .previous = {margin, pager, inner/3, button},
        .page = {margin + inner/3, pager, inner/3, button},
        .next = {margin + 2*inner/3, pager, inner/3, button},
        .quote = {margin, top + button + gap, inner, button},
        .note = {margin, top + 2*button + gap, inner, footer - top - 2*button - 2*gap},
    };
    for (int i = 0; i < KL_MARK_KINDS; ++i) {
        int left = (inner + gap) * i / KL_MARK_KINDS;
        int right = (inner + gap) * (i + 1) / KL_MARK_KINDS;
        layout.tabs[i] = (kl_core_ui_box){margin + left, top + button + 2 * gap, right - left - gap, button};
    }
    for (int i = 0; i < 3; i++)
        layout.buttons[i] = (kl_core_ui_box){margin + i*inner/3 + gap/2, footer, inner/3 - gap, button};
    return layout;
}

int kl_annotations_panel_top(const kl_annotations *marks, const kl_core_reader *reader) {
    if (marks->view == KL_MARKS_SELECT) return 0;
    int top = arrange(marks, reader).panel.y;
    return top ? kl_reader_overlay_top(reader, top) : 0;
}

static int button(painter *p, kl_core_ui_box box, const char *caption) {
    outline(p, box, box.h/2, 176);
    return label(p, box, caption, 1, 22);
}

static const char *const kind_names[] = {"全部", "书签", "划线", "笔记"};

static kl_mark_kind mark_kind(const kl_annotation *entry) {
    return entry->start == entry->end ? KL_MARK_BOOKMARK : entry->note[0] ? KL_MARK_NOTE : KL_MARK_LINE;
}

static const char *mark_chapter(const kl_book *book, const kl_annotation *entry) {
    size_t at = book ? kl_book_find_chapter(book, entry->chapter) : SIZE_MAX;
    return at == SIZE_MAX ? "" : kl_chapter_label(&book->chapters[at]);
}

static int url_order(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* Scan chapter names once per committed query. Never keep chapter pointers across a TOC refresh. */
static void filter_list(kl_annotations *marks, const kl_book *book) {
    kl_match_pattern query;
    if (kl_match_prepare(&query, marks->query)) query.length = 0;
    const char **urls = NULL;
    size_t found = 0;
    if (query.length && book && book->count) {
        urls = calloc(book->count, 2 * sizeof(*urls));
        if (urls) {
            for (size_t i = 0; i < book->count; i++) {
                const kl_chapter *chapter = &book->chapters[i];
                if (!kl_match_contains(&query, kl_chapter_label(chapter))) continue;
                urls[found++] = chapter->url;
                if (chapter->opening_url) urls[found++] = chapter->opening_url;
            }
            qsort(urls, found, sizeof(*urls), url_order);
        }
    }
    memset(marks->totals, 0, sizeof(marks->totals));
    for (size_t i = marks->count; i > 0; --i) {
        const kl_annotation *entry = &marks->entries[i-1];
        if (query.length && !kl_match_contains(&query, entry->quote) && !kl_match_contains(&query, entry->note) &&
            !(urls ? bsearch(&entry->chapter, urls, found, sizeof(*urls), url_order) != NULL :
                     kl_match_contains(&query, mark_chapter(book, entry)))) continue;
        marks->results[marks->totals[KL_MARK_ALL]++] = (uint16_t)(i-1);
        marks->totals[mark_kind(entry)]++;
    }
    free(urls);
    marks->results_dirty = 0;
}

typedef struct {
    size_t chapter;
    const kl_annotation *entry;
} export_item;

static int reading_order(const void *a, const void *b) {
    const export_item *x = a, *y = b;
    if (x->chapter != y->chapter) return x->chapter < y->chapter ? -1 : 1;
    if (x->entry->start != y->entry->start) return x->entry->start < y->entry->start ? -1 : 1;
    return (x->entry > y->entry) - (x->entry < y->entry);
}

static void export_text(FILE *file, const char *value, const char *prefix, int markdown) {
    fputs(prefix, file);
    for (const char *p = value; *p; p++) {
        if (*p == '\n' || *p == '\r') {
            if (*p == '\r' && p[1] == '\n') p++;
            fputc('\n', file);
            if (markdown && *prefix == '>') fputs(prefix, file);
        } else {
            if (markdown && strchr("\\`*_[]<>!#|~&", *p)) fputc('\\', file);
            fputc(*p, file);
        }
    }
    fputs("\n\n", file);
}

// Export the committed filter across all pages. Never include internal IDs, source URLs or sync fields.
int kl_annotations_export(kl_annotations *marks, const kl_book *book, const char *inbox, int markdown) {
    if (marks->results_dirty) filter_list(marks, book);
    size_t count = marks->totals[marks->filter];
    if (!count || !inbox || inbox[0] != '/') return -1;
    const char *title = book && book->reading_name[0] ? book->reading_name : "阅读笔记";
    char directory[1024], stem[104], temp[1080], path[1200];
    size_t parent = strlen(inbox);
    while (parent && inbox[parent - 1] == '/') parent--;
    while (parent && inbox[parent - 1] != '/') parent--;
    if (parent < 2) return -1;
    if (parent > sizeof(directory) - 12) return -1;
    snprintf(directory, sizeof(directory), "%.*s/exports", (int)parent - 1, inbox);
    if (mkdir(directory, 0700) && errno != EEXIST) return -1;
    size_t len = 0;
    while (title[len] && len < 96) {
        unsigned char c = (unsigned char)title[len];
        stem[len++] = c < 32 || strchr("/\\:*?\"<>|.", c) ? '_' : (char)c;
    }
    while (len && ((unsigned char)title[len] & 0xc0) == 0x80) len--;
    stem[len] = 0;

    export_item *items = calloc(count, sizeof(*items));
    if (!items) return -1;
    size_t used = 0;
    for (size_t i = 0; i < marks->totals[KL_MARK_ALL] && used < count; i++) {
        const kl_annotation *entry = &marks->entries[marks->results[i]];
        if (marks->filter && mark_kind(entry) != marks->filter) continue;
        size_t chapter = book ? kl_book_find_chapter(book, entry->chapter) : SIZE_MAX;
        items[used++] = (export_item){chapter, entry};
    }
    if (used != count) { free(items); return -1; }
    qsort(items, count, sizeof(*items), reading_order);
    snprintf(temp, sizeof(temp), "%s/.notes-XXXXXX", directory);
    int fd = mkstemp(temp);
    FILE *file = fd < 0 ? NULL : fdopen(fd, "w");
    if (!file) {
        if (fd >= 0) { close(fd); unlink(temp); }
        free(items);
        return -1;
    }
    export_text(file, title, markdown ? "# " : "", markdown);
    fprintf(file, "%s · %zu 条\n\n", kind_names[marks->filter], count);
    for (size_t i = 0; i < count; i++) {
        const kl_annotation *entry = items[i].entry;
        if (!i || items[i].chapter != items[i-1].chapter) {
            const char *name = items[i].chapter == SIZE_MAX ? "其他摘录" : kl_chapter_label(&book->chapters[items[i].chapter]);
            export_text(file, name, markdown ? "## " : "", markdown);
        }
        fprintf(file, "%s%zu · %s\n\n", markdown ? "### " : "", i+1, kind_names[mark_kind(entry)]);
        if (*entry->quote) export_text(file, entry->quote, markdown ? "> " : "", markdown);
        if (*entry->note) export_text(file, entry->note, "笔记　", markdown);
    }
    free(items);
    int failed = ferror(file) || fflush(file) || fsync(fd);
    if (fclose(file)) failed = 1;
    // Reserve a fresh name even on filesystems without hard links (Kindle USB storage).
    for (unsigned i = 1; !failed && i <= 9999; i++) {
        const char *ext = markdown ? "md" : "txt";
        snprintf(path, sizeof(path), "%s/%s-阅读笔记-%u.%s", directory, stem, i, ext);
        int reserve = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (reserve < 0) {
            if (errno == EEXIST) continue;
            break;
        }
        close(reserve);
        if (!rename(temp, path)) return 0;
        unlink(path);
        break;
    }
    unlink(temp);
    return -1;
}

static size_t list_item(const kl_annotations *marks, size_t row) {
    for (size_t i = 0; i < marks->totals[KL_MARK_ALL]; i++) {
        size_t id = marks->results[i];
        if (id >= marks->count) continue;
        if (marks->filter && mark_kind(&marks->entries[id]) != marks->filter) continue;
        if (!row--) return id;
    }
    return SIZE_MAX;
}

static size_t list_pages(const kl_annotations *marks, const marks_layout *layout) {
    size_t count = marks->totals[marks->filter];
    return count ? (count - 1) / layout->row_count + 1 : 1;
}

static int draw_pager(painter *p, const marks_layout *layout, const char *notice, size_t page, size_t pages) {
    char count[48];
    snprintf(count, sizeof(count), "%zu / %zu", page + 1, pages);
    return (page && button(p, layout->previous, "‹ 上一页")) ||
           label(p, layout->page, notice ? notice : count, 1, 65) ||
           (page + 1 < pages && button(p, layout->next, "下一页 ›"));
}

/* Keep the match in view, even when it is near the end of a long selection. */
static int preview_label(painter *p, kl_core_ui_box box, const char *text, const kl_match_pattern *q, uint8_t ink) {
    char line[KL_CORE_SELECTION_QUOTE_BYTES + 4];
    size_t at = q && q->length ? kl_match_end(q, text) : SIZE_MAX;
    if (at == SIZE_MAX) at = 0;
    for (size_t n = 0; at && q && n < q->length + 5; n++) {
        do { at--; } while (at && ((unsigned char)text[at] & 0xc0) == 0x80);
    }
    size_t len = at ? 3 : 0;
    if (at) memcpy(line, "…", 3);
    for (; text[at] && len < sizeof(line) - 1; ++at) {
        char c = text[at];
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        if (c == ' ' && (!len || line[len - 1] == ' ')) continue;
        line[len++] = c;
    }
    line[len] = 0;
    return kl_ellipsized_label(p, box, line, 0, ink);
}

static int draw_list(kl_annotations *marks, painter *p, const marks_layout *g, const kl_book *book) {
    int searching = marks->view == KL_MARKS_SEARCH;
    if (marks->results_dirty) filter_list(marks, book);
    size_t count = marks->totals[marks->filter];
    int choosing = marks->choosing_format;
    int recover = marks->damaged_original && !searching && !choosing;
    char caption[64];
    snprintf(caption, sizeof(caption), "导出 %zu 条", count);
    kl_core_ui_box title = g->title;
    if (recover) {
        if (marks->incomplete) snprintf(caption, sizeof(caption), "文件不完整 · 只读预览");
        else snprintf(caption, sizeof(caption), "异常 %zu 条 · 只读预览", marks->invalid_entries);
    }
    title.w = (choosing || recover ? g->markdown.x : g->export.x) - title.x - 8;
    const char *heading = choosing ? caption : marks->export_notice ? marks->export_notice : recover ? caption : "阅读笔记";
    if (kl_core_font_size(p->font, kl_core_ui_text_size(g->unit, choosing || recover || marks->export_notice ? 30 : 40)) ||
        kl_ellipsized_label(p, title, heading, 0, 22) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(g->unit, 30)) ||
        (choosing && button(p, g->markdown, "Markdown")) ||
        (recover && button(p, g->markdown, "恢复")) ||
        (!searching && count && button(p, g->export, choosing ? "TXT" : "导出")) ||
        button(p, g->close, searching || choosing ? "取消" : "关闭")) return -1;
    for (int i = 0; i < KL_MARK_KINDS; ++i) {
        char caption[48];
        snprintf(caption, sizeof(caption), "%s %zu", kind_names[i], marks->totals[i]);
        int selected = i == (int)marks->filter;
        rounded(p, g->tabs[i], g->tabs[i].h / 5, selected ? 26 : 239);
        if (label(p, g->tabs[i], caption, 1, selected ? 255 : 26)) return -1;
    }
    const char *query = searching ? marks->input.text : marks->query;
    kl_core_ui_box field = g->field;
    outline(p, field, field.h / 5, searching ? 30 : 174);
    int pad = kl_core_ui_unit(g->unit, 22);
    field.x += pad;
    field.w -= 2 * pad;
    if ((*query ? kl_input_label(p, field, query) : label(p, field, "查找摘录、笔记或章节名", 0, 95)) ||
        button(p, g->clear, *query || searching ? "清空" : "查找")) return -1;
    if (searching) {
        kl_core_ui_box feedback = g->rows;
        feedback.h = g->field.h;
        if (label(p, feedback, marks->notice ? marks->notice : "按「查找」查看结果", 0, 87)) return -1;
        return kl_core_text_keyboard_render(&marks->input, p->font, p->c, p->w, p->h, p->s, "查找");
    }
    size_t pages = list_pages(marks, g);
    if (marks->list_page >= pages) marks->list_page = pages - 1;
    if (!marks->totals[marks->filter]) {
        const char *empty[] = {"还没有书签、划线或笔记", "还没有书签", "还没有划线", "还没有笔记"};
        return label(p, g->rows, marks->notice ? marks->notice :
            *query ? "没有匹配的内容" : empty[marks->filter], 1, 83);
    }
    kl_match_pattern pattern;
    if (kl_match_prepare(&pattern, query)) pattern.length = 0;
    for (size_t row = 0; row < g->row_count; row++) {
        size_t id = list_item(marks, marks->list_page * g->row_count + row);
        if (id == SIZE_MAX) break;
        const kl_annotation *entry = &marks->entries[id];
        int y = g->rows.y + (int)row * g->row_height;
        int line = kl_core_ui_unit(g->unit, 44);
        int top = y + (g->row_height - line * (entry->note[0] ? 3 : 2)) / 2;
        int tag = kl_core_ui_unit(g->unit, 90);
        kl_core_ui_box badge = {g->rows.x, top, tag, line};
        kl_core_ui_box heading = {badge.x + tag + pad, top, g->rows.w - tag - pad, line};
        kl_core_ui_box preview = {g->rows.x, top + line, g->rows.w, line};
        fill(p, (kl_core_ui_box){g->rows.x, y, g->rows.w, 1}, 213);
        rounded(p, badge, line / 6, 237);
        if (kl_core_font_size(p->font, kl_core_ui_text_size(g->unit, 28)) ||
            label(p, badge, kind_names[mark_kind(entry)], 1, 38) ||
            preview_label(p, heading, mark_chapter(book, entry), &pattern, 81) ||
            kl_core_font_size(p->font, kl_core_ui_text_size(g->unit, 33)) ||
            preview_label(p, preview, entry->note[0] ? entry->note : entry->quote, &pattern, 12)) return -1;
        if (entry->note[0]) {
            preview.y += line;
            if (kl_core_font_size(p->font, kl_core_ui_text_size(g->unit, 29)) ||
                preview_label(p, preview, entry->quote, &pattern, 87)) return -1;
        }
    }
    return kl_core_font_size(p->font, kl_core_ui_text_size(g->unit, 30)) ||
           draw_pager(p, g, marks->notice, marks->list_page, pages);
}

static int draw_item(kl_annotations *marks, painter *p, const marks_layout *g, const kl_book *book) {
    if (marks->item >= marks->count) return -1;
    const kl_annotation *entry = &marks->entries[marks->item];
    const char *kind = kind_names[mark_kind(entry)];
    char title[336], text[KL_ANNOTATION_QUOTE + KL_CORE_TEXT_INPUT_MAX_BYTES + 40];
    const char *name = mark_chapter(book, entry);
    snprintf(title, sizeof(title), "%s%s%s", kind, *name ? " · " : "", name);
    if (entry->note[0]) snprintf(text, sizeof(text), "%s\n\n原文摘录\n%s", entry->note, entry->quote);
    else snprintf(text, sizeof(text), "%s", entry->quote[0] ? entry->quote : "书签所在位置暂无文字");
    if (kl_ellipsized_label(p, g->title, marks->notice ? marks->notice : title, 0, 22) ||
        button(p, g->close, marks->from_list ? "返回" : "关闭") ||
        kl_core_font_size(p->font, kl_core_ui_text_size(g->unit, 34)) ||
        kl_reader_draw_text_page(p, g->detail, text, &marks->detail_page, &marks->detail_pages) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(g->unit, 30))) return -1;
    if (marks->view == KL_MARKS_DELETE) {
        kl_core_ui_box prompt = g->previous;
        prompt.w = g->detail.w;
        rounded(p, g->buttons[0], g->buttons[0].h/2, 25);
        int can_keep = entry->note[0] && entry->end != entry->start;
        return label(p, prompt, can_keep ? "删除笔记时要保留划线吗？" :
                     entry->start == entry->end ? "删除这个书签？" : "删除这条划线？", 1, 22) ||
               label(p, g->buttons[0], can_keep ? "只删笔记" : "确认删除", 1, 255) ||
               (can_keep && button(p, g->buttons[1], "连同划线删除")) ||
               button(p, g->buttons[2], "取消");
    }
    if ((marks->detail_pages > 1 && draw_pager(p, g, NULL, marks->detail_page, marks->detail_pages)) ||
        button(p, g->buttons[0], "前往正文")) return -1;
    if (!marks->writable) return label(p, g->buttons[2], "只读预览", 1, 22);
    return
           (entry->end != entry->start && button(p, g->buttons[1], entry->note[0] ? "编辑笔记" : "写笔记")) ||
           button(p, g->buttons[2], "删除");
}

static int draw_recovery(const kl_annotations *marks, painter *p, const marks_layout *g) {
    char summary[128];
    snprintf(summary, sizeof(summary), "将恢复本书全部 %zu 条可读标注。", marks->count);
    kl_core_ui_box line = g->quote;
    if (kl_core_font_size(p->font, kl_core_ui_text_size(g->unit, 38)) ||
        label(p, g->title, "恢复阅读笔记", 0, 22) ||
        kl_core_font_size(p->font, kl_core_ui_text_size(g->unit, 30)) ||
        label(p, line, summary, 0, 22)) return -1;
    line.y += line.h;
    if (label(p, line, "原件会先备份到同一目录。", 0, 22)) return -1;
    line.y += line.h;
    if (label(p, line, "无法读取的内容仅保留在备份中。", 0, 22)) return -1;
    rounded(p, g->buttons[2], g->buttons[2].h / 2, 25);
    return button(p, g->buttons[0], "取消") ||
           label(p, g->buttons[2], "备份并恢复", 1, 255);
}

int kl_annotations_draw(kl_annotations *marks, kl_core_reader *reader, kl_core_eink *display, const kl_book *book) {
    painter p = {kl_core_eink_draw_page(display), reader->width, reader->height, (int)display->line_length, reader->chrome};
    marks_layout layout = arrange(marks, reader);
    unsigned old = kl_core_font_current_size(p.font);
    int result = -1;
    if (!p.c) return -1;
    if (marks->view != KL_MARKS_SELECT) {
        int panel_top = kl_annotations_panel_top(marks, reader);
        fill(&p, (kl_core_ui_box){0, panel_top, p.w, p.h-panel_top}, 255);
        fill(&p, (kl_core_ui_box){0, layout.panel.y, p.w, 1}, 190);
    }
    if (kl_core_font_size(p.font, kl_core_ui_text_size(layout.unit, 30))) goto done;
    switch (marks->view) {
    case KL_MARKS_RECOVER:
        result = draw_recovery(marks, &p, &layout);
        break;
    case KL_MARKS_SELECT:
        result = kl_core_selection_draw(reader, &marks->selection, p.c, p.s) || draw_selection_menu(&p, marks, reader);
        break;
    case KL_MARKS_LIST:
    case KL_MARKS_SEARCH:
        result = draw_list(marks, &p, &layout, book);
        break;
    case KL_MARKS_EDIT: {
        char quote[KL_CORE_SELECTION_QUOTE_BYTES];
        const char *preview = marks->item < marks->count ? marks->entries[marks->item].quote : quote;
        if (preview == quote && kl_core_selection_text(reader, &marks->selection, quote)) goto done;
        outline(&p, layout.note, kl_core_ui_unit(p.w, 12), 186);
        kl_core_ui_box note = layout.note;
        int inset = kl_core_ui_unit(p.w, 15);
        note.x += inset; note.w -= 2*inset;
        result = label(&p, layout.title, marks->notice ? marks->notice : "笔记", 0, 22) ||
                 button(&p, layout.close, "取消") ||
                 preview_label(&p, layout.quote, preview, NULL, 83) ||
                 kl_input_label(&p, note, kl_core_text_input_query(&marks->input)) ||
                 (marks->keyboard ?
                  kl_core_text_keyboard_render(&marks->input, p.font, p.c, p.w, p.h, p.s, "保存笔记") :
                  button(&p, layout.buttons[2], "保存笔记"));
        break;
    }
    case KL_MARKS_ITEM:
    case KL_MARKS_DELETE:
        result = draw_item(marks, &p, &layout, book);
        break;
    }
done:
    return kl_core_font_size(p.font, old) || result ? -1 : 0;
}

kl_marks_action kl_annotations_back(kl_annotations *marks) {
    if (marks->choosing_format) {
        marks->choosing_format = 0;
        return KL_MARKS_DRAW;
    }
    marks->notice = NULL;
    switch (marks->view) {
    case KL_MARKS_RECOVER:
    case KL_MARKS_SEARCH: marks->view = KL_MARKS_LIST; break;
    case KL_MARKS_EDIT:
        marks->view = marks->item < marks->count ? KL_MARKS_ITEM : KL_MARKS_SELECT;
        break;
    case KL_MARKS_DELETE: marks->view = KL_MARKS_ITEM; break;
    case KL_MARKS_ITEM:
        if (!marks->from_list) return KL_MARKS_CLOSE;
        marks->view = KL_MARKS_LIST;
        break;
    default: return KL_MARKS_CLOSE;
    }
    return KL_MARKS_DRAW;
}

static void set_query(kl_annotations *marks, const char *query) {
    query += strspn(query, " ");
    size_t len = strlen(query);
    while (len && query[len - 1] == ' ') len--;
    if (len > KL_CORE_TEXT_INPUT_MAX_BYTES) return;
    memcpy(marks->query, query, len);
    marks->query[len] = 0;
    marks->results_dirty = 1;
    marks->list_page = 0;
    marks->view = KL_MARKS_LIST;
    marks->notice = NULL;
}

static kl_marks_action edit_tap(kl_annotations *marks, kl_core_reader *reader, const char *chapter,
                               const marks_layout *layout, int x, int y) {
    if (contains(layout->close, x, y)) return kl_annotations_back(marks);
    int searching = marks->view == KL_MARKS_SEARCH;
    if (searching && contains(layout->clear, x, y)) {
        kl_core_text_input_clear(&marks->input);
        return KL_MARKS_DRAW;
    }
    int had_notice = marks->notice != NULL;
    marks->notice = NULL;
    kl_core_text_input *input = &marks->input;
    kl_core_text_keyboard_action hit;
    if (marks->keyboard) hit = kl_core_text_keyboard_hit(input, reader->width, reader->height, x, y);
    else if (contains(layout->note, x, y)) {
        marks->keyboard = 1;
        return KL_MARKS_DRAW;
    } else if (contains(layout->buttons[2], x, y)) hit = (kl_core_text_keyboard_action){KL_CORE_TEXT_KEYBOARD_SUBMIT, 0};
    else return KL_MARKS_IDLE;
    switch (hit.kind) {
    case KL_CORE_TEXT_KEYBOARD_HIDE:
        if (searching) return kl_annotations_back(marks);
        if (kl_core_text_input_confirm(input) >= 0) marks->keyboard = 0;
        else marks->notice = "请先确认拼音或检查字数";
        break;
    case KL_CORE_TEXT_KEYBOARD_SUBMIT: {
        if (kl_core_text_input_confirm(input) < 0) {
            marks->notice = "请先确认拼音或检查字数";
            break;
        }
        if (searching) {
            set_query(marks, input->text);
            return KL_MARKS_DRAW;
        }
        const char *note = kl_core_text_input_query(input);
        if (!*note) {
            marks->notice = "请输入笔记";
            break;
        }
        int result;
        if (marks->item < marks->count) result = set_note(marks, &marks->entries[marks->item], note);
        else result = add_entry(marks, reader, chapter, marks->selection.start, marks->selection.end, note);
        if (!result) {
            puts("reader annotation=note");
            if (marks->from_list) {
                marks->detail_page = 0;
                marks->view = KL_MARKS_ITEM;
                marks->results_dirty = 1;
                return KL_MARKS_DRAW;
            }
            return KL_MARKS_CLOSE;
        }
        marks->notice = "笔记保存失败";
        break;
    }
    default: {
        int update = kl_core_text_keyboard_edit(input, hit);
        if (!update) return KL_MARKS_IDLE;
        if (update == KL_KEYBOARD_STRIP && !had_notice) return KL_MARKS_STRIP;
        if (update < 0) marks->notice = "请检查拼音或字数";
        break;
    }
    }
    return KL_MARKS_DRAW;
}

kl_marks_action kl_annotations_tap(kl_annotations *marks, kl_core_reader *reader, const char *chapter,
                                    int x, int y, int direction) {
    marks_layout layout = arrange(marks, reader);
    marks->export_notice = NULL;
    if (marks->choosing_format) {
        marks->choosing_format = 0;
        if (contains(layout.markdown, x, y)) return KL_MARKS_EXPORT_MD;
        if (contains(layout.export, x, y)) return KL_MARKS_EXPORT_TXT;
        return KL_MARKS_DRAW;
    }
    if (marks->view == KL_MARKS_LIST || marks->view == KL_MARKS_SEARCH) {
        for (int i = 0; i < KL_MARK_KINDS; ++i) {
            if (!contains(layout.tabs[i], x, y)) continue;
            if (i == (int)marks->filter) return KL_MARKS_IDLE;
            marks->filter = (kl_mark_kind)i;
            marks->list_page = 0;
            return KL_MARKS_DRAW;
        }
    }
    switch (marks->view) {
    case KL_MARKS_RECOVER:
        if (contains(layout.buttons[0], x, y) || (y >= 0 && y < layout.panel.y))
            return kl_annotations_back(marks);
        if (!contains(layout.buttons[2], x, y)) return KL_MARKS_IDLE;
        marks->view = KL_MARKS_LIST;
        if (write_marks(marks, 1)) {
            marks->export_notice = "恢复失败，请重新打开";
        } else {
            free(marks->damaged_original);
            marks->damaged_original = NULL;
            marks->invalid_entries = marks->incomplete = 0;
            marks->writable = 1;
            marks->export_notice = "原件已备份，恢复成功";
            puts("reader annotation=recovered");
        }
        return KL_MARKS_DRAW;
    case KL_MARKS_SELECT: {
        int tip, side;
        kl_core_ui_box menu = selection_menu(marks, reader, &tip, &side);
        if (!marks->writable && (contains(selection_button(menu, SELECT_LINE), x, y) ||
                                 contains(selection_button(menu, SELECT_NOTE), x, y))) {
            if (marks->damaged_original) kl_annotations_list(marks);
            else {
                marks->selection_notice = contains(selection_button(menu, SELECT_LINE), x, y) ? SELECT_LINE : SELECT_NOTE;
                marks->notice = "存储不可用";
            }
            return KL_MARKS_DRAW;
        }
        if (contains(selection_button(menu, SELECT_LINE), x, y)) {
            if (!add_entry(marks, reader, chapter, marks->selection.start, marks->selection.end, NULL)) {
                puts("reader annotation=underline");
                return KL_MARKS_CLOSE;
            }
            marks->selection_notice = SELECT_LINE;
            marks->notice = "保存失败";
            return KL_MARKS_DRAW;
        }
        if (contains(selection_button(menu, SELECT_NOTE), x, y)) {
            if (kl_core_text_input_init(&marks->input, "")) return KL_MARKS_IDLE;
            marks->item = SIZE_MAX;
            marks->notice = NULL;
            marks->keyboard = 1;
            marks->view = KL_MARKS_EDIT;
            return KL_MARKS_DRAW;
        }
        if (contains(selection_button(menu, SELECT_DICTIONARY), x, y)) return KL_MARKS_LOOKUP;
        if (contains(selection_button(menu, SELECT_FIND), x, y)) {
            marks->selection_notice = SELECT_FIND;
            char quote[KL_CORE_SELECTION_QUOTE_BYTES];
            if (kl_core_selection_text(reader, &marks->selection, quote) ||
                kl_core_text_input_init(&marks->input, quote)) {
                marks->notice = "请选短句";
                return KL_MARKS_DRAW;
            }
            return KL_MARKS_FIND;
        }
        if (contains(selection_button(menu, SELECT_COPY), x, y)) {
            marks->selection_notice = SELECT_COPY;
            char quote[KL_CORE_SELECTION_QUOTE_BYTES];
            marks->notice = kl_core_selection_text(reader, &marks->selection, quote) ||
                            kl_core_clipboard_copy(quote, strlen(quote)) ? "复制失败" : "已复制";
            return KL_MARKS_DRAW;
        }
        return KL_MARKS_CLOSE;
    }
    case KL_MARKS_LIST: {
        if (marks->damaged_original && contains(layout.markdown, x, y)) {
            marks->view = KL_MARKS_RECOVER;
            return KL_MARKS_DRAW;
        }
        if (contains(layout.export, x, y) && marks->totals[marks->filter]) {
            marks->choosing_format = 1;
            return KL_MARKS_DRAW;
        }
        if (contains(layout.close, x, y)) return KL_MARKS_CLOSE;
        if (contains(layout.clear, x, y) && marks->query[0]) {
            set_query(marks, "");
            return KL_MARKS_DRAW;
        }
        if (contains(layout.field, x, y) || contains(layout.clear, x, y)) {
            if (kl_core_text_input_init(&marks->input, marks->query)) return KL_MARKS_IDLE;
            marks->keyboard = 1;
            marks->notice = NULL;
            marks->view = KL_MARKS_SEARCH;
            return KL_MARKS_DRAW;
        }
        if (direction < 0 || contains(layout.previous, x, y)) {
            if (marks->list_page) { marks->list_page--; return KL_MARKS_DRAW; }
        } else if (direction > 0 || contains(layout.next, x, y)) {
            if (marks->list_page + 1 < list_pages(marks, &layout)) { marks->list_page++; return KL_MARKS_DRAW; }
        } else if (contains(layout.rows, x, y)) {
            size_t row = marks->list_page * layout.row_count + (size_t)(y - layout.rows.y) / (size_t)layout.row_height;
            size_t index = list_item(marks, row);
            if (index == SIZE_MAX) return KL_MARKS_IDLE;
            marks->item = index;
            marks->detail_page = 0;
            marks->notice = NULL;
            marks->view = KL_MARKS_ITEM;
            return KL_MARKS_DRAW;
        }
        return KL_MARKS_IDLE;
    }
    case KL_MARKS_EDIT:
    case KL_MARKS_SEARCH:
        return edit_tap(marks, reader, chapter, &layout, x, y);
    case KL_MARKS_ITEM:
        if (contains(layout.close, x, y)) return kl_annotations_back(marks);
        if (y >= 0 && y < layout.panel.y) return KL_MARKS_CLOSE;
        if (marks->item >= marks->count) return KL_MARKS_CLOSE;
        if (direction < 0 || contains(layout.previous, x, y)) {
            if (!marks->detail_page) return KL_MARKS_IDLE;
            marks->detail_page--;
            return KL_MARKS_DRAW;
        }
        if (direction > 0 || contains(layout.next, x, y)) {
            if (marks->detail_page + 1 >= marks->detail_pages) return KL_MARKS_IDLE;
            marks->detail_page++;
            return KL_MARKS_DRAW;
        }
        if (contains(layout.buttons[0], x, y)) return KL_MARKS_OPEN;
        if (!marks->writable) return KL_MARKS_IDLE;
        if (contains(layout.buttons[1], x, y) && marks->entries[marks->item].start != marks->entries[marks->item].end) {
            if (kl_core_text_input_init(&marks->input, marks->entries[marks->item].note)) return KL_MARKS_IDLE;
            marks->notice = NULL;
            marks->keyboard = 1;
            marks->view = KL_MARKS_EDIT;
            return KL_MARKS_DRAW;
        }
        if (contains(layout.buttons[2], x, y)) {
            marks->view = KL_MARKS_DELETE;
            return KL_MARKS_DRAW;
        }
        return KL_MARKS_IDLE;
    case KL_MARKS_DELETE: {
        if (y < layout.panel.y || contains(layout.close, x, y) || contains(layout.buttons[2], x, y))
            return kl_annotations_back(marks);
        if (marks->item >= marks->count) return KL_MARKS_CLOSE;
        kl_annotation *entry = &marks->entries[marks->item];
        int can_keep = entry->note[0] && entry->end != entry->start;
        int left = contains(layout.buttons[0], x, y);
        if (!left && !(can_keep && contains(layout.buttons[1], x, y))) return KL_MARKS_IDLE;
        int keep_line = can_keep && left;
        if (!(keep_line ? set_note(marks, entry, "") : remove_entry(marks, marks->item))) {
            puts(keep_line ? "reader annotation=note_removed" : "reader annotation=deleted");
            if (!marks->from_list) return KL_MARKS_CLOSE;
            kl_annotations_list(marks);
        } else {
            marks->view = KL_MARKS_ITEM;
            marks->notice = "删除失败";
        }
        return KL_MARKS_DRAW;
    }
    }
    return KL_MARKS_IDLE;
}
