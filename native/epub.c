#include "epub.h"
#include "epub_document.h"
#include "protocol/json_util.h"
#include "text_projection.h"
#include "vendor/stb_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef KL_DEVICE
#include "reader/selection.h"
#endif

typedef struct {
    kl_epub *epub;
    size_t capacity;
} link_context;

static int link_order(const void *left, const void *right) {
    const kl_epub_link *a = left, *b = right;
    return strcmp(a->href, b->href);
}

static const kl_epub_link *find_link(const kl_epub *epub, const char *href) {
    if (!epub->link_count || !href) return NULL;
    kl_epub_link key = {.href = (char *)href};
    return bsearch(&key, epub->links, epub->link_count, sizeof(*epub->links), link_order);
}

static int load_link(const char *json, size_t length, void *context) {
    link_context *batch = context;
    kl_epub *epub = batch->epub;
    long spine;
    if (kl_core_json_int(json, length, "spine", &spine) || spine < 0) return -1;
    if (epub->link_count == batch->capacity) {
        size_t capacity = batch->capacity ? batch->capacity * 2 : 16;
        kl_epub_link *links = realloc(epub->links, capacity * sizeof(*links));
        if (!links) return -1;
        epub->links = links;
        batch->capacity = capacity;
    }
    char *href = malloc(length + 1), *fragment = malloc(length + 1);
    if (!href || !fragment || kl_core_json_str(json, length, "href", href, length + 1) || !*href ||
        kl_core_json_str(json, length, "fragment", fragment, length + 1)) {
        free(href);
        free(fragment);
        return -1;
    }
    epub->links[epub->link_count++] = (kl_epub_link){.href = href, .fragment = fragment, .spine = (size_t)spine};
    return 0;
}

static void clear_links(kl_epub *epub) {
    for (size_t i = 0; i < epub->link_count; i++) {
        free(epub->links[i].href);
        free(epub->links[i].fragment);
    }
    free(epub->links);
    epub->links = NULL;
    epub->link_count = 0;
}

static void mark_links(kl_epub *epub) {
    kl_core_document *doc = &epub->document;
    kl_core_epub_anchor_span *ranges = calloc(doc->resource_count, sizeof(*ranges));
    if (!ranges) return;
    size_t count = 0;
    for (size_t i = 0; i < doc->resource_count; i++) {
        const kl_core_document_resource *resource = &doc->resources[i];
        if (resource->kind != KL_CORE_RESOURCE_LINK || resource->start >= resource->end ||
            !find_link(epub, resource->target)) continue;
        if (count && resource->start <= ranges[count - 1].end) {
            if (resource->end > ranges[count - 1].end) ranges[count - 1].end = resource->end;
        } else ranges[count++] = (kl_core_epub_anchor_span){resource->start, resource->end};
    }
    if (!count) { free(ranges); return; }
    kl_core_glyph_style_span *styles = calloc(2 * (doc->glyph_style_count + count), sizeof(*styles));
    if (!styles) { free(ranges); return; }
    size_t style = 0, link = 0, used = 0, at = 0;
    while (style < doc->glyph_style_count || link < count) {
        const kl_core_glyph_style_span *glyph = style < doc->glyph_style_count ? &doc->glyph_styles[style] : NULL;
        const kl_core_epub_anchor_span *range = link < count ? &ranges[link] : NULL;
        int styled = glyph && glyph->start <= at;
        int linked = range && range->start <= at;
        size_t next_style = glyph ? (styled ? glyph->end : glyph->start) : SIZE_MAX;
        size_t next_link = range ? (linked ? range->end : range->start) : SIZE_MAX;
        size_t next = next_style < next_link ? next_style : next_link;
        if (styled || linked) {
            kl_core_glyph_style_span span = styled ? *glyph : (kl_core_glyph_style_span){0};
            span.start = (uint32_t)at;
            span.end = (uint32_t)next;
            if (linked) span.flags |= KL_CORE_GLYPH_UNDERLINE;
            styles[used++] = span;
        }
        at = next;
        if (styled && at == glyph->end) style++;
        if (linked && at == range->end) link++;
    }
    free(ranges);
    if (used > KL_CORE_DOCUMENT_MAX_UNITS) { free(styles); return; }
    free(doc->glyph_styles);
    doc->glyph_styles = styles;
    doc->glyph_style_count = used;
}

