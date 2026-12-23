#include "color.h"
#include "reader.h"
#include "protocol/json_util.h"
#include "runtime.h"
#include "ui/painter.h"
#include "reader_bands.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <unistd.h>
#include <sys/stat.h>

unsigned kl_core_reader_text_pixels(const kl_core_reader *r){return r?kl_core_reader_scale_pixels(r->px,r->style.ppi):0;}
static unsigned heading_size(const kl_core_reader *r,const kl_core_heading_style *h) {
    unsigned px=(unsigned)((uint64_t)r->px*(unsigned)h->scale/1000);px=px<12?12:px>96?96:px;
    px=kl_core_reader_scale_pixels(px,r->style.ppi);return px<12?12:px;
}
static kl_core_font *heading_face(kl_core_reader *r,const kl_core_heading_style *h) {
    if(h->paragraph&&h->scale==1000)return r->body;
    unsigned weight=(h->paragraph||h->publisher)?r->style.weight:(unsigned)h->weight;
    kl_core_font *font=h->ordinary?r->paragraph_font:r->heading;
    if(!font||kl_core_font_size(font,heading_size(r,h))||kl_core_font_weight(font,weight))return NULL;
    kl_core_font_publisher_bold(font,h->publisher&&h->weight);
    return font;
}
kl_core_font *kl_core_reader_line_font(kl_core_reader *r,const kl_core_text_line *line) {
    return line->heading&&line->heading<=r->heading_count?heading_face(r,&r->headings[line->heading-1]):r->body;
}
static const kl_core_glyph_style_span *glyph_style_at(const kl_core_reader *r,size_t byte){
    size_t lo=0,hi=r->glyph_style_count;
    while(lo<hi){size_t mid=lo+(hi-lo)/2;if(r->glyph_styles[mid].end<=byte)lo=mid+1;else hi=mid;}
    if(lo==r->glyph_style_count||byte<r->glyph_styles[lo].start)return NULL;
    if(byte<r->reader_heading_end){
        size_t start=0,end=r->heading_count;
        while(start<end){
            size_t middle=start+(end-start)/2;
            if(r->headings[middle].end<=byte)start=middle+1;
            else end=middle;
        }
        if(start<r->heading_count&&byte>=r->headings[start].start&&r->headings[start].reader_typography)
            return NULL;
    }
    size_t first=0,last=r->footnote_count;
    while(first<last){size_t mid=first+(last-first)/2;if(r->footnotes[mid].end<=byte)first=mid+1;else last=mid;}
    /* Page-bottom labels are drawn and measured by the footnote renderer. */
    return first<r->footnote_count&&byte>=r->footnotes[first].start?NULL:&r->glyph_styles[lo];
}
static const kl_core_glyph_style_span *layout_style_at(void *context,size_t byte){
    return glyph_style_at(context,byte);
}
static int uses_translation_face(const kl_core_reader *r,const kl_core_glyph_style_span *style){
    return !r->use_body_for_translation&&style->translated&&style->family==KL_CORE_GLYPH_FAMILY_BODY;
}
static kl_core_font *glyph_face(kl_core_reader *r,kl_core_font *face,const kl_core_glyph_style_span *style,uint32_t cp){
    unsigned face_flags=KL_CORE_GLYPH_ITALIC|KL_CORE_GLYPH_BOLD|KL_CORE_GLYPH_NORMAL_WEIGHT;
    if(!style||(!style->scale&&!(style->flags&face_flags)&&!style->family&&!style->translated))return face;
    unsigned base=kl_core_font_current_size(face);
    unsigned px=style->scale?base*style->scale/1000:base;
    if(px<12)px=12;if(px>96)px=96;
    int bold=(style->flags&KL_CORE_GLYPH_BOLD)||
        (!(style->flags&KL_CORE_GLYPH_NORMAL_WEIGHT)&&kl_core_font_is_publisher_bold(face));
    kl_core_font *font=uses_translation_face(r,style)?r->translation_font:r->family_fonts[style->family];
    if(!font&&style->family!=KL_CORE_GLYPH_FAMILY_BODY&&style->family!=KL_CORE_GLYPH_FAMILY_MONO)
        font=r->family_fonts[KL_CORE_GLYPH_FAMILY_DEFAULT];
    /* Kindle's symbol face includes ASCII space without the Latin cells. */
    if(style->family==KL_CORE_GLYPH_FAMILY_MONO&&cp>=32&&cp<127&&!kl_core_font_has_primary(font,'M'))font=NULL;
    if(!kl_core_font_has_primary(font,cp))font=r->styled_font;
    if(kl_core_font_size(font,px)||kl_core_font_weight(font,kl_core_font_current_weight(face)))return NULL;
    kl_core_font_publisher_bold(font,bold);
    kl_core_font_italic(font,(style->flags&KL_CORE_GLYPH_ITALIC)!=0);
    return font;
}
static int italic_padding(const kl_core_reader *r,const kl_core_glyph_style_span *style){
    return style&&(style->flags&KL_CORE_GLYPH_ITALIC)?(int)kl_core_reader_scale_pixels(3,r->style.ppi):0;
}
static int styled_advance(kl_core_reader *r,kl_core_font *font,const kl_core_glyph_style_span *style,uint32_t cp,int width){
    if(width>0&&style&&style->family==KL_CORE_GLYPH_FAMILY_MONO&&font==r->styled_font&&cp>=32&&cp<127)
        width=kl_core_font_advance(font,'M');
    return width;
}
int kl_core_reader_glyph_advance(kl_core_reader *r,kl_core_font *face,size_t byte,uint32_t cp){
    if(cp==0xad&&r->epub_word_spacing)return 0;
    const kl_core_glyph_style_span *style=glyph_style_at(r,byte);
    uint32_t character=cp=='\t'?' ':cp;
    kl_core_font *font=glyph_face(r,face,style,character);if(!font)return -1;
    int width=styled_advance(r,font,style,character,kl_core_font_advance(font,character));
    if(width<=0)return width;
    return width*(cp=='\t'?4:1)+italic_padding(r,style);
}
static int measure_at(void *context,size_t byte,uint32_t cp,unsigned heading){
    kl_core_reader *r=context;
    kl_core_font *face=heading?heading_face(r,&r->headings[heading-1]):r->body;
    return face?kl_core_reader_glyph_advance(r,face,byte,cp):-1;
}
static int glyph_baseline_delta(const kl_core_reader *r,kl_core_font *font,const kl_core_glyph_style_span *style){
    if(!style)return 0;
    if(style->flags&KL_CORE_GLYPH_RAISED)return -kl_core_font_ascender(font)/2;
    if(style->flags&KL_CORE_GLYPH_LOWERED)return (int)kl_core_reader_scale_pixels(10,r->style.ppi);
    return 0;
}
static int metrics_at(void *context,size_t byte,uint32_t cp,unsigned heading,int default_step,
                      int *ascent,int *descent,int *step){
    kl_core_reader *r=context;
    const kl_core_glyph_style_span *style=glyph_style_at(r,byte);
    if(!style||((style->flags&KL_CORE_GLYPH_RAISED)&&!(style->flags&KL_CORE_GLYPH_UNDERLINE)&&
       (!style->scale||style->scale<=800))){
        if(default_step>*step)*step=default_step;
        return 0;
    }
    kl_core_font *base=heading?heading_face(r,&r->headings[heading-1]):r->body;
    kl_core_font *face=base?glyph_face(r,base,style,cp=='\t'?' ':cp):NULL;
    if(!face)return -1;
    int base_ascent=kl_core_font_ascender(base);
    int ascender=kl_core_font_ascender(face);
    int delta=glyph_baseline_delta(r,face,style);
    int extra_up=ascender-delta-base_ascent;
    int ink=kl_core_font_text_height(face),below=ink-ascender;
    int ink_bottom=below+delta;
    if((style->flags&KL_CORE_GLYPH_UNDERLINE)&&below+2>ink_bottom)ink_bottom=below+2;
    int extra_down=ink_bottom-(kl_core_font_text_height(base)-base_ascent);
    if(extra_up>*ascent)*ascent=extra_up;
    if(extra_down>*descent)*descent=extra_down;
    int preferred=default_step;
    if(style->family==KL_CORE_GLYPH_FAMILY_SERIF||(style->family!=KL_CORE_GLYPH_FAMILY_BODY&&style->line_height)){
        if(style->line_height)preferred=ink*style->line_height/1000;
        if(style->family==KL_CORE_GLYPH_FAMILY_SERIF)preferred=preferred*100/128;
        if(style->paragraph&&preferred<default_step)preferred=default_step;
        if(preferred<ink)preferred=ink;
    }
    if(preferred>*step)*step=preferred;
    return 0;
}
typedef struct {kl_core_reader *reader;const kl_core_heading_style *style;} heading_context;
static int heading_advance(void *context,uint32_t cp) {
    heading_context *c=context;kl_core_font *font=heading_face(c->reader,c->style);return font?kl_core_font_advance(font,cp):-1;
}
static int body_inset(const kl_core_reader *r) {return (int)((int64_t)r->height*96/1872);}
static void body_margins(kl_core_reader *r,const kl_core_reader_style *style) {
    int w=r->width, gap=kl_core_ui_unit(w,6), gain=kl_core_ui_unit(w,26);
    int top_min=kl_core_ui_unit(w,KL_READER_HEADER_INSET)+kl_core_ui_unit(w,KL_READER_HEADER_HEIGHT)+gap;
    int bottom_min=kl_core_ui_unit(w,KL_READER_FOOTER_INSET)+kl_core_ui_unit(w,KL_READER_FOOTER_HEIGHT)+gap;
    r->margin=(int)((int64_t)r->width*style->margin/1072);
    r->top=kl_reader_top_spacing(r->height,style->top_margin)-gain;
    r->bottom=r->height*134/1872+(int)((int64_t)r->height*((int)style->bottom_margin-52)/5400)-gain;
    if(r->top<top_min)r->top=top_min;
    if(r->bottom<bottom_min)r->bottom=bottom_min;
}
static kl_core_layout_config config(const kl_core_reader *r) {
    int text_height=kl_core_font_text_height(r->body);
    unsigned px=kl_core_reader_text_pixels(r);
    int line_spacing=(int)kl_core_reader_scale_pixels(r->style.line_spacing,r->style.ppi);
    int step=text_height+line_spacing;
    return (kl_core_layout_config){.width=r->width-2*r->margin,.height=r->height-r->top-r->bottom,
        .line_height=step,.paragraph_gap=r->style.paragraph_gap?(int)kl_core_reader_scale_pixels(r->style.paragraph_spacing,r->style.ppi):0,
        .normalize_txt_indent=r->normalize_txt_indent,.skip_blank_lines=r->style.skip_blank_lines,
        .line_spacing=line_spacing,
        .indent=r->style.indent?(int)px*2:0,.font_size=(int)px,.text_height=text_height,.image_margin=r->margin,
        .image_top=r->top+r->bottom-body_inset(r),.image_bottom=r->bottom,.image_viewport_height=r->height,
        .epub_word_spacing=r->epub_word_spacing,.epub_anchors=r->epub_anchors,.epub_anchor_count=r->epub_anchor_count,
        .epub_soft_wraps=r->epub_soft_wraps,
        .epub_codes=r->epub_codes,.epub_code_count=r->epub_code_count};
}
static int heading_gap(int value,unsigned px,int maximum) {
    int64_t gap=value<0?-(int64_t)value*px/1000:value;return gap>maximum?maximum:(int)gap;
}
static int prose_line_edges(kl_core_reader *r,const kl_core_text_line *line,int *top,int *bottom){
    kl_core_font *face=kl_core_reader_line_font(r,line);
    if(!face)return 0;
    int baseline=r->top+line->y+kl_core_font_ascender(face)+line->baseline_raise;
    *top=r->height;*bottom=0;
    for(size_t at=line->start;at<line->end;){
        size_t source=at;uint32_t cp;
        if(kl_core_layout_marker_at(r->markers,r->marker_count,source)!=SIZE_MAX||
           kl_core_utf8_next(r->text,line->end,&at,&cp))return 0;
        if(cp=='\t'||(cp==0xad&&r->epub_word_spacing))continue;
        const kl_core_glyph_style_span *style=glyph_style_at(r,source);
        kl_core_font *glyph=glyph_face(r,face,style,cp);
        int x,y,w,h;
        if(!glyph||kl_core_font_bounds(glyph,cp,&x,&y,&w,&h))return 0;
        if(!w||!h)continue;
        y+=baseline+glyph_baseline_delta(r,glyph,style);
        if(y<*top)*top=y;
        if(y+h>*bottom)*bottom=y+h;
    }
    return *top<*bottom;
}
static void balance_prose_pages(kl_core_reader *r,const kl_core_layout_config *c,kl_core_layout *layout){
    /* Approximate the inside ink edges of the two pinned information rows. */
    int header=r->height*(KL_CORE_READER_HEADER_CENTER+25)/1872;
    int footer=r->height*(KL_CORE_READER_FOOTER_TOP+16)/1872;
    for(size_t i=1;i+1<layout->page_count;i++){
        const kl_core_text_page *page=&layout->pages[i];
        if(page->line_count<2||kl_core_footnotes_page_lines(layout,i))continue;
        kl_core_text_line *first=&layout->lines[page->first_line],*last=first+page->line_count-1;
        int slack=c->height-last->y-last->height;
        if(slack<0||slack>c->line_height+c->paragraph_gap)continue;
        kl_core_text_line *line=first;
        for(;line<=last;line++){
            const kl_core_heading_style *h=line->heading?&r->headings[line->heading-1]:NULL;
            if(line->image||(h&&(!h->paragraph||h->preformatted)))break;
        }
        if(line<=last)continue;
        int top,bottom,unused;
        if(!prose_line_edges(r,first,&top,&unused)||!prose_line_edges(r,last,&unused,&bottom))continue;
        int shift=((footer-bottom)-(top-header))/2;
        if(shift>slack)shift=slack;
        if(shift< -first->y)shift=-first->y;
        for(line=first;line<=last;line++)line->y+=shift;
    }
}
const kl_core_heading_style kl_core_chapter_opening_style={
    .level=1,.scale=1460,.line_height=1230,.align=KL_CORE_ALIGN_LEFT,.before=-1150,.after=-1000,
    .weight=2,.spacing=3,.rule=KL_CORE_HEADING_CHAPTER_OPENING,.gray=22,.reader_typography=1,
};

