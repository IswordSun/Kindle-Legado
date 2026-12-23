#ifndef KL_CORE_EPUB_HYPHEN_H
#define KL_CORE_EPUB_HYPHEN_H
#include <stddef.h>
#include <stdint.h>

enum { KL_CORE_EPUB_HYPHEN_WORD_LIMIT = 128 };
int kl_core_epub_hyphen_letter(uint32_t cp);
/* Marks offsets between original Unicode scalars. The caller owns count+1 bytes. */
void kl_core_epub_hyphen_points(const uint32_t *word,size_t count,unsigned char *points);
#endif