#ifdef KL_DEVICE
const kl_epub_link *kl_epub_link_at(const kl_epub *epub, kl_core_reader *reader, int x, int y) {
    if (!epub->link_count) return NULL;
    size_t from, to;
    size_t picture = kl_core_reader_picture_at(reader, x, y, NULL, NULL);
    if (picture) {
        from = reader->images[picture - 1].start;
        to = reader->images[picture - 1].end;
    } else if (kl_core_selection_hit(reader, x, y, &from, &to)) return NULL;
    from = kl_text_to_original(reader, from, KL_TEXT_START);
    if (from == SIZE_MAX) return NULL;
    const kl_core_document *doc = &epub->document;
    for (size_t i = 0; i < doc->resource_count; i++) {
        const kl_core_document_resource *resource = &doc->resources[i];
        if (resource->start > from) break;
        if (resource->kind != KL_CORE_RESOURCE_LINK || from >= resource->end) continue;
        const kl_epub_link *link = find_link(epub, resource->target);
        if (link) return link;
    }
    return NULL;
}
#endif

static int east_asian_prose(uint32_t cp) {
    return (cp >= 0x3400 && cp <= 0x4dbf) || (cp >= 0x4e00 && cp <= 0x9fff) ||
           (cp >= 0xf900 && cp <= 0xfaff) || (cp >= 0x20000 && cp <= 0x2fa1f) ||
           (cp >= 0x30000 && cp <= 0x323af) || (cp >= 0x3040 && cp <= 0x30ff) ||
           (cp >= 0x3001 && cp <= 0x303f) || (cp >= 0xff01 && cp <= 0xff0f) ||
           (cp >= 0xff1a && cp <= 0xff20) || (cp >= 0xff5b && cp <= 0xff65) ||
           (cp >= 0x2018 && cp <= 0x201d) || cp == 0x2014 || cp == 0x2026;
}

static int source_line_wrap(const char *html, const kl_core_document_unit *unit) {
    int newline = 0;
    for (size_t i = unit->source; i < unit->end; i++) {
        char ch = html[i];
        if (ch == '\n' || ch == '\r') newline = 1;
        else if (ch != ' ' && ch != '\t') return 0;
    }
    return newline;
}

static int mark_soft_wraps(kl_epub *epub, const char *html, size_t length) {
    const kl_core_document *doc = &epub->document;
    for (size_t i = 1; i + 1 < doc->unit_count; i++) {
        const kl_core_document_unit *unit = &doc->units[i];
        size_t byte = unit->text, before = doc->units[i - 1].text, after = doc->units[i + 1].text;
        uint32_t left, right;
        if (doc->text[byte] != ' ' || unit->end > length || !source_line_wrap(html, unit) ||
            kl_core_utf8_next(doc->text, doc->length, &before, &left) || !east_asian_prose(left) ||
            kl_core_utf8_next(doc->text, doc->length, &after, &right) || !east_asian_prose(right)) continue;
        /* Only the layout skips the space. Page offsets, hashes and sync text
           still refer to the same canonical chapter bytes. */
        if (!epub->soft_wraps) {
            epub->soft_wraps = calloc((doc->length + 7) / 8, 1);
            if (!epub->soft_wraps) return -1;
        }
        epub->soft_wraps[byte / 8] |= (uint8_t)(1u << (byte % 8));
    }
    return 0;
}

typedef struct {
    kl_epub *epub;
    size_t remaining_pixels;
} image_context;

