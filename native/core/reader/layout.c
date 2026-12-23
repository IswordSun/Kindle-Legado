#include "layout.h"
#include "epub_hyphen.h"
#include "vendor/liblinebreak/linebreak.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

int kl_core_utf8_next(const char *s, size_t len, size_t *p, uint32_t *cp) {
    if (!s || !p || !cp || *p >= len) return -1;
    size_t start = *p;
    unsigned char first = (unsigned char)s[start];
    unsigned count; uint32_t v;
    if (first < 0x80) { count = 1; v = first; }
    else if (first >= 0xc2 && first <= 0xdf) { count = 2; v = first & 31u; }
    else if (first >= 0xe0 && first <= 0xef) { count = 3; v = first & 15u; }
    else if (first >= 0xf0 && first <= 0xf4) { count = 4; v = first & 7u; }
    else return -1;
    if (count > len - start) return -1;
    for (unsigned i = 1; i < count; i++) {
        unsigned char c = (unsigned char)s[start + i];
        if ((c & 0xc0) != 0x80) return -1;
        v = (v << 6) | (c & 63u);
    }
    if ((count == 3 && v < 0x800) || (count == 4 && v < 0x10000) ||
        (v >= 0xd800 && v <= 0xdfff) || v > 0x10ffff || v == 0) return -1;
    *cp = v; *p = start + count; return 0;
}
int kl_core_utf8_boundary(const char *s, size_t len, size_t p) {
    return s && p <= len && (p == len || ((unsigned char)s[p] & 0xc0) != 0x80);
}
static int no_start(uint32_t c) {
    switch (c) {
        case 0x3001: case 0x3002: case 0xff0c: case 0xff0e: case 0xff01:
        case 0xff1f: case 0xff1a: case 0xff1b: case 0x201d: case 0x2019:
        case 0x3009: case 0x300b: case 0x300d: case 0x300f: case 0x3011:
        case 0xff09: case 0x2026: case ',': case '.': case '!': case '?':
        case ':': case ';': case ')': case ']': case '}': return 1;
        default: return 0;
    }
}
static int no_end(uint32_t c) {
    switch (c) {
        case 0x201c: case 0x2018: case 0x3008: case 0x300a: case 0x300c:
        case 0x300e: case 0x3010: case 0xff08: case '(': case '[': case '{': return 1;
        default: return 0;
    }
}
static int word(uint32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '\'';
}
static int newline(uint32_t c) { return c == '\n' || c == '\r'; }
static size_t newline_end(const char *s, size_t len, size_t p, uint32_t cp) {
    if (cp == '\r' && p < len && s[p] == '\n') p++;
    return p;
}
static int code_whitespace(uint32_t cp){
    /* Character.isWhitespace in the APK excludes the nonbreaking spaces. */
    return (cp>=9&&cp<=13)||(cp>=0x1c&&cp<=0x20)||cp==0x1680||
           (cp>=0x2000&&cp<=0x200a&&cp!=0x2007)||
           cp==0x2028||cp==0x2029||cp==0x205f||cp==0x3000;
}

static size_t code_ink_start(const char *s,size_t start,size_t end,
                             const kl_core_layout_config *c,size_t *trim){
    size_t count=0,ink=start;
    for(size_t at=start;at<end;){
        size_t from=at;uint32_t cp;
        if(kl_core_utf8_next(s,end,&at,&cp)||!code_whitespace(cp))break;
        if(newline(cp)){
            const kl_core_glyph_style_span *style=c->style_at?c->style_at(c->measure_context,from):NULL;
            if(from==start&&style&&style->code_crlf)return ink;
            count+=style&&style->code_crlf?2u:1u;
            break;
        }
        if(++count<=*trim)ink=at;
    }
    if(count<*trim)*trim=count;
    return ink;
}

static const kl_core_glyph_style_span *opening_code(const char *s,size_t len,size_t start,
                                               const kl_core_layout_config *c){
    if(!c->style_at||start>=len)return NULL;
    const kl_core_glyph_style_span *style=c->style_at(c->measure_context,start);
    if((!style||!style->code_align)&&s[start]==' '&&start+1<len)
        style=c->style_at(c->measure_context,start+1);
    return style&&style->code_align?style:NULL;
}

static int append_line(kl_core_layout *out, size_t *cap, kl_core_text_line line) {
    if (out->line_count == *cap) {
        size_t n = *cap ? *cap * 2 : 64;
        if (n > SIZE_MAX / sizeof(*out->lines)) return -1;
        void *v = realloc(out->lines, n * sizeof(*out->lines));
        if (!v) return -1;
        out->lines = v; *cap = n;
    }
    out->lines[out->line_count++] = line; return 0;
}
static int append_page(kl_core_layout *out, size_t *cap, kl_core_text_page page) {
    if (out->page_count == *cap) {
        size_t n = *cap ? *cap * 2 : 16;
        if (n > SIZE_MAX / sizeof(*out->pages)) return -1;
        void *v = realloc(out->pages, n * sizeof(*out->pages));
        if (!v) return -1;
        out->pages = v; *cap = n;
    }
    out->pages[out->page_count++] = page; return 0;
}
void kl_core_layout_free(kl_core_layout *out) {
    if (!out) return;
    if(out->free_decoration)out->free_decoration(out->decoration);
    free(out->word_pads);free(out->lines);free(out->pages);memset(out,0,sizeof(*out));
}
/* The font stack emits no separate ink/advance for emoji presentation
   selectors and supplementary ideographic variation selectors. Preserve
   their source bytes and the scalar step indices shared with drawing and hit testing. */
static int zero_width_format(uint32_t cp){return cp==0x200c||cp==0x200d||cp==0xfe0e||cp==0xfe0f||(cp>=0xe0100&&cp<=0xe01ef);}
int kl_core_layout_build(const char *s,size_t len,const kl_core_layout_config *c,
                    kl_core_measure_fn measure,void *ctx,kl_core_layout *out) {
    return kl_core_layout_build_images(s,len,c,measure,ctx,NULL,0,out);
}
int kl_core_layout_build_images(const char *s,size_t len,const kl_core_layout_config *c,
                           kl_core_measure_fn measure,void *ctx,const kl_core_layout_image *images,
                           size_t image_count,kl_core_layout *out) {
    return kl_core_layout_build_content(s,len,c,measure,ctx,images,image_count,NULL,0,out);
}
size_t kl_core_layout_marker_at(const kl_core_layout_marker *markers,size_t count,size_t byte) {
    size_t lo=0,hi=count;
    while(lo<hi){size_t m=lo+(hi-lo)/2;if(markers[m].start<byte)lo=m+1;else hi=m;}
    return lo<count&&markers[lo].start==byte?lo:SIZE_MAX;
}
typedef struct {
    size_t start, end;
    int allowed;
} prose_line_start;

static int no_break_space(uint32_t cp) {
    return cp == 0xa0 || cp == 0x2007 || cp == 0x202f;
}

static size_t leading_spaces_end(const char *text, size_t length, size_t start) {
    size_t at = start;
    while (at < length) {
        size_t next = at;
        uint32_t cp;
        if (kl_core_utf8_next(text, length, &next, &cp) || !kl_core_text_horizontal_space(cp)) break;
        at = next;
    }
    return at;
}

