#ifndef KL_READER_MATCH_H
#define KL_READER_MATCH_H

#include "reader/layout.h"
#include "reader_script.h"
#include "ui/text_input.h"
#include <string.h>

/* One prefix table per query, shared by the TOC, chapter and annotation searches. */
typedef struct {
    uint32_t cp[KL_CORE_TEXT_INPUT_MAX_BYTES];
    size_t prefix[KL_CORE_TEXT_INPUT_MAX_BYTES], length;
} kl_match_pattern;

static inline uint32_t kl_match_fold(uint32_t cp) {
    if (cp < 128) return cp >= 'A' && cp <= 'Z' ? cp + ('a' - 'A') : cp;
    return kl_visible_codepoint(cp);
}

static inline size_t kl_match_advance(const kl_match_pattern *q, size_t k, uint32_t cp) {
    cp = kl_match_fold(cp);
    while (k && cp != q->cp[k]) k = q->prefix[k - 1];
    return k + (cp == q->cp[k]);
}

static inline int kl_match_prepare(kl_match_pattern *q, const char *text) {
    size_t bytes = strlen(text);
    if (bytes > KL_CORE_TEXT_INPUT_MAX_BYTES) return -1;
    q->length = 0;
    for (size_t i = 0; i < bytes;) {
        uint32_t cp;
        if (kl_core_utf8_next(text, bytes, &i, &cp)) return -1;
        size_t n = q->length++;
        q->cp[n] = kl_match_fold(cp);
        q->prefix[n] = n ? kl_match_advance(q, q->prefix[n - 1], cp) : 0;
    }
    return 0;
}

static inline size_t kl_match_end(const kl_match_pattern *q, const char *text) {
    if (!q->length) return 0;
    size_t len = text ? strlen(text) : 0;
    for (size_t i = 0, k = 0; i < len;) {
        uint32_t cp;
        if (kl_core_utf8_next(text, len, &i, &cp)) break;
        k = kl_match_advance(q, k, cp);
        if (k == q->length) return i;
    }
    return SIZE_MAX;
}

static inline int kl_match_contains(const kl_match_pattern *q, const char *text) {
    return kl_match_end(q, text) != SIZE_MAX;
}
#endif
