/* Included by the pinned libmobi EPUB helper. Keep absolute Palm offsets
 * until link resolution, even when emitting just one window at a time. */
#include "read.h"
#include "buffer.h"
#include "parse_rawml.h"
#include "util.h"
#include <ctype.h>
#include <strings.h>
#include <unistd.h>

bool kl_copy_text(void *, const unsigned char *, size_t);
MOBI_RET mobi_decompress_content(const MOBIData *, char *, FILE *, size_t *,
                                MOBI_RET (*)(void *, const unsigned char *, size_t), void *);
MOBI_RET mobi_reconstruct_resources(const MOBIData *, MOBIRawml *);
MOBI_RET mobi_build_opf(MOBIRawml *, const MOBIData *);
MOBI_RET kl_join_skeletons(MOBIRawml *, MOBIBuffer *, MOBIPart *, size_t, size_t, size_t *, size_t);
MOBI_RET kl_parse_indices(MOBIRawml *, const MOBIData *, bool, bool);
MOBI_RET mobi_iterate_txtparts(MOBIRawml *, MOBI_RET (*)(MOBIPart *));
MOBI_RET mobi_get_filepos_array(MOBIArray *, const MOBIPart *);
MOBI_RET mobi_get_ncx_filepos_array(MOBIArray *, const MOBIRawml *);
MOBI_RET kl_kf7_window(const MOBIRawml *, const MOBIArray *, size_t *, size_t);
MOBI_RET kl_kf8_links(const MOBIRawml *, bool, bool);
MOBIFiletype mobi_determine_flowpart_type(const MOBIRawml *, size_t);
MOBI_RET mobi_strip_mobitags(MOBIPart *);
MOBI_RET mobi_get_id_by_offset(char *, const MOBIPart *, size_t, MOBIAttrType *);
MOBI_RET mobi_get_aid_by_offset(char *, const MOBIPart *, size_t);
mz_bool kl_zip_stream(mz_zip_archive *, const char *,
                      mz_bool (*)(void *, tdefl_compressor *, mz_uint64 *, mz_uint32 *), void *);

enum { KL_WINDOW = 256 * 1024, KL_TEXT_LIMIT = RAWTEXT_SIZEMAX };
typedef struct {
    size_t offset, stored, size;
    mz_uint32 crc;
} KLSection;

/* Ranges are in reading order. Their bytes stay in Palm record order. */
typedef struct {
    size_t source, length, end;
} KLRange;

typedef struct {
    KLSection *blocks;
    KLRange *ranges;
    size_t count, size;
} KLGroup;

typedef struct {
    const MOBIData *book;
    MOBIRawml *raw;
    tdefl_compressor *deflate;
    unsigned char *pending;
    size_t used, received, written;
    mz_uint32 crc;
    MOBI_RET error;
    size_t primary_start, primary_end, base, next, fragment, span;
    MOBIArray *targets;
    MOBIPart *aux, *part;
    bool needs_offsets, scanned, replay;
    FILE *spool;
    char spool_name[FILENAME_MAX];
    KLSection *sections, **flows;
    KLGroup *groups;
    const KLSection *cached;
    MOBIPart block;
    size_t disk_size;
    MOBIPart target;
} KLStream;

/* /tmp is RAM. Keep the scratch file in the worker's .importing directory.
   Kindle FSP loses open files on unlink, so remove it only after close.
   The worker also removes this directory after failure or interruption. */
static MOBI_RET kl_open_spool(KLStream *s, const char *fullpath) {
    int len = snprintf(s->spool_name, sizeof(s->spool_name), "%s.skel-XXXXXX", fullpath);
    if (len < 0 || (size_t)len >= sizeof(s->spool_name)) return MOBI_WRITE_FAILED;
    int fd = mkstemp(s->spool_name);
    if (fd < 0) return MOBI_WRITE_FAILED;
    if (!(s->spool = fdopen(fd, "w+b"))) {
        close(fd);
        unlink(s->spool_name);
        return MOBI_WRITE_FAILED;
    }
    size_t groups = s->raw->skel ? s->raw->skel->entries_count : 0;
    size_t flows = s->raw->fdst ? s->raw->fdst->fdst_section_count : 0;
    size_t count = groups;
    for (MOBIPart *p = s->raw->flow->next; p; p = p->next) {
        if (!p->size || p->uid >= flows) return MOBI_DATA_CORRUPT;
        size_t blocks = 1 + (p->size - 1) / KL_WINDOW;
        if (blocks > SIZE_MAX - count) return MOBI_DATA_CORRUPT;
        count += blocks;
    }
    s->sections = calloc(count, sizeof(KLSection));
    if (!s->sections) return MOBI_MALLOC_FAILED;
    if (groups) {
        s->groups = calloc(groups, sizeof(KLGroup));
        if (!s->groups) return MOBI_MALLOC_FAILED;
    }
    if (flows) {
        s->flows = calloc(flows, sizeof(*s->flows));
        if (!s->flows) return MOBI_MALLOC_FAILED;
        KLSection *block = s->sections + groups;
        for (MOBIPart *p = s->raw->flow->next; p; p = p->next) {
            s->flows[p->uid] = block;
            block += 1 + (p->size - 1) / KL_WINDOW;
        }
    }
    return MOBI_SUCCESS;
}

