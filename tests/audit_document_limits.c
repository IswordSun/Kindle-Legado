// Regression tests for the native chapter parser's capacity handling.
//
// A chapter must stay readable when one optional structure exceeds the
// parser's bounds: an over-long attribute value, more blocks/anchors/links
// than ITEM_LIMIT, or deeper nesting than DEPTH_LIMIT. Before the fix each of
// these returned -2 ("capacity/allocation failure"), which document_parse()
// deliberately never retries, so the whole chapter became unreadable.
//
// Build with -fsanitize=address,undefined so any out-of-bounds access while
// degrading also fails the test.
#define _POSIX_C_SOURCE 200809L
#include "chapter/document.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void expect_readable(const char *label, const char *html, size_t length, size_t minimum_text) {
    kl_core_document doc;
    int rc = kl_core_document_parse(html, length, &doc);
    if (rc) {
        printf("FAIL %-34s parse returned %d (chapter unreadable)\n", label, rc);
        failures++;
        return;
    }
    if (!(doc.warnings & KL_CORE_DOC_UNSUPPORTED) || doc.block_count > 4096 ||
        doc.anchor_count > 4096 || doc.resource_count > 4096) {
        printf("FAIL %s did not signal bounded fallback\n", label);
        failures++;
    }
    if (!doc.text || doc.length < minimum_text) {
        printf("FAIL %-34s text lost: length=%zu expected>=%zu\n", label, doc.length, minimum_text);
        failures++;
    } else {
        printf("ok   %-34s rc=0 length=%zu units=%zu blocks=%zu anchors=%zu resources=%zu\n",
               label, doc.length, doc.unit_count, doc.block_count, doc.anchor_count, doc.resource_count);
    }
    kl_core_document_free(&doc);
}

static char *build(size_t *length, const char *prefix, const char *repeat, size_t copies,
                   const char *suffix) {
    size_t prefix_length = strlen(prefix), repeat_length = strlen(repeat), suffix_length = strlen(suffix);
    size_t total = prefix_length + repeat_length * copies + suffix_length + 1;
    char *buffer = malloc(total);
    if (!buffer) { *length = 0; return NULL; }
    size_t at = 0;
    memcpy(buffer + at, prefix, prefix_length); at += prefix_length;
    for (size_t i = 0; i < copies; i++) { memcpy(buffer + at, repeat, repeat_length); at += repeat_length; }
    memcpy(buffer + at, suffix, suffix_length); at += suffix_length;
    buffer[at] = 0;
    *length = at;
    return buffer;
}