static int load_image(const char *json, size_t length, void *context) {
    image_context *batch = context;
    char target[2048], path[4096];
    if (kl_core_json_str(json, length, "target", target, sizeof(target)) ||
        kl_core_json_str(json, length, "file", path, sizeof(path))) return -1;
    kl_epub *epub = batch->epub;
    kl_core_document *doc = &epub->document;
    uint8_t *pixels = NULL;
    int width = 0, height = 0;
    for (size_t i = 0; i < doc->resource_count; i++) {
        const kl_core_document_resource *resource = &doc->resources[i];
        if (resource->kind != KL_CORE_RESOURCE_IMAGE ||
            resource->start >= resource->end || !resource->target ||
            strcmp(resource->target, target)) continue;
        if (!pixels) {
            if (epub->image_plane_count == sizeof(epub->image_planes) / sizeof(epub->image_planes[0])) break;
            FILE *file = fopen(path, "rb");
            if (!file) break;
            int channels;
            if (stbi_info_from_file(file, &width, &height, &channels) && width > 0 && height > 0 &&
                width <= 65535 && height <= 65535 &&
                (size_t)width <= batch->remaining_pixels / (size_t)height && !fseek(file, 0, SEEK_SET))
                pixels = stbi_load_from_file(file, &width, &height, &channels, 2);
            fclose(file);
            if (!pixels) break;
            size_t count = (size_t)width * height;
            batch->remaining_pixels -= count;
            for (size_t pixel = 0; pixel < count; pixel++) {
                unsigned alpha = pixels[2 * pixel + 1];
                pixels[pixel] = (pixels[2 * pixel] * alpha + 255 * (255 - alpha) + 127) / 255;
            }
            epub->image_planes[epub->image_plane_count++] = pixels;
        }
        if (epub->image_count == doc->resource_count) return -1;
        epub->images[epub->image_count++] = (kl_core_layout_image){
            .start = resource->start, .end = resource->end,
            .width = resource->width ? resource->width : width,
            .height = resource->height ? resource->height : height,
            .pixels = pixels, .pixel_width = width, .pixel_height = height,
            .source_width = width, .source_height = height, .align = resource->align,
            .space_before = resource->space_before, .space_after = resource->space_after,
            .spacing = resource->spacing, .flags = resource->flags, .sizing = resource->sizing,
            .float_side = resource->float_side, .float_gap = resource->float_gap
        };
    }
    return 0;
}

static int compare_image_offsets(const void *left, const void *right) {
    size_t a = ((const kl_core_layout_image *)left)->start, b = ((const kl_core_layout_image *)right)->start;
    return (a > b) - (a < b);
}

static int chapter_number_label(const char *text, size_t length) {
    size_t at = 0;
    uint32_t cp;
    if (kl_core_utf8_next(text, length, &at, &cp) || cp != U'第') return 0;
    int has_number = 0;
    while (at < length && !kl_core_utf8_next(text, length, &at, &cp)) {
        if (kl_core_text_horizontal_space(cp)) continue;
        switch (cp) {
        case U'章': case U'节': case U'回': case U'卷': case U'篇': case U'部':
            while (at < length) {
                if (kl_core_utf8_next(text, length, &at, &cp) || !kl_core_text_horizontal_space(cp)) return 0;
            }
            return has_number;
        case U'零': case U'〇': case U'一': case U'二': case U'两': case U'三': case U'四':
        case U'五': case U'六': case U'七': case U'八': case U'九': case U'十': case U'百':
        case U'千': case U'万':
            break;
        default:
            if (!(cp >= '0' && cp <= '9') && !(cp >= U'０' && cp <= U'９')) return 0;
        }
        has_number = 1;
    }
    return 0;
}

static const kl_core_heading_style chapter_number_style = {
    .level = 1, .scale = 780, .line_height = 1280, .align = KL_CORE_ALIGN_LEFT,
    .before = -1900, .after = -240, .weight = 1, .spacing = 3, .gray = 76, .reader_typography = 1
};
static const kl_core_heading_style section_opening_style = {
    .level = 3, .scale = 1130, .line_height = 1270, .align = KL_CORE_ALIGN_LEFT,
    .before = -600, .after = -540, .weight = 1, .spacing = 3, .gray = 36, .reader_typography = 1
};

