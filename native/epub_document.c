#include "epub_document.h"
#include <stdlib.h>

int kl_epub_parse_document(kl_core_document *document, const char *html, size_t length,
                           const char *css, size_t css_length, const char *publisher, size_t publisher_length) {
    int result = kl_core_document_parse_epub(html, length, KL_CORE_TEXT_ORIGINAL, KL_CORE_EPUB_ORIGINAL_NONE,
                                       NULL, 0, document);
    return result ? result : kl_core_document_epub_stylesheet(document, html, length, css, css_length,
                                                         publisher, publisher_length);
}

char *kl_epub_readable_text(const char *html, size_t length, const char *css, size_t css_length,
                            size_t *text_length, kl_epub_image_span image, void *context) {
    kl_core_document document = {0};
    char *text = NULL;
    *text_length = 0;
    if (!kl_epub_parse_document(&document, html, length, css, css_length, NULL, 0)) {
        if (image) for (size_t i = 0; i < document.resource_count; i++) {
            const kl_core_document_resource *resource = &document.resources[i];
            if (resource->kind == KL_CORE_RESOURCE_IMAGE && resource->target &&
                resource->start < resource->end && resource->end <= document.length)
                image(context, resource->start, resource->end, resource->target);
        }
        text = document.text;
        *text_length = document.length;
        document.text = NULL;
    }
    kl_core_document_free(&document);
    return text;
}

void kl_epub_release_text(char *text) {
    free(text);
}

char *kl_epub_presentation_text(const char *html, size_t length, const char *css, size_t css_length,
                                const char *publisher, size_t publisher_length, size_t *text_length,
                                kl_epub_text_span span, void *context) {
    kl_core_document doc = {0};
    *text_length = 0;
    if (css_length > KL_EPUB_LAYOUT_CSS_LIMIT) css_length = 0;
    if (publisher_length > KL_EPUB_PUBLISHER_CSS_LIMIT) publisher_length = 0;
    if (kl_epub_parse_document(&doc, html, length, css, css_length, publisher, publisher_length)) {
        kl_core_document_free(&doc);
        return NULL;
    }
    for (size_t i = 0; i < doc.resource_count; i++) {
        const kl_core_document_resource *resource = &doc.resources[i];
        if (resource->start >= resource->end || resource->end > doc.length) continue;
        unsigned kind = resource->kind == KL_CORE_RESOURCE_IMAGE ? KL_EPUB_TEXT_IMAGE :
                        resource->kind == KL_CORE_RESOURCE_LINK ? KL_EPUB_TEXT_LINK : KL_EPUB_TEXT_REFERENCE;
        span(context, resource->start, resource->end, kind, resource->target);
    }
    for (size_t i = 0; i < doc.block_count; i++) {
        const kl_core_document_block *block = &doc.blocks[i];
        if (block->start >= block->end || block->end > doc.length) continue;
        if (block->kind == KL_CORE_BLOCK_HEADING || block->kind == KL_CORE_BLOCK_NOTE || block->id) {
            unsigned kind = block->kind == KL_CORE_BLOCK_HEADING ? KL_EPUB_TEXT_HEADING :
                            block->kind == KL_CORE_BLOCK_NOTE ? KL_EPUB_TEXT_NOTE : KL_EPUB_TEXT_BLOCK;
            span(context, block->start, block->end, kind, block->id);
        }
    }
    char *text = doc.text;
    *text_length = doc.length;
    doc.text = NULL;
    kl_core_document_free(&doc);
    return text;
}