typedef struct {
    kl_core_layout layout;
    kl_core_heading_style styles[2];
    char text[sizeof(((kl_core_reader *)0)->opening_number)+sizeof(((kl_core_reader *)0)->opening_title)];
    kl_core_text_line image;
    size_t image_row;
    int image_inline,image_inset,inset,after;
} opening_layout;

static int opening_image_width(const kl_core_reader *r,int width) {
    const kl_core_layout_image *art=&r->opening_image;
    if(art->sizing.width<0)return (int)(-(int64_t)width*art->sizing.width/100000);
    unsigned px=art->sizing.width>0?(unsigned)art->sizing.width:(unsigned)art->pixel_width;
    return (int)kl_core_reader_scale_pixels(px,r->style.ppi);
}

static kl_core_text_line fit_opening_image(const kl_core_layout_image *art,int width,int max_width,int max_height) {
    if(max_width<1||max_height<1)return (kl_core_text_line){0};
    if(width<1)width=1;
    if(width>max_width)width=max_width;
    int64_t height=(int64_t)width*art->pixel_height/art->pixel_width;
    if(height>max_height){
        width=(int)((int64_t)width*max_height/height);
        height=max_height;
    }
    return (kl_core_text_line){.width=width>0?width:1,.height=height>0?(int)height:1};
}

static int opening_title_layout(kl_core_reader *r,opening_layout *opening) {
    const kl_core_heading_style number_style={
        .level=1,.scale=780,.line_height=1280,.align=KL_CORE_ALIGN_LEFT,.before=-1250,.after=-270,
        .weight=1,.spacing=3,.gray=76,
    };
    unsigned numbered=r->opening_number[0]!=0;
    size_t split=numbered?strlen(r->opening_number):0;
    int length=snprintf(opening->text,sizeof(opening->text),"%s%s%s",
                        r->opening_number,numbered?"\n":"",r->opening_title);
    if(length<0||(size_t)length>=sizeof(opening->text))return -1;
    int room=r->height-r->top-r->bottom-opening->image_inset,body_step=config(r).line_height;
    for(unsigned scale=1000;scale>=400;scale-=150){
        kl_core_layout_heading blocks[2]={0};
        heading_context contexts[2];
        opening->styles[0]=numbered?number_style:kl_core_chapter_opening_style;
        if(opening->image_inset)opening->styles[0].before=0;
        if(numbered){
            opening->styles[1]=kl_core_chapter_opening_style;
            opening->styles[1].before=0;
        }
        for(unsigned i=0;i<=numbered;i++){
            kl_core_heading_style *style=&opening->styles[i];
            style->scale=style->scale*(int)scale/1000;
            kl_core_font *face=heading_face(r,style);
            if(!face)return -1;
            unsigned px=kl_core_font_current_size(face);
            int height=kl_core_font_text_height(face),step=(int)(px*(unsigned)style->line_height/1000);
            contexts[i]=(heading_context){r,style};
            blocks[i]=(kl_core_layout_heading){
                .start=i?split+1:0,.end=numbered&&!i?split:(size_t)length,
                .line_height=step>height?step:height,.text_height=height,
                .before=heading_gap(style->before,px,room),.after=heading_gap(style->after,px,room),
                .align=style->align,.measure=heading_advance,.context=&contexts[i],
            };
        }
        kl_core_layout_config c={.width=r->width-2*r->margin,.height=room,.line_height=body_step,
            .text_height=kl_core_font_text_height(r->body),.headings=blocks,.heading_count=numbered+1};
        kl_core_text_line inline_image={0};
        int image_gap=(int)kl_core_reader_scale_pixels(8,r->style.ppi);
        if(opening->image_inline){
            inline_image=fit_opening_image(&r->opening_image,opening_image_width(r,c.width),
                                          c.width/5,blocks[numbered].text_height);
            blocks[numbered].right_margin=inline_image.width+image_gap;
        }
        if(kl_core_layout_build(opening->text,(size_t)length,&c,kl_core_font_advance,r->body,&opening->layout))return -1;
        if(opening->layout.page_count==1&&opening->layout.line_count){
            const kl_core_text_line *last=&opening->layout.lines[opening->layout.line_count-1];
            int after=blocks[numbered].after,required=last->y+last->height+after;
            if(required<=room-body_step*(numbered?2:1)){
                opening->inset=opening->image_inset+required;
                opening->after=after;
                if(inline_image.width){
                    for(size_t i=0;i<opening->layout.line_count;i++){
                        const kl_core_text_line *row=&opening->layout.lines[i];
                        if(row->heading!=numbered+1)continue;
                        opening->image_row=i;inline_image.x=image_gap;
                        inline_image.y=row->y+(row->height-inline_image.height)/2;
                        opening->image=inline_image;
                        break;
                    }
                }
                return 0;
            }
        }
        kl_core_layout_free(&opening->layout);
    }
    return 0;
}

static int opening_image_line(const kl_core_reader *r,const kl_core_layout_config *c,kl_core_text_line *line,int *gap) {
    const kl_core_layout_image *art=&r->opening_image;
    if(!art->pixels||art->pixel_width<1||art->pixel_height<1)return 0;
    unsigned px=kl_core_reader_text_pixels(r);
    int before=heading_gap(kl_core_chapter_opening_style.before,px,c->height/8);
    int after=heading_gap(r->opening_title[0]?-500:kl_core_chapter_opening_style.after,px,c->height/8);
    int max_height=c->height-before-after-c->line_height;
    if(max_height>c->height/3)max_height=c->height/3;
    *line=fit_opening_image(art,opening_image_width(r,c->width),c->width,max_height);
    if(!line->height)return 0;
    line->y=before;
    *gap=after;
    return before+line->height+after;
}

static int layout_chapter_opening(kl_core_reader *r,const kl_core_layout_config *config,opening_layout *opening) {
    const kl_core_layout_image *art=&r->opening_image;
    if(art->pixels&&r->opening_title[0]&&r->opening_image_style!=KL_CORE_OPENING_IMAGE_BLOCK){
        int width=opening_image_width(r,config->width);
        int limit=(int)kl_core_reader_scale_pixels(80,r->style.ppi);
        if(r->opening_image_style==KL_CORE_OPENING_IMAGE_INLINE||
           (width<limit&&(int64_t)width*art->pixel_height<(int64_t)limit*art->pixel_width)){
            opening->image_inline=1;
            int result=opening_title_layout(r,opening);
            if(!result&&opening->inset)return 0;
            opening->image_inline=0;
        }
    }
    opening->image_inset=opening_image_line(r,config,&opening->image,&opening->after);
    if(!r->opening_title[0]){
        opening->inset=opening->image_inset;
        return 0;
    }
    int result=opening_title_layout(r,opening);
    if(!result&&!opening->inset&&opening->image_inset){
        opening->image=(kl_core_text_line){0};
        opening->image_inset=0;
        result=opening_title_layout(r,opening);
    }
    return result;
}