static int load_document(kl_epub *epub, const kl_worker *worker, const char *html, size_t length, const char *title, int scanning) {
    if (kl_core_json_str(worker->reply, worker->length, "result.chapterOpening.title",
                    epub->opening_title, sizeof(epub->opening_title)) ||
        kl_core_json_str(worker->reply, worker->length, "result.chapterOpening.number",
                    epub->opening_number, sizeof(epub->opening_number))) {
        epub->opening_title[0] = epub->opening_number[0] = '\0';
    }
    if (epub->opening_title[0]) {
        char display_title[sizeof(epub->opening_title)];
        if (!kl_core_json_str(worker->reply, worker->length, "result.chapterOpeningDisplayTitle", display_title, sizeof(display_title)))
            snprintf(epub->opening_title, sizeof(epub->opening_title), "%s", display_title);
    }
    size_t limit = worker->length < KL_EPUB_LAYOUT_CSS_LIMIT ? worker->length : KL_EPUB_LAYOUT_CSS_LIMIT;
    size_t publisher_limit = worker->length < KL_EPUB_PUBLISHER_CSS_LIMIT ? worker->length : KL_EPUB_PUBLISHER_CSS_LIMIT;
    char *css = malloc(limit + 1);
    char *publisher = malloc(publisher_limit + 1);
    if (!css || !publisher) {
        free(css);
        free(publisher);
        return -1;
    }
    if (kl_core_json_str(worker->reply, worker->length, "result.css", css, limit + 1)) css[0] = '\0';
    if (kl_core_json_str(worker->reply, worker->length, "result.publisherCss", publisher, publisher_limit + 1))
        publisher[0] = '\0';
    kl_core_document *doc = &epub->document;
    int rc = kl_epub_parse_document(doc, html, length, css, strlen(css), publisher, strlen(publisher));
    free(css);
    free(publisher);
    if (rc || !doc->text) return -1;
    if (scanning) {
        if (!doc->resource_count) return 0;
        epub->images = calloc(doc->resource_count, sizeof(*epub->images));
        if (!epub->images) return -1;
        for (size_t i = 0; i < doc->resource_count; i++) {
            const kl_core_document_resource *r = &doc->resources[i];
            if (r->kind == KL_CORE_RESOURCE_IMAGE && r->start < r->end && r->end <= doc->length)
                epub->images[epub->image_count++] = (kl_core_layout_image){.start = r->start, .end = r->end};
        }
        qsort(epub->images, epub->image_count, sizeof(*epub->images), compare_image_offsets);
        return 0;
    }
    if (mark_soft_wraps(epub, html, length)) return -1;
    if (doc->resource_count && kl_core_json_has(worker->reply, worker->length, "result.epubLinks")) {
        link_context batch = {.epub = epub};
        if (!kl_core_json_array_view(worker->reply, worker->length, "result.epubLinks", load_link, &batch) && epub->link_count) {
            qsort(epub->links, epub->link_count, sizeof(*epub->links), link_order);
            mark_links(epub);
        } else clear_links(epub);
    }

    if (doc->block_count) {
        epub->headings = calloc(doc->block_count, sizeof(*epub->headings));
        if (!epub->headings) return -1;
        size_t first = strspn(doc->text, " \t\r\n");
        size_t next_opening = 0, title_length = title ? strlen(title) : 0;
        for (size_t i = 0; i < doc->block_count; i++) {
            const kl_core_document_block *block = &doc->blocks[i];
            size_t count = epub->heading_count;
            if (block->start >= block->end ||
                (count && block->start < epub->headings[count - 1].end)) continue;
            kl_core_heading_style style = block->style;
            const kl_core_document_block *following = i + 1 < doc->block_count ? &doc->blocks[i + 1] : NULL;
            int leading = block->start <= first && first < block->end;
            int subsequent = next_opening && block->start == next_opening;
            if (following && (following->kind != KL_CORE_BLOCK_HEADING || following->start < block->end ||
                following->start - block->end > strspn(doc->text + block->end, " \t\r\n"))) following = NULL;
            if ((leading || subsequent) && block->kind == KL_CORE_BLOCK_HEADING) {
                if (leading && block->level <= 2 && following && following->level <= 2 &&
                    chapter_number_label(doc->text + first, block->end - first)) {
                    style = chapter_number_style;
                    next_opening = following->start;
                } else {
                    style = block->level > 2 ? section_opening_style : kl_core_chapter_opening_style;
                    if (subsequent) style.before = 0;
                    if ((style.rule & KL_CORE_HEADING_CHAPTER_OPENING) && following && following->level > 2)
                        next_opening = following->start;
                }
            } else if (leading && block->kind == KL_CORE_BLOCK_PARAGRAPH && title_length &&
                       block->end - first == title_length && !memcmp(doc->text + first, title, title_length)) {
                style = kl_core_chapter_opening_style;
            }
            if (!style.level) continue;
            epub->headings[count] = style;
            epub->headings[count].start = block->start;
            epub->headings[count].end = block->end;
            epub->heading_count++;
        }
    }
    if (doc->resource_count) {
        epub->images = calloc(doc->resource_count, sizeof(*epub->images));
        if (!epub->images) return -1;
        image_context batch = {epub, KL_EPUB_IMAGE_PIXELS};
        if (kl_core_json_array_view(worker->reply, worker->length, "result.images", load_image, &batch)) return -1;
        qsort(epub->images, epub->image_count, sizeof(*epub->images), compare_image_offsets);
    }
    return 0;
}

