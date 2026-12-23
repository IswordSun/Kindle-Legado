#ifndef KL_CORE_READER_LAYOUT_H
#define KL_CORE_READER_LAYOUT_H
#include <stddef.h>
#include <stdint.h>
typedef int (*kl_core_measure_fn)(void *context, uint32_t codepoint);
enum {
    KL_CORE_GLYPH_FAMILY_BODY, KL_CORE_GLYPH_FAMILY_DEFAULT, KL_CORE_GLYPH_FAMILY_SANS, KL_CORE_GLYPH_FAMILY_SERIF,
    KL_CORE_GLYPH_FAMILY_MONO, KL_CORE_GLYPH_FAMILY_FANG_SONG, KL_CORE_GLYPH_FAMILY_FANG_ZI_JI, KL_CORE_GLYPH_FAMILY_YOU_SONG,
    KL_CORE_GLYPH_FAMILY_JIN_KAI, KL_CORE_GLYPH_FAMILY_YUN_HEI, KL_CORE_GLYPH_FAMILY_COUNT
};
enum { KL_CORE_GLYPH_RAISED=1u, KL_CORE_GLYPH_ITALIC=2u, KL_CORE_GLYPH_BOLD=4u, KL_CORE_GLYPH_NORMAL_WEIGHT=8u,
       KL_CORE_GLYPH_COLOR=16u, KL_CORE_GLYPH_LOWERED=32u, KL_CORE_GLYPH_UNDERLINE=64u, KL_CORE_GLYPH_STRIKE=128u };
typedef struct {
    uint32_t start,end;
    uint16_t scale,line_height;
    uint8_t flags,family,gray,translated,paragraph;
    uint8_t code_align; /* KL_CORE_ALIGN_* plus one, for a paragraph starting on CODE */
    uint8_t code_crlf; /* source CRLF normalized to one display newline */
} kl_core_glyph_style_span;
enum { KL_CORE_ALIGN_CENTER, KL_CORE_ALIGN_LEFT, KL_CORE_ALIGN_RIGHT, KL_CORE_ALIGN_JUSTIFY };
enum { KL_CORE_HEADING_RULE_LEFT=1, KL_CORE_HEADING_RULE_RIGHT=2, KL_CORE_HEADING_CHAPTER_OPENING=4 };
typedef struct { uint32_t start,end; } kl_core_epub_anchor_span;
/* A marked chapter byte stays in the source coordinate space but has no glyph. */
static inline int kl_core_epub_soft_wrap_at(const uint8_t *wraps,size_t byte){
    return wraps&&(wraps[byte/8]&(1u<<(byte%8)));
}
enum { KL_CORE_CODE_MARGIN_TOP=1u,KL_CORE_CODE_MARGIN_BOTTOM=2u };
/* A code element's indexed text interval can include the preceding buffered
   text inside PRE. Source identifies the element for stylesheet reapplication. */
typedef struct {
    uint32_t start,end,source;
    uint16_t scale;
    uint8_t edges,align;
} kl_core_epub_code_box;
enum { KL_CORE_LIST_UNSET,KL_CORE_LIST_NONE,KL_CORE_LIST_DISC,KL_CORE_LIST_CIRCLE,KL_CORE_LIST_SQUARE,
       KL_CORE_LIST_DECIMAL,KL_CORE_LIST_DECIMAL_ZERO,KL_CORE_LIST_LOWER_ALPHA,KL_CORE_LIST_UPPER_ALPHA,
       KL_CORE_LIST_LOWER_GREEK,KL_CORE_LIST_LOWER_ROMAN,KL_CORE_LIST_UPPER_ROMAN };
