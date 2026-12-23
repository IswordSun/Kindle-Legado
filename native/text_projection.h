#ifndef KINDLE_LEGADO_TEXT_PROJECTION_H
#define KINDLE_LEGADO_TEXT_PROJECTION_H

#include "reader/reader.h"
#include "worker.h"

typedef struct kl_text_projection kl_text_projection;
enum { KL_SOURCE_IMAGE_LIMIT = 8 };
typedef enum { KL_TEXT_START, KL_TEXT_END } kl_text_side;
typedef struct {
    const char *text;
    size_t length;
    uint64_t hash;
} kl_text_view;

/* Original UTF-8 offsets after a chapter has been reflowed. A missing or
   ambiguous passage has start == SIZE_MAX. Context is excluded from the span. */
typedef struct { size_t start, end; } kl_passage;
kl_passage kl_text_find_passage(const char *text, const char *before, const char *quote,
                                const char *after, size_t min_bytes);

/* A chapter retains both its original text and a projection while it is open. */
kl_text_projection *kl_text_projection_load(const kl_worker *worker, const char *original, size_t length,
                                            const char **display, size_t *display_length);
/* Install after projecting markup, which is indexed in the illustrated body.
   Only persistent reading locations use the underlying prose coordinates. */
void kl_text_projection_illustrations(kl_text_projection **projection, const kl_worker *worker,
                                     const char *body, size_t length);
void kl_text_projection_bind(kl_core_reader *reader, kl_text_projection *projection);
void kl_text_projection_free(kl_text_projection *projection);
kl_text_view kl_reader_original(const kl_core_reader *reader);
size_t kl_text_to_display(const kl_core_reader *reader, size_t original, kl_text_side side);
size_t kl_text_to_display_anchor(const kl_core_reader *reader, size_t original);
size_t kl_text_to_original(const kl_core_reader *reader, size_t display, kl_text_side side);
size_t kl_reader_original_anchor(const kl_core_reader *reader);
size_t kl_reader_restore_original_anchor(kl_core_reader *reader, size_t original);

#endif