static int kl_stream_close(KLStream *s) {
    int failed = 0;
    if (s->spool) {
        failed = fclose(s->spool);
        if (unlink(s->spool_name)) failed = 1;
    }
    free(s->flows);
    free(s->sections);
    if (s->groups) {
        for (size_t i = 0; i < s->raw->skel->entries_count; i++) {
            free(s->groups[i].blocks);
            free(s->groups[i].ranges);
        }
        free(s->groups);
    }
    free(s->block.data);
    free(s->target.data);
    array_free(s->targets);
    return failed;
}

/* Each group is independently readable. Use a bounded compression buffer
   to limit flash writes, falling back to the raw bytes if they don't fit. */
static MOBI_RET kl_store_section(KLStream *s, KLSection *entry, MOBIPart *p, size_t size) {
    entry->offset = s->disk_size;
    entry->size = size;
    entry->crc = (mz_uint32)mz_crc32(0, p->data, size);
    mz_ulong capacity = size < KL_WINDOW ? size : KL_WINDOW;
    unsigned char *packed = size >= 4096 ? malloc(capacity) : NULL;
    bool compressed = packed && mz_compress2(packed, &capacity, p->data, size, MZ_BEST_SPEED)
                                == MZ_OK && capacity < size;
    entry->stored = compressed ? capacity : size;
    size_t done = fwrite(compressed ? packed : p->data, 1, entry->stored, s->spool);
    free(packed);
    if (done != entry->stored) return MOBI_WRITE_FAILED;
    s->disk_size += done;
    free(p->data);
    p->data = NULL;
    return MOBI_SUCCESS;
}

static MOBI_RET kl_read_section(KLStream *s, const KLSection *entry, MOBIPart *out, size_t prefix) {
    if (!entry->size || !entry->stored) return MOBI_DATA_CORRUPT;
    if (fseek(s->spool, (long)entry->offset, SEEK_SET)) return MOBI_WRITE_FAILED;
    unsigned char *buffer = malloc(prefix + entry->size);
    if (!buffer) return MOBI_MALLOC_FAILED;
    unsigned char *data = buffer + prefix;
    bool packed = entry->stored < entry->size;
    unsigned char *bytes = packed ? malloc(entry->stored) : data;
    if (!bytes) { free(buffer); return MOBI_MALLOC_FAILED; }
    mz_ulong size = entry->size;
    bool ok = fread(bytes, 1, entry->stored, s->spool) == entry->stored;
    if (packed) {
        ok = ok && mz_uncompress(data, &size, bytes, entry->stored) == MZ_OK;
        free(bytes);
    }
    if (!ok || size != entry->size || mz_crc32(0, data, size) != entry->crc) {
        free(buffer);
        return MOBI_DATA_CORRUPT;
    }
    out->data = buffer;
    out->size = prefix + size;
    return MOBI_SUCCESS;
}

/* NCX, guide and kindle:pos:fid offsets refer to the original markup,
   including when the destination has already been written to the ZIP. */
static MOBIPart *kl_lookup_section(void *context, size_t uid) {
    KLStream *s = context;
    if (s->error) return NULL;
    if (!s->target.data || uid != s->target.uid) {
        free(s->target.data);
        s->target = (MOBIPart){ .uid = uid, .type = T_HTML };
        s->error = uid < s->next ? kl_read_section(s, &s->sections[uid], &s->target, 0)
                                 : MOBI_DATA_CORRUPT;
    }
    return s->error ? NULL : &s->target;
}

static bool kl_streamable(const MOBIData *m) {
    if (!m->rh || m->rh->text_length <= 8 * 1024 * 1024 ||
        !m->mh || !m->mh->text_encoding || *m->mh->text_encoding != MOBI_UTF8 ||
        mobi_get_fileversion(m) < 4 || mobi_is_dictionary(m)) return false;
    if (mobi_exists_skel_indx(m) || mobi_exists_frag_indx(m))
        return mobi_is_kf8(m) && mobi_exists_skel_indx(m) && mobi_exists_frag_indx(m);
    if (mobi_is_kf8(m)) return !mobi_exists_guide_indx(m) && !mobi_exists_ncx(m);
    return !mobi_exists_fdst(m) && !mobi_exists_guide_indx(m);
}

