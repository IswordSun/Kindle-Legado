#include "reader/layout.h"

#include <assert.h>
#include <string.h>

static int cell(void *context, uint32_t cp) {
    (void)context;
    (void)cp;
    return 10;
}

static kl_core_layout_marker reference(const char *body, const char *source, const char *label) {
    const char *start = strstr(body, source);
    assert(start);
    size_t offset = (size_t)(start - body);
    return (kl_core_layout_marker){
        .start = offset, .end = offset + strlen(source), .label = label, .keep_with_previous = 1,
    };
}

static void check(const char *body, int width, const kl_core_layout_marker *markers, size_t count,
                  const char *second_line, const char *before_break, const char *closing) {
    kl_core_layout_config config = {.width = width, .height = 200, .line_height = 20, .font_size = 20};
    kl_core_layout layout = {0};
    assert(!kl_core_layout_build_content(body, strlen(body), &config, cell, NULL,
                                    NULL, 0, markers, count, &layout));
    assert(layout.line_count >= 2);
    const kl_core_text_line *line = &layout.lines[1];
    assert(!strncmp(body + line->start, second_line, strlen(second_line)));
    const char *boundary = strstr(body, before_break);
    assert(boundary && layout.lines[0].end == (size_t)(boundary - body));
    if (closing) {
        const char *punctuation = strstr(body, closing);
        assert(punctuation && (size_t)(punctuation - body) < line->end);
    }
    kl_core_layout_free(&layout);
}

int main(void) {
    const char *single = "甲乙丙丁戊 [ 1 ] 。己庚辛";
    kl_core_layout_marker first = reference(single, "[ 1 ]", "[1]");
    check(single, 90, &first, 1, "戊", "戊", "。");

    const char *adjacent = "甲乙丙丁戊 [ 1 ] [2]　，己庚辛";
    kl_core_layout_marker markers[] = {
        reference(adjacent, "[ 1 ]", "[1]"), reference(adjacent, "[2]", "[2]")
    };
    check(adjacent, 130, markers, 2, "戊", "戊", "，");
    check("甲乙丙丁  。戊己庚", 60, NULL, 0, "丁", "丁", "。");

    const char *glued = "甲乙丙丁\xc2\xa0戊己庚";
    check(glued, 40, NULL, 0, "丁\xc2\xa0戊", "丁", NULL);
    check(glued, 50, NULL, 0, "丁\xc2\xa0戊", "丁", NULL);
    check("甲乙丙丁 戊己庚", 50, NULL, 0, "戊", "戊", NULL);

    const char *paragraph = "甲乙丙丁戊 [ 1 ]\n。己庚辛";
    first = reference(paragraph, "[ 1 ]", "[1]");
    check(paragraph, 100, &first, 1, "。", "\n", NULL);
    return 0;
}
