#include "annotations.h"
#include "text_projection.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static kl_core_reader chapter(const char *text, uint64_t fingerprint) {
    return (kl_core_reader){.text = (char *)text, .length = strlen(text), .document_hash = fingerprint,
                       .layout = {.page_count = 1}};
}

int main(int argc, char **argv) {
    assert(argc == 2);
    const char *prose = "序。\n灯塔　亮了。\n船驶入港湾。";
    kl_passage span = kl_text_find_passage(prose, "序。", "\n灯塔亮了。\n", "船驶入", 1);
    assert(span.start == strlen("序。") && span.end == strlen("序。\n灯塔　亮了。\n"));
    assert(kl_text_find_passage(prose, "", "　\n", "", 1).start == SIZE_MAX);
    assert(kl_text_find_passage(prose, "", "　\n灯塔", "", 8).start == SIZE_MAX);
    assert(kl_text_find_passage("aaaa", "", "aaa", "", 1).start == SIZE_MAX);
    assert(kl_text_find_passage("灯塔亮了。\n灯塔 亮了。", "", "灯塔亮了。", "", 1).start == SIZE_MAX);
    assert(kl_text_find_passage(prose, "", "灯塔灭了。", "", 1).start == SIZE_MAX);
    span = kl_text_find_passage("航🙂　海\t灯", "", "🙂\n海", "", 1);
    assert(span.start == strlen("航") && span.end == strlen("航🙂　海"));
    const char *original = "且說玄德正在徐州。\n再說玄德屯兵新野。";
    const char *quote = "玄德";
    size_t anchor = (size_t)(strstr(original, "玄德屯兵") - original);
    char path[1024];
    int size = snprintf(path, sizeof(path), "%s.annotations.json", argv[1]);
    assert(size > 0 && (size_t)size < sizeof(path));
    FILE *file = fopen(path, "w");
    assert(file);
    assert(fprintf(file, "{\"version\":1,\"androidImports\":[\"h:123\",\"h:456\"],"
                         "\"items\":[{\"chapter\":\"one\",\"document\":\"0000000000000001\","
                         "\"start\":%zu,\"end\":%zu,\"quote\":\"%s\",\"note\":\"記得這一處\","
                         "\"androidKey\":\"h:123\",\"androidNote\":\"手機原文\"}]}\n",
                   anchor, anchor + strlen(quote), quote) > 0);
    assert(fclose(file) == 0);

    kl_core_reader unchanged = chapter(original, 1);
    kl_core_reader inserted = chapter("新增一句。\n且說玄德正在徐州。\n再說玄德屯兵新野。", 2);
    kl_core_reader removed = chapter("新增一句。\n且說玄德正在徐州。", 3);
    kl_core_reader right_context = chapter("且說玄德正在徐州。\n該日玄德屯兵新野。", 4);
    size_t located;
    kl_annotations marks = {0};
    kl_annotations_load(&marks, argv[1]);
    assert(marks.writable && marks.count == 1 && !marks.entries[0].contextual);
    assert(kl_annotation_resolve(&marks.entries[0], &inserted, &located) == -1);
    kl_annotations_capture_anchors(&marks, &inserted, "one");
    assert(!marks.entries[0].contextual);
    kl_annotations_capture_anchors(&marks, &unchanged, "one");
    kl_annotations_free(&marks);
    kl_annotations_load(&marks, argv[1]);
    assert(marks.writable && marks.count == 1);
    const kl_annotation *mark = &marks.entries[0];
    assert(mark->contextual && !mark->unique_quote && !strcmp(mark->note, "記得這一處"));
    assert(!strcmp(mark->android_key, "h:123") && !strcmp(mark->android_note, "手機原文"));
    assert(!strcmp(marks.android_imports, "[\"h:123\",\"h:456\"]"));
    assert(!kl_annotation_resolve(mark, &unchanged, &located) && located == anchor);
    assert(!kl_annotation_resolve(mark, &inserted, &located));
    assert(inserted.text + located == strstr(inserted.text, "玄德屯兵"));
    assert(!kl_annotation_resolve(mark, &right_context, &located));
    assert(right_context.text + located == strstr(right_context.text, "玄德屯兵"));
    assert(kl_annotation_resolve(mark, &removed, &located) == -1);
    kl_core_reader repeated = chapter("且說玄德正在徐州。\n再說玄德屯兵新野。\n"
                                 "且說玄德正在徐州。\n再說玄德屯兵新野。", 5);
    assert(kl_annotation_resolve(mark, &repeated, &located) == -1);
    kl_annotations_free(&marks);
    puts("Annotation anchors survive insertions and reject ambiguous or deleted occurrences");
    return 0;
}
