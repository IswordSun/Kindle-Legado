#ifndef KL_CORE_READER_SELECTION_H
#define KL_CORE_READER_SELECTION_H
#include "reader.h"
#include "chapter/document.h"
#define KL_CORE_SELECTION_QUOTE_BYTES 4096
#define KL_CORE_SELECTION_RANGE_BYTES 64
typedef struct {size_t start,end,page;uint64_t document_hash;int active;} kl_core_selection;
typedef struct {int x,y,w,h;} kl_core_selection_box;
typedef enum {
    KL_CORE_SELECTION_EXPORT_OK,KL_CORE_SELECTION_EXPORT_INPUT,KL_CORE_SELECTION_EXPORT_DOCUMENT,
    KL_CORE_SELECTION_EXPORT_RESOURCE,KL_CORE_SELECTION_EXPORT_NOTE,KL_CORE_SELECTION_EXPORT_BOUNDARY,
    KL_CORE_SELECTION_EXPORT_GROUP,KL_CORE_SELECTION_EXPORT_SOURCE,KL_CORE_SELECTION_EXPORT_RANGE,
    KL_CORE_SELECTION_EXPORT_ROUNDTRIP
} kl_core_selection_export_error;
/* Exact visible glyph hit, excluding image/note/hidden spans. UTF-8 half-open. */
int kl_core_selection_hit(kl_core_reader *reader,int x,int y,size_t *from,size_t *to);
int kl_core_selection_initial_word(kl_core_reader *reader,int x,int y,kl_core_selection *selection);
/* start_handle!=0 moves the first endpoint; otherwise moves the last endpoint.
   Nearest visible boundary on this page; crossing a replaced/hidden span fails. */
int kl_core_selection_drag(kl_core_reader *reader,kl_core_selection *selection,int start_handle,int x,int y);
/* 1 changed, 0 unchanged, -1 invalid. Use to avoid repainting stationary drags.
   Legacy kl_core_selection_drag keeps returning 0 for either successful outcome. */
int kl_core_selection_drag_update(kl_core_reader *reader,kl_core_selection *selection,int start_handle,int x,int y);
/* Turn only within this loaded chapter and extend the chosen endpoint onto
   the neighbouring page. Transactional: invalid/resource-crossing turns leave
   the reader and source range untouched. 1 changed, 0 chapter edge, -1 invalid. */
int kl_core_selection_turn(kl_core_reader *reader,kl_core_selection *selection,int direction,int start_handle);
/* count receives required rectangles. NULL boxes with zero capacity queries
   only count/handles and succeeds; a too-small nonzero capacity fails. Off-page
   endpoints have zero-sized handles at the visible range's clipped anchors. */
int kl_core_selection_geometry(kl_core_reader *reader,const kl_core_selection *selection,
                          kl_core_selection_box *boxes,size_t capacity,size_t *count,
                          kl_core_selection_box *start_handle,kl_core_selection_box *end_handle);
/* Draw over a rendered body: thick underline plus two handles; retain glyph ink. */
int kl_core_selection_draw(kl_core_reader *reader,const kl_core_selection *selection,uint8_t *canvas,int stride);
/* Plain selected display text for copy/query, independent of cloud coordinates.
   Atomic note indicators are omitted; hidden/resource spans remain rejected. */
int kl_core_selection_text(kl_core_reader *reader,const kl_core_selection *selection,char out[KL_CORE_SELECTION_QUOTE_BYTES]);
/* Paint a read-only search range over existing glyph ink; no selection state
   or handles. Native black_4 is alpha 0x44. Endpoints are UTF-8 body bytes. */
int kl_core_reader_shade_range(kl_core_reader *reader,size_t from,size_t to,uint8_t *canvas,int stride,unsigned alpha);
/* Original cached XHTML is borrowed, never copied. Exact official span bounds,
   no grouped-object truncation, hidden text, resources, or approximate upload.
   Leading/trailing whitespace is trimmed; internal newlines are retained. */
int kl_core_selection_export(const kl_core_document *document,const char *html,size_t html_length,
                        size_t from,size_t to,char quote[KL_CORE_SELECTION_QUOTE_BYTES],
                        char range[KL_CORE_SELECTION_RANGE_BYTES]);
/* Same strict export; optional diagnostic contains no book or selected text. */
int kl_core_selection_export_checked(const kl_core_document *document,const char *html,size_t html_length,
                        size_t from,size_t to,char quote[KL_CORE_SELECTION_QUOTE_BYTES],
                        char range[KL_CORE_SELECTION_RANGE_BYTES],kl_core_selection_export_error *error);
/* Only for original native EPUB markup. Never reuse its offsets for Web writes. */
int kl_core_selection_export_native(const kl_core_document *document,const char *html,size_t html_length,
                        size_t from,size_t to,char quote[KL_CORE_SELECTION_QUOTE_BYTES],
                        char range[KL_CORE_SELECTION_RANGE_BYTES]);
/* Native TXT and EPUB share raw UTF-16 anchors. Remove CR/LF from the
   excerpt exactly as the official underline action does. */
int kl_core_selection_export_native_underline(const kl_core_document *document,const char *source,size_t length,
    int literal,size_t from,size_t to,char quote[KL_CORE_SELECTION_QUOTE_BYTES],char range[KL_CORE_SELECTION_RANGE_BYTES],
    kl_core_selection_export_error *error);
int kl_core_selection_export_styled_epub_underline(const kl_core_document *document,size_t from,size_t to,
    char quote[KL_CORE_SELECTION_QUOTE_BYTES],char range[KL_CORE_SELECTION_RANGE_BYTES],int *mode,kl_core_selection_export_error *error);
#endif