/* During the scan the primary flow is only borrowed. A KF7 anchor can
   precede its link by many windows. KF8 references determine flow types. */
static MOBI_RET kl_scan_markup(KLStream *s, unsigned char *data, size_t count) {
    MOBIPart view = { .data = data, .size = count, .type = T_HTML };
    if (s->targets) return mobi_get_filepos_array(s->targets, &view);
    MOBIPart *head = s->raw->flow;
    head->data = view.data;
    head->size = count;
    for (MOBIPart *p = head->next; p; p = p->next) {
        if (p->type == T_UNKNOWN) p->type = mobi_determine_flowpart_type(s->raw, p->uid);
    }
    head->data = NULL;
    head->size = 0;
    return MOBI_SUCCESS;
}

static MOBI_RET kl_emit_markup(KLStream *s, size_t count) {
    if (!s->deflate) return kl_scan_markup(s, s->pending, count);
    if (s->targets && !s->scanned) {
        /* Books without NCX or absolute offsets keep the one-pass path.
           Once a filepos appears, finish collecting anchors before replay. */
        MOBI_RET ret = kl_scan_markup(s, s->pending, count);
        if (ret) return ret;
        if (s->targets->size) {
            s->replay = true;
            return MOBI_SUCCESS;
        }
    }
    MOBIPart *part = s->raw->markup;
    part->data = malloc(count + 1);
    if (!part->data) return MOBI_MALLOC_FAILED;
    if (!kl_copy_text(part->data, s->pending, count)) return MOBI_DATA_CORRUPT;
    part->data[count] = 0;
    part->size = count;
    MOBI_RET status = s->targets ?
        kl_kf7_window(s->raw, s->targets, &s->next, s->base) : kl_kf8_links(s->raw, false, false);
    if (status == MOBI_SUCCESS && mobi_is_kf8(s->book)) status = mobi_strip_mobitags(part);
    if (status != MOBI_SUCCESS) return status;
    if (part->size > KL_TEXT_LIMIT - s->written) return MOBI_DATA_CORRUPT;
    s->crc = (mz_uint32)mz_crc32(s->crc, part->data, part->size);
    if (tdefl_compress_buffer(s->deflate, part->data, part->size, TDEFL_NO_FLUSH) != TDEFL_STATUS_OKAY)
        return MOBI_WRITE_FAILED;
    s->written += part->size;
    free(part->data);
    part->data = NULL;
    part->size = 0;
    return MOBI_SUCCESS;
}

static size_t kl_markup_prefix(const unsigned char *data, size_t size) {
    /* Keep any incomplete tag (including recindex or kindle:embed) together
       across Palm record boundaries. Plain text need not end on a codepoint
       boundary here: deflate concatenates all slices into a single member. */
    size_t end = size;
    while (end && data[end - 1] != '<') end--;
    if (!end) end = size;
    else if (--end < KL_WINDOW / 2) {
        /* Long text after a short tag is safe to flush. A '>' inside a
           quoted attribute does not terminate the tag. */
        unsigned char quote = 0;
        for (size_t i = end + 1; i < size; i++) {
            const unsigned char c = data[i];
            if (quote) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') quote = c;
            else if (c == '>') {
                end = size;
                break;
            }
        }
    }
    return end;
}

/* Read assembled bytes without ever materializing a whole large SKEL.
   Keep just one verified physical block, including for random NCX lookups. */
static MOBI_RET kl_group_window(KLStream *s, const KLGroup *g, size_t at, MOBIPart *part) {
    if (at >= g->size) return MOBI_DATA_CORRUPT;
    size_t lo = 0, hi = g->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (g->ranges[mid].end <= at) lo = mid + 1;
        else hi = mid;
    }
    size_t length = g->size - at;
    if (length > KL_WINDOW) length = KL_WINDOW;
    unsigned char *data = malloc(length);
    if (!data) return MOBI_MALLOC_FAILED;
    size_t copied = 0;
    while (copied < length) {
        if (lo >= g->count) { free(data); return MOBI_DATA_CORRUPT; }
        const KLRange *r = &g->ranges[lo];
        size_t left = r->end - (at + copied);
        size_t source = r->source + (r->length - left);
        const KLSection *block = &g->blocks[source / KL_WINDOW];
        if (s->cached != block) {
            free(s->block.data);
            s->block.data = NULL;
            s->cached = NULL;
            MOBI_RET ret = kl_read_section(s, block, &s->block, 0);
            if (ret) { free(data); return ret; }
            s->cached = block;
        }
        size_t offset = source % KL_WINDOW;
        size_t count = block->size - offset;
        if (count > left) count = left;
        if (count > length - copied) count = length - copied;
        if (!count || !kl_copy_text(data + copied, s->block.data + offset, count)) {
            free(data);
            return MOBI_DATA_CORRUPT;
        }
        copied += count;
        if (count == left) lo++;
    }
    if (at + length < g->size) {
        length = kl_markup_prefix(data, length);
        if (!length) { free(data); return MOBI_FILE_UNSUPPORTED; }
    }
    part->data = data;
    part->size = length;
    return MOBI_SUCCESS;
}