static int build_layout(kl_core_reader *r,kl_core_layout_image *images,size_t image_count,
                        const kl_core_layout_marker *markers,size_t marker_count,kl_core_layout *out) {
    kl_core_layout_config c=config(r);size_t count=r->heading_count;
    if(r->opening_title[0]||r->opening_image.pixels){
        opening_layout opening={0};
        int result=layout_chapter_opening(r,&c,&opening);
        c.opening_inset=opening.inset;
        kl_core_layout_free(&opening.layout);
        if(result)return -1;
    }
    kl_core_layout_heading *titles=count?calloc(count,sizeof(*titles)):NULL;
    heading_context *contexts=count?calloc(count,sizeof(*contexts)):NULL;
    if(count&&(!titles||!contexts)){free(titles);free(contexts);return -1;}
    for(size_t i=0;i<count;i++){
        const kl_core_heading_style *h=&r->headings[i];kl_core_font *font=heading_face(r,h);
        if(!font){free(titles);free(contexts);return -1;}
        unsigned px=heading_size(r,h);int height=kl_core_font_text_height(font),step=(int)(px*(unsigned)h->line_height/1000);
        if(h->paragraph){
            unsigned scale=(unsigned)h->scale;
            if(h->line_height_explicit)step=(int)(px*(unsigned)h->line_height/1000);
            else step=(int)((int64_t)c.line_height*scale/1000);
        }
        if(step<height)step=height;
        int before=heading_gap(h->before,px,c.height/2);
        if(h->start==0&&!h->paragraph&&!h->reader_typography){
            /* At a chapter boundary the publisher's top margin starts at the
               screen origin. It overlaps our reserved header space, rather
               than being added after both the body margin and another gap. */
            int target=h->spacing&1?before:(int)((int64_t)r->height*145/1872);
            before=target>r->top?target-r->top:0;
        }
        if(before>c.height/2)before=c.height/2;
        contexts[i]=(heading_context){r,h};
        int wrap=h->ordinary&&(h->align==KL_CORE_ALIGN_LEFT||h->align==KL_CORE_ALIGN_JUSTIFY);
        int indent=wrap?c.indent:0;
        int units=wrap&&h->reader_indent?(r->style.indent?2001:1):h->indent_units;
        if(units){
            int cell=kl_core_font_advance(font,0x7a7a); /* 空, as used by the official paragraph */
            if(cell<=0)cell=(int)kl_core_font_current_size(font);
            indent=(int)((int64_t)cell*(units-1)/1000);
        }
        if(indent>c.width/2)indent=c.width/2;
        int side=heading_gap(h->caption_margin,kl_core_reader_text_pixels(r),c.width/4);
        int margin_limit=(c.width-2*side)/4;
        int left=heading_gap(h->left_margin,px,margin_limit);
        int right=heading_gap(h->right_margin,px,margin_limit);
        int rule_inset=r->width*28/1404;
        if(h->rule&KL_CORE_HEADING_RULE_RIGHT){
            int available=margin_limit-right;
            right+=rule_inset<available?rule_inset:available;
        }
        if(r->epub_word_spacing&&h->list.kind){
            /* APK reserves 35dp for each nested list level. */
            int inset=(int)((35u*kl_core_reader_style_ppi(&r->style)+80)/160)*h->list.depth;
            left+=inset<margin_limit-left?inset:margin_limit-left;
        }
        titles[i]=(kl_core_layout_heading){h->start,h->end,step,height,
            before,heading_gap(h->after,px,c.height/2),
            h->rule&KL_CORE_HEADING_RULE_LEFT?rule_inset:0,h->align,heading_advance,&contexts[i],h->paragraph,
            side,indent,wrap,h->no_hyphens,
            left,right,h->preformatted,0};
        if(h->paragraph&&!(h->spacing&2)){
            if(h->ordinary&&h->scale==1000&&!h->preformatted&&!h->line_height_explicit)
                titles[i].use_reader_paragraph_gap=1;
            else titles[i].after=c.paragraph_gap;
        }
    }
    c.headings=titles;c.heading_count=count;
    if(r->glyph_style_count){
        c.measure_at=measure_at;c.metrics_at=metrics_at;c.measure_context=r;
        if(r->epub_word_spacing)c.style_at=layout_style_at;
    }
    int rc=kl_core_layout_build_content(r->text,r->length,&c,kl_core_font_advance,r->body,images,image_count,markers,marker_count,out);
    if(!rc){
        int notes=kl_core_footnotes_apply(out,&c,r->text,r->length,r->footnotes,r->footnote_count,r->style.font,r->px,r->style.ppi,images,image_count);
        if(notes==1){
            kl_core_layout_free(out);
            c.block_images=1;
            rc=kl_core_layout_build_content(r->text,r->length,&c,kl_core_font_advance,r->body,images,image_count,markers,marker_count,out);
            if(!rc)notes=kl_core_footnotes_apply(out,&c,r->text,r->length,r->footnotes,r->footnote_count,r->style.font,r->px,r->style.ppi,images,image_count);
        }
        if(!rc&&notes){kl_core_layout_free(out);rc=-1;}
    }
    if(!rc){
        /* Full-page covers and top-bleed art use their original screen-relative
           area. Moving ordinary body text must not resize or recenter them. */
        for(size_t i=0;i<out->page_count;i++){
            const kl_core_text_page *page=&out->pages[i];if(!page->line_count)continue;
            kl_core_text_line *first=&out->lines[page->first_line];
            if(first->image&&(images[first->image-1].flags&(KL_CORE_IMAGE_FULL_PAGE|KL_CORE_IMAGE_BLEED_TOP)))
                first->y-=r->top-c.image_top;
        }
        if(r->balance_prose)balance_prose_pages(r,&c,out);
    }
    if(!rc)out->opening_inset=c.opening_inset;
    free(titles);free(contexts);return rc;
}
int kl_core_reader_set_headings(kl_core_reader *r,const kl_core_heading_style *headings,size_t count) {
    if(!r||!r->body||count>KL_CORE_LAYOUT_MAX_HEADINGS||(count&&!headings))return -1;
    int need_face=r->opening_title[0]!=0,need_paragraph_face=0;
    size_t reader_heading_end=0;
    for(size_t i=0;i<count;i++){
        const kl_core_heading_style *h=&headings[i];
        if(h->scale<500||h->scale>3000||h->line_height<500||h->line_height>4000||
           h->weight<0||h->weight>6||h->level<1||h->level>6||
           h->align<KL_CORE_ALIGN_CENTER||h->align>KL_CORE_ALIGN_JUSTIFY||h->rule<0||h->rule>(KL_CORE_HEADING_RULE_LEFT|KL_CORE_HEADING_RULE_RIGHT|KL_CORE_HEADING_CHAPTER_OPENING)||
           h->paragraph<0||h->paragraph>1||h->gray>255||h->indent_units<0||h->indent_units>8001)return -1;
        if(h->reader_typography)reader_heading_end=h->end;
        if(!h->paragraph||h->scale!=1000){
            if(h->ordinary)need_paragraph_face=1;
            else need_face=1;
        }
    }
    kl_core_reader candidate=*r;candidate.headings=headings;candidate.heading_count=count;
    candidate.reader_heading_end=reader_heading_end;
    if(need_face&&!candidate.heading){
        const char *path=r->style.font;
#ifdef KL_DEVICE
        if(!access("/usr/java/lib/fonts/STSongMedium.ttf",R_OK)){
            candidate.heading=kl_core_font_open("/usr/java/lib/fonts/STSongMedium.ttf",kl_core_reader_text_pixels(r));
            if(!candidate.heading)puts("reader heading font fallback=1");
        }
#endif
        if(!candidate.heading)candidate.heading=kl_core_font_open(path,kl_core_reader_text_pixels(r));
        if(!candidate.heading){puts("reader open failed stage=heading-font");return -1;}
    }
    if(need_paragraph_face&&!candidate.paragraph_font)
        candidate.paragraph_font=kl_core_font_open(r->style.font,kl_core_reader_text_pixels(r));
    kl_core_layout next={0};
    if((need_paragraph_face&&!candidate.paragraph_font)||
       (r->layout.page_count&&build_layout(&candidate,r->images,r->image_count,r->markers,r->marker_count,&next))){
        if(candidate.heading!=r->heading)kl_core_font_close(candidate.heading);
        if(candidate.paragraph_font!=r->paragraph_font)kl_core_font_close(candidate.paragraph_font);
        return -1;
    }
    kl_core_layout_free(&r->layout);r->layout=next;
    r->heading=candidate.heading;r->paragraph_font=candidate.paragraph_font;
    r->headings=headings;r->heading_count=count;r->reader_heading_end=reader_heading_end;
    r->page=kl_core_layout_page_at(&r->layout,r->anchor);return 0;
}
void kl_core_reader_close(kl_core_reader *r) {
    if (!r) return;
    kl_core_layout_free(&r->layout); kl_core_font_close(r->body); kl_core_font_close(r->chrome); kl_core_font_close(r->heading);
    kl_core_font_close(r->paragraph_font);
    kl_core_font_close(r->styled_font);
    kl_core_font_close(r->translation_font);
    for(size_t i=1;i<KL_CORE_GLYPH_FAMILY_COUNT;i++)kl_core_font_close(r->family_fonts[i]);
    free(r->glyph_styles);
    memset(r, 0, sizeof(*r));
}
int kl_core_reader_open(kl_core_reader *r, const char *text, size_t len, const char *font, int w, int h, unsigned px) {
    if(!font)return -1;
    kl_core_reader_style style;kl_core_reader_style_default(&style,font,px);
    return kl_core_reader_open_style(r,text,len,&style,w,h);
}
uint64_t kl_core_reader_text_hash(const char *text,size_t len) {
    uint64_t hash=UINT64_C(14695981039346656037);
    for(size_t i=0;i<len;i++){hash^=(unsigned char)text[i];hash*=UINT64_C(1099511628211);}
    return hash;
}
int kl_core_reader_prepare(kl_core_reader *r,const char *text,size_t len,const kl_core_reader_style *requested,int w,int h) {
    if(!r||!text||w<400||h<400||!kl_core_reader_style_valid(requested))return -1;
    kl_core_reader_style style=*requested;unsigned px=style.px;const char *font=style.font;
    memset(r, 0, sizeof(*r)); r->text = text; r->length = len;
    r->width = w; r->height = h; r->px = px;
    r->style=style;
    body_margins(r,&style);
    r->body = kl_core_font_open(font,kl_core_reader_text_pixels(r));
    unsigned chrome_px=kl_core_reader_scale_pixels(24,style.ppi);r->chrome=kl_core_font_open(font,chrome_px<12?12:chrome_px);
    if (!r->body || !r->chrome || kl_core_font_weight(r->body,style.weight)) {
        puts("reader open failed stage=font");kl_core_reader_close(r);return -1;
    }
    r->document_hash=kl_core_reader_text_hash(text,len);return 0;
}
int kl_core_reader_initial_layout(kl_core_reader *r) {
    if(!r||!r->body||r->layout.page_count)return -1;
    if(build_layout(r,r->images,r->image_count,r->markers,r->marker_count,&r->layout)){
        puts("reader open failed stage=body-layout");return -1;
    }
    r->page=kl_core_layout_page_at(&r->layout,r->anchor);return 0;
}
static int open_style(kl_core_reader *r,const char *text,size_t len,const kl_core_reader_style *style,int w,int h,int epub,
                      const kl_core_epub_anchor_span *anchors,size_t count) {
    if(kl_core_reader_prepare(r,text,len,style,w,h))return -1;
    r->epub_word_spacing=epub;r->epub_anchors=anchors;r->epub_anchor_count=count;
    if(kl_core_reader_initial_layout(r)){kl_core_reader_close(r);return -1;}
    return 0;
}
int kl_core_reader_open_style(kl_core_reader *r,const char *text,size_t len,const kl_core_reader_style *style,int w,int h){
    return open_style(r,text,len,style,w,h,0,NULL,0);
}
int kl_core_reader_open_epub(kl_core_reader *r,const char *text,size_t len,const kl_core_reader_style *style,int w,int h,
                        const kl_core_epub_anchor_span *anchors,size_t count){
    return open_style(r,text,len,style,w,h,1,anchors,count);
}
static int text_to(kl_core_reader *,uint8_t *,int,const char *,int,int,int);
int kl_core_reader_set_images(kl_core_reader *r,kl_core_layout_image *images,size_t count) {
    if(!r||!r->body) return -1;
    kl_core_layout next={0};
    if(r->layout.page_count&&build_layout(r,images,count,r->markers,r->marker_count,&next))return -1;
    kl_core_layout_free(&r->layout);r->layout=next;r->images=images;r->image_count=count;
    r->page=kl_core_layout_page_at(&r->layout,r->anchor);return 0;
}
int kl_core_reader_set_markers(kl_core_reader *r,const kl_core_layout_marker *markers,size_t count) {
    return kl_core_reader_set_notes(r,markers,count,r?r->footnotes:NULL,r?r->footnote_count:0);
}
int kl_core_reader_set_notes(kl_core_reader *r,const kl_core_layout_marker *markers,size_t marker_count,
                        const kl_core_reader_footnote *footnotes,size_t count) {
    if(!r||!r->body)return -1;kl_core_layout next={0};
    kl_core_reader candidate=*r;candidate.footnotes=footnotes;candidate.footnote_count=count;
    if(r->layout.page_count&&build_layout(&candidate,r->images,r->image_count,markers,marker_count,&next))return -1;
    kl_core_layout_free(&r->layout);r->layout=next;r->markers=markers;r->marker_count=marker_count;
    r->footnotes=footnotes;r->footnote_count=count;r->page=kl_core_layout_page_at(&r->layout,r->anchor);return 0;
}
static kl_core_font *family_candidate(const char *path,unsigned px,uint64_t *identity){
    if(!identity)return kl_core_font_open(path,px);
    struct stat st;
    if(stat(path,&st)||!S_ISREG(st.st_mode)||st.st_size<=0)return NULL;
    const uint64_t fields[]={kl_core_reader_text_hash(path,strlen(path)),st.st_dev,st.st_ino,
        st.st_size,st.st_mtime,st.st_ctime};
    for(size_t i=0;i<sizeof(fields)/sizeof(*fields);i++){
        *identity^=fields[i];
        *identity*=UINT64_C(1099511628211);
    }
    return NULL;
}
static kl_core_font *visit_font_files(const char *const *files,unsigned px,uint64_t *identity){
    const char *fallback=kl_core_font_fallback_directory();
    const char *roots[]={KL_CORE_SHARED_FONT_ROOT,KL_CORE_FONT_ROOT,fallback};
    char path[1024];
    for(size_t i=0;files[i];i++){
        for(size_t j=0;j<sizeof(roots)/sizeof(*roots);j++){
            if(!roots[j]||(j==1&&!strcmp(roots[0],roots[1])))continue;
            int n=snprintf(path,sizeof(path),"%s/%s",roots[j],files[i]);
            kl_core_font *font=n>0&&n<(int)sizeof(path)?family_candidate(path,px,identity):NULL;
            if(font)return font;
        }
    }
    return NULL;
}
static kl_core_font *visit_family(unsigned family,unsigned px,uint64_t *identity){
    static const char *const files[KL_CORE_GLYPH_FAMILY_COUNT][7]={
        [KL_CORE_GLYPH_FAMILY_SANS]={"source_han_sans_cn_regular.ttf","source_han_sans_cn_regular.otf",
            "SourceHanSansSC-Regular.otf","SourceHanSansCN-Regular.otf","SourceHanSans-Light.ttf",
            "AlibabaPuHuiTi-3-55-Regular.ttf"},
        [KL_CORE_GLYPH_FAMILY_SERIF]={"SourceHanSerifCN-Medium_FDK_motify_strip.otf",
            "SourceHanSerifCN-Medium.otf","SourceHanSerifSC-Regular.otf","SourceHanSerif-Regular.ttf","SourceHanSerifCN-Regular.otf"},
        [KL_CORE_GLYPH_FAMILY_MONO]={"NotoSansMono-Regular.ttf"},
        [KL_CORE_GLYPH_FAMILY_FANG_SONG]={"FZSKBXKK.TTF","FZSKBXKK.ttf","FZFSK--GBK1-0.ttf",
            "FZFangSong-Z02S.ttf","simfang.ttf"},
        [KL_CORE_GLYPH_FAMILY_FANG_ZI_JI]={"fang_zheng_zi_ji.ttf"},
        [KL_CORE_GLYPH_FAMILY_YOU_SONG]={"FZYouSJJW_509R_1.ttf","FZYouSK_509R.TTF","方正悠宋.ttf"},
        [KL_CORE_GLYPH_FAMILY_JIN_KAI]={"FZKai-Z03S.ttf","simkai.ttf","CEJK03-W04.ttf",
            "TsangerJinKai04-W04.ttf","CangErJinKai04-W04.ttf","仓耳今楷04.ttf"},
        [KL_CORE_GLYPH_FAMILY_YUN_HEI]={"TsangerYunHei-W04.ttf","TsangerYunHei04-W04.ttf","CangErYunHei04-W04.ttf","仓耳云黑04.ttf"}
    };
    kl_core_font *font=visit_font_files(files[family],px,identity);
    if(font)return font;
    if(family==KL_CORE_GLYPH_FAMILY_MONO)
        return family_candidate("/usr/java/lib/fonts/Kindle_MonospacedSymbol.ttf",px,identity);
    const char *fallback=kl_core_font_fallback_directory();
    if(family!=KL_CORE_GLYPH_FAMILY_DEFAULT||!fallback)return NULL;
    char path[1024];
    int n=snprintf(path,sizeof(path),"%s/NotoSansCJKsc-Regular.otf",fallback);
    return n>0&&n<(int)sizeof(path)?family_candidate(path,px,identity):NULL;
}
void kl_core_reader_prefer_heading_font(kl_core_reader *r,const char *menu_font){
    if(r->heading)return;
    unsigned px=kl_core_reader_text_pixels(r);
    r->heading=visit_family(KL_CORE_GLYPH_FAMILY_SERIF,px,NULL);
#ifdef KL_DEVICE
    if(!r->heading)r->heading=kl_core_font_open("/usr/java/lib/fonts/STSongMedium.ttf",px);
#endif
    if(!r->heading&&menu_font&&*menu_font)r->heading=kl_core_font_open(menu_font,px);
    if(!r->heading)r->heading=kl_core_font_open(KL_CORE_UI_FONT,px);
}

