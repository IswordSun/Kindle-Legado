#ifndef KINDLE_LEGADO_FIXED_EPUB_PAGE_H
#define KINDLE_LEGADO_FIXED_EPUB_PAGE_H

#include <mupdf/fitz.h>

typedef struct kl_epub_area {
    struct kl_epub_area *next;
    fz_rect bounds;
    const char *href;
    char shape;
    unsigned count;
    float coords[];
} kl_epub_area;

typedef struct {
    fz_link *slots[2];
    kl_epub_area *areas[2];
} kl_epub_page_links;

/* Four fields per slot: media type, ZIP member, width, height. A spread has two slots. */
fz_display_list *kl_epub_display_list(fz_context *ctx, const char *book, char *const fields[],
                                      int spread, int viewport_w, int viewport_h, kl_epub_page_links *links);
void kl_epub_transform_area(kl_epub_area *area, fz_matrix transform, fz_rect clip);
void kl_epub_drop_page_links(fz_context *ctx, kl_epub_page_links *links);

#endif
