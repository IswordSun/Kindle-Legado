#ifndef KINDLE_LEGADO_EPUB_DOCUMENT_H
#define KINDLE_LEGADO_EPUB_DOCUMENT_H

#include "chapter/document.h"

enum {
    KL_EPUB_LAYOUT_CSS_LIMIT = 192 * 1024,
    KL_EPUB_PUBLISHER_CSS_LIMIT = 96 * 1024,
    KL_EPUB_TEXT_IMAGE = 1,
    KL_EPUB_TEXT_LINK,
    KL_EPUB_TEXT_REFERENCE,
    KL_EPUB_TEXT_HEADING,
    KL_EPUB_TEXT_NOTE,
    KL_EPUB_TEXT_BLOCK,
};

int kl_epub_parse_document(kl_core_document *document, const char *html, size_t length,
                           const char *css, size_t css_length, const char *publisher, size_t publisher_length);
typedef void (*kl_epub_image_span)(void *context, size_t start, size_t end, const char *target);
char *kl_epub_readable_text(const char *html, size_t length, const char *css, size_t css_length,
                            size_t *text_length, kl_epub_image_span image, void *context);
void kl_epub_release_text(char *text);
typedef void (*kl_epub_text_span)(void *context, size_t start, size_t end, unsigned kind, const char *name);
char *kl_epub_presentation_text(const char *html, size_t length, const char *css, size_t css_length,
                                const char *publisher, size_t publisher_length, size_t *text_length,
                                kl_epub_text_span span, void *context);

#endif