static const char *const translated_serif[]={"SourceHanSerifCN-SemiBold.otf","SourceHanSerifSC-SemiBold.otf",NULL};
static kl_core_font *open_translation_font(const char *path,unsigned px){
    const char *name=strrchr(path,'/');name=name?name+1:path;
    const char *const serif[]={"Lora-VariableFont_wght.ttf","brelaregular.otf","NanumMyeongjo-Bold.ttf",
        "EBGaramond-VariableFont_wght.ttf"};
    const char *const sans[]={"OpenSans-VariableFont_wdth,wght.ttf","Kano.otf","Roboto-Regular.ttf","open-dyslexic.ttf"};
    unsigned family=KL_CORE_GLYPH_FAMILY_DEFAULT;
    for(size_t i=0;i<sizeof(serif)/sizeof(*serif);i++)if(!strcmp(name,serif[i]))family=KL_CORE_GLYPH_FAMILY_SERIF;
    for(size_t i=0;i<sizeof(sans)/sizeof(*sans);i++)if(!strcmp(name,sans[i]))family=KL_CORE_GLYPH_FAMILY_SANS;
    kl_core_font *font=family==KL_CORE_GLYPH_FAMILY_SERIF?visit_font_files(translated_serif,px,NULL):NULL;
    if(!font)font=visit_family(family,px,NULL);
    if(!font&&family!=KL_CORE_GLYPH_FAMILY_DEFAULT)font=visit_family(KL_CORE_GLYPH_FAMILY_DEFAULT,px,NULL);
    return font;
}
uint64_t kl_core_reader_publisher_font_identity(void){
    uint64_t identity=UINT64_C(14695981039346656037);
    for(unsigned family=1;family<KL_CORE_GLYPH_FAMILY_COUNT;family++)
        visit_family(family,0,&identity);
    visit_font_files(translated_serif,0,&identity);
    return identity;
}
int kl_core_reader_set_glyph_styles(kl_core_reader *r,const kl_core_glyph_style_span *spans,size_t count){
    if(!r||!r->body||(count&&!spans)||count>r->length)return -1;
    if(!count&&!r->glyph_style_count)return 0;
    unsigned families=0;int needs_translation=0;
    for(size_t i=0;i<count;i++){
        const kl_core_glyph_style_span *span=&spans[i];
        if(span->start>=span->end||span->end>r->length||(i&&spans[i-1].end>span->start)||
           (span->scale&&(span->scale<500||span->scale>2400))||span->family>=KL_CORE_GLYPH_FAMILY_COUNT||span->code_align>KL_CORE_ALIGN_JUSTIFY+1||
           (span->line_height&&(span->line_height<500||span->line_height>4000))||
           !kl_core_utf8_boundary(r->text,r->length,span->start)||!kl_core_utf8_boundary(r->text,r->length,span->end))return -1;
        families|=1u<<span->family;
        needs_translation|=uses_translation_face(r,span);
    }
    if(count==r->glyph_style_count){
        size_t i=0;
        for(;i<count;i++){
            const kl_core_glyph_style_span *a=&spans[i],*b=&r->glyph_styles[i];
            if(a->start!=b->start||a->end!=b->end||a->scale!=b->scale||
               a->flags!=b->flags||a->family!=b->family||a->gray!=b->gray||a->translated!=b->translated||
               a->line_height!=b->line_height||a->paragraph!=b->paragraph||
               a->code_align!=b->code_align||a->code_crlf!=b->code_crlf)break;
        }
        if(i==count)return 0;
    }
    kl_core_reader candidate=*r;
    candidate.glyph_styles=count?malloc(count*sizeof(*spans)):NULL;
    if(count&&!candidate.glyph_styles)return -1;
    if(count)memcpy(candidate.glyph_styles,spans,count*sizeof(*spans));
    candidate.glyph_style_count=count;
    unsigned px=kl_core_reader_text_pixels(r);
    if(count&&!candidate.styled_font)candidate.styled_font=kl_core_font_open(r->style.font,px);
    if(needs_translation&&!candidate.translation_font)candidate.translation_font=open_translation_font(r->style.font,px);
    for(unsigned i=KL_CORE_GLYPH_FAMILY_SANS;i<KL_CORE_GLYPH_FAMILY_COUNT;i++){
        if(!(families&(1u<<i)))continue;
        if(!candidate.family_fonts[i])candidate.family_fonts[i]=visit_family(i,px,NULL);
        if(i!=KL_CORE_GLYPH_FAMILY_MONO&&!candidate.family_fonts[i])families|=1u<<KL_CORE_GLYPH_FAMILY_DEFAULT;
    }
    if((families&(1u<<KL_CORE_GLYPH_FAMILY_DEFAULT))&&!candidate.family_fonts[KL_CORE_GLYPH_FAMILY_DEFAULT])
        candidate.family_fonts[KL_CORE_GLYPH_FAMILY_DEFAULT]=visit_family(KL_CORE_GLYPH_FAMILY_DEFAULT,px,NULL);
    kl_core_layout next={0};
    if((count&&!candidate.styled_font)||
       (r->layout.page_count&&build_layout(&candidate,r->images,r->image_count,r->markers,r->marker_count,&next))){
        if(candidate.styled_font!=r->styled_font)kl_core_font_close(candidate.styled_font);
        if(candidate.translation_font!=r->translation_font)kl_core_font_close(candidate.translation_font);
        for(unsigned i=1;i<KL_CORE_GLYPH_FAMILY_COUNT;i++)
            if(candidate.family_fonts[i]!=r->family_fonts[i])kl_core_font_close(candidate.family_fonts[i]);
        free(candidate.glyph_styles);return -1;
    }
    if(!count){kl_core_font_close(candidate.styled_font);candidate.styled_font=NULL;}
    if(!needs_translation){kl_core_font_close(candidate.translation_font);candidate.translation_font=NULL;}
    for(unsigned i=1;i<KL_CORE_GLYPH_FAMILY_COUNT;i++){
        if(!(families&(1u<<i))){kl_core_font_close(candidate.family_fonts[i]);candidate.family_fonts[i]=NULL;}
        r->family_fonts[i]=candidate.family_fonts[i];
    }
    free(r->glyph_styles);kl_core_layout_free(&r->layout);r->layout=next;
    r->glyph_styles=candidate.glyph_styles;r->glyph_style_count=count;r->styled_font=candidate.styled_font;
    r->translation_font=candidate.translation_font;
    r->page=kl_core_layout_page_at(&r->layout,r->anchor);return 0;
}
static __thread unsigned image_plane;
static __thread int color_used;