static int prose_break(const char *text, size_t length, size_t start, size_t end,
                       uint32_t current, uint32_t following, const kl_core_layout_marker *markers,
                       size_t count, prose_line_start *scan) {
    if (no_break_space(current) ||
        (no_break_space(following) && current != ' ' && current != '\t' && current != 0x3000 &&
         current != '-' && current != 0x2010 && current != 0x200b)) return 0;

    if (start >= scan->start && start < scan->end)
        return scan->allowed;
    size_t glyph = start;
    uint32_t cp = following;
    while ((cp == ' ' || cp == '\t' || cp == 0x3000 || no_break_space(cp)) && end < length) {
        glyph = end;
        if (kl_core_utf8_next(text, length, &end, &cp)) break;
    }
    size_t marker = kl_core_layout_marker_at(markers, count, glyph);
    int allowed = !no_start(cp) && (marker == SIZE_MAX || !markers[marker].keep_with_previous);
    /* Break checks across the same run of spaces share one lookahead. */
    *scan = (prose_line_start){start, end, allowed};
    return allowed;
}

enum { KL_CORE_EPUB_ANCHOR_BREAK=4 };
static int epub_break_allowed(char code,int no_hyphens,int image_or_marker){
    return code!=KL_CORE_EPUB_ANCHOR_BREAK&&(no_hyphens||image_or_marker||code<=LINEBREAK_ALLOWBREAK);
}
static int epub_text_breaks(const char *text,size_t len,char *breaks,const uint8_t *wraps){
    if(!wraps){
        set_linebreaks_utf8((const utf8_t*)text,len,"zh",breaks);
        return 0;
    }
    /* Apply punctuation and word rules to the visible text, then restore the
       byte indices used by the reader, note references and saved positions. */
    utf8_t *visible=malloc(len);
    if(!visible)return -1;
    size_t count=0;
    for(size_t at=0;at<len;at++)
        if(!kl_core_epub_soft_wrap_at(wraps,at))visible[count++]=(utf8_t)text[at];
    set_linebreaks_utf8(visible,count,"zh",breaks);
    free(visible);
    for(size_t at=len;at>0;){
        at--;
        breaks[at]=kl_core_epub_soft_wrap_at(wraps,at)?LINEBREAK_NOBREAK:breaks[--count];
    }
    return 0;
}
static void epub_anchor_breaks(const char *text,size_t len,char *breaks,
                              const kl_core_epub_anchor_span *spans,size_t count){
    for(size_t i=0;i<count;i++){
        size_t start=spans[i].start,end=spans[i].end;
        /* The APK closes the range on the first non-anchor character.
           Adjacent anchors update its start to the last anchor's boundary. */
        if(end==len||newline((unsigned char)text[end])||(i+1<count&&spans[i+1].start==end))continue;
        size_t from=start&&!newline((unsigned char)text[start-1])?start-1:start;
        uint32_t cp;
        if(!kl_core_utf8_next(text,len,&end,&cp))memset(breaks+from,KL_CORE_EPUB_ANCHOR_BREAK,end-from);
    }
}
static size_t epub_hyphen_fit(const char *text,size_t len,const char *breaks,size_t start,size_t overflow,
                              int available,const kl_core_layout_config *c,unsigned heading,
                              kl_core_measure_fn measure,void *context,const kl_core_layout_marker *markers,size_t marker_count){
    uint32_t word[KL_CORE_EPUB_HYPHEN_WORD_LIMIT];
    size_t ends[KL_CORE_EPUB_HYPHEN_WORD_LIMIT],at=start,count=0;
    unsigned char points[KL_CORE_EPUB_HYPHEN_WORD_LIMIT+1];
    while(at<len){
        if(count==KL_CORE_EPUB_HYPHEN_WORD_LIMIT||kl_core_layout_marker_at(markers,marker_count,at)!=SIZE_MAX||
           kl_core_epub_soft_wrap_at(c->epub_soft_wraps,at))return 0;
        uint32_t cp;
        if(kl_core_utf8_next(text,len,&at,&cp)||breaks[at-1]==KL_CORE_EPUB_ANCHOR_BREAK)return 0;
        if(!count&&!kl_core_epub_hyphen_letter(cp))return 0;
        if(cp!=0xad&&epub_break_allowed(breaks[at-1],0,0))break;
        word[count]=cp;ends[count++]=at;
    }
    if(count<4)return 0;
    kl_core_epub_hyphen_points(word,count,points);
    at=start;
    size_t best=0;
    for(size_t i=0;i<count&&ends[i]<=overflow;i++){
        int width=word[i]==0xad?0:c->measure_at?c->measure_at(c->measure_context,at,word[i],heading):
            measure(context,word[i]);
        if(width<0||width>available)break;
        available-=width;
        at=ends[i];
        if(points[i+1])best=at;
    }
    return best;
}

