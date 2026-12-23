#ifndef KL_CORE_READER_SETTINGS_H
#define KL_CORE_READER_SETTINGS_H
#include <stddef.h>
#include <stdint.h>
#include <limits.h>
#define KL_CORE_READER_REFRESH_DEFAULT 10u
#define KL_CORE_READER_REFRESH_MAX 60u
#define KL_CORE_READER_SIZE_MIN 36
#define KL_CORE_READER_SIZE_MAX 96
/* Older preferences and compact secondary readers may still use 26..35.
   Main body entry normalizes them to the current control minimum. */
#define KL_CORE_READER_STYLE_MIN 26
#define KL_CORE_READER_SIZE_STEP 2
#define KL_CORE_READER_SIZE_STEPS ((KL_CORE_READER_SIZE_MAX-KL_CORE_READER_SIZE_MIN)/KL_CORE_READER_SIZE_STEP+1)
#define KL_CORE_READER_LINE_SPACING_MAX 64
#define KL_CORE_READER_MARGIN_MIN 16
#define KL_CORE_READER_MARGIN_MAX 96
#define KL_CORE_READER_PARAGRAPH_SPACING_MAX 64
unsigned kl_core_reader_size_at(unsigned index);
unsigned kl_core_reader_size_index(unsigned px);
unsigned kl_core_reader_size_label(unsigned px);
unsigned kl_core_reader_size_step(unsigned px,int direction);
/* Reference typography uses the existing 300-PPI scale. Zero is the legacy
   API default (300); device selection supplies a verified physical PPI. */
unsigned kl_core_reader_scale_pixels(unsigned reference,unsigned ppi);
/* Inverse conversion for pre-PPI persisted raster dimensions. */
static inline unsigned kl_core_reader_reference_pixels(unsigned pixels,unsigned ppi){
    if(!ppi)ppi=300;
    if(ppi!=167&&ppi!=212&&ppi!=300)return 0;
    uint64_t value=((uint64_t)pixels*300u+ppi/2u)/ppi;
    return value>UINT_MAX?0:(unsigned)value;
}
typedef struct {
    unsigned px,weight,line_spacing,margin,refresh_mode; /* refresh_mode: legacy WRSTYLE2 field; daily UI always clear */
    /* Font and extra line/paragraph spacing use 300-PPI reference units.
       Margin retains its 1072-wide layout scale, independently of typography. */
    unsigned paragraph_spacing, top_margin, bottom_margin;
    unsigned refresh_pages; /* 0 = legacy default (6), otherwise 1..60 */
    int indent,paragraph_gap; /* switches; disabling gap retains its numeric value */
    int skip_blank_lines, page_animation;
    char font[512];
    unsigned ppi; /* Runtime device context; never serialized as a user setting. */
} kl_core_reader_style;
unsigned kl_core_reader_style_ppi(const kl_core_reader_style *style);
unsigned kl_core_reader_refresh_pages(const kl_core_reader_style *style);
unsigned kl_core_reader_line_at(unsigned px,unsigned index);
unsigned kl_core_reader_line_index(unsigned px,unsigned spacing);
unsigned kl_core_reader_margin_at(unsigned index);
unsigned kl_core_reader_margin_index(unsigned margin);
/* +/- uses two reference units, clamped at the saved compatible bounds. */
void kl_core_reader_style_default(kl_core_reader_style *style,const char *font,unsigned px);
int kl_core_reader_style_valid(const kl_core_reader_style *style);
/* Atomic, validated preferences at an already account-scoped path. */
int kl_core_reader_style_save(const char *path,const kl_core_reader_style *style);
int kl_core_reader_style_load(const char *path,kl_core_reader_style *style);
/* WRSTYLE1..4 used device pixels; WRSTYLE5 uses reference units. Loading
   for a panel converts old dimensions once, without rewriting the file. */
int kl_core_reader_style_load_for_ppi(const char *path,kl_core_reader_style *style,unsigned ppi);
#endif