void kl_core_color_select(unsigned plane){image_plane=plane<=3?plane:0;color_used=0;}
unsigned kl_core_color_plane(void){return image_plane;}
void kl_core_color_note_image(void){color_used=1;}
int kl_core_color_used(void){return color_used;}
const uint8_t *kl_core_color_pixels(const uint8_t *pixels,size_t count,int rgb){
    if(!pixels||!rgb||!image_plane)return pixels;
    kl_core_color_note_image();
    return pixels+(size_t)image_plane*count;
}

static void image_box(const kl_core_reader *r,const kl_core_text_line *line,const kl_core_layout_image *im,
                      int *x,int *y,int *w,int *h){
    *x=r->margin+line->x;*y=r->top+line->y+line->image_y;*w=line->width;*h=line->height;
    if(!im->pixels||(im->flags&(KL_CORE_IMAGE_CROP|KL_CORE_IMAGE_STRETCH)))return;
    int iw=im->source_width>0?im->source_width:im->pixel_width;
    int ih=im->source_height>0?im->source_height:im->pixel_height;
    if(iw<1||ih<1)return;
    if((int64_t)iw * *h>(int64_t)ih * *w)*h=(int)((int64_t)ih * *w/iw);
    else *w=(int)((int64_t)iw * *h/ih);
    if(*w<1)*w=1;if(*h<1)*h=1;
    *x+=im->align==1?0:im->align==2?line->width-*w:(line->width-*w)/2;
    if(im->flags&KL_CORE_IMAGE_FULL_PAGE)*y+=(line->height-*h)/2;
}

size_t kl_core_reader_picture_at(const kl_core_reader *r,int x,int y,int *width,int *height){
    if(!r||r->page>=r->layout.page_count)return 0;
    const kl_core_text_page *page=&r->layout.pages[r->page];
    for(size_t i=page->first_line;i<page->first_line+page->line_count;i++){
        const kl_core_text_line *line=&r->layout.lines[i];
        if(!line->image||line->image>r->image_count)continue;
        int left,top,w,h;
        image_box(r,line,&r->images[line->image-1],&left,&top,&w,&h);
        if(x<left||x>=left+w||y<top||y>=top+h)continue;
        if(width)*width=w;
        if(height)*height=h;
        return line->image;
    }
    return 0;
}
int kl_core_reader_picture_below(const kl_core_reader *r,int y){
    if(!r||r->page>=r->layout.page_count)return 0;
    const kl_core_text_page *page=&r->layout.pages[r->page];
    for(size_t i=page->first_line;i<page->first_line+page->line_count;i++){
        const kl_core_text_line *line=&r->layout.lines[i];
        if(!line->image||line->image>r->image_count)continue;
        int x,top,w,h;
        image_box(r,line,&r->images[line->image-1],&x,&top,&w,&h);
        if(top+h>y)return 1;
    }
    return 0;
}

static int paint_reader_image(kl_core_reader *r,const kl_core_text_line *line,const kl_core_layout_image *im,
                              uint8_t *canvas,int stride) {
    int w=line->width,h=line->height,x=r->margin+line->x,y=r->top+line->y+line->image_y;
    if(x<0||y<0||w<1||h<1||x>r->width-w||y>r->height-h)return -1;
    if(!im->pixels||im->pixel_width<=0||im->pixel_height<=0) {
        if(im->silent_placeholder)return 0;
        memset(canvas+(size_t)y*stride+x,180,(size_t)w);
        memset(canvas+(size_t)(y+h-1)*stride+x,180,(size_t)w);
        for(int row=0;row<h;row++){canvas[(size_t)(y+row)*stride+x]=180;canvas[(size_t)(y+row)*stride+x+w-1]=180;}
        if(h>=48&&w>=280) {
            char label[256];size_t n=line->end-line->start;if(n>=sizeof(label))n=sizeof(label)-1;
            while(n&&!kl_core_utf8_boundary(r->text,r->length,line->start+n))n--;
            memcpy(label,r->text+line->start,n);label[n]=0;
            return text_to(r,canvas,stride,label,x+12,y+36,x+w-12);
        }
        return 0;
    }
    int iw=im->source_width>0?im->source_width:im->pixel_width,ih=im->source_height>0?im->source_height:im->pixel_height;
    int sw=im->pixel_width,sh=im->pixel_height,sx=0,sy=0;
    if(im->flags&KL_CORE_IMAGE_CROP){
        if((int64_t)iw*h>(int64_t)ih*w){
            sw=(int)((int64_t)sw*ih*w/((int64_t)iw*h));if(sw<1)sw=1;
            sx=(im->pixel_width-sw)/2;
        }else{
            sh=(int)((int64_t)sh*iw*h/((int64_t)ih*w));if(sh<1)sh=1;
            sy=(im->pixel_height-sh)/2;
        }
    }else image_box(r,line,im,&x,&y,&w,&h);
    const uint8_t *pixels=kl_core_color_pixels(im->pixels,(size_t)im->pixel_width*im->pixel_height,im->rgb);
    for(int row=0;row<h;row++)for(int col=0;col<w;col++)
        canvas[(size_t)(y+row)*stride+x+col]=pixels[(size_t)(sy+(int)((int64_t)row*sh/h))*im->pixel_width+
            sx+(int)((int64_t)col*sw/w)]^(r->inverse_images?255:0);
    return 0;
}

int kl_core_reader_opening_image_hit(const kl_core_reader *r,int x,int y) {
    const kl_core_text_line *bounds=&r->opening_image_bounds;
    int padding=(int)kl_core_reader_scale_pixels(8,r->style.ppi);
    return !r->page&&bounds->width&&x>=bounds->x-padding&&x<bounds->x+bounds->width+padding&&
           y>=bounds->y-padding&&y<bounds->y+bounds->height+padding;
}

int kl_core_reader_preview_opening_image(kl_core_reader *r,const kl_core_layout_image *art,
                                    uint8_t *canvas,int stride,int header) {
    if(!art->pixels||stride<r->width)return -1;
    int width=r->width-2*r->margin,height=r->height-header-r->bottom;
    kl_core_text_line image=fit_opening_image(art,width,width,height);
    if(!image.width)return -1;
    image.x=(width-image.width)/2;
    image.y=header+(height-image.height)/2-r->top;
    memset(canvas,255,(size_t)stride*r->height);
    return paint_reader_image(r,&image,art,canvas,stride);
}

