#ifndef KL_CORE_READER_COLOR_H
#define KL_CORE_READER_COLOR_H

#include <stddef.h>
#include <stdint.h>

/* Each renderer still draws one 8-bit plane, including all masks and overlays.
   A Colorsoft frame selects red, green, then blue only when an image uses RGB. */
void kl_core_color_select(unsigned plane);
unsigned kl_core_color_plane(void);
void kl_core_color_note_image(void);
int kl_core_color_used(void);
const uint8_t *kl_core_color_pixels(const uint8_t *pixels,size_t count,int rgb);

#endif
