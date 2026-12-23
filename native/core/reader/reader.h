#ifndef KL_CORE_READER_H
#define KL_CORE_READER_H
#include "layout.h"
#include "font.h"
#include "settings.h"
#include "footnotes.h"
/* Reading chrome uses a 1404 × 1872 portrait reference. Body layout reserves
   its vertical bands at every font size and margin setting. */
enum { KL_CORE_READER_HEADER_CENTER=66, KL_CORE_READER_HEADER_BOTTOM=124,
       KL_CORE_READER_FOOTER_TOP=1782, KL_CORE_READER_FOOTER_HEIGHT=64,
       KL_CORE_READER_INFO_INSET=76 };
/* Display rows inserted by an illustrated text source. A selection spanning
   these rows quotes only the whitespace that originally joined the text. */
typedef struct {
    size_t first, last;
    const char *join;
    size_t join_length;
} kl_core_prose_gap;
typedef struct {
    const char *text; size_t length;
    struct kl_text_projection *projection; /* Borrowed original text and offset mapping. */
    const kl_core_prose_gap *prose_gaps; size_t prose_gap_count;
    kl_core_font *body,*chrome,*heading,*paragraph_font,*styled_font,*translation_font;
    kl_core_font *family_fonts[KL_CORE_GLYPH_FAMILY_COUNT];
    kl_core_layout layout;
    int width, height, margin, top, bottom;
    int normalize_txt_indent; /* Draw imported TXT paragraph indents from the reader style. */
    int balance_prose; /* Reader chapters with a pinned header and footer. */
    int epub_word_spacing;
    const uint8_t *epub_soft_wraps; // borrowed chapter byte mask
    int use_body_for_translation; /* Imported EPUB translation follows the selected body font. */
    const kl_core_epub_anchor_span *epub_anchors; size_t epub_anchor_count;
    const kl_core_epub_code_box *epub_codes; size_t epub_code_count;
    unsigned px; /* Saved/UI size in 300-PPI reference units, not raster pixels. */
    kl_core_reader_style style;
    size_t page, anchor;
    uint64_t document_hash;
    kl_core_layout_image *images; size_t image_count; // borrowed, pixels may arrive later
    int inverse_images; /* Counter-invert photos before the final night palette. */
    const kl_core_heading_style *headings; size_t heading_count; // borrowed chapter heading styles
    const kl_core_layout_marker *markers; size_t marker_count; // borrowed note indicators
    const kl_core_reader_footnote *footnotes; size_t footnote_count; // borrowed page-bottom text
    kl_core_glyph_style_span *glyph_styles;size_t glyph_style_count;
    const char *cloud_label; // optional manual cloud-resume button
    const char *middle_label; // optional borrowed toolbar label
    const char *status_message; // optional borrowed notice in the footer
    char opening_title[256],opening_number[64]; /* Titles kept outside the prose byte offsets. */
    kl_core_layout_image opening_image; /* Optional artwork, borrowing pixels from the chapter. */
    int opening_image_style; /* KL_CORE_OPENING_IMAGE_* */
    kl_core_text_line opening_image_bounds; /* Last painted bounds in screen coordinates. */
    char opening_image_action[33]; /* Cached click rule identity. */
    size_t reader_heading_end; /* Last byte of the reader-defined chapter or section headings. */
    /* Optional off-screen preparation only. Nonzero cancels before a line;
       the partial canvas must not be published. Foreground readers leave NULL. */
    int (*render_cancel)(void *context);void *render_context;
} kl_core_reader;
// Reader borrows immutable text for its lifetime; caller retains its storage.
int kl_core_reader_open(kl_core_reader *r, const char *text, size_t len, const char *font, int w, int h, unsigned px);
/* Open directly with the inherited style, avoiding default-style pagination. */
int kl_core_reader_open_style(kl_core_reader *r,const char *text,size_t len,const kl_core_reader_style *style,int w,int h);
/* Anchor spans are borrowed from the same immutable document as the text. */
int kl_core_reader_open_epub(kl_core_reader *r,const char *text,size_t len,const kl_core_reader_style *style,int w,int h,
                        const kl_core_epub_anchor_span *anchors,size_t count);