static int paint_image(kl_core_reader *r,const kl_core_text_line *line,uint8_t *canvas,int stride) {
    if(!line->image||line->image>r->image_count)return -1;
    return paint_reader_image(r,line,&r->images[line->image-1],canvas,stride);
}
static int reader_reflow(kl_core_reader *r,const kl_core_reader_style *style,int width,int height) {
    if(!r||!r->body||width<400||height<400||!kl_core_reader_style_valid(style))return -1;
    /* Build with a separate face so failed loading or layout leaves the live
       face, glyph cache, layout and byte anchor untouched. */
    int density=kl_core_reader_style_ppi(style)!=kl_core_reader_style_ppi(&r->style);
    int new_face=style->px!=r->style.px||density||style->weight!=r->style.weight||strcmp(style->font,r->style.font);
    if(!new_face&&width==r->width&&height==r->height&&style->line_spacing==r->style.line_spacing&&style->margin==r->style.margin&&
       style->top_margin==r->style.top_margin&&style->bottom_margin==r->style.bottom_margin&&
       style->indent==r->style.indent&&style->paragraph_gap==r->style.paragraph_gap&&
       style->skip_blank_lines==r->style.skip_blank_lines&&
       style->paragraph_spacing==r->style.paragraph_spacing){
        r->style.refresh_mode=style->refresh_mode;r->style.refresh_pages=style->refresh_pages;
        r->style.page_animation=style->page_animation;
        return 0;
    }
    kl_core_font *body=new_face?kl_core_font_open(style->font,kl_core_reader_scale_pixels(style->px,style->ppi)):r->body;
    if(!body)return -1;
    if(kl_core_font_weight(body,style->weight)){if(new_face)kl_core_font_close(body);return -1;}
    unsigned chrome_px=kl_core_reader_scale_pixels(32,style->ppi);
    kl_core_reader candidate=*r;
    candidate.body=body;candidate.px=style->px;candidate.style=*style;
    candidate.width=width;candidate.height=height;
    int changed_font=strcmp(style->font,r->style.font);
    int new_paragraph=r->paragraph_font&&changed_font;
    if(new_paragraph)candidate.paragraph_font=kl_core_font_open(style->font,kl_core_reader_text_pixels(&candidate));
    int new_super=r->styled_font&&changed_font;
    if(new_super){
        unsigned px=kl_core_reader_text_pixels(&candidate);
        candidate.styled_font=kl_core_font_open(style->font,px);
        candidate.translation_font=NULL;
        for(size_t i=0;i<r->glyph_style_count;i++)if(uses_translation_face(r,&r->glyph_styles[i])){
            candidate.translation_font=open_translation_font(style->font,px);break;
        }
    }
    body_margins(&candidate,style);
    kl_core_layout next={0};
    if((new_super&&!candidate.styled_font)||(new_paragraph&&!candidate.paragraph_font)||
       build_layout(&candidate,r->images,r->image_count,r->markers,r->marker_count,&next)||
       (density&&kl_core_font_size(r->chrome,chrome_px<12?12:chrome_px))) {
        kl_core_layout_free(&next);
        if(new_face)kl_core_font_close(body);
        if(new_paragraph)kl_core_font_close(candidate.paragraph_font);
        if(new_super){kl_core_font_close(candidate.styled_font);kl_core_font_close(candidate.translation_font);}
        return -1;
    }
    if(new_face)kl_core_font_close(r->body);kl_core_layout_free(&r->layout);
    if(new_paragraph){kl_core_font_close(r->paragraph_font);r->paragraph_font=candidate.paragraph_font;}
    if(new_super){
        kl_core_font_close(r->styled_font);r->styled_font=candidate.styled_font;
        kl_core_font_close(r->translation_font);r->translation_font=candidate.translation_font;
    }
    r->body=body;r->px=candidate.px;r->style=*style;r->margin=candidate.margin;
    r->width=width;r->height=height;
    r->top=candidate.top;r->bottom=candidate.bottom;r->layout=next;
    r->page=kl_core_layout_page_at(&r->layout,r->anchor);
    return 0;
}
int kl_core_reader_apply_style(kl_core_reader *r,const kl_core_reader_style *style){
    return r?reader_reflow(r,style,r->width,r->height):-1;
}
int kl_core_reader_resize(kl_core_reader *r,int width,int height){
    return r?reader_reflow(r,&r->style,width,height):-1;
}
int kl_core_reader_set_size(kl_core_reader *r, unsigned px) {
    if(!r||!r->body||px<KL_CORE_READER_STYLE_MIN||px>KL_CORE_READER_SIZE_MAX)return -1;
    if(px==r->px)return 0;
    kl_core_reader_style style=r->style;style.px=px;
    return kl_core_reader_apply_style(r,&style);
}
int kl_core_reader_turn(kl_core_reader *r, int direction) {
    if (!r || !r->layout.page_count) return -1;
    size_t next = r->page;
    if (direction > 0 && next + 1 < r->layout.page_count) next++;
    if (direction < 0 && next) next--;
    if (next == r->page) return 0;
    r->page = next; r->anchor = r->layout.pages[next].start; return 1;
}
static int text_to(kl_core_reader *r,uint8_t *canvas,int stride,const char *s,int x,int baseline,int right) {
    size_t p = 0, len = strlen(s); uint32_t cp;
    while (p < len) {
        if (kl_core_utf8_next(s, len, &p, &cp)) return -1;
        int advance = kl_core_font_advance(r->chrome, cp);
        if (advance < 0) return -1;
        if (x > right - advance) break;
        if (kl_core_font_draw(r->chrome, cp, canvas, r->width, r->height, stride, x, baseline) < 0) return -1;
        x += advance;
    }
    return 0;
}
static int text(kl_core_reader *r,uint8_t *canvas,int stride,const char *s,int x,int baseline) {
    return text_to(r,canvas,stride,s,x,baseline,r->width-r->margin);
}
int kl_core_reader_page_bleeds_top(const kl_core_reader *r) {
    if(!r||r->page>=r->layout.page_count)return 0;
    const kl_core_text_page *page=&r->layout.pages[r->page];
    if(!page->line_count)return 0;const kl_core_text_line *line=&r->layout.lines[page->first_line];
    return line->image&&(line->y<0||(r->images[line->image-1].flags&KL_CORE_IMAGE_FULL_PAGE));
}
static void publisher_rule(const kl_core_reader *r,uint8_t *canvas,int stride,int x,int y,
                           int length,int thickness,uint8_t ink){
    int left=x<0?0:x,right=x+length;
    if(right>r->width)right=r->width;
    if(left>=right)return;
    for(int row=0;row<thickness;row++){
        int at=y+row;
        if(at<0||at>=r->height)continue;
        uint8_t *pixels=canvas+(size_t)at*stride+left;
        for(int i=0;i<right-left;i++)if(pixels[i]>ink)pixels[i]=ink;
    }
}
/* The disc and its shadow fit inside the original clickable glyph cell. */
static int paint_note_icon(painter *p,int x,int center,int advance){
    int shadow=advance/11;
    if(shadow<1)shadow=1;
    int diameter=advance-3*shadow;
    kl_core_ui_box disc={x+(advance-diameter-shadow)/2,center-(diameter+shadow)/2,diameter,diameter};
    rounded(p,(kl_core_ui_box){disc.x+shadow,disc.y+shadow,diameter,diameter},diameter/2,165);
    rounded(p,disc,diameter/2,18);
    unsigned saved=kl_core_font_current_size(p->font),px=(unsigned)(diameter*7/10);
    if(kl_core_font_size(p->font,px<12?12:px>96?96:px))return -1;
    int ink_left,ink_top,width,height;
    int bad=kl_core_font_bounds(p->font,0x6ce8,&ink_left,&ink_top,&width,&height);
    if(!bad)bad=kl_core_font_draw_gray(p->font,0x6ce8,p->c,p->w,p->h,p->s,
        disc.x+(diameter-width)/2-ink_left,disc.y+(diameter-height)/2-ink_top,255)<0;
    return kl_core_font_size(p->font,saved)||bad?-1:0;
}

static int paint_number_note(painter *p,kl_core_font *body,const char *label_text,int left,int top){
    char digits[6];
    size_t count=0,length=strlen(label_text);
    int advance=0;
    for(size_t at=0;at<length;){
        uint32_t cp;
        if(kl_core_utf8_next(label_text,length,&at,&cp))return -1;
        int width=kl_core_font_advance(body,cp);
        if(width<0)return -1;
        advance+=width;
        if(cp>=0xff10&&cp<=0xff19)cp-=0xff10-'0';
        if(cp<'0'||cp>'9')continue;
        if(count==sizeof(digits)-1)return 0;
        digits[count++]=(char)cp;
    }
    if(!count)return 0;
    digits[count]=0;

    unsigned saved=kl_core_font_current_size(p->font),px=kl_core_font_current_size(body)*3/5;
    if(kl_core_font_size(p->font,px<12?12:px>96?96:px))return -1;
    int bold=kl_core_font_is_publisher_bold(p->font);
    kl_core_font_publisher_bold(p->font,1);
    int width=0,result=0;
    for(size_t i=0;i<count;i++){
        int digit=kl_core_font_advance(p->font,(unsigned char)digits[i]);
        if(digit<0){result=-1;break;}
        width+=digit;
    }
    int height=kl_core_font_height(p->font),box_width=width+height/3;
    if(box_width<height*4/5)box_width=height*4/5;
    if(box_width>advance)box_width=advance;
    if(!result&&box_width>=width){
        int radius=height/5,border=(height+8)/14;
        int shadow=height/16;if(shadow<1)shadow=1;
        int shadow_x=box_width+shadow<=advance?shadow:0;
        kl_core_ui_box box={left+(advance-box_width-shadow_x)/2,top+height/6,box_width,height};
        rounded(p,(kl_core_ui_box){box.x+shadow_x,box.y+shadow,box.w,box.h},radius,172);
        rounded(p,box,radius,22);
        rounded(p,(kl_core_ui_box){box.x+border,box.y+border,box.w-2*border,box.h-2*border},radius-border,255);
        result=label(p,box,digits,1,18)?-1:advance;
    }
    kl_core_font_publisher_bold(p->font,bold);
    return kl_core_font_size(p->font,saved)?-1:result;
}
void kl_core_epub_list_label(kl_core_epub_list_item item,char label[32]){
    size_t n=0;
    int32_t value=item.ordinal;
    switch(item.kind){
        case KL_CORE_LIST_DISC: strcpy(label,"●");return;
        case KL_CORE_LIST_CIRCLE: strcpy(label,"◌");return;
        case KL_CORE_LIST_SQUARE: strcpy(label,"▪");return;
        case KL_CORE_LIST_DECIMAL: snprintf(label,32,"%d.",(int)value);return;
        case KL_CORE_LIST_DECIMAL_ZERO: snprintf(label,32,"%02d.",(int)value);return;
        case KL_CORE_LIST_LOWER_ROMAN:case KL_CORE_LIST_UPPER_ROMAN:{
            if(value<0||value>3999){snprintf(label,32,"%d.",(int)value);return;}
            static const struct {int value;const char *text;} numeral[]={
                {1000,"M"},{900,"CM"},{500,"D"},{400,"CD"},{100,"C"},{90,"XC"},{50,"L"},
                {40,"XL"},{10,"X"},{9,"IX"},{5,"V"},{4,"IV"},{1,"I"}
            };
            for(size_t i=0;i<sizeof(numeral)/sizeof(*numeral);i++){
                while(value>=numeral[i].value){
                    const char *from=numeral[i].text;
                    while(*from){char ch=*from++;label[n++]=item.kind==KL_CORE_LIST_LOWER_ROMAN?ch-'A'+'a':ch;}
                    value-=numeral[i].value;
                }
            }
            break;
        }
        case KL_CORE_LIST_LOWER_ALPHA:case KL_CORE_LIST_UPPER_ALPHA:case KL_CORE_LIST_LOWER_GREEK:{
            int base=item.kind==KL_CORE_LIST_LOWER_GREEK?10:26;
            unsigned first=item.kind==KL_CORE_LIST_LOWER_GREEK?0x3b1:item.kind==KL_CORE_LIST_LOWER_ALPHA?'a':'A';
            unsigned digits[10];size_t count=0;
            while(value>0){value--;digits[count++]=first+(unsigned)(value%base);value/=base;}
            while(count){
                unsigned cp=digits[--count];
                if(cp>=0x80){label[n++]=(char)(0xc0|(cp>>6));label[n++]=(char)(0x80|(cp&0x3f));}
                else label[n++]=(char)cp;
            }
            break;
        }
        default: label[0]=0;return;
    }
    label[n++]='.';label[n]=0;
}