typedef struct { int32_t ordinal; uint8_t kind,depth; } kl_core_epub_list_item;
/* Heading source spans remain in the original text/cloud coordinate space. */
typedef struct {
    size_t start,end; unsigned level;
    int scale,line_height,align,before,after,weight; unsigned spacing; int rule;
    int paragraph;
    unsigned gray, line_height_explicit;
    int caption_margin; /* encoded using the same px/milli-em convention */
    int publisher; /* book-supplied heading, whose bold weight is paint only */
    int indent_units; /* thousandths of a glyph cell plus one, or zero if unspecified */
    int reader_indent; /* imported EPUB prose follows the first-line setting */
    int ordinary; /* publisher paragraph using the normal body line box */
    int no_hyphens;
    int left_margin,right_margin;
    unsigned side_spacing;
    kl_core_epub_list_item list;
    int preformatted;
    /* A publisher border can span several nested headings on the same page. */
    size_t left_rule_end,right_rule_end;
    int right_rule_width;
    int reader_typography; /* Reader-defined chapter and section typography. */
} kl_core_heading_style;
typedef struct {
    size_t start,end; int line_height,text_height,before,after,inset,align;
    kl_core_measure_fn measure; void *context;
    int paragraph;
    int side_margin;
    int first_indent; /* pixels, at the beginning of this block only */
    int wrap;
    int no_hyphens;
    int left_margin,right_margin;
    int preformatted;
    int use_reader_paragraph_gap;
} kl_core_layout_heading;
enum { KL_CORE_LAYOUT_MAX_HEADINGS=16384 };
/* Whitespace within a TXT line, matching the importer's trimmed titles. */
static inline int kl_core_text_horizontal_space(uint32_t cp) {
    return cp==' '||cp=='\t'||cp==0x85||cp==0xa0||cp==0x1680||
           (cp>=0x2000&&cp<=0x200a)||cp==0x2028||cp==0x2029||
           cp==0x202f||cp==0x205f||cp==0x3000;
}
typedef struct {
    int width, height, line_height, paragraph_gap, indent, font_size;
    int normalize_txt_indent, skip_blank_lines;
    int line_spacing; /* Additional space already included in the prose line height. */
    int text_height; /* final line ink/metrics box; 0 keeps legacy line-height fit */
    int image_margin,image_top; /* full-bleed extensions beyond text bounds */
    const kl_core_layout_heading *headings; size_t heading_count;
    int balance; /* share unused line-fit space on continued text pages */
    int (*measure_at)(void *,size_t,uint32_t,unsigned);
    void *measure_context;
    int image_bottom, image_viewport_height;
    /* When installed, measure_at receives the original code point, including tab.
       metrics_at accumulates the line ink extents and preferred baseline step. */
    int (*metrics_at)(void *,size_t,uint32_t,unsigned,int,int *,int *,int *);
    int block_images; /* fallback when a wrapped image cannot share a page with its notes */
    int epub_word_spacing;
    const uint8_t *epub_soft_wraps;
    const kl_core_epub_anchor_span *epub_anchors;
    size_t epub_anchor_count;
    const kl_core_epub_code_box *epub_codes; size_t epub_code_count;
    const kl_core_glyph_style_span *(*style_at)(void *,size_t);
    int opening_inset; /* Set aside space for a source title outside the body text. */
} kl_core_layout_config;
enum { KL_CORE_IMAGE_FIT_WIDTH=1u,KL_CORE_IMAGE_FULL_PAGE=2u,KL_CORE_IMAGE_BLEED_LEFT=4u,
       KL_CORE_IMAGE_BLEED_RIGHT=8u,KL_CORE_IMAGE_BLEED_TOP=16u,
       KL_CORE_IMAGE_BLEED_BOTTOM=32u,KL_CORE_IMAGE_STRETCH=64u,KL_CORE_IMAGE_CROP=128u,
       KL_CORE_IMAGE_BASELINE=256u };
/* Positive lengths are px; negative lengths are milli-em, or milli-percent
   when the matching bit in percent is set. Zero means auto/unconstrained. */
