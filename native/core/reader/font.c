#include "reader_script.h"
#include "font.h"
#include "runtime.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/stat.h>
#include <inttypes.h>
/* Hold the glyphs from a short run of CJK pages under the existing byte limit. */
#define CACHE_COUNT 768
#define CACHE_HINT_COUNT (CACHE_COUNT * 4)
#define ADVANCE_COUNT 8192
#define FALLBACK_COUNT 4u
static const char *default_names[]={"NotoSansCJKsc-Regular.otf","NotoSans.ttf","NotoSansSymbols2-Regular.ttf","NotoEmoji.ttf"};
static pthread_once_t default_once=PTHREAD_ONCE_INIT;
static char default_directory[1024];static unsigned default_mask;
static char default_identity[2048]="fallback-meta-v1:none";
static void discover_defaults(void){
    const char *dir=getenv("KL_CORE_FONT_FALLBACK_DIR");if(!dir||!*dir)dir=KL_CORE_SHARED_FONT_ROOT "/noto";
    size_t n=strnlen(dir,sizeof(default_directory));if(!n||n>sizeof(default_directory)-64)return;
    struct stat st;if(lstat(dir,&st)||!S_ISDIR(st.st_mode))return;
    memcpy(default_directory,dir,n+1);while(n>1&&default_directory[n-1]=='/')default_directory[--n]=0;
    struct stat files[FALLBACK_COUNT];
    for(unsigned i=0;i<FALLBACK_COUNT;i++){
        char path[1100];snprintf(path,sizeof(path),"%s/%s",default_directory,default_names[i]);
        if(!lstat(path,&st)&&S_ISREG(st.st_mode)&&st.st_size>0){default_mask|=1u<<i;files[i]=st;}
    }
    if(!default_mask){default_directory[0]=0;return;}
    int written=snprintf(default_identity,sizeof(default_identity),"fallback-meta-v1:%s:%u",default_directory,default_mask);
    if(written<0||(size_t)written>=sizeof(default_identity)){default_identity[0]=0;return;}
    size_t at=(size_t)written;
    for(unsigned i=0;i<FALLBACK_COUNT;i++)if(default_mask&(1u<<i)){
        written=snprintf(default_identity+at,sizeof(default_identity)-at,":%u:%ju:%ju:%jd:%jd:%jd",i,
            (uintmax_t)files[i].st_dev,(uintmax_t)files[i].st_ino,(intmax_t)files[i].st_size,
            (intmax_t)files[i].st_mtime,(intmax_t)files[i].st_ctime);
        if(written<0||(size_t)written>=sizeof(default_identity)-at){default_identity[0]=0;return;}at+=(size_t)written;
    }
}
const char *kl_core_font_fallback_directory(void){pthread_once(&default_once,discover_defaults);return default_directory[0]?default_directory:NULL;}
int kl_core_font_fallback_complete(void){pthread_once(&default_once,discover_defaults);return default_mask==(1u<<FALLBACK_COUNT)-1;}
const char *kl_core_font_fallback_identity(void){pthread_once(&default_once,discover_defaults);return default_identity[0]?default_identity:NULL;}
typedef struct {char *path;FT_Face face;unsigned px;int attempted;} fallback_face;
typedef struct {uint32_t cp;int advance;unsigned style;} advance_entry;
#define CACHE_LIMIT (2u * 1024u * 1024u)
typedef struct {
    uint32_t cp; uint64_t age;
    int valid, advance, left, top, width, height; unsigned style;
    uint8_t *alpha;
} glyph;
struct kl_core_font {
    FT_Library library; FT_Face face;
    fallback_face fallbacks[FALLBACK_COUNT];unsigned fallback_count;
    int ascender, descent, height; unsigned px, weight, italic, publisher_bold;
    advance_entry advances[ADVANCE_COUNT];
    uint16_t cache_hints[CACHE_HINT_COUNT]; /* slot plus one, rechecked after eviction */
    glyph cache[CACHE_COUNT]; size_t bytes; uint64_t clock;
};
static void clear(kl_core_font *f) {
    for (unsigned i = 0; i < CACHE_COUNT; i++) free(f->cache[i].alpha);
    memset(f->cache, 0, sizeof(f->cache));memset(f->advances,0,sizeof(f->advances)); f->bytes = 0; f->clock = 0;
    memset(f->cache_hints,0,sizeof(f->cache_hints));
}
void kl_core_font_close(kl_core_font *f) {
    if (!f) return;
    clear(f); if (f->face) FT_Done_Face(f->face);
    for(unsigned i=0;i<f->fallback_count;i++){
        if(f->fallbacks[i].face)FT_Done_Face(f->fallbacks[i].face);
        free(f->fallbacks[i].path);
    }
    if (f->library) FT_Done_FreeType(f->library);
    free(f);
}
int kl_core_font_size(kl_core_font *f, unsigned px) {
    if (!f || px < 12 || px > 96) return -1;
    if (f->px == px) return 0;
    if (FT_Set_Pixel_Sizes(f->face, 0, px)) return -1;
    f->px = px;
    f->ascender = (int)((f->face->size->metrics.ascender + 63) / 64);
    f->descent = (int)((-f->face->size->metrics.descender + 63) / 64);
    f->height = (int)((f->face->size->metrics.height + 63) / 64);
    if (f->height < (int)px) f->height = (int)px;
    return 0;
}
int kl_core_font_weight(kl_core_font *f,unsigned weight) {
    if(!f||weight>6)return -1;
    f->weight=weight;
    return 0;
}
unsigned kl_core_font_current_weight(const kl_core_font *f){return f?f->weight:0;}
unsigned kl_core_font_current_size(const kl_core_font *f){return f?f->px:0;}
kl_core_font *kl_core_font_open_plain(const char *path, unsigned px) {
    kl_core_font *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    if (FT_Init_FreeType(&f->library) || FT_New_Face(f->library, path, 0, &f->face) ||
        FT_Select_Charmap(f->face, FT_ENCODING_UNICODE) || kl_core_font_size(f, px)) {
        kl_core_font_close(f); return NULL;
    }
    return f;
}
kl_core_font *kl_core_font_open(const char *path,unsigned px){
    kl_core_font *f=kl_core_font_open_plain(path,px);if(!f)return NULL;
    const char *dir=kl_core_font_fallback_directory();
    for(unsigned i=0;dir&&i<FALLBACK_COUNT;i++)if(default_mask&(1u<<i)){
        char fallback[1100];snprintf(fallback,sizeof(fallback),"%s/%s",dir,default_names[i]);
        if(strcmp(path,fallback)&&kl_core_font_add_fallback(f,fallback)){kl_core_font_close(f);return NULL;}
    }
    return f;
}
int kl_core_font_add_fallback(kl_core_font *f,const char *path){
    if(!f||!path||!path[0])return -1;size_t n=strlen(path);if(n>1023)return -1;
    for(unsigned i=0;i<f->fallback_count;i++)if(!strcmp(path,f->fallbacks[i].path))return 0;
    if(f->fallback_count==FALLBACK_COUNT)return -1;
    char *copy=malloc(n+1);if(!copy)return -1;memcpy(copy,path,n+1);
    f->fallbacks[f->fallback_count++].path=copy;clear(f);return 0;
}
static FT_Face character_face(kl_core_font *f,uint32_t cp,FT_UInt *index){
    *index=FT_Get_Char_Index(f->face,cp);if(*index)return f->face;
    for(unsigned i=0;i<f->fallback_count;i++){
        fallback_face *b=&f->fallbacks[i];
        if(!b->attempted){
            b->attempted=1;
            if(FT_New_Face(f->library,b->path,0,&b->face))b->face=NULL;
            if(b->face&&(!FT_IS_SCALABLE(b->face)||FT_Select_Charmap(b->face,FT_ENCODING_UNICODE))){FT_Done_Face(b->face);b->face=NULL;}
        }
        if(!b->face)continue;
        if(b->px!=f->px){if(FT_Set_Pixel_Sizes(b->face,0,f->px))continue;b->px=f->px;}
        *index=FT_Get_Char_Index(b->face,cp);if(*index)return b->face;
    }
    *index=FT_Get_Char_Index(f->face,'?');return f->face;
}
static int variation_selector(const kl_core_font *f,uint32_t cp){
    /* A selector has no separate ink in this monochrome preview. This does
       not implement emoji sequence shaping or CJK variant glyph selection. */
    return f&&f->fallback_count&&(cp==0xfe0e||cp==0xfe0f||(cp>=0xe0100&&cp<=0xe01ef));
}
static int invisible_glyph(const kl_core_font *f,uint32_t cp){
    /* Join controls have no independent ink or advance, including when no
       fallback font supplies a glyph. Keep their bytes in the source text. */
    return f&&(cp==0x200c||cp==0x200d||variation_selector(f,cp));
}
int kl_core_font_has_primary(const kl_core_font *f,uint32_t cp){return f&&FT_Get_Char_Index(f->face,kl_visible_codepoint(cp))!=0;}
void kl_core_font_italic(kl_core_font *f,int enabled){if(f)f->italic=enabled!=0;}
void kl_core_font_publisher_bold(kl_core_font *f,int enabled){if(f)f->publisher_bold=enabled!=0;}
int kl_core_font_is_publisher_bold(const kl_core_font *f){return f&&f->publisher_bold;}
static unsigned style_key(const kl_core_font *f){return (f->px<<4)|(f->weight<<1)|f->italic;}
static glyph *get(kl_core_font *f, uint32_t cp) {
    cp=kl_visible_codepoint(cp);
    if (!f) return NULL;
    unsigned victim = 0,style=(style_key(f)<<1)|f->publisher_bold;
    uint16_t *hint=&f->cache_hints[(cp*2654435761u+style*97u)%CACHE_HINT_COUNT];
    if(*hint){
        glyph *g=&f->cache[*hint-1];
        if(g->valid&&g->cp==cp&&g->style==style){g->age=++f->clock;return g;}
    }
    for (unsigned i = 0; i < CACHE_COUNT; i++) {
        if (f->cache[i].valid && f->cache[i].cp == cp && f->cache[i].style == style) {
            *hint=(uint16_t)(i+1);f->cache[i].age = ++f->clock; return &f->cache[i];
        }
        if (!f->cache[i].valid || (f->cache[victim].valid && f->cache[i].age < f->cache[victim].age)) victim = i;
    }
    FT_UInt index;FT_Face face=character_face(f,cp,&index);
    if (FT_Load_Glyph(face, index, FT_LOAD_DEFAULT | FT_LOAD_NO_BITMAP)) return NULL;
    FT_GlyphSlot slot = face->glyph;
    if((f->weight||f->publisher_bold)&&slot->format==FT_GLYPH_FORMAT_OUTLINE&&slot->outline.n_points) {
        FT_Pos user_strength=(FT_Pos)((uint64_t)f->px*f->weight*64/96);
        /* Android's synthetic bold thickens the ink by roughly an em/24,
           independently of the user's stroke setting and the glyph advance. */
        FT_Pos book_strength=f->publisher_bold?(FT_Pos)((uint64_t)f->px*64/24):0;
        if(FT_Outline_Embolden(&slot->outline,user_strength+book_strength))return NULL;
        slot->advance.x+=user_strength;
    }
    if(f->italic&&slot->format==FT_GLYPH_FORMAT_OUTLINE&&slot->outline.n_points){
        FT_Matrix shear={65536,16384,0,65536};
        FT_Outline_Transform(&slot->outline,&shear);
    }
    if(FT_Render_Glyph(slot,FT_RENDER_MODE_NORMAL))return NULL;
    FT_Bitmap *b = &slot->bitmap;
    if (b->pixel_mode != FT_PIXEL_MODE_GRAY && b->width && b->rows) return NULL;
    size_t bytes = (size_t)b->width * b->rows;
    if (bytes > CACHE_LIMIT) return NULL;
    glyph *g = &f->cache[victim];
    f->bytes -= (size_t)g->width * (size_t)g->height; free(g->alpha); memset(g, 0, sizeof(*g));
    while (f->bytes > CACHE_LIMIT - bytes) {
        unsigned old = 0;
        for (unsigned i = 0; i < CACHE_COUNT; i++)
            if (f->cache[i].valid && (!f->cache[old].valid || f->cache[i].age < f->cache[old].age)) old = i;
        glyph *e = &f->cache[old];
        f->bytes -= (size_t)e->width * (size_t)e->height; free(e->alpha); memset(e, 0, sizeof(*e));
    }
    if (bytes) {
        g->alpha = malloc(bytes); if (!g->alpha) return NULL;
        for (unsigned y = 0; y < b->rows; y++) {
            const uint8_t *row = b->pitch >= 0 ? b->buffer + (size_t)y * (size_t)b->pitch :
                b->buffer + (size_t)(b->rows - 1 - y) * (size_t)(-b->pitch);
            memcpy(g->alpha + (size_t)y * b->width, row, b->width);
        }
    }
    g->valid = 1; g->cp = cp; g->style=style; g->age = ++f->clock;
    g->advance = (int)((slot->advance.x + 32) / 64);
    if (g->advance < 1) g->advance = 1;
    g->left = slot->bitmap_left; g->top = slot->bitmap_top;
    g->width = (int)b->width; g->height = (int)b->rows; f->bytes += bytes;
    *hint=(uint16_t)(victim+1);
    return g;
}
int kl_core_font_advance(void *context, uint32_t cp) {
    cp=kl_visible_codepoint(cp);
    kl_core_font *f=context;if(!f)return -1;
    if(invisible_glyph(f,cp))return 0;
    unsigned style=style_key(f);
    advance_entry *entry=&f->advances[(cp*2654435761u+style*97u)%ADVANCE_COUNT];
    if(entry->advance&&entry->cp==cp&&entry->style==style)return entry->advance;
    FT_UInt index;FT_Face face=character_face(f,cp,&index);
    if(FT_Load_Glyph(face,index,FT_LOAD_DEFAULT|FT_LOAD_NO_BITMAP))return -1;
    FT_GlyphSlot slot=face->glyph;FT_Pos advance=slot->advance.x;
    if(f->weight&&slot->format==FT_GLYPH_FORMAT_OUTLINE&&slot->outline.n_points)
        advance+=(FT_Pos)((uint64_t)f->px*f->weight*64/96);
    int pixels=(int)((advance+32)/64);if(pixels<1)pixels=1;
    *entry=(advance_entry){cp,pixels,style};return pixels;
}
int kl_core_font_ascender(const kl_core_font *f) { return f ? f->ascender : 0; }
int kl_core_font_bounds(kl_core_font *f,uint32_t cp,int *left,int *top,int *width,int *height){
    if(!left||!top||!width||!height)return -1;
    if(invisible_glyph(f,cp)){*left=*top=*width=*height=0;return 0;}
    glyph *g=get(f,cp);if(!g)return -1;
    *left=g->left;*top=-g->top;*width=g->width;*height=g->height;return 0;
}
int kl_core_font_text_height(const kl_core_font *f){if(!f)return 0;int span=f->ascender+f->descent;return span>f->height?span:f->height;}
int kl_core_font_height(const kl_core_font *f) { return f ? f->height : 0; }
size_t kl_core_font_cache_bytes(const kl_core_font *f) { return f ? f->bytes : 0; }
int kl_core_font_draw(kl_core_font *f, uint32_t cp, uint8_t *canvas, int w, int h, int stride, int x, int baseline) {
    return kl_core_font_draw_gray(f,cp,canvas,w,h,stride,x,baseline,0);
}
int kl_core_font_draw_gray(kl_core_font *f,uint32_t cp,uint8_t *canvas,int w,int h,int stride,int x,int baseline,uint8_t gray) {
    if (!canvas || w <= 0 || h <= 0 || stride < w) return -1;
    if(invisible_glyph(f,cp))return 0;
    glyph *g = get(f, cp); if (!g) return -1;
    int64_t left = (int64_t)x + g->left, top = (int64_t)baseline - g->top;
    int64_t right = left + g->width, bottom = top + g->height;
    if (right <= 0 || bottom <= 0 || left >= w || top >= h || !g->width || !g->height)
        return g->advance;

    int x0 = left < 0 ? 0 : (int)left, x1 = right > w ? w : (int)right;
    int y0 = top < 0 ? 0 : (int)top, y1 = bottom > h ? h : (int)bottom;
    int columns = x1 - x0;
    const uint8_t *alpha = g->alpha + (size_t)(y0 - top) * g->width + (size_t)(x0 - left);
    for (int y = y0; y < y1; y++) {
        uint8_t *row = canvas + (size_t)y * stride + x0;
        const uint8_t *mask = alpha + (size_t)(y - y0) * g->width;
        for (int i = 0; i < columns; i++) {
            unsigned a = mask[i];
            row[i] = (uint8_t)((row[i] * (255u - a) + gray * a + 127u) / 255u);
        }
    }
    return g->advance;
}