static int paint_list_label(kl_core_reader *r,kl_core_font *face,const kl_core_text_line *line,
                            kl_core_epub_list_item item,uint8_t gray,uint8_t *canvas,int stride){
    int right=r->margin+line->left_edge-(int)((15u*kl_core_reader_style_ppi(&r->style)+80)/160);
    if(right<=0)return 0;
    char text[32];
    kl_core_epub_list_label(item,text);
    size_t n=strlen(text),at=0;uint32_t cp;
    if(!n)return 0;
    unsigned size=kl_core_font_current_size(face);
    if(item.kind==KL_CORE_LIST_DISC||item.kind==KL_CORE_LIST_CIRCLE){
        unsigned half=size/2;
        if(kl_core_font_size(face,half<12?12:half))return -1;
    }
    int result=-1,x=right;
    while(at<n){
        if(kl_core_utf8_next(text,n,&at,&cp))goto done;
        int advance=kl_core_font_advance(face,cp);
        if(advance<0)goto done;
        x-=advance;
    }
    int baseline=r->top+line->y+(line->height-kl_core_font_text_height(face))/2+kl_core_font_ascender(face);
    at=0;
    while(at<n){
        if(kl_core_utf8_next(text,n,&at,&cp))goto done;
        int advance=kl_core_font_draw_gray(face,cp,canvas,right,r->height,stride,x,baseline,gray);
        if(advance<0)goto done;
        x+=advance;
    }
    result=0;
done:
    return kl_core_font_size(face,size)?-1:result;
}

int kl_core_reader_chapter_opening_visible(const kl_core_reader *r) {
    if(!r||r->page||!r->layout.page_count)return 0;
    if(r->layout.opening_inset)return 1;
    const kl_core_text_page *page=&r->layout.pages[0];
    for(size_t i=0;i<page->line_count;i++){
        unsigned heading=r->layout.lines[page->first_line+i].heading;
        if(heading&&r->headings[heading-1].reader_typography)return 1;
    }
    return 0;
}

static void paint_opening_divider(const kl_core_reader *r,uint8_t *canvas,int stride,int y){
    int px=(int)kl_core_reader_text_pixels(r);
    int arm=px*2,gap=px/3,diamond=px/9,middle=r->margin+arm+gap;
    int line=(int)kl_core_reader_scale_pixels(2,r->style.ppi);
    if(line<1)line=1;
    publisher_rule(r,canvas,stride,r->margin,y,arm,line,112);
    publisher_rule(r,canvas,stride,middle+gap+1,y,arm,line,112);
    for(int row=-diamond;row<=diamond;row++){
        int half=diamond-abs(row);
        publisher_rule(r,canvas,stride,middle-half,y+row,half*2+1,1,28);
    }
}

static int paint_chapter_opening(kl_core_reader *r,uint8_t *canvas,int stride) {
    if(!r->layout.opening_inset){
        const kl_core_text_page *page=&r->layout.pages[0];
        const kl_core_text_line *last=NULL;
        size_t end=page->first_line+page->line_count;
        for(size_t i=page->first_line;i<end;i++){
            const kl_core_text_line *row=&r->layout.lines[i];
            if(row->heading&&(r->headings[row->heading-1].rule&KL_CORE_HEADING_CHAPTER_OPENING))
                last=row;
        }
        if(last&&(end>=r->layout.line_count||r->layout.lines[end].heading!=last->heading)){
            int gap=last->after;
            if(last+1<r->layout.lines+end)gap=(last+1)->y-last->y-last->height;
            if(gap>0)paint_opening_divider(r,canvas,stride,r->top+last->y+last->height+gap/2);
        }
        return 0;
    }
    opening_layout opening={0};
    kl_core_layout_config c=config(r);
    int result=layout_chapter_opening(r,&c,&opening);
    if(!result&&opening.inset){
        for(size_t i=0;i<opening.layout.line_count&&!result;i++){
            const kl_core_text_line *row=&opening.layout.lines[i];
            if(!row->heading)continue;
            const kl_core_heading_style *style=&opening.styles[row->heading-1];
            kl_core_font *face=heading_face(r,style);
            if(!face){result=-1;break;}
            int x=r->margin+row->x,y=r->top+opening.image_inset+row->y+kl_core_font_ascender(face);
            for(size_t at=row->start;at<row->end;){
                uint32_t cp;
                if(kl_core_utf8_next(opening.text,row->end,&at,&cp)){result=-1;break;}
                int width=kl_core_font_draw_gray(face,cp,canvas,r->width,r->height,stride,x,y,(uint8_t)style->gray);
                if(width<0){result=-1;break;}
                x+=width;
            }
            if(opening.image_inline&&i==opening.image_row)
                opening.image.x+=x-r->margin;
        }
        if(!result)paint_opening_divider(r,canvas,stride,r->top+opening.inset-opening.after/2);
    }
    if(!result&&opening.image.width){
        result=paint_reader_image(r,&opening.image,&r->opening_image,canvas,stride);
        if(!result)r->opening_image_bounds=(kl_core_text_line){.x=r->margin+opening.image.x,
            .y=r->top+opening.image.y,.width=opening.image.width,.height=opening.image.height};
    }
    kl_core_layout_free(&opening.layout);
    return result;
}