static int projected_span(const kl_core_reader *view, size_t start, size_t end, size_t *first, size_t *last) {
    /* Give a replacement crossing a style boundary to the run containing its
       first character. Both neighbouring runs then share the same boundary. */
    *first = kl_text_to_display(view, start, KL_TEXT_END);
    *last = kl_text_to_display(view, end, KL_TEXT_END);
    return *first != SIZE_MAX && *last != SIZE_MAX && *first < *last;
}

int kl_epub_load(kl_epub *epub, const kl_worker *worker, const char *html, size_t length, const char *title) {
    return load_document(epub, worker, html, length, title, 0);
}

int kl_epub_scan(kl_epub *epub, const kl_worker *worker, const char *html, size_t length) {
    return load_document(epub, worker, html, length, NULL, 1);
}

int kl_epub_project(kl_epub *epub, kl_book_notes *notes, const kl_core_reader *view) {
    kl_core_document *doc = &epub->document;
    for (size_t i = 0; i < epub->image_count; i++) {
        const kl_core_layout_image *image = &epub->images[i];
        size_t start = kl_text_to_display(view, image->start, KL_TEXT_START);
        size_t end = kl_text_to_display(view, image->end, KL_TEXT_END);
        if (start == SIZE_MAX || end == SIZE_MAX || end < start || end - start != image->end - image->start ||
            memcmp(view->text + start, doc->text + image->start, end - start)) return -1;
    }
    uint8_t *soft_wraps = NULL;
    if (epub->soft_wraps) {
        soft_wraps = calloc((view->length + 7) / 8, 1);
        if (!soft_wraps) return -1;
        for (size_t i = 0; i < doc->length; i++) {
            if (!(epub->soft_wraps[i / 8] & (1u << (i % 8)))) continue;
            size_t start = kl_text_to_display(view, i, KL_TEXT_START);
            size_t end = kl_text_to_display(view, i + 1, KL_TEXT_END);
            if (start < view->length && end == start + 1 && view->text[start] == ' ')
                soft_wraps[start / 8] |= (uint8_t)(1u << (start % 8));
        }
    }
    if (kl_book_notes_project(notes, view)) {
        free(soft_wraps);
        return -1;
    }
    free(epub->soft_wraps);
    epub->soft_wraps = soft_wraps;
    for (size_t i = 0; i < epub->image_count; i++) {
        kl_core_layout_image *image = &epub->images[i];
        image->start = kl_text_to_display(view, image->start, KL_TEXT_START);
        image->end = kl_text_to_display(view, image->end, KL_TEXT_END);
    }
    size_t used = 0;
    for (size_t i = 0; i < epub->heading_count; i++) {
        kl_core_heading_style heading = epub->headings[i];
        if (!projected_span(view, heading.start, heading.end, &heading.start, &heading.end)) continue;
        if (heading.left_rule_end) {
            size_t end = kl_text_to_display(view, heading.left_rule_end, KL_TEXT_END);
            heading.left_rule_end = end == SIZE_MAX ? 0 : end;
        }
        if (heading.right_rule_end) {
            size_t end = kl_text_to_display(view, heading.right_rule_end, KL_TEXT_END);
            heading.right_rule_end = end == SIZE_MAX ? 0 : end;
        }
        epub->headings[used++] = heading;
    }
    epub->heading_count = used;
    used = 0;
    for (size_t i = 0; i < doc->glyph_style_count; i++) {
        kl_core_glyph_style_span span = doc->glyph_styles[i];
        size_t start, end;
        if (!projected_span(view, span.start, span.end, &start, &end)) continue;
        span.start = (uint32_t)start;
        span.end = (uint32_t)end;
        doc->glyph_styles[used++] = span;
    }
    doc->glyph_style_count = used;
    used = 0;
    for (size_t i = 0; i < doc->epub_anchor_count; i++) {
        kl_core_epub_anchor_span span = doc->epub_anchors[i];
        size_t start, end;
        if (!projected_span(view, span.start, span.end, &start, &end)) continue;
        doc->epub_anchors[used++] = (kl_core_epub_anchor_span){(uint32_t)start, (uint32_t)end};
    }
    doc->epub_anchor_count = used;
    used = 0;
    for (size_t i = 0; i < doc->epub_code_count; i++) {
        kl_core_epub_code_box box = doc->epub_codes[i];
        size_t start, end;
        if (!projected_span(view, box.start, box.end, &start, &end)) continue;
        box.start = (uint32_t)start;
        box.end = (uint32_t)end;
        doc->epub_codes[used++] = box;
    }
    doc->epub_code_count = used;
    epub->projection = view->projection;
    epub->display = view->text;
    epub->display_length = view->length;
    return 0;
}