/* Offsets reference unmodified HTML. Preserve the preferred id/name across
   window boundaries even when the fallback attribute occurs first. */
MOBI_RET kl_resolve_position(void *context, size_t uid, size_t offset,
                             char *value, MOBIAttrType *preferred) {
    KLStream *s = context;
    if (s->error) return s->error;
    if (uid >= s->next) return MOBI_DATA_CORRUPT;
    const KLGroup *g = &s->groups[uid];
    if (!g->blocks) {
        const MOBIPart *p = kl_lookup_section(s, uid);
        if (!p) return s->error;
        return preferred ? mobi_get_id_by_offset(value, p, offset, preferred)
                         : mobi_get_aid_by_offset(value, p, offset);
    }
    if (offset > g->size) return MOBI_DATA_CORRUPT;
    char fallback[MOBI_ATTRVALUE_MAXSIZE + 1] = {0};
    for (size_t at = offset; at < g->size;) {
        MOBIPart part = { .uid = uid, .type = T_HTML };
        s->error = kl_group_window(s, g, at, &part);
        if (s->error) return s->error;
        MOBIAttrType attr = preferred ? *preferred : ATTR_ID;
        value[0] = 0;
        /* Only the original Palm offset can start inside a tag. Later
           windows begin between tags, possibly in plain text containing
           literal id= or aid= examples. Resume at the next opening tag. */
        size_t scan = 0;
        if (at != offset) {
            unsigned char *tag = memchr(part.data, '<', part.size);
            scan = tag ? (size_t)(tag - part.data) : part.size;
        }
        MOBI_RET ret = preferred ? mobi_get_id_by_offset(value, &part, scan, &attr)
                                 : mobi_get_aid_by_offset(value, &part, scan);
        at += part.size;
        free(part.data);
        if (!preferred) {
            if (ret == MOBI_SUCCESS) return ret;
            continue;
        }
        if (ret) return ret;
        if (!*value) continue;
        if (attr == *preferred) return MOBI_SUCCESS;
        if (!*fallback) strcpy(fallback, value);
    }
    if (!preferred) return MOBI_DATA_CORRUPT;
    strcpy(value, fallback);
    if (*fallback) *preferred = *preferred == ATTR_ID ? ATTR_NAME : ATTR_ID;
    return MOBI_SUCCESS;
}

/* Build an edit list rather than a second copy of a large chapter. A
   fragment may split one earlier range and add at most two descriptors.
   Insertions are relative to the result of all preceding edits. */
static MOBI_RET kl_plan_group(KLStream *s, size_t start, size_t skeleton, size_t count) {
    KLGroup *g = &s->groups[s->next];
    if (count > (SIZE_MAX - 1) / 2) return MOBI_DATA_CORRUPT;
    g->ranges = calloc(1 + count * 2, sizeof(KLRange));
    g->blocks = calloc(1 + (s->span - 1) / KL_WINDOW, sizeof(KLSection));
    if (!g->ranges || !g->blocks) return MOBI_MALLOC_FAILED;
    g->size = s->span;
    g->ranges[g->count++] = (KLRange){ .length = skeleton };
    size_t source = skeleton, cursor = 0, before = 0;
    for (size_t i = 0; i < count; i++) {
        MOBIIndexEntry *entry = &s->raw->frag->entries[s->fragment + i];
        uint32_t file, length;
        char *end;
        if (!entry->label) return MOBI_DATA_CORRUPT;
        unsigned long label = strtoul(entry->label, &end, 10);
        if (end == entry->label || *end || label < start || label - start > source ||
            mobi_get_indxentry_tagvalue(&file, entry, INDX_TAG_FRAG_FILE_NR) ||
            file != s->next ||
            mobi_get_indxentry_tagvalue(&length, entry, INDX_TAG_FRAG_LENGTH) ||
            length > s->span - source) return MOBI_DATA_CORRUPT;
        if (!length) continue;
        size_t position = label - start;
        if (position < before) cursor = before = 0;
        while (cursor < g->count && position >= before + g->ranges[cursor].length)
            before += g->ranges[cursor++].length;
        size_t split = position - before;
        if (split && cursor == g->count) return MOBI_DATA_CORRUPT;
        KLRange *r = g->ranges + cursor;
        memmove(r + (split ? 2 : 1), r, (g->count - cursor) * sizeof(*r));
        if (split) {
            r[2].source += split;
            r[2].length -= split;
            r->length = split;
            cursor++;
            g->count++;
        }
        g->ranges[cursor] = (KLRange){ .source = source, .length = length };
        g->count++;
        before = position;
        source += length;
    }
    size_t end = 0;
    for (size_t i = 0; i < g->count; i++) {
        end += g->ranges[i].length;
        g->ranges[i].end = end;
    }
    if (end != s->span) return MOBI_DATA_CORRUPT;
    s->fragment += count;
    return source == s->span ? MOBI_SUCCESS : MOBI_DATA_CORRUPT;
}