/* For a new chapter, install headings, notes, glyph styles and images before
   paginating. Close the prepared reader if any step fails. */
int kl_core_reader_prepare(kl_core_reader *r,const char *text,size_t len,const kl_core_reader_style *style,int w,int h);
int kl_core_reader_initial_layout(kl_core_reader *r);
extern const kl_core_heading_style kl_core_chapter_opening_style;
void kl_core_reader_prefer_heading_font(kl_core_reader *r,const char *menu_font);
int kl_core_reader_chapter_opening_visible(const kl_core_reader *r);
unsigned kl_core_reader_text_pixels(const kl_core_reader *reader);
void kl_core_reader_close(kl_core_reader *r);
int kl_core_reader_set_headings(kl_core_reader *r,const kl_core_heading_style *headings,size_t count);
/* Shared face and metrics for body, annotation drawing and hit testing. */
kl_core_font *kl_core_reader_line_font(kl_core_reader *r,const kl_core_text_line *line);
int kl_core_reader_set_glyph_styles(kl_core_reader *r,const kl_core_glyph_style_span *spans,size_t count);
/* Font-file metadata for the background EPUB page estimate cache. */
uint64_t kl_core_reader_publisher_font_identity(void);
int kl_core_reader_glyph_advance(kl_core_reader *r,kl_core_font *face,size_t byte,uint32_t cp);
int kl_core_reader_set_images(kl_core_reader *r,kl_core_layout_image *images,size_t count);
/* 1-based body image at a point, using the actual painted rectangle. */
size_t kl_core_reader_picture_at(const kl_core_reader *r,int x,int y,int *width,int *height);
int kl_core_reader_picture_below(const kl_core_reader *r,int y);
int kl_core_reader_set_markers(kl_core_reader *r,const kl_core_layout_marker *markers,size_t count);
/* Install hidden definition spans and page notes in one transactional reflow. */
int kl_core_reader_set_notes(kl_core_reader *r,const kl_core_layout_marker *markers,size_t marker_count,
                        const kl_core_reader_footnote *footnotes,size_t count);
/* 1-based marker index, 0 for ordinary text/background. */
size_t kl_core_reader_marker_hit(kl_core_reader *r,int x,int y);
/* Visible marker box in the current page; 1-based marker ID. */
int kl_core_reader_marker_bounds(kl_core_reader *r,size_t marker,int *x,int *y,int *w,int *h);
int kl_core_reader_set_size(kl_core_reader *r, unsigned px);
/* Reflow transactionally without changing source/cloud anchors. */
int kl_core_reader_apply_style(kl_core_reader *r,const kl_core_reader_style *style);
int kl_core_reader_resize(kl_core_reader *r,int width,int height);
int kl_core_reader_turn(kl_core_reader *r, int direction);
uint64_t kl_core_reader_text_hash(const char *text,size_t length);
int kl_core_reader_render(kl_core_reader *r, uint8_t *canvas, int stride);
/* Body only, clears canvas; application chrome is composited separately.
   Returns 1 only for opt-in cancellation (discard canvas), -1 for failure. */
int kl_core_reader_page_bleeds_top(const kl_core_reader *reader);
/* Format a decorative EPUB list label without changing document coordinates. */
void kl_core_epub_list_label(kl_core_epub_list_item item,char label[32]);
enum { KL_CORE_OPENING_IMAGE_AUTO, KL_CORE_OPENING_IMAGE_INLINE, KL_CORE_OPENING_IMAGE_BLOCK };
int kl_core_reader_opening_image_hit(const kl_core_reader *r,int x,int y);
int kl_core_reader_preview_opening_image(kl_core_reader *r,const kl_core_layout_image *art,uint8_t *canvas,int stride,int header);
int kl_core_reader_render_body(kl_core_reader *r,uint8_t *canvas,int stride);
int kl_core_reader_save(const kl_core_reader *r, const char *path);
int kl_core_reader_restore(kl_core_reader *r, const char *path, int restore_size);
#endif