/* An attribute value longer than the decoder bound must not drop the chapter. */
static void over_long_attributes(void) {
    enum { PAD = 5000 };
    char *value = malloc(PAD + 1);
    if (!value) { printf("FAIL allocation\n"); failures++; return; }
    memset(value, 'A', PAD);
    value[PAD] = 0;

    static const struct { const char *label, *open, *close; } cases[] = {
        {"data: URI image src", "<html><body><p><img src=\"data:image/png;base64,", "\"/>tail</p></body></html>"},
        {"inline style", "<html><body><p style=\"", "\">styled</p></body></html>"},
        {"class list", "<html><body><p class=\"", "\">classified</p></body></html>"},
        {"anchor href", "<html><body><p><a href=\"", "\">linked</a></p></body></html>"},
        {"element id", "<html><body><p id=\"", "\">identified</p></body></html>"},
        {"image alt", "<html><body><p><img src=\"a.png\" alt=\"", "\"/></p></body></html>"},
        {"width attribute", "<html><body><p><img src=\"a.png\" width=\"", "\"/></p></body></html>"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        size_t length = 0;
        char *html = build(&length, cases[i].open, value, 1, cases[i].close);
        if (!html) { printf("FAIL allocation\n"); failures++; continue; }
        expect_readable(cases[i].label, html, length, 4);
        free(html);
    }
    free(value);
}

/* More blocks, anchors and resources than ITEM_LIMIT must degrade, not fail. */
static void structural_item_limit(void) {
    enum { COUNT = 5000 };
    size_t length = 0;
    char *html = build(&length, "<html><body>", "<p>para</p>", COUNT, "</body></html>");
    if (!html) { printf("FAIL allocation\n"); failures++; return; }
    expect_readable("5000 paragraphs", html, length, COUNT * 5 - 1);
    free(html);

    /* Distinct identifiers, so the anchor table really grows past ITEM_LIMIT. */
    size_t capacity = 32 + COUNT * 32;
    html = malloc(capacity);
    if (!html) { printf("FAIL allocation\n"); failures++; return; }
    size_t at = (size_t)snprintf(html, capacity, "<html><body>");
    for (size_t i = 0; i < COUNT; i++)
        at += (size_t)snprintf(html + at, capacity - at, "<a id=\"a%zu\">t</a>", i);
    at += (size_t)snprintf(html + at, capacity - at, "</body></html>");
    length = at;
    expect_readable("5000 anchors", html, length, COUNT);
    free(html);

    html = build(&length, "<html><body>", "<a href=\"x\">t</a>", COUNT, "</body></html>");
    if (!html) { printf("FAIL allocation\n"); failures++; return; }
    expect_readable("5000 links", html, length, COUNT);
    free(html);

    html = build(&length, "<html><body>", "<img src=\"a.png\"/>", COUNT, "</body></html>");
    if (!html) { printf("FAIL allocation\n"); failures++; return; }
    expect_readable("5000 images", html, length, COUNT * strlen("【图片】"));
    free(html);
}

/* Deeper nesting than DEPTH_LIMIT must degrade, not fail. */
static void structural_depth_limit(void) {
    enum { DEPTH = 80 };
    size_t length = 0;
    char *html = build(&length, "<html><body>", "<div>", DEPTH, "deep");
    if (!html) { printf("FAIL allocation\n"); failures++; return; }
    /* Close every opened element so the document is well formed. */
    char *closed = malloc(length + DEPTH * 6 + 32);
    if (!closed) { printf("FAIL allocation\n"); failures++; free(html); return; }
    size_t at = 0;
    memcpy(closed, html, length); at = length;
    for (size_t i = 0; i < DEPTH; i++) { memcpy(closed + at, "</div>", 6); at += 6; }
    memcpy(closed + at, "</body></html>", 14); at += 14;
    expect_readable("80 nested divs", closed, at, 4);
    free(closed);
    free(html);
}

static void preserve_boundaries(void) {
    char html[4096] = "<body><p>first";
    for (int i = 0; i < 80; i++) strcat(html, "<span>");
    strcat(html, "visible<script>if (x<y) z()</script><b hidden><i>secret</i></b><br/>end");
    for (int i = 0; i < 80; i++) strcat(html, "</span>");
    strcat(html, "last</p><p id='after'>after</p></body>");
    kl_core_document doc;
    if (kl_core_document_parse(html, strlen(html), &doc)) { failures++; return; }
    if (!strstr(doc.text, "firstvisible") || !strstr(doc.text, "endlast\nafter") ||
        strstr(doc.text, "secret") || strstr(doc.text,"if (") || doc.anchor_count != 1 ||
        strcmp(doc.text + doc.anchors[0].text, "after") || doc.block_count != 2 ||
        (doc.warnings & KL_CORE_DOC_MARKUP_RECOVERED)) {
        printf("FAIL deep text, frames or anchor lost: %s\n", doc.text);
        failures++;
    }
    kl_core_document_free(&doc);

    size_t len;
    char *text = build(&len, "", "text\n", 5000, "tail");
    if (!text || kl_core_document_parse_text(text, len, &doc)) { free(text); failures++; return; }
    if (doc.block_count != 4096 || doc.length != len || memcmp(doc.text, text, len)) {
        puts("FAIL TXT saturation");
        failures++;
    }
    kl_core_document_free(&doc);
    free(text);
}

int main(void) {
    preserve_boundaries();
    over_long_attributes();
    structural_item_limit();
    structural_depth_limit();
    if (failures) {
        printf("audit_document_limits: %d failure(s)\n", failures);
        return 1;
    }
    printf("audit_document_limits: all cases readable\n");
    return 0;
}
