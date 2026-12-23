#ifndef KL_CORE_READER_FOOTNOTES_H
#define KL_CORE_READER_FOOTNOTES_H
#include "layout.h"
#include "font.h"
/* start/end reference the original body. text includes its numeric label;
   prefix bytes precede the copied source at content_start (0 disables images). */
typedef struct {size_t start,end;const char *text;size_t content_start,prefix;} kl_core_reader_footnote;
/* Layout owns an optional decoration; note text remains borrowed. Original
   body/source bytes and the body line order are never rewritten. Returns 1
   when a float group must be reflowed before its reference can share a page. */
int kl_core_footnotes_apply(kl_core_layout *layout,const kl_core_layout_config *config,const char *text,size_t length,
                      const kl_core_reader_footnote *notes,size_t count,const char *font,unsigned px,unsigned ppi,
                      const kl_core_layout_image *images,size_t image_count);
int kl_core_footnotes_draw_images(const kl_core_layout *layout,size_t page,uint8_t *canvas,int width,int height,int stride,int margin,int top,int inverse_images);
int kl_core_footnotes_draw(const kl_core_layout *layout,size_t page,uint8_t *canvas,int width,int height,int stride,int margin,int top);
/* Paint compact superscript numeric references inside their original source
   cells, including justification. Returns 1 painted, 0 ordinary, -1 failure. */
int kl_core_footnotes_reference_draw(const kl_core_layout *layout,const kl_core_text_line *line,kl_core_font *body,
                              size_t byte,uint32_t cp,uint8_t *canvas,int width,int height,int stride,
                              int x,int baseline,unsigned step);
/* Paint an atomic label in the note font. Returns its reserved width, 0 for
   other markers, or -1 on failure. */
int kl_core_footnotes_marker_draw(const kl_core_layout *layout,kl_core_font *body,size_t byte,
                            const char *label,uint8_t *canvas,int width,int height,int stride,int x,int baseline);
/* Exposed for layout regression and selection bounds, not UI controls. */
int kl_core_footnotes_page_top(const kl_core_layout *layout,size_t page);
size_t kl_core_footnotes_page_lines(const kl_core_layout *layout,size_t page);
/* Actual page of an inline note image; SIZE_MAX if it is an ordinary body image. */
size_t kl_core_footnotes_image_page(const kl_core_layout *layout,size_t image);
#endif
