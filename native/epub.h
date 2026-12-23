#ifndef KINDLE_LEGADO_EPUB_H
#define KINDLE_LEGADO_EPUB_H

#include "book.h"

enum { KL_EPUB_IMAGE_PIXELS = 8 * 1024 * 1024 };

typedef struct {
    char *href, *fragment;
    size_t spine;
} kl_epub_link;

typedef struct {
    kl_core_document document;
    kl_core_heading_style *headings;
    kl_core_layout_image *images;
    uint8_t *soft_wraps;
    uint8_t *image_planes[64];
    char opening_title[256], opening_number[64];
    size_t heading_count, image_count, image_plane_count;
    kl_epub_link *links;
    size_t link_count;
    const char *display;
    size_t display_length;
    struct kl_text_projection *projection;
} kl_epub;

int kl_epub_load(kl_epub *epub, const kl_worker *worker, const char *html, size_t length, const char *title);
int kl_epub_scan(kl_epub *epub, const kl_worker *worker, const char *html, size_t length);
int kl_epub_project(kl_epub *epub, kl_book_notes *notes, const kl_core_reader *view);
int kl_epub_open(kl_epub *epub, const kl_book_notes *notes, kl_core_reader *reader,
                 const kl_core_reader_style *style, int width, int height, const char *menu_font);
void kl_epub_close(kl_epub *epub);
#ifdef KL_DEVICE
const kl_epub_link *kl_epub_link_at(const kl_epub *epub, kl_core_reader *reader, int x, int y);
#endif

#endif