int kl_epub_open(kl_epub *epub, const kl_book_notes *notes, kl_core_reader *reader,
                 const kl_core_reader_style *style, int width, int height, const char *menu_font) {
    const kl_core_document *doc = &epub->document;
    const char *text = epub->display ? epub->display : doc->text;
    size_t length = epub->display ? epub->display_length : doc->length;
    if (kl_core_reader_prepare(reader, text, length, style, width, height)) return -1;
    reader->projection = epub->projection;
    reader->epub_word_spacing = 1;
    reader->epub_soft_wraps = epub->soft_wraps;
    reader->epub_anchors = doc->epub_anchors;
    reader->epub_anchor_count = doc->epub_anchor_count;
    reader->epub_codes = doc->epub_codes;
    reader->epub_code_count = doc->epub_code_count;
    memcpy(reader->opening_title, epub->opening_title, sizeof(epub->opening_title));
    memcpy(reader->opening_number, epub->opening_number, sizeof(epub->opening_number));
    if (reader->opening_title[0] || (epub->heading_count && epub->headings[0].reader_typography))
        kl_core_reader_prefer_heading_font(reader, menu_font);
    return (notes->marker_count && kl_core_reader_set_markers(reader, notes->markers, notes->marker_count)) ||
           kl_core_reader_set_headings(reader, epub->headings, epub->heading_count) ||
           kl_core_reader_set_glyph_styles(reader, doc->glyph_styles, doc->glyph_style_count) ||
           kl_core_reader_set_images(reader, epub->images, epub->image_count) ||
           kl_core_reader_initial_layout(reader);
}

void kl_epub_close(kl_epub *epub) {
    clear_links(epub);
    for (size_t i = 0; i < epub->image_plane_count; i++) stbi_image_free(epub->image_planes[i]);
    free(epub->images);
    free(epub->headings);
    free(epub->soft_wraps);
    kl_core_document_free(&epub->document);
    *epub = (kl_epub){0};
}