typedef struct { int width,height,max_width,max_height; unsigned percent; } kl_core_image_sizing;
/* Images borrow decoded image planes; unknown source dimensions initially reserve a compact loading box.
   Once dimensions arrive the reader reflows while keeping its source anchor. */
typedef struct {
    size_t start,end;
    int width,height;
    uint8_t *pixels; int pixel_width,pixel_height;
    int source_width,source_height; /* decoded original ratio, independent of downsampling */
    int align,space_before,space_after; unsigned spacing,flags; /* 0 center, 1 left, 2 right; negative spacing is milli-em */
    kl_core_image_sizing sizing;
    int rgb; /* optional R/G/B planes follow the grayscale pixels */
    int silent_placeholder;
    int float_side,float_gap; /* 1 left, 2 right; negative gap is milli-em */
} kl_core_layout_image;
/* Replaces a source span visually without changing document/cloud anchors.
   An empty label hides a linked endnote body from the main reading flow. */
typedef struct {
    size_t start,end;
    const char *label;
    int keep_with_previous; /* numeric annotation attached to the preceding text */
} kl_core_layout_marker;
typedef struct { size_t start, end; int x, y; unsigned image; int width,height; unsigned heading;
                 int extra; unsigned steps; int before,after,baseline_raise;
                 size_t float_group,word_pad; int epub_spacing,hyphen_width,left_edge;
                 /* Fragments share the complete row's justification and ink metrics. */
                 unsigned step_offset; int inline_continuation,image_y;
                 int text_right; /* Screen position after the last rendered glyph. */ } kl_core_text_line;
typedef struct { size_t start, next, first_line, line_count; } kl_core_text_page;
typedef struct {
    kl_core_text_line *lines;
    kl_core_text_page *pages;
    size_t line_count, page_count;
    int opening_inset;
    int *word_pads;
    size_t word_pad_count;
    void *decoration;void (*free_decoration)(void *);
} kl_core_layout;
/* Extra spacing for one layout step of a justified line; zero when the line is
   not justified. Every consumer that measures glyph advances must add it. */
static inline int kl_core_line_pad(const kl_core_layout *layout,const kl_core_text_line *line,unsigned step) {
    if(!line || line->extra <= 0 || line->steps<2) return 0;
    step+=line->step_offset;
    if(step>=line->steps-1)return 0;
    if(line->word_pad)return layout->word_pads[line->word_pad-1+step];
    unsigned gaps=line->steps-1; /* no padding after the final visible element */
    if(line->epub_spacing){
        float gap=(float)line->extra/(float)gaps;
        return (int)((step+1)*gap)-(int)(step*gap);
    }
    int base = line->extra / (int)gaps;
    int rem = line->extra % (int)gaps;
    return base + ((int)step < rem ? 1 : 0);
}
// Strict UTF-8 scalar decoding. Advances p only on success.
int kl_core_utf8_next(const char *text, size_t len, size_t *p, uint32_t *cp);
int kl_core_utf8_boundary(const char *text, size_t len, size_t p);
// out must not own an existing layout; success owns arrays until kl_core_layout_free.
int kl_core_layout_build(const char *text, size_t len, const kl_core_layout_config *config,
                    kl_core_measure_fn measure, void *context, kl_core_layout *out);
int kl_core_layout_build_images(const char *text,size_t len,const kl_core_layout_config *config,
                           kl_core_measure_fn measure,void *context,const kl_core_layout_image *images,
                           size_t image_count,kl_core_layout *out);
int kl_core_layout_build_content(const char *text,size_t len,const kl_core_layout_config *config,
                           kl_core_measure_fn measure,void *context,const kl_core_layout_image *images,size_t image_count,
                           const kl_core_layout_marker *markers,size_t marker_count,kl_core_layout *out);
size_t kl_core_layout_marker_at(const kl_core_layout_marker *markers,size_t count,size_t byte);
void kl_core_layout_free(kl_core_layout *layout);
size_t kl_core_layout_page_at(const kl_core_layout *layout, size_t byte_offset);
#endif