/* SKEL offsets are relative to the primary flow. Padding between groups
   is not part of the preceding HTML. Bound each fragment before adding it. */
static MOBI_RET kl_group_span(KLStream *s, size_t start) {
    const MOBIIndx *index = s->raw->skel, *frags = s->raw->frag;
    const MOBIIndexEntry *entry = &index->entries[s->next];
    uint32_t end = s->primary_end - s->primary_start, length, count;
    if ((s->next + 1 < index->entries_count &&
         mobi_get_indxentry_tagvalue(&end, entry + 1, INDX_TAG_SKEL_POSITION)) ||
        end <= start || end > s->primary_end - s->primary_start ||
        mobi_get_indxentry_tagvalue(&length, entry, INDX_TAG_SKEL_LENGTH) ||
        length > end - start ||
        mobi_get_indxentry_tagvalue(&count, entry, INDX_TAG_SKEL_COUNT) ||
        !frags || s->fragment > frags->entries_count ||
        count > frags->entries_count - s->fragment) return MOBI_DATA_CORRUPT;
    size_t skeleton = length;
    s->span = length;
    for (size_t j = 0; j < count; j++) {
        if (mobi_get_indxentry_tagvalue(&length, &frags->entries[s->fragment + j],
                                        INDX_TAG_FRAG_LENGTH) ||
            length > end - start - s->span) return MOBI_DATA_CORRUPT;
        s->span += length;
    }
    if (!s->span) return MOBI_DATA_CORRUPT;
    return s->span > KL_WINDOW ? kl_plan_group(s, start, skeleton, count) : MOBI_SUCCESS;
}

/* Consume one SKEL and its FRAG records. Keep only the part descriptors
   for the manifest and spine, with immutable markup in the spool. */
static MOBI_RET kl_accept_skeleton(KLStream *s, const unsigned char *bytes, size_t size) {
    MOBIIndx *index = s->raw->skel;
    while (size) {
        if (s->next == index->entries_count) return MOBI_SUCCESS; /* trailing padding */
        if (!s->used) {
            uint32_t start;
            if (mobi_get_indxentry_tagvalue(&start, &index->entries[s->next],
                                            INDX_TAG_SKEL_POSITION) ||
                start < s->base || start >= s->primary_end - s->primary_start)
                return MOBI_DATA_CORRUPT;
            size_t gap = start - s->base;
            if (gap > size) gap = size;
            s->base += gap;
            bytes += gap;
            size -= gap;
            if (!size) break;
            MOBI_RET status = kl_group_span(s, start);
            if (status) return status;
            if (s->next) {
                s->part->next = calloc(1, sizeof(MOBIPart));
                s->part = s->part->next;
                if (!s->part) return MOBI_MALLOC_FAILED;
            }
            s->part->uid = s->next;
            s->part->size = s->span;
            s->part->type = T_HTML;
        }
        size_t offset = s->used % KL_WINDOW;
        size_t block = s->span - (s->used - offset);
        if (block > KL_WINDOW) block = KL_WINDOW;
        if (!offset && !(s->pending = malloc(block))) return MOBI_MALLOC_FAILED;
        size_t take = block - offset;
        if (take > size) take = size;
        if (!kl_copy_text(s->pending + offset, bytes, take)) return MOBI_DATA_CORRUPT;
        s->used += take;
        bytes += take;
        size -= take;
        if (offset + take != block) continue;
        KLGroup *g = &s->groups[s->next];
        KLSection *entry = &s->sections[s->next];
        if (g->blocks) {
            entry = &g->blocks[(s->used - 1) / KL_WINDOW];
            s->part->data = s->pending;
        } else {
            kl_scan_markup(s, s->pending, s->span);
            MOBIBuffer *buf = mobi_buffer_init_null(s->pending, s->span);
            if (!buf) return MOBI_MALLOC_FAILED;
            MOBI_RET ret = kl_join_skeletons(s->raw, buf, s->part, s->next, s->next + 1,
                                             &s->fragment, s->base);
            if (ret != MOBI_SUCCESS) return ret;
            if (s->part->size != s->span) return MOBI_DATA_CORRUPT;
            free(s->pending);
        }
        s->pending = NULL;
        MOBI_RET ret = kl_store_section(s, entry, s->part, block);
        if (ret) return ret;
        if (s->used < s->span) continue;
        s->base += s->span;
        s->used = 0;
        s->next++;
    }
    return MOBI_SUCCESS;
}