typedef struct { size_t image; unsigned step; int x,width,height; } inline_picture;
static int epub_group_end(const char *text,const char *breaks,size_t end,size_t *at,
                          const kl_core_layout_marker *markers,size_t count,int no_hyphens,
                          const kl_core_layout_image *images,const inline_picture *pictures,
                          size_t picture_count,size_t *picture,const uint8_t *wraps){
    while(*at<end){
        if(*picture<picture_count){
            const kl_core_layout_image *image=&images[pictures[*picture].image];
            if(*at==image->start){*at=image->end;(*picture)++;return 1;}
        }
        size_t marker=kl_core_layout_marker_at(markers,count,*at);
        if(marker!=SIZE_MAX){
            *at=markers[marker].end;
            if(markers[marker].label[0])return epub_break_allowed(breaks[*at-1],no_hyphens,1);
            continue;
        }
        if(kl_core_epub_soft_wrap_at(wraps,*at)){(*at)++;continue;}
        uint32_t cp;
        if(kl_core_utf8_next(text,end,at,&cp))return -1;
        return (cp!=0xad||no_hyphens)&&epub_break_allowed(breaks[*at-1],no_hyphens,0);
    }
    return -1;
}
static int epub_word_pads(kl_core_layout *layout,size_t *capacity,kl_core_text_line *line,
                          const char *text,const char *breaks,const kl_core_layout_marker *markers,size_t count,int no_hyphens,
                          const kl_core_layout_image *images,const inline_picture *pictures,size_t picture_count,
                          const uint8_t *wraps){
    size_t at=line->start,picture=0;
    unsigned gaps=0;
    for(unsigned step=0;step<line->steps-1;step++){
        int boundary=epub_group_end(text,breaks,line->end,&at,markers,count,no_hyphens,images,pictures,picture_count,&picture,wraps);
        if(boundary<0)return -1;
        gaps+=(unsigned)boundary;
    }
    if(!gaps){line->extra=0;return 0;}
    line->epub_spacing=1;
    if(gaps==line->steps-1)return 0;
    size_t steps=line->steps-1;
    if(steps>SIZE_MAX/sizeof(*layout->word_pads)-layout->word_pad_count)return -1;
    size_t total=layout->word_pad_count+steps;
    if(total>*capacity){
        size_t maximum=SIZE_MAX/sizeof(*layout->word_pads);
        size_t next=*capacity<=maximum/2?*capacity*2:maximum;
        if(next<total)next=total;
        int *pads=realloc(layout->word_pads,next*sizeof(*pads));
        if(!pads)return -1;
        layout->word_pads=pads;*capacity=next;
    }
    int *pads=layout->word_pads+layout->word_pad_count;
    line->word_pad=layout->word_pad_count+1;
    layout->word_pad_count=total;
    float gap=(float)line->extra/(float)gaps;
    at=line->start;picture=0;
    unsigned group=0;
    for(size_t step=0;step<steps;step++){
        int boundary=epub_group_end(text,breaks,line->end,&at,markers,count,no_hyphens,images,pictures,picture_count,&picture,wraps);
        if(boundary<0)return -1;
        int previous=(int)(group*gap);
        group+=(unsigned)boundary;
        pads[step]=(int)(group*gap)-previous;
    }
    return 0;
}
static pthread_once_t epub_linebreak_init=PTHREAD_ONCE_INIT;
static int image_length(int value,int percent,int em,int extent) {
    int64_t n=value<0?-(int64_t)value*(percent?extent:em)/(percent?100000:1000):value;
    return n>INT_MAX?INT_MAX:n<1?0:(int)n;
}
static int image_can_float(const kl_core_layout_config *config,const kl_core_layout_image *image) {
    return !config->block_images&&(image->float_side==1||image->float_side==2)&&
        !(image->flags&(KL_CORE_IMAGE_FULL_PAGE|KL_CORE_IMAGE_BLEED_LEFT|KL_CORE_IMAGE_BLEED_RIGHT|
                         KL_CORE_IMAGE_BLEED_TOP|KL_CORE_IMAGE_BLEED_BOTTOM));
}
static void image_dimensions(const kl_core_layout_image *image,int limit,int height,int em,
                             int line_height,int available,int full,int stretch_to_width,
                             int viewport,int *width,int *image_height) {
    int w=image->width,h=image->height;
    if(!w||!h){w=limit;h=line_height>height/3?height:line_height*3;}
    const kl_core_image_sizing *size=&image->sizing;
    if(!full){
        int sw=image_length(size->width,size->percent&1,em,limit);
        int sh=image_length(size->height,size->percent&2,em,height);
        /* Scale with the original ratio through successive constraints. */
        int ratio_w=sw&&sh?sw:w,ratio_h=sw&&sh?sh:h;
        if(sw&&sh){w=sw;h=sh;}
        else if(sw){int64_t scaled=(int64_t)h*sw/w;h=scaled>INT_MAX?INT_MAX:(int)scaled;w=sw;}
        else if(sh){int64_t scaled=(int64_t)w*sh/h;w=scaled>INT_MAX?INT_MAX:(int)scaled;h=sh;}
        int mw=image_length(size->max_width,size->percent&4,em,limit);
        int mh=image_length(size->max_height,size->percent&8,em,height);
        if(mw&&w>mw){h=(int)((int64_t)ratio_h*mw/ratio_w);w=mw;}
        if(mh&&h>mh){w=(int)((int64_t)ratio_w*mh/ratio_h);h=mh;}
        if(w<1)w=1;if(h<1)h=1;
    }
    int fit=(image->flags&KL_CORE_IMAGE_FIT_WIDTH)&&!size->width&&!size->max_width&&!size->max_height;
    if(viewport){w=limit;h=available;}
    else if(stretch_to_width||fit||w>limit){
        int64_t scaled=(int64_t)h*limit/w;
        h=scaled>INT_MAX?INT_MAX:(int)scaled;w=limit;
    }
    if(h>available){w=(int)((int64_t)w*available/h);h=available;}
    *width=w<1?1:w;*image_height=h<1?1:h;
}

static int inline_dimensions(const kl_core_layout_config *c,const kl_core_layout_image *image,
                             int width,int ink_height,int em,int *w,int *h){
    if(!c->epub_word_spacing||c->block_images||image->float_side||(image->flags&~KL_CORE_IMAGE_BASELINE)||
       image->space_before||image->space_after||!image->width||!image->height)return 0;
    image_dimensions(image,width,c->height,em,c->line_height,c->height,0,0,0,w,h);
    return *w<width&&*h<=ink_height;
}

static int paragraph_has_picture_text(const char *s,size_t len,size_t paragraph_start,
                                      const kl_core_layout_image *images,size_t count,size_t picture){
    if(images[picture].start>paragraph_start)return 1;
    size_t end=images[picture].end;
    while(++picture<count&&images[picture].start==end)end=images[picture].end;
    return end<len&&!newline((unsigned char)s[end]);
}

static int append_inline_row(kl_core_layout *out,size_t *capacity,const kl_core_text_line *row,int base_height,
                             const kl_core_layout_image *images,const inline_picture *pictures,size_t count){
    size_t begin=out->line_count,start=row->start;
    unsigned step=0,pad_step=0;
    int x=row->x,padding=0;
    for(size_t i=0;i<count;i++){
        const inline_picture *picture=&pictures[i];
        const kl_core_layout_image *image=&images[picture->image];
        for(;pad_step<picture->step;pad_step++)padding+=kl_core_line_pad(out,row,pad_step);
        if(start<image->start){
            kl_core_text_line text=*row;
            text.start=start;text.end=image->start;text.x=x;text.step_offset=step;
            text.before=0;text.after=0;text.hyphen_width=0;
            text.inline_continuation=out->line_count>begin;
            if(append_line(out,capacity,text))return -1;
        }
        int image_x=row->x+picture->x+padding;
        int image_y=row->baseline_raise;
        if(image->flags&KL_CORE_IMAGE_BASELINE)image_y+=base_height-picture->height;
        kl_core_text_line art={.start=image->start,.end=image->end,.x=image_x,.y=row->y,
            .image=(unsigned)picture->image+1,.width=picture->width,.height=picture->height,
            .inline_continuation=out->line_count>begin,.image_y=image_y};
        if(append_line(out,capacity,art))return -1;
        int gap=kl_core_line_pad(out,row,pad_step++);
        padding+=gap;
        x=image_x+picture->width+gap;start=image->end;step=picture->step+1;
    }
    if(start<row->end){
        kl_core_text_line text=*row;
        text.start=start;text.x=x;text.step_offset=step;text.inline_continuation=1;
        text.before=0;text.after=0;
        if(append_line(out,capacity,text))return -1;
    }
    out->lines[begin].before=row->before;
    out->lines[begin].after=row->height+row->after-out->lines[begin].height;
    return 0;
}

/* A contiguous run uses the first float to anchor its column. Each new
   row starts at that same edge. Keep the laid-out boxes in source order. */
static int place_float_run(kl_core_layout *out,size_t *capacity,const kl_core_layout_config *c,
        const kl_core_layout_image *images,size_t count,size_t first,const kl_core_layout_marker *markers,
        size_t marker_count,int row,int prefix_end,int prefix_height,int em,size_t *placed,int *bottom) {
    int widths[256],heights[256];
    int column_width=0,has_right=0;
    size_t end=first,begin=out->line_count;
    for(;end<count&&end-first<sizeof(widths)/sizeof(widths[0]);end++){
        const kl_core_layout_image *art=&images[end];
        if((end>first&&images[end-1].end!=art->start)||!image_can_float(c,art)||
           (art->spacing&3)||kl_core_layout_marker_at(markers,marker_count,art->start)!=SIZE_MAX)break;
        int w,h;
        image_dimensions(art,c->width,c->height,em,c->line_height,c->height,0,0,0,&w,&h);
        if(w>=c->width)break;
        widths[end-first]=w;heights[end-first]=h;
        column_width=w<c->width-column_width?column_width+w:c->width;
        has_right|=art->float_side==2;
    }
    if(end-first<2||!has_right)return 0;
    int right=images[first].float_side==2;
    int x=right?c->width-column_width:prefix_end;
    if(prefix_end>c->width-column_width){
        int shift=heights[0]>prefix_height?heights[0]:prefix_height;
        if(shift>c->height-row)return 0;
        row+=shift;
        if(!right)x=0;
    }
    int cursor=x,low=row;
    for(size_t i=first;i<end;i++){
        const kl_core_layout_image *art=&images[i];
        int w=widths[i-first],h=heights[i-first];
        int margin=art->float_side==2?image_length(art->float_gap,0,em,c->width):0;
        int room=column_width-(cursor-x);
        if(i>first&&((int64_t)w+margin>room)){
            row=low;cursor=x;room=column_width;
        }
        if(w>room||h>c->height-row){
            out->line_count=begin;
            return 0;
        }
        kl_core_text_line line={.start=art->start,.end=art->end,.x=cursor,.y=row,
            .image=(unsigned)i+1,.width=w,.height=h,.float_group=first+1};
        if(append_line(out,capacity,line))return -1;
        if(row+h>low)low=row+h;
        cursor+=w;
        cursor+=margin<c->width-cursor?margin:c->width-cursor;
    }
    *placed=end-first;
    *bottom=low;
    return 1;
}

