#ifndef KL_CORE_UI_SCALE_H
#define KL_CORE_UI_SCALE_H
#include <stddef.h>
/* The short edge stays usable after swapping the two panel dimensions. */
static inline int kl_core_ui_viewport_supported(int width,int height) {
    return width>=600&&height>=600&&(width>=800||height>=800);
}
/* UI density is independent of the reading font and the reference canvas.
   At Voyage resolution keep natural control sizes; on lower-resolution
   six-inch displays use a bounded fallback. Larger panels gain space. */
static inline int kl_core_ui_unit(int width,int pixels) {
    int basis=width<1072?width:1072;
    int size=(int)((long long)basis*pixels/1072);return size<1?1:size;
}
static inline unsigned kl_core_ui_text_size(int width,unsigned pixels) {
    if(pixels<28)pixels=28;
    int size=kl_core_ui_unit(width,(int)pixels);return size<12?12u:size>96?96u:(unsigned)size;
}
static inline int kl_core_ui_compact(int width) {return width<1200;}
static inline int kl_core_ui_navigation_icon_size(int width) {return kl_core_ui_unit(width,56);}
static inline size_t kl_core_ui_annotation_rows(int width,int thoughts) {return kl_core_ui_compact(width)&&!thoughts?4u:5u;}
static inline size_t kl_core_ui_font_shortcuts(int width) {return kl_core_ui_compact(width)?8u:15u;}
#endif