/* A Palm record can straddle several FDST ranges and their padding.
   Retain absolute record positions even when skipping unused bytes. */
static MOBI_RET kl_accept_record(void *context, const unsigned char *bytes, size_t size) {
    KLStream *s = context;
    if (size > s->book->rh->text_length - s->received) return MOBI_DATA_CORRUPT;
    if (s->received < s->primary_start) {
        size_t skip = s->primary_start - s->received;
        if (skip > size) skip = size;
        s->received += skip;
        bytes += skip;
        size -= skip;
    }
    size_t count = s->received < s->primary_end ? s->primary_end - s->received : 0;
    if (count > size) count = size;
    if (s->raw->skel) {
        MOBI_RET ret = kl_accept_skeleton(s, bytes, count);
        if (ret) return ret;
    } else {
        if (count > 2 * KL_WINDOW - s->used) return MOBI_DATA_CORRUPT;
        if (count && !kl_copy_text(s->pending + s->used, bytes, count)) return MOBI_DATA_CORRUPT;
        s->used += count;
    }
    s->received += count;
    bytes += count;
    size -= count;
    while (size && s->aux) {
        MOBIPart *p = s->aux;
        size_t start = s->raw->fdst->fdst_section_starts[p->uid];
        if (s->received < start) {
            size_t skip = start - s->received;
            if (skip > size) skip = size;
            s->received += skip;
            bytes += skip;
            size -= skip;
            continue;
        }
        size_t at = s->received - start;
        if (at >= p->size) return MOBI_DATA_CORRUPT;
        size_t offset = at % KL_WINDOW;
        size_t block = p->size - (at - offset);
        if (block > KL_WINDOW) block = KL_WINDOW;
        if (!offset && !(p->data = malloc(block))) return MOBI_MALLOC_FAILED;
        size_t take = block - offset;
        if (take > size) take = size;
        if (!kl_copy_text(p->data + offset, bytes, take)) return MOBI_DATA_CORRUPT;
        if (s->flows && offset + take == block) {
            MOBI_RET ret = kl_store_section(s, &s->flows[p->uid][at / KL_WINDOW], p, block);
            if (ret) return ret;
        }
        if (at + take == p->size) s->aux = p->next;
        s->received += take;
        bytes += take;
        size -= take;
    }
    s->received += size; /* trailing padding, or already scanned supplementary flows */
    if (s->raw->skel || s->used < KL_WINDOW) return MOBI_SUCCESS;
    size_t end = kl_markup_prefix(s->pending, s->used);
    if (end < KL_WINDOW / 2) {
        if (s->used <= KL_WINDOW + KL_WINDOW / 2) return MOBI_SUCCESS;
        s->needs_offsets = true;
        return MOBI_FILE_UNSUPPORTED;
    }
    MOBI_RET status = kl_emit_markup(s, end);
    if (status != MOBI_SUCCESS) return status;
    s->base += end;
    s->used -= end;
    memmove(s->pending, s->pending + end, s->used);
    return MOBI_SUCCESS;
}

static MOBI_RET kl_read_markup(KLStream *s) {
    s->used = s->received = s->base = 0;
    if (!s->raw->skel) {
        s->pending = malloc(2 * KL_WINDOW);
        if (!s->pending) return MOBI_MALLOC_FAILED;
    }
    MOBI_RET status = mobi_decompress_content(s->book, NULL, NULL, NULL, kl_accept_record, s);
    if (!status && (s->received != s->book->rh->text_length || s->aux))
        status = MOBI_DATA_CORRUPT;
    if (!status && s->raw->skel && (s->used || s->next != s->raw->skel->entries_count))
        status = MOBI_DATA_CORRUPT;
    if (!status && s->used) status = kl_emit_markup(s, s->used);
    free(s->pending);
    return status;
}