static void float_run_bounds(const kl_core_text_line *lines,size_t count,
        const kl_core_layout_image *images,int y,int height,int em,int *left,int *right) {
    int full_width=*right;
    for(size_t i=0;i<count;i++){
        const kl_core_text_line *line=&lines[i];
        if(y>=line->y+line->height||line->y-y>=height)continue;
        const kl_core_layout_image *art=&images[line->image-1];
        if(art->float_side!=1)continue;
        int gap=image_length(art->float_gap,0,em,full_width);
        int edge=line->x+line->width;
        if(gap>full_width-edge)gap=full_width-edge;
        if(edge+gap>*left)*left=edge+gap;
    }
    for(size_t i=0;i<count;i++){
        const kl_core_text_line *line=&lines[i];
        if(y>=line->y+line->height||line->y-y>=height||line->x+line->width<=*left)continue;
        const kl_core_layout_image *art=&images[line->image-1];
        if(art->float_side!=2)continue;
        int gap=image_length(art->float_gap,0,em,full_width);
        /* Right floats with a left margin use their x coordinate as
           the wrap edge. Zero-margined boxes get a default separation. */
        int edge=line->x;
        if(!gap)edge=edge>10?edge-10:0;
        if(edge<*right)*right=edge;
    }
}

int kl_core_layout_build_content(const char *s,size_t len,const kl_core_layout_config *c,
                           kl_core_measure_fn measure,void *ctx,const kl_core_layout_image *images,size_t image_count,
                           const kl_core_layout_marker *markers,size_t marker_count,kl_core_layout *out) {
    if (!s || !c || !measure || !out || c->width <= 0 || c->height <= 0 ||
        c->image_margin<0||c->image_margin>(INT_MAX-c->width)/2||c->image_top<0||c->image_top>INT_MAX-c->height||
        c->image_bottom<0||c->image_bottom>INT_MAX-c->height-c->image_top||c->image_viewport_height<0||
        c->line_height <= 0 || c->line_height > c->height || c->text_height<0 || c->text_height>c->line_height || c->indent < 0 ||
        c->indent >= c->width || c->paragraph_gap < 0 ||
        c->paragraph_gap > c->height) return -1;
    /* A chapter may reuse the same decoded glyph image hundreds of times. */
    if(image_count>4096 || (image_count&&!images)) return -1;
    if(marker_count>8192 || (marker_count&&!markers))return -1;
    if(c->epub_anchor_count>len||(c->epub_anchor_count&&!c->epub_anchors))return -1;
    for(size_t i=0;i<c->epub_anchor_count;i++){
        const kl_core_epub_anchor_span *span=&c->epub_anchors[i];
        if(span->start>=span->end||span->end>len||(i&&c->epub_anchors[i-1].end>span->start)||
           !kl_core_utf8_boundary(s,len,span->start)||!kl_core_utf8_boundary(s,len,span->end))return -1;
    }
    if(c->epub_code_count>len||(c->epub_code_count&&!c->epub_codes))return -1;
    for(size_t i=0;i<c->epub_code_count;i++){
        const kl_core_epub_code_box *box=&c->epub_codes[i];
        if(box->start>=box->end||box->end>len||(i&&box->start<c->epub_codes[i-1].end)||
           box->scale<500||box->scale>3000||box->align>KL_CORE_ALIGN_JUSTIFY||
           !kl_core_utf8_boundary(s,len,box->start)||!kl_core_utf8_boundary(s,len,box->end))return -1;
    }
    for(size_t i=0;i<marker_count;i++)if(!markers[i].label||markers[i].start>=markers[i].end||markers[i].end>len||
        (i&&markers[i].start<markers[i-1].end)||!kl_core_utf8_boundary(s,len,markers[i].start)||!kl_core_utf8_boundary(s,len,markers[i].end))return -1;
    for(size_t i=0;i<image_count;i++) {
        const kl_core_image_sizing *size=&images[i].sizing;
        const int values[]={size->width,size->height,size->max_width,size->max_height};
        if(size->percent>15)return -1;
        for(unsigned j=0;j<4;j++)if(values[j]<-1000000||values[j]>65535)return -1;
        if(images[i].start>=images[i].end||images[i].end>len||
           (i&&images[i].start<images[i-1].end)||
           !kl_core_utf8_boundary(s,len,images[i].start)||!kl_core_utf8_boundary(s,len,images[i].end)||
           images[i].width<0||images[i].height<0||images[i].width>65535||images[i].height>65535) return -1;
    }
    if(c->heading_count>KL_CORE_LAYOUT_MAX_HEADINGS||(c->heading_count&&!c->headings))return -1;
    for(size_t i=0;i<c->heading_count;i++){
        const kl_core_layout_heading *h=&c->headings[i];
        if(h->start>=h->end||h->end>len||(i&&h->start<c->headings[i-1].end)||
           !kl_core_utf8_boundary(s,len,h->start)||!kl_core_utf8_boundary(s,len,h->end)||!h->measure||
           h->text_height<1||h->line_height<h->text_height||h->text_height>c->height||
           h->inset<0||h->side_margin<0||h->side_margin>c->width/4||
           h->left_margin<0||h->left_margin>c->width/4||h->right_margin<0||h->right_margin>c->width/4||
           h->inset>=c->width-2*h->side_margin-h->left_margin-h->right_margin||
           h->first_indent<0||h->first_indent>c->width/2||h->before<0||h->before>c->height/2||h->after<0||h->after>c->height/2)return -1;
    }
    memset(out, 0, sizeof(*out));
    size_t image=0,heading=0;
    size_t p = 0; uint32_t cp;
    while (p < len) if (kl_core_utf8_next(s, len, &p, &cp)) return -1;
    char *breaks=NULL;
    size_t pad_capacity=0;
    if(c->epub_word_spacing&&len){
        if(pthread_once(&epub_linebreak_init,init_linebreak))return -1;
        breaks=malloc(len);
        if(!breaks)return -1;
        if(epub_text_breaks(s,len,breaks,c->epub_soft_wraps)){free(breaks);return -1;}
        epub_anchor_breaks(s,len,breaks,c->epub_anchors,c->epub_anchor_count);
    }
    size_t lc = 0, pc = 0, paragraph_start = 0;
    prose_line_start prose = {0};
    size_t code_trim=SIZE_MAX,code_box=0;
    int previous_pre=0;
    /* At most image_count floats can be present. Consecutive left
       floats are ordered from the outer margin towards the text. */
    struct { int edge,bottom; } left_floats[256];
    inline_picture row_pictures[256];
    p = 0;
    do {
        kl_core_text_page page = {p, p, out->line_count, 0};
        int y = p==0?c->opening_inset:0,previous_code_margin=0;
        int float_bottom=0,float_left=0,float_right=0;
        int right_float_x=0,right_float_y=0;
        int row_text_end=0,row_next=0,previous_text_end=0;
        int row_height=0,row_raise=0;
        size_t previous_text=SIZE_MAX;
        size_t float_group=0,left_count=0,run_line=0,run_count=0;
        while (p < len) {
            while(image<image_count&&images[image].end<=p)image++;
            int right_column=float_group&&float_right&&!run_count&&!left_count&&previous_text!=SIZE_MAX&&
                image<image_count&&images[image].start==p&&images[image].float_side==2&&
                !(images[image].spacing&3)&&!(images[float_group-1].spacing&3)&&p!=paragraph_start&&
                out->lines[previous_text].float_group==float_group&&out->lines[previous_text].y<float_bottom;
            if(float_group&&y>=float_bottom&&!right_column){
                float_group=0;float_left=0;float_right=0;
                left_count=0;run_count=0;
                previous_text=SIZE_MAX;
            }
            if(left_count&&y>=left_floats[left_count-1].bottom){
                do left_count--;while(left_count&&y>=left_floats[left_count-1].bottom);
                float_left=left_count?left_floats[left_count-1].edge:0;
            }
            size_t hidden=kl_core_layout_marker_at(markers,marker_count,p);
            if(hidden!=SIZE_MAX&&!markers[hidden].label[0]){p=markers[hidden].end;if(p<len&&(s[p]=='\n'||s[p]=='\r')){size_t after=p;uint32_t cp2;if(kl_core_utf8_next(s,len,&after,&cp2))goto failed;p=newline_end(s,len,after,cp2);}paragraph_start=p;continue;}
            while(heading<c->heading_count&&p>=c->headings[heading].end)heading++;
            const kl_core_layout_heading *title=heading<c->heading_count&&p>=c->headings[heading].start?&c->headings[heading]:NULL;
            const kl_core_glyph_style_span *inline_code=opening_code(s,len,paragraph_start,c);
            int pre=title&&title->preformatted;
            int code=pre||inline_code;
            size_t leading_end=p;
            if(p==paragraph_start&&!code&&
               (c->normalize_txt_indent||(c->skip_blank_lines&&(!title||title->paragraph)))){
                leading_end=leading_spaces_end(s,len,p);
                if(c->skip_blank_lines&&(!title||title->paragraph)&&
                   (leading_end==len||s[leading_end]=='\n'||s[leading_end]=='\r')&&
                   (!title||leading_end<title->end)&&
                   (image>=image_count||images[image].start>leading_end)&&
                   (hidden==SIZE_MAX||markers[hidden].start>leading_end)){
                    /* Advance the source position without adding a layout row. */
                    p=leading_end;
                    if(p<len){
                        uint32_t separator=(unsigned char)s[p++];
                        p=newline_end(s,len,p,separator);
                    }
                    paragraph_start=p;
                    continue;
                }
            }
            int left=title?title->side_margin+title->left_margin:0;
            int right=title?title->side_margin+title->right_margin:0;
            int em=c->font_size>0?c->font_size:c->line_height;
            int base_height=title?title->text_height:(c->text_height?c->text_height:c->line_height);
            int inset=title?title->inset:0;
            int indent=title?(p==title->start?title->first_indent:0):(p==paragraph_start&&!inline_code?c->indent:0);
            int paragraph_width=c->width-left-right-inset;
            int allow_inline=!float_group&&!code&&(!title||title->paragraph);
            int at_image=image<image_count&&p==images[image].start;
            int art_width,art_height;
            int starts_inline=at_image&&allow_inline&&
                inline_dimensions(c,&images[image],paragraph_width,base_height,em,&art_width,&art_height)&&
                art_width<=paragraph_width-indent&&paragraph_has_picture_text(s,len,paragraph_start,images,image_count,image);
            if(at_image&&!starts_inline){
                previous_code_margin=0;code_trim=SIZE_MAX;previous_pre=0;
                const kl_core_layout_image *art=&images[image];
                int full=(images[image].flags&KL_CORE_IMAGE_FULL_PAGE)!=0;
                int viewport=full&&(images[image].flags&(KL_CORE_IMAGE_STRETCH|KL_CORE_IMAGE_CROP));
                if(full&&out->line_count>page.first_line)break;
                unsigned flags=images[image].flags;if(full)flags|=KL_CORE_IMAGE_BLEED_LEFT|KL_CORE_IMAGE_BLEED_RIGHT|KL_CORE_IMAGE_BLEED_TOP;
                int left=flags&KL_CORE_IMAGE_BLEED_LEFT?c->image_margin:0,right=flags&KL_CORE_IMAGE_BLEED_RIGHT?c->image_margin:0;
                int top=flags&KL_CORE_IMAGE_BLEED_TOP&&!y?c->image_top:0,limit=c->width+left+right;
                int bottom=flags&KL_CORE_IMAGE_BLEED_BOTTOM?c->image_bottom:0;
                int em=c->font_size>0?c->font_size:c->line_height;
                int before=images[image].spacing&1?images[image].space_before:0;
                int after_gap=images[image].spacing&2?images[image].space_after:c->paragraph_gap;
                if(before<0)before=(int)(-(int64_t)before*em/1000);if(after_gap<0)after_gap=(int)(-(int64_t)after_gap*em/1000);
                if(before>c->height/2)before=c->height/2;if(after_gap>c->height/2)after_gap=c->height/2;
                if(full)before=after_gap=0;
                int available=c->height+top+bottom-before;
                if(top&&bottom&&c->image_viewport_height&&available>c->image_viewport_height-before)
                    available=c->image_viewport_height-before;
                if(viewport&&c->image_viewport_height>0)available=c->image_viewport_height;
                int w,h;
                image_dimensions(art,limit,c->height,em,c->line_height,available,full,full||left||right,viewport,&w,&h);
                int floating=image_can_float(c,art)&&w<c->width;
                int leading=before-top+(full?(available-h)/2:0);
                int row=y,gap=0,prefix_end=row_text_end,occupied=0;
                int left_float=images[image].float_side==1;
                int stacked_y=0;
                /* A second right float reached through a wrapped text row
                   uses the existing column and leaves that row available. */
                if(right_column&&floating){
                    int shift=out->lines[previous_text].y-right_float_y;
                    int column_width=limit-right_float_x;
                    int stacked_height=h,stacked_width=w;
                    if(w>column_width){
                        stacked_width=column_width;
                        stacked_height=(int)((int64_t)h*column_width/w);
                        if(stacked_height<1)stacked_height=1;
                    }
                    if(shift<0||shift>available-float_bottom||stacked_height>available-float_bottom-shift){
                        right_column=0;
                    }else{
                        stacked_y=float_bottom+shift;
                        w=stacked_width;h=stacked_height;
                    }
                }else right_column=0;
                const kl_core_text_line *prior=out->line_count>page.first_line?&out->lines[out->line_count-1]:NULL;
                /* The APK packs consecutive left floats without a gutter
                   between the images. The last inside margin separates text. */
                int preceding_left=floating&&float_group&&prior&&prior->image&&
                    prior->end==p&&prior->float_group==float_group&&images[prior->image-1].float_side==1;
                int adjoining=preceding_left&&left_float&&prior->y==y&&!before&&
                    left_count<sizeof(left_floats)/sizeof(left_floats[0]);
                if(float_group&&!adjoining&&!right_column){
                    if(y<float_bottom)y=float_bottom;
                    if(y<row_next)y=row_next;
                    row_text_end=0;row_next=0;previous_text=SIZE_MAX;
                    continue;
                }
                /* Keep the source-order text runs on either side of an
                   embedded float so anchors and hit-testing stay exact. */
                int join=floating&&!before&&previous_text!=SIZE_MAX;
                if(join){
                    prefix_end=previous_text_end;
                    row=out->lines[previous_text].y;
                }
                if(floating&&!float_group&&image+1<image_count&&art->end==images[image+1].start){
                    run_line=out->line_count;
                    int prefix_height=join?out->lines[previous_text].height:0;
                    int placed=place_float_run(out,&lc,c,images,image_count,image,markers,marker_count,
                                               row,prefix_end,prefix_height,em,&run_count,&float_bottom);
                    if(placed<0)goto failed;
                    if(placed){
                        float_group=image+1;
                        image+=run_count;
                        if(p==paragraph_start)paragraph_start=images[image-1].end;
                        p=images[image-1].end;
                        if(join){
                            kl_core_text_line *prefix=&out->lines[previous_text];
                            prefix->float_group=float_group;
                            row_next=y;row_height=prefix->height;row_raise=prefix->baseline_raise;
                            y=row;row_text_end=prefix_end;
                        }
                        previous_text=SIZE_MAX;
                        if(p<len&&newline((unsigned char)s[p])){
                            uint32_t next;size_t after=p;
                            if(kl_core_utf8_next(s,len,&after,&next))goto failed;
                            p=paragraph_start=newline_end(s,len,after,next);
                            if(row_next){
                                y=row_next<=c->height-c->paragraph_gap?row_next+c->paragraph_gap:c->height;
                                row_next=0;row_text_end=0;
                            }
                        }
                        continue;
                    }
                }
                if(floating&&!right_column){
                    gap=image_length(images[image].float_gap,0,em,limit);
                    int boundary=adjoining?prior->x+prior->width:float_left;
                    occupied=prefix_end>boundary?prefix_end:boundary;
                    int room=limit-float_right-occupied;
                    if(w>room){
                        if(float_group){
                            y=row_next>float_bottom?row_next:float_bottom;
                            row_text_end=0;row_next=0;previous_text=SIZE_MAX;
                            continue;
                        }
                        join=0;row=y;prefix_end=0;occupied=0;
                    }
                }
                if(!viewport&&row>available-h){
                    if(!adjoining)break;
                    y=row_next>float_bottom?row_next:float_bottom;
                    row_text_end=0;row_next=0;previous_text=SIZE_MAX;
                    continue;
                }
                int image_x=full?(limit-w)/2-left:images[image].align==1?-left:images[image].align==2?limit-w-left:(limit-w)/2-left;
                kl_core_text_line line={.start=p,.end=images[image].end,.x=image_x,.y=row+leading,
                                   .image=(unsigned)image+1,.width=w,.height=h,.before=leading,.after=after_gap};
                int at_paragraph_start=p==paragraph_start;
                if(floating){
                    if(right_column){
                        line.x=right_float_x;line.y=stacked_y;
                    }else{
                        int room=limit-float_right-occupied-w;
                        if(gap>room)gap=room;
                        line.x=left_float?occupied:limit-float_right-w;
                    }
                    int end_y=line.y+h;
                    int padding=images[image].spacing&2?after_gap:0;
                    if(padding>c->height-end_y)padding=c->height-end_y;
                    if(left_float){
                        float_left=line.x+w+gap;
                        left_floats[left_count].edge=float_left;
                        left_floats[left_count++].bottom=end_y+padding;
                    }else if(!right_column){
                        float_right=limit-line.x+gap;
                        right_float_x=line.x;right_float_y=line.y;
                    }
                    if(end_y+padding>float_bottom)float_bottom=end_y+padding;
                    line.after=padding;
                    if(!float_group)float_group=image+1;
                    line.float_group=float_group;
                    if(join)out->lines[previous_text].float_group=float_group;
                    if(join&&!left_float){
                        const kl_core_text_line *prefix=&out->lines[previous_text];
                        row_next=y;row_height=prefix->height;row_raise=prefix->baseline_raise;
                    }
                    if(!join||!left_float){y=right_column?row:line.y;row_text_end=prefix_end;}
                    else {row_text_end=0;row_next=0;}
                }
                if(append_line(out,&lc,line))goto failed;
                previous_text=SIZE_MAX;
                p=images[image++].end;
                /* A paragraph delimiter following a block image ends that block;
                   it must not create another empty text line. */
                if(p<len&&(s[p]=='\n'||s[p]=='\r')){
                    uint32_t cp2;size_t after=p;if(kl_core_utf8_next(s,len,&after,&cp2))goto failed;
                    p=newline_end(s,len,after,cp2);at_paragraph_start=1;
                    if(floating&&row_next){
                        y=row_next<=c->height-c->paragraph_gap?row_next+c->paragraph_gap:c->height;
                        row_text_end=0;row_next=0;
                    }
                }
                if(floating){if(at_paragraph_start)paragraph_start=p;continue;}
                row_text_end=0;row_next=0;y=line.y+h;
                if(y<=c->height-after_gap)y+=after_gap;else y=c->height;
                paragraph_start=p;if(full||y>c->height)break;continue;
            }
            while(code_box<c->epub_code_count&&c->epub_codes[code_box].end<=paragraph_start)code_box++;
            const kl_core_epub_code_box *box=pre&&code_box<c->epub_code_count&&
                c->epub_codes[code_box].start<=paragraph_start?&c->epub_codes[code_box]:NULL;
            int align=inline_code?inline_code->code_align-1:box?box->align:title?title->align:KL_CORE_ALIGN_JUSTIFY;
            if(float_group&&((title&&!title->wrap)||align==KL_CORE_ALIGN_CENTER||align==KL_CORE_ALIGN_RIGHT)){
                y=row_next>float_bottom?row_next:float_bottom;
                row_text_end=0;row_next=0;
                continue;
            }
            int line_height=title?title->line_height:c->line_height;
            int64_t requested_margin=box?(int64_t)em*box->scale/1000:0;
            int code_margin=requested_margin>c->height/2?c->height/2:(int)requested_margin;
            int before=title&&p==title->start?title->before:0;
            if(box&&(box->edges&KL_CORE_CODE_MARGIN_TOP)&&p==paragraph_start)before=code_margin;
            if(code&&before)before=before>previous_code_margin?before-previous_code_margin:0;
            if(!y&&before>c->height-base_height)before=c->height-base_height;
            if(y>c->height-base_height-before)break;
            /* Keep a new heading with at least one following line when it fits. */
            if(title&&!title->paragraph&&p==title->start&&y&&y>c->height-before-base_height-title->after-c->line_height)break;
            y+=before;
            kl_core_measure_fn line_measure=title?title->measure:measure;
            void *line_context=title?title->context:ctx;
            int no_hyphens=title&&title->no_hyphens;
            size_t ink_start=p;
            if(code){
                if(p==paragraph_start||(pre&&p==title->start)){
                    if(pre!=previous_pre)code_trim=SIZE_MAX;
                    size_t trim_start=code_ink_start(s,p,pre?title->end:len,c,&code_trim);
                    if(trim_start<len)ink_start=trim_start;
                }
            }else{
                code_trim=SIZE_MAX;
                if(c->normalize_txt_indent&&leading_end<len&&
                   s[leading_end]!='\n'&&s[leading_end]!='\r')ink_start=leading_end;
                if(breaks&&(!title||title->wrap)&&(p==paragraph_start||(title&&p==title->start))){
                    /* Use the paragraph's layout indent once. Keep literal
                       fullwidth spaces in the document for source positions. */
                    size_t after=p;
                    while(len-after>=3&&!memcmp(s+after,"\xe3\x80\x80",3))after+=3;
                    /* Let the outer loop encounter leading block resources
                       itself. The text loop cannot place a non-inline image. */
                    if(after-p>=6&&after<len&&s[after]!='\n'&&s[after]!='\r'&&
                       (image>=image_count||after<images[image].start)&&
                       kl_core_layout_marker_at(markers,marker_count,after)==SIZE_MAX)ink_start=after;
                }
            }

            int wrap_height=line_height;
        measure_row:;
            int limit=c->width-right-float_right;
            size_t start=ink_start,end=start,next=start,last_legal=start;
            int left_edge=float_left+left;
            if(run_count){
                float_run_bounds(out->lines+run_line,run_count,images,y,wrap_height,em,&left_edge,&limit);
            }
            int x=left_edge+inset;
            int row_indent=indent;
            if(row_indent>limit-x)row_indent=limit>x?limit-x:0;
            x+=row_indent;
            if(row_text_end>x)x=row_text_end;
            size_t hyphen_end=0;
            int hyphen_width=0;
        measure_text_segment:;
            end=next=last_legal=start;
            int used = x, ended_paragraph = 0; unsigned steps = 0;
            int legal_used = used; unsigned legal_steps = 0;
            int extra_ascent=0,extra_descent=0,legal_ascent=0,legal_descent=0,step_height=0,legal_height=0;
            size_t scan_image=image,picture_count=0;
            while (next < len) {
                if(c->normalize_txt_indent&&title&&!title->paragraph&&next==title->end){
                    /* This span covers the visible title on the first TXT line. */
                    const char *separator=memchr(s+next,'\n',len-next);
                    end=next;
                    next=separator?(size_t)(separator-s)+1:len;
                    /* The chapter style owns the gap immediately below its title. */
                    while(next<len){
                        size_t blank=next;uint32_t cp=0;
                        while(blank<len){
                            if(kl_core_utf8_next(s,len,&blank,&cp))goto failed;
                            if(!kl_core_text_horizontal_space(cp))break;
                        }
                        if(!newline(cp))break;
                        next=newline_end(s,len,blank,cp);
                    }
                    ended_paragraph=1;
                    break;
                }
                while(scan_image<image_count&&images[scan_image].end<=next)scan_image++;
                int picture=scan_image<image_count&&next==images[scan_image].start;
                int picture_width=0,picture_height=0;
                if(picture&&(picture_count==sizeof(row_pictures)/sizeof(row_pictures[0])||
                    !allow_inline||!inline_dimensions(c,&images[scan_image],paragraph_width,
                    base_height,em,&picture_width,&picture_height))){end=next;break;}
                size_t at = next, after = next; uint32_t current;
                size_t marker=kl_core_layout_marker_at(markers,marker_count,next);
                if(marker!=SIZE_MAX&&!markers[marker].label[0]){next=markers[marker].end;end=next;last_legal=next;legal_used=used;legal_steps=steps;legal_ascent=extra_ascent;legal_descent=extra_descent;legal_height=step_height;continue;}
                if(!picture&&marker==SIZE_MAX&&kl_core_epub_soft_wrap_at(c->epub_soft_wraps,at)){
                    end=next=at+1;
                    if(last_legal==at)last_legal=next;
                    continue;
                }
                if(picture){after=images[scan_image].end;current=0xf100;}
                else if(kl_core_utf8_next(s,len,&after,&current))goto failed;
                if (newline(current)) {
                    end = at; next = newline_end(s, len, after, current);
                    ended_paragraph = 1; break;
                }
                unsigned title_index=title?(unsigned)heading+1:0;
                int width = picture?picture_width:c->measure_at&&marker==SIZE_MAX?c->measure_at(c->measure_context,at,current,title_index):
                    line_measure(line_context, current == '\t' ? ' ' : current);
                if(!picture&&marker!=SIZE_MAX) {
                    width=0;size_t at_label=0,n=strlen(markers[marker].label);uint32_t value;
                    while(at_label<n){if(kl_core_utf8_next(markers[marker].label,n,&at_label,&value))goto failed;int advance=line_measure(line_context,value);if(advance<0||(!advance&&!zero_width_format(value))||width>INT_MAX-advance)goto failed;width+=advance;}
                    after=markers[marker].end;current=0x6ce8;
                    if(!width){end=after;next=after;last_legal=after;legal_used=used;legal_steps=steps;legal_ascent=extra_ascent;legal_descent=extra_descent;legal_height=step_height;continue;}
                }
                if (current == '\t' && !c->measure_at && width <= INT_MAX / 4) width *= 4;
                if(breaks&&current==0xad)width=0;
                if (width < 0 || (!width&&!zero_width_format(current)&&!(breaks&&current==0xad))) goto failed;
                if(width>limit-x&&!float_group&&!picture)goto failed;
                if (used > limit - width) {
                    if(!picture&&breaks&&!no_hyphens&&marker==SIZE_MAX&&at>last_legal&&
                       breaks[after-1]==LINEBREAK_NOBREAK&&(int64_t)used-legal_used+width<=c->width-left-right){
                        int dash=measure(ctx,'-');
                        int word_width=used-legal_used+width;
                        if(dash>0&&word_width>dash){
                            /* The APK chooses a split whose discarded tail is wider
                               than the dash. Keep the dash within a right float row. */
                            int available=limit-legal_used;
                            if(limit<c->width-right)available-=dash;
                            if(available>=word_width-dash)available=word_width-dash-1;
                            if(available>INT_MAX-legal_used-dash)available=INT_MAX-legal_used-dash;
                            size_t word_limit=scan_image<image_count?images[scan_image].start:len;
                            hyphen_end=epub_hyphen_fit(s,word_limit,breaks,last_legal,at,available,
                                c,title_index,line_measure,line_context,markers,marker_count);
                            if(hyphen_end){
                                hyphen_width=dash;
                                goto measure_text_segment;
                            }
                        }
                    }
                    // Break only between legal punctuation/word boundaries.
                    if (last_legal > start) { next = last_legal; end = next; used = legal_used; steps = legal_steps; extra_ascent=legal_ascent;extra_descent=legal_descent;step_height=legal_height; }
                    else { next = at; end = next; }
                    break;
                }
                if(picture){
                    row_pictures[picture_count++]=(inline_picture){scan_image,steps,used-x,width,picture_height};
                }else if(c->metrics_at&&marker==SIZE_MAX){
                    if(c->metrics_at(c->measure_context,at,current,title_index,line_height,
                        &extra_ascent,&extra_descent,&step_height))goto failed;
                }else if(line_height>step_height)step_height=line_height;
                used += width; end = after; next = after; steps++;
                if(after==hyphen_end){used+=hyphen_width;break;}
                size_t peek = after; uint32_t following;
                if (peek == len || kl_core_utf8_next(s, len, &peek, &following)) {
                    last_legal = after;legal_used=used;legal_steps=steps;legal_ascent=extra_ascent;legal_descent=extra_descent;legal_height=step_height;
                } else if (picture || newline(following) ||
                           (breaks?((current!=0xad||no_hyphens)&&epub_break_allowed(breaks[after-1],no_hyphens,marker!=SIZE_MAX)):
                            (!no_end(current)&&!(word(current)&&word(following))&&
                             prose_break(s,len,after,peek,current,following,markers,marker_count,&prose)))) {
                    last_legal=after;legal_used=used;legal_steps=steps;legal_ascent=extra_ascent;
                    legal_descent=extra_descent;legal_height=step_height;
                }
            }
            while(picture_count&&images[row_pictures[picture_count-1].image].end>end)picture_count--;
            if(next<=start&&float_group){
                y=row_next>y?row_next:float_bottom;
                row_text_end=0;row_next=0;previous_text=SIZE_MAX;continue;
            }
            if (next <= start) goto failed;
            if(!step_height)step_height=line_height;
            int text_height=base_height+extra_ascent+extra_descent;
            /* Large or raised glyphs can reach into the next picture row. */
            int float_height=step_height>text_height?step_height:text_height;
            if(run_count&&float_height>wrap_height){
                wrap_height=float_height;
                goto measure_row;
            }
            /* Give a run with different font metrics its own baseline. */
            if(row_next>y&&(text_height!=row_height||extra_ascent!=row_raise)){
                y=row_next;row_text_end=0;row_next=0;
                continue;
            }
            if(y>c->height-text_height&&out->line_count>page.first_line)break;
            line_height=float_height;
            if(row_next>y&&line_height<row_next-y)line_height=row_next-y;
            if(picture_count&&(align==KL_CORE_ALIGN_CENTER||align==KL_CORE_ALIGN_RIGHT)){
                int remaining=limit-used;
                if(remaining>0)x+=align==KL_CORE_ALIGN_RIGHT?remaining:remaining/2;
            }else if(align==KL_CORE_ALIGN_CENTER||align==KL_CORE_ALIGN_RIGHT){
                int actual=0;size_t at=start;uint32_t cp2;
                while(at<end){
                    size_t byte=at,marker=kl_core_layout_marker_at(markers,marker_count,at);
                    if(marker!=SIZE_MAX){
                        const char *label=markers[marker].label;size_t p=0,n=strlen(label);
                        while(p<n){if(kl_core_utf8_next(label,n,&p,&cp2))goto failed;int w=line_measure(line_context,cp2);if(w<0)goto failed;actual+=w;}
                        at=markers[marker].end;continue;
                    }
                    if(kl_core_utf8_next(s,end,&at,&cp2))goto failed;
                    if(kl_core_epub_soft_wrap_at(c->epub_soft_wraps,byte))continue;
                    uint32_t value=cp2=='\t'?' ':cp2;
                    int advance=c->measure_at?c->measure_at(c->measure_context,byte,cp2,title?(unsigned)heading+1:0):line_measure(line_context,value);
                    if(breaks&&cp2==0xad)advance=0;
                    if(advance<0||(!advance&&!zero_width_format(cp2)&&!(breaks&&cp2==0xad)))goto failed;
                    actual+=advance*(cp2=='\t'&&!c->measure_at?4:1);
                }
                int remaining=limit-x-actual-hyphen_width;if(remaining>0)x+=align==KL_CORE_ALIGN_RIGHT?remaining:remaining/2;
            }
            /* Keep final lines and unusually short lines at their natural width. */
            int extra = 0;
            while(image<image_count&&images[image].end<=next)image++;
            int ends_at_float=image<image_count&&next==images[image].start&&image_can_float(c,&images[image]);
            int justify=align==KL_CORE_ALIGN_JUSTIFY&&(!title||next<title->end);
            if (!ended_paragraph && !ends_at_float && justify && next < len && used < limit && steps>1) {
                extra = limit - used;
                int max_padding=breaks?limit/4:c->font_size>0?c->font_size*2:c->line_height;
                if (extra > max_padding) extra = 0;
            }
            int after=line_height-text_height;
            int margin_after=title&&next>=title->end?title->after:0;
            if(box&&(box->edges&KL_CORE_CODE_MARGIN_BOTTOM)&&(ended_paragraph||next>=title->end))
                margin_after=code_margin;
            const kl_core_glyph_style_span *break_style=ended_paragraph&&!title&&c->style_at?
                c->style_at(c->measure_context,end):NULL;
            int prose_boundary=title?title->use_reader_paragraph_gap&&next>=title->end:
                ended_paragraph&&!(break_style&&break_style->code_align);
            /* Replace the extra line spacing at a paragraph boundary, leaving
               the measured glyph box intact even for taller inline content. */
            int spacing_adjustment=prose_boundary?c->paragraph_gap-c->line_spacing:0;
            if(spacing_adjustment< -after)spacing_adjustment= -after;
            after+=margin_after+spacing_adjustment;
            kl_core_text_line line={.start=start,.end=end,.x=x,.y=y,.heading=title?(unsigned)heading+1:0,
                .height=text_height,.extra=extra,.steps=steps,.before=before,.after=after,
                .baseline_raise=extra_ascent,.float_group=float_group,.hyphen_width=hyphen_width,.left_edge=left_edge+inset};
            if(breaks&&extra&&epub_word_pads(out,&pad_capacity,&line,s,breaks,markers,marker_count,no_hyphens,
               images,row_pictures,picture_count,c->epub_soft_wraps))goto failed;
            if(picture_count?append_inline_row(out,&lc,&line,base_height,images,row_pictures,picture_count):append_line(out,&lc,line))goto failed;
            previous_text=!picture_count&&ends_at_float&&(!title||title->wrap)?out->line_count-1:SIZE_MAX;
            previous_text_end=used;
            row_text_end=0;row_next=0;
            p = next; y += line_height + spacing_adjustment;
            previous_code_margin=pre?margin_after:0;previous_pre=pre;
            if(margin_after){if(y<=c->height-margin_after)y+=margin_after;else y=c->height;}
            if(ended_paragraph)paragraph_start=p;
        }
        if(p==page.start&&p<len)goto failed;
        page.next = p; page.line_count = out->line_count - page.first_line;
        if(c->skip_blank_lines&&!page.line_count&&p==len&&out->page_count){
            out->pages[out->page_count-1].next=p;
            break;
        }
        if(c->balance&&p<len&&page.line_count){
            const kl_core_text_line *first=&out->lines[page.first_line],*last=&out->lines[out->line_count-1];
            int bleed=0;for(size_t k=page.first_line;k<out->line_count;k++)if(out->lines[k].y<0||out->lines[k].image)bleed=1;
            int slack=c->height-last->y-last->height;
            /* A heading near the foot can push content to the next page. Do not
               vertically centre that intentionally short page or full-page art. */
            if(!bleed&&!first->heading&&slack>0&&slack<=c->line_height+c->paragraph_gap)
                for(size_t k=page.first_line;k<out->line_count;k++)out->lines[k].y+=slack/2;
        }
        if (append_page(out, &pc, page)) goto failed;
    } while (p < len);
    free(breaks);return 0;
failed:
    free(breaks);kl_core_layout_free(out);return -1;
}
size_t kl_core_layout_page_at(const kl_core_layout *l, size_t offset) {
    if (!l || !l->page_count) return 0;
    size_t lo = 0, hi = l->page_count;
    while (lo + 1 < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (l->pages[mid].start <= offset) lo = mid; else hi = mid;
    }
    /* A note-only continuation has no independent source/cloud position. */
    while(lo&&!l->pages[lo].line_count)lo--;
    return lo;
}