int kl_core_reader_render_body(kl_core_reader *r,uint8_t *canvas,int stride) {
    if(!r || !canvas || stride<r->width || r->page>=r->layout.page_count) return -1;
    memset(canvas,255,(size_t)stride*(size_t)r->height);
    r->opening_image_bounds=(kl_core_text_line){0};
    kl_core_text_page *page = &r->layout.pages[r->page];
    if(kl_core_reader_chapter_opening_visible(r)&&paint_chapter_opening(r,canvas,stride))return -1;
    unsigned previous_heading=0;
    for (size_t i = 0; i < page->line_count; i++) {
        if(r->render_cancel&&r->render_cancel(r->render_context))return 1;
        kl_core_text_line *line = &r->layout.lines[page->first_line + i];
        if(line->image) { if(paint_image(r,line,canvas,stride))return -1; continue; }
        kl_core_font *face=kl_core_reader_line_font(r,line);if(!face)return -1;
        const kl_core_heading_style *heading=line->heading?&r->headings[line->heading-1]:NULL;
        const kl_core_text_line *next=i+1<page->line_count?&r->layout.lines[page->first_line+i+1]:NULL;
        if(heading&&(heading->rule&KL_CORE_HEADING_RULE_LEFT)){
            int left=r->margin,top=r->top+line->y,thickness=r->width*8/1404;if(thickness<2)thickness=2;
            int bottom=top+line->height;
            if(next&&(next->heading==line->heading||next->start<heading->left_rule_end))bottom=r->top+next->y;
            if(bottom>r->height-r->bottom)bottom=r->height-r->bottom;
            for(int row=top;row<bottom;row++)memset(canvas+(size_t)row*stride+left,65,(size_t)thickness);
        }
        if(heading&&(heading->rule&KL_CORE_HEADING_RULE_RIGHT)){
            int top=r->top+line->y,bottom=top+line->height;
            int limit=r->width/80;
            int thickness=heading_gap(heading->right_rule_width,kl_core_reader_text_pixels(r),limit);
            if(thickness<1)thickness=1;
            if(next&&(next->heading==line->heading||next->start<heading->right_rule_end))bottom=r->top+next->y;
            if(bottom>r->height-r->bottom)bottom=r->height-r->bottom;
            int x=r->width-r->margin-thickness;
            for(int row=top;row<bottom;row++)memset(canvas+(size_t)row*stride+x,65,(size_t)thickness);
        }
        int x = r->margin + line->x, y = r->top + line->y + kl_core_font_ascender(face)+line->baseline_raise;
        uint8_t gray=line->heading?(uint8_t)r->headings[line->heading-1].gray:0;
        if(r->epub_word_spacing&&line->heading){
            kl_core_epub_list_item item=r->headings[line->heading-1].list;
            if(item.kind>KL_CORE_LIST_NONE&&(line->heading!=previous_heading||
               (line->start&&r->text[line->start-1]=='\n'))){
                const kl_core_glyph_style_span *style=glyph_style_at(r,line->start);
                uint8_t ink=style&&(style->flags&KL_CORE_GLYPH_COLOR)?style->gray:gray;
                if(paint_list_label(r,face,line,item,ink,canvas,stride))return -1;
            }
        }
        previous_heading=line->heading;
        size_t p = line->start; uint32_t cp; unsigned step = 0;
        while (p < line->end) {
            size_t marker=kl_core_layout_marker_at(r->markers,r->marker_count,p);
            if(marker!=SIZE_MAX){
                if(!r->markers[marker].label[0]){p=r->markers[marker].end;continue;}
                int left=x;const char *label=r->markers[marker].label;size_t at=0,n=strlen(label);
                painter note={canvas,r->width,r->height,stride,r->chrome};
                if(!strcmp(label,"注")){
                    int width=kl_core_font_advance(face,0x6ce8);if(width<1)return -1;
                    if(paint_note_icon(&note,x,r->top+line->y+line->height/2,width))return -1;
                    x+=width;
                }else{
                    int note_advance=r->markers[marker].keep_with_previous?
                        paint_number_note(&note,face,label,x,r->top+line->y):0;
                    if(!note_advance)note_advance=kl_core_footnotes_marker_draw(&r->layout,face,p,label,
                        canvas,r->width,r->height,stride,x,y);
                    if(note_advance<0)return -1;
                    if(note_advance){x+=note_advance;}
                    else{
                        while(at<n){if(kl_core_utf8_next(label,n,&at,&cp))return -1;int advance=kl_core_font_draw(face,cp,canvas,r->width,r->height,stride,x,y);if(advance<0)return -1;x+=advance;}
                        if(x>left&&y+4<r->height)memset(canvas+(size_t)(y+4)*stride+left,100,(size_t)(x-left));
                    }
                }
                x += kl_core_line_pad(&r->layout,line, step++);
                p=r->markers[marker].end;continue;
            }
            size_t source=p;
            if (kl_core_utf8_next(r->text, line->end, &p, &cp)) return -1;
            if(kl_core_epub_soft_wrap_at(r->epub_soft_wraps,source))continue;
            int advance;
            if(cp==0xad&&r->epub_word_spacing)advance=0;
            else if (cp == '\t') advance = kl_core_reader_glyph_advance(r,face,source,cp);
            else {
                int reference=kl_core_footnotes_reference_draw(&r->layout,line,face,source,cp,canvas,r->width,r->height,stride,x,y,step);
                if(reference<0)return -1;
                if(reference)advance=kl_core_font_advance(face,cp);
                else{
                    const kl_core_glyph_style_span *style=glyph_style_at(r,source);
                    kl_core_font *glyph=glyph_face(r,face,style,cp);if(!glyph)return -1;
                    int baseline=y+glyph_baseline_delta(r,glyph,style);
                    uint8_t ink=style&&(style->flags&KL_CORE_GLYPH_COLOR)?style->gray:gray;
                    int original=kl_core_font_advance(glyph,cp);
                    advance=styled_advance(r,glyph,style,cp,original);
                    if(advance<0||original<0||kl_core_font_draw_gray(glyph,cp,canvas,r->width,r->height,stride,
                        x+(advance-original)/2,baseline,ink)<0)return -1;
                    if(advance>0)advance+=italic_padding(r,style);
                    if(style&&advance>0&&(style->flags&(KL_CORE_GLYPH_UNDERLINE|KL_CORE_GLYPH_STRIKE))){
                        int descender=kl_core_font_text_height(glyph)-kl_core_font_ascender(glyph);
                        int length=advance+kl_core_line_pad(&r->layout,line,step);
                        if(style->flags&KL_CORE_GLYPH_UNDERLINE)
                            publisher_rule(r,canvas,stride,x,y+descender+1,length,1,ink);
                        if(style->flags&KL_CORE_GLYPH_STRIKE){
                            int stroke=(int)kl_core_reader_scale_pixels(3,r->style.ppi);
                            int middle=y+(descender-kl_core_font_ascender(glyph))/2;
                            publisher_rule(r,canvas,stride,x,middle-stroke/2,length,stroke,ink);
                        }
                    }
                }
            }
            if (advance < 0) return -1;
            x += advance;
            x += kl_core_line_pad(&r->layout,line, step++);
        }
        if(line->hyphen_width&&kl_core_font_draw_gray(r->body,'-',canvas,r->width,r->height,stride,x,y,gray)<0)return -1;
        line->text_right = x + line->hyphen_width;
    }
    if(r->render_cancel&&r->render_cancel(r->render_context))return 1;
    return kl_core_footnotes_draw_images(&r->layout,r->page,canvas,r->width,r->height,stride,r->margin,r->top,r->inverse_images);
}
int kl_core_reader_render(kl_core_reader *r, uint8_t *canvas, int stride) {
    if (!r || !canvas || stride < r->width || r->page >= r->layout.page_count) return -1;
    if(kl_core_reader_render_body(r,canvas,stride)) return -1;
    int baseline = 44;
    if (text(r, canvas, stride, "字号 −", r->margin, baseline) ||
        text(r, canvas, stride, "字号 +", r->width/4 + r->margin, baseline) ||
        text(r, canvas, stride, r->middle_label?r->middle_label:"本地阅读", r->width/2 + r->margin, baseline) ||
        text(r, canvas, stride, "退出", 3*r->width/4 + r->margin, baseline)) return -1;
    memset(canvas + (size_t)88 * (size_t)stride + r->margin, 180, (size_t)(r->width - 2*r->margin));
    char status[256];
    snprintf(status,sizeof(status),"%zu / %zu 页 · %s",r->page+1,r->layout.page_count,
        r->status_message&&r->status_message[0]?r->status_message:"左右轻触或滑动翻页 · 侧边 PagePress 翻页");
    if(text_to(r,canvas,stride,status,r->margin,r->height-24,r->cloud_label?r->width-260:r->width-r->margin))return -1;
    if(r->cloud_label&&text(r,canvas,stride,r->cloud_label,r->width-230,r->height-24))return -1;
    return 0;
}
size_t kl_core_reader_marker_hit(kl_core_reader *r,int x,int y) {
    if(!r||!r->body||r->page>=r->layout.page_count)return 0;
    const kl_core_text_page *page=&r->layout.pages[r->page];
    for(size_t k=page->first_line;k<page->first_line+page->line_count;k++){
        const kl_core_text_line *line=&r->layout.lines[k];if(line->image||y<r->top+line->y||y>=r->top+line->y+line->height)continue;kl_core_font *face=kl_core_reader_line_font(r,line);if(!face)return 0;
        size_t p=line->start;int left=r->margin+line->x;unsigned step=0;
        while(p<line->end){size_t marker=kl_core_layout_marker_at(r->markers,r->marker_count,p);uint32_t cp;
            if(marker!=SIZE_MAX){if(!r->markers[marker].label[0]){p=r->markers[marker].end;continue;}int width=0;size_t at=0,n=strlen(r->markers[marker].label);while(at<n){if(kl_core_utf8_next(r->markers[marker].label,n,&at,&cp))return 0;width+=kl_core_font_advance(face,cp);}
                if(width&&x>=left&&x<left+width)return marker+1;left+=width;p=r->markers[marker].end;
            }else {
                size_t at=p;if(kl_core_utf8_next(r->text,line->end,&p,&cp))return 0;
                if(kl_core_epub_soft_wrap_at(r->epub_soft_wraps,at))continue;
                int w=kl_core_reader_glyph_advance(r,face,at,cp);if(w<0)return 0;left+=w;
            }
            left+=kl_core_line_pad(&r->layout,line,step++);
        }
    }return 0;
}
int kl_core_reader_marker_bounds(kl_core_reader *r,size_t wanted,int *x,int *y,int *w,int *h) {
    if(!r||!r->body||!wanted||wanted>r->marker_count||r->page>=r->layout.page_count)return -1;
    const kl_core_text_page *page=&r->layout.pages[r->page];
    for(size_t k=page->first_line;k<page->first_line+page->line_count;k++){
        const kl_core_text_line *line=&r->layout.lines[k];if(line->image)continue;kl_core_font *face=kl_core_reader_line_font(r,line);if(!face)return -1;
        size_t p=line->start;int left=r->margin+line->x;unsigned step=0;
        while(p<line->end){size_t marker=kl_core_layout_marker_at(r->markers,r->marker_count,p);uint32_t cp;
            if(marker!=SIZE_MAX){if(!r->markers[marker].label[0]){p=r->markers[marker].end;continue;}int width=0;size_t at=0,n=strlen(r->markers[marker].label);
                while(at<n){if(kl_core_utf8_next(r->markers[marker].label,n,&at,&cp))return -1;int a=kl_core_font_advance(face,cp);if(a<0)return -1;width+=a;}
                if(marker+1==wanted&&width){*x=left;*y=r->top+line->y;*w=width;*h=kl_core_font_text_height(face);return 0;}
                left+=width;p=r->markers[marker].end;
            }else{
                size_t at=p;if(kl_core_utf8_next(r->text,line->end,&p,&cp))return -1;
                if(kl_core_epub_soft_wrap_at(r->epub_soft_wraps,at))continue;
                int width=kl_core_reader_glyph_advance(r,face,at,cp);if(width<0)return -1;left+=width;
            }
            left+=kl_core_line_pad(&r->layout,line,step++);
        }
    }return -1;
}
int kl_core_reader_save(const kl_core_reader *r, const char *path) {
    if (!r || !path || !r->body) return -1;
    char temp[1024]; int n = snprintf(temp, sizeof(temp), "%s.tmp.XXXXXX", path);
    if (n < 0 || (size_t)n >= sizeof(temp)) return -1;
    int fd = mkstemp(temp); if (fd < 0) return -1;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(temp); return -1; }
    int ok = fprintf(f, "{\"version\":1,\"document\":\"%016" PRIx64 "\",\"offset\":%zu,\"px\":%u}\n",
                     r->document_hash, r->anchor, r->px) > 0 && fflush(f) == 0 && fsync(fd) == 0;
    if (fclose(f)) ok = 0;
    if (!ok || rename(temp, path)) { unlink(temp); return -1; }
    return 0;
}
int kl_core_reader_restore(kl_core_reader *r, const char *path, int restore_size) {
    if (!r || !path || !r->body) return -1;
    FILE *f = fopen(path, "r"); if (!f) return -1;
    char buf[512]; size_t len = fread(buf, 1, sizeof(buf), f);
    int bad = ferror(f) || len == sizeof(buf); fclose(f);
    if (bad) return -1;
    char stored[32], expected[32]; long version, px; int64_t offset;
    snprintf(expected, sizeof(expected), "%016" PRIx64, r->document_hash);
    if (kl_core_json_int(buf, len, "version", &version) || version != 1 ||
        kl_core_json_str(buf, len, "document", stored, sizeof(stored)) || strcmp(stored, expected) ||
        kl_core_json_int64(buf, len, "offset", &offset) || offset < 0 || (uint64_t)offset > r->length ||
        !kl_core_utf8_boundary(r->text, r->length, (size_t)offset)) return -1;
    if (restore_size && (kl_core_json_int(buf, len, "px", &px) || px < KL_CORE_READER_STYLE_MIN ||
                         px > KL_CORE_READER_SIZE_MAX || kl_core_reader_set_size(r, (unsigned)px))) return -1;
    r->anchor = (size_t)offset; r->page = kl_core_layout_page_at(&r->layout, r->anchor);
    return 0;
}