static MOBI_RET kl_prepare_markup(KLStream *s, const char *fullpath) {
    const MOBIData *m = s->book;
    MOBIRawml *raw = s->raw;
    s->primary_end = m->rh->text_length;
    if (s->primary_end > KL_TEXT_LIMIT || mobi_get_text_maxsize(m) == MOBI_NOTSET)
        return MOBI_DATA_CORRUPT;
    raw->flow = calloc(1, sizeof(MOBIPart));
    raw->markup = calloc(1, sizeof(MOBIPart));
    if (!raw->flow || !raw->markup) return MOBI_MALLOC_FAILED;
    raw->flow->type = raw->markup->type = T_HTML;
    MOBI_RET status = mobi_reconstruct_resources(m, raw);
    if (status != MOBI_SUCCESS) return status;
    if (!mobi_is_kf8(m)) {
        s->targets = array_init(256);
        if (!s->targets) return MOBI_MALLOC_FAILED;
    }
    status = kl_parse_indices(raw, m, true, false);
    if (status != MOBI_SUCCESS) return status;
    s->part = raw->markup;
    size_t aux_bytes = 0;
    if (mobi_exists_fdst(m) && m->mh->fdst_section_count && *m->mh->fdst_section_count > 1) {
        status = mobi_parse_fdst(m, raw);
        if (status != MOBI_SUCCESS) return status;
        MOBIFdst *f = raw->fdst;
        /* mobi_parse_fdst has already checked ordering, bounds and overlap. */
        s->primary_start = f->fdst_section_starts[0];
        s->primary_end = f->fdst_section_ends[0];
        MOBIPart *tail = raw->flow;
        for (size_t i = 1; i < f->fdst_section_count; i++) {
            tail->next = calloc(1, sizeof(MOBIPart));
            tail = tail->next;
            if (!tail) return MOBI_MALLOC_FAILED;
            tail->uid = i;
            tail->type = T_UNKNOWN;
            tail->size = f->fdst_section_ends[i] - f->fdst_section_starts[i];
            aux_bytes += tail->size;
        }
        s->aux = raw->flow->next;
    }
    if (raw->skel || aux_bytes > KL_WINDOW) {
        status = kl_open_spool(s, fullpath);
        if (status) return status;
    }
    s->scanned = raw->ncx != NULL;
    if (s->scanned || s->aux || raw->skel) {
        status = kl_read_markup(s);
        if (status != MOBI_SUCCESS) return status;
    }
    if (s->spool && (fflush(s->spool) || ferror(s->spool))) return MOBI_WRITE_FAILED;
    if (raw->skel) {
        raw->part_context = s;
        /* A reference can straddle two fragments. Scan assembled windows
           only until every supplementary flow has a type. */
        MOBIPart *unknown = raw->flow->next;
        for (size_t i = 0; unknown && i < s->next; i++) {
            const KLGroup *g = &s->groups[i];
            for (size_t at = 0; at < g->size;) {
                while (unknown && unknown->type != T_UNKNOWN) unknown = unknown->next;
                if (!unknown) break;
                MOBIPart view = { .type = T_HTML };
                status = kl_group_window(s, g, at, &view);
                if (status) return status;
                kl_scan_markup(s, view.data, view.size);
                free(view.data);
                at += view.size;
            }
        }
    }
    status = mobi_build_opf(raw, m);
    if (s->error) return s->error;
    if (status != MOBI_SUCCESS) return status;
    if (s->targets && s->scanned) {
        status = mobi_get_ncx_filepos_array(s->targets, raw);
        if (status == MOBI_SUCCESS) array_sort(s->targets, true);
    } else if (raw->flow->next && !s->flows) {
        MOBIRawml aux = *raw;
        aux.markup = NULL;
        status = kl_kf8_links(&aux, true, false);
        if (!status) status = mobi_iterate_txtparts(&aux, mobi_strip_mobitags);
    }
    return s->error ? s->error : status;
}

static mz_bool kl_feed_markup(void *context, tdefl_compressor *deflate, mz_uint64 *size, mz_uint32 *crc) {
    KLStream *s = context;
    s->deflate = deflate;
    s->error = kl_read_markup(s);
    *size = s->written;
    *crc = s->crc;
    return s->error == MOBI_SUCCESS && !s->replay;
}

typedef struct {
    KLStream *stream;
    const MOBIPart *part;
} KLFlowFeed;

