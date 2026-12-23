#ifndef KINDLE_LEGADO_CHAPTER_IMAGES_H
#define KINDLE_LEGADO_CHAPTER_IMAGES_H

#include "epub.h"

enum { KL_SOURCE_IMAGE_PIXELS = 2 * 1024 * 1024 };

kl_core_layout_image kl_chapter_title_image(const kl_worker *worker, int *style);
/* The chapter owns its image planes. Repeated placements borrow one plane. */
void kl_chapter_illustrations(kl_epub *assets, const kl_worker *worker, const kl_core_reader *view);

#endif