static mz_bool kl_feed_group(void *context, tdefl_compressor *deflate, mz_uint64 *size, mz_uint32 *crc) {
    KLFlowFeed *feed = context;
    KLStream *s = feed->stream;
    const KLGroup *g = &s->groups[feed->part->uid];
    MOBIRawml single = *s->raw;
    *size = *crc = 0;
    for (size_t at = 0; at < g->size;) {
        MOBIPart local = { .uid = feed->part->uid, .type = T_HTML };
        single.markup = &local;
        MOBI_RET ret = kl_group_window(s, g, at, &local);
        at += local.size;
        if (!ret) ret = kl_kf8_links(&single, false, false);
        if (!ret) ret = mobi_strip_mobitags(&local);
        if (!s->error) s->error = ret;
        if (!s->error && local.size > KL_TEXT_LIMIT - *size) s->error = MOBI_DATA_CORRUPT;
        if (!s->error) {
            *crc = (mz_uint32)mz_crc32(*crc, local.data, local.size);
            *size += local.size;
            if (tdefl_compress_buffer(deflate, local.data, local.size, TDEFL_NO_FLUSH) != TDEFL_STATUS_OKAY)
                s->error = MOBI_WRITE_FAILED;
        }
        free(local.data);
        if (s->error) return false;
    }
    return true;
}

/* Keep the value delimiter with a split URL. An '=' in '?mime=' may be
   part of the value, so look back as far as the parser's attribute limit.
   Long SVG paths and CSS rules need only their opening/closing state. */
static size_t kl_flow_tail(const MOBIPart *p, unsigned char open, unsigned char close) {
    size_t tail = 0;
    for (size_t i = 1; i <= p->size && i <= MOBI_ATTRVALUE_MAXSIZE + 2; i++) {
        unsigned char c = p->data[p->size - i];
        if (c == close || c == ')' || c == open) break;
        if (c == '=') tail = i;
        if (c == '(' || isspace(c)) return i;
    }
    return tail;
}

static mz_bool kl_feed_flow(void *context, tdefl_compressor *deflate, mz_uint64 *size, mz_uint32 *crc) {
    KLFlowFeed *feed = context;
    KLStream *s = feed->stream;
    const MOBIPart *part = feed->part;
    const KLSection *entry = s->flows[part->uid];
    const unsigned char open = part->type == T_CSS ? '{' : '<';
    const unsigned char close = part->type == T_CSS ? '}' : '>';
    unsigned char carry[MOBI_ATTRVALUE_MAXSIZE + 2];
    size_t carried = 0;
    bool inside = false;
    MOBIRawml single = *s->raw;
    *size = *crc = 0;
    for (size_t at = 0; at < part->size; at += KL_WINDOW, entry++) {
        MOBIPart local = { .uid = part->uid, .type = part->type };
        single.markup = &local;
        MOBI_RET ret = kl_read_section(s, entry, &local, carried);
        if (ret) { s->error = ret; return false; }
        memcpy(local.data, carry, carried);
        carried = part->size - at > KL_WINDOW ? kl_flow_tail(&local, open, close) : 0;
        local.size -= carried;
        memcpy(carry, local.data + local.size, carried);
        bool continued = inside;
        for (size_t i = local.size; i; i--) {
            unsigned char c = local.data[i - 1];
            if (c == open || c == close) { inside = c == open; break; }
        }
        ret = kl_kf8_links(&single, false, continued);
        if (!s->error) s->error = ret;
        if (!s->error) {
            *crc = (mz_uint32)mz_crc32(*crc, local.data, local.size);
            *size += local.size;
            if (tdefl_compress_buffer(deflate, local.data, local.size, TDEFL_NO_FLUSH) != TDEFL_STATUS_OKAY)
                s->error = MOBI_WRITE_FAILED;
        }
        free(local.data);
        if (s->error) return false;
    }
    return true;
}

static mz_bool kl_zip_part(mz_zip_archive *zip, const char *name, KLStream *s,
                           const MOBIPart *part, bool flow) {
    if (!flow && !s->raw->skel) return kl_zip_stream(zip, name, kl_feed_markup, s);
    if (part->size > KL_WINDOW) {
        KLFlowFeed feed = { s, part };
        return kl_zip_stream(zip, name, flow ? kl_feed_flow : kl_feed_group, &feed);
    }
    /* Transform only this member. Keep the original flow list available
       so CSS and SVG can still refer to each other by their Palm IDs. */
    MOBIPart local = { .uid = part->uid, .type = part->type };
    MOBIRawml single = *s->raw;
    single.markup = &local;
    const KLSection *entry = flow ? s->flows[part->uid] : &s->sections[part->uid];
    MOBI_RET ret = kl_read_section(s, entry, &local, 0);
    if (!ret) ret = kl_kf8_links(&single, false, false);
    if (!ret) ret = mobi_strip_mobitags(&local);
    if (!s->error) s->error = ret;
    mz_bool ok = !s->error && mz_zip_writer_add_mem(zip, name, local.data, local.size, MZ_DEFAULT_COMPRESSION);
    free(local.data);
    return ok;
}
