#include "footnotes.h"
#include "settings.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

typedef struct { kl_core_layout wrap;kl_core_layout_marker *markers;size_t *images,count,placed,reserved_lines; } note_layout;
typedef struct { size_t note,first,count;int continued; } note_fragment;
typedef struct { size_t first,count;int top,lines; } note_page;
typedef struct {
    kl_core_font *font,*reference;int step,gap,overhead,height,width;
    const char *source;const kl_core_reader_footnote *notes;size_t note_count;
    const kl_core_layout_image *images;size_t image_count;
    note_layout *wrapped;note_fragment *fragments;size_t fragment_count,fragment_cap;
    note_page *pages;size_t page_count,page_cap;
} note_flow;
static void free_flow(void *context){
    note_flow *f=context;if(!f)return;
    if(f->wrapped)for(size_t i=0;i<f->note_count;i++){kl_core_layout_free(&f->wrapped[i].wrap);free(f->wrapped[i].markers);free(f->wrapped[i].images);}
    kl_core_font_close(f->font);kl_core_font_close(f->reference);free(f->wrapped);free(f->fragments);free(f->pages);free(f);
}
static int grow(void **array,size_t *cap,size_t count,size_t size){
    if(count<*cap)return 0;
    size_t next=*cap?*cap*2:16;if(next>262144||next>SIZE_MAX/size)return -1;
    void *p=realloc(*array,next*size);if(!p)return -1;*array=p;*cap=next;return 0;
}
static int fragment(note_flow *f,note_page *p,size_t note,size_t first,size_t count){
    if(grow((void **)&f->fragments,&f->fragment_cap,f->fragment_count,sizeof(*f->fragments)))return -1;
    f->fragments[f->fragment_count++]=(note_fragment){note,first,count,first!=0};p->count++;p->lines+=(int)count;return 0;
}
static int add_page(note_flow *f,kl_core_text_page **pages,size_t *capacity,size_t *count,kl_core_text_page page,note_page notes){
    if(grow((void **)pages,capacity,*count,sizeof(**pages))||
       grow((void **)&f->pages,&f->page_cap,*count,sizeof(*f->pages)))return -1;
    (*pages)[*count]=page;f->pages[(*count)++]=notes;f->page_count=*count;return 0;
}
static int remaining_cost(const note_flow *f,size_t first,size_t end){
    int64_t cost=0;
    for(size_t i=first;i<end;i++){
        const note_layout *note=&f->wrapped[i];
        size_t left=note->wrap.line_count-note->placed;
        if(!left)continue;
        cost+=(int64_t)left*f->step+f->gap+(note->placed?f->step:0);
        if(cost>f->height)return f->height;
    }
    return (int)cost;
}
static int note_advance(void *context,uint32_t cp){
    note_flow *f=context;return cp==0xfffc?kl_core_font_text_height(f->font):kl_core_font_advance(f->font,cp);
}
static int map_images(note_flow *f,size_t note,size_t length){
    const kl_core_reader_footnote *n=&f->notes[note];note_layout *wrap=&f->wrapped[note];
    if(!n->prefix||n->prefix>length)return 0;
    if(n->content_start>SIZE_MAX-(length-n->prefix))return -1;
    for(size_t i=0;i<f->image_count;i++){
        const kl_core_layout_image *image=&f->images[i];
        if(image->start<n->content_start||image->end>n->content_start+length-n->prefix)continue;
        if(!wrap->markers){
            wrap->markers=calloc(f->image_count,sizeof(*wrap->markers));wrap->images=calloc(f->image_count,sizeof(*wrap->images));
            if(!wrap->markers||!wrap->images)return -1;
        }
        wrap->markers[wrap->count]=(kl_core_layout_marker){n->prefix+image->start-n->content_start,n->prefix+image->end-n->content_start,"￼"};
        wrap->images[wrap->count++]=i;
    }
    return 0;
}
/* Give every new note its first line, then keep each complete note that fits
   alongside those first lines. A long note must not split a short neighbor. */
static int fill_notes(note_flow *f,note_page *page,size_t *pending,size_t first_new,size_t end,int budget){
    int used=f->overhead,tail=f->step-kl_core_font_text_height(f->font);
    page->first=f->fragment_count;
    int available_height=budget-used+tail+f->gap;
    int first_line=f->step+f->gap;
    int reserved=(int)(end-first_new)*first_line;
    int can_reserve=reserved<=available_height;
    if(!can_reserve)reserved=0;
    for(size_t n=first_new;n<end&&can_reserve;n++){
        note_layout *note=&f->wrapped[n];
        size_t lines=note->wrap.line_count;
        note->reserved_lines=1;
        if(lines-1<=(size_t)((available_height-reserved)/f->step)){
            note->reserved_lines=lines;
            reserved+=(int)(lines-1)*f->step;
        }
    }
    for(size_t n=*pending;n<end;n++){
        note_layout *note=&f->wrapped[n];
        size_t at=note->placed,total=note->wrap.line_count;
        if(at==total)continue;
        if(can_reserve&&n>=first_new)reserved-=(int)note->reserved_lines*f->step+f->gap;
        int prefix=at?f->step:0,gap=page->count?f->gap:0;
        int available=budget-used-prefix-gap+tail-reserved;
        if(available<f->step)continue;
        size_t count=(size_t)(available/f->step);if(count>total-at)count=total-at;
        if(fragment(f,page,n,at,count))return -1;
        used+=prefix+gap+(int)count*f->step;note->placed+=count;
    }
    while(*pending<end&&f->wrapped[*pending].placed==f->wrapped[*pending].wrap.line_count)(*pending)++;
    /* Leading belongs between lines, never below the final line. */
    page->top=page->count?f->height-used+tail:-1;return 0;
}
int kl_core_footnotes_apply(kl_core_layout *layout,const kl_core_layout_config *c,const char *text,size_t length,
                      const kl_core_reader_footnote *notes,size_t count,const char *font,unsigned px,unsigned ppi,
                      const kl_core_layout_image *images,size_t image_count){
    if(!count)return 0;
    if(!layout||layout->decoration||!c||!text||!font||!notes||count>1024||c->height<100||c->width<100)return -1;
    note_flow *f=calloc(1,sizeof(*f));if(!f)return -1;
    f->wrapped=calloc(count,sizeof(*f->wrapped));
    unsigned size=px*3/4;if(size<24)size=24;if(size>40)size=40;
    size=kl_core_reader_scale_pixels(size,ppi);if(size<12)size=12;
    unsigned reference=kl_core_reader_scale_pixels(px*2/3,ppi);if(reference<12)reference=12;
    f->font=kl_core_font_open(font,size);f->reference=kl_core_font_open(font,reference);f->note_count=count;
    if(!f->wrapped||!f->font||!f->reference){free_flow(f);return -1;}
    f->source=text;f->notes=notes;f->height=c->height;f->width=c->width;f->images=images;f->image_count=image_count;
    f->step=kl_core_font_height(f->font)+(int)size/5;f->gap=(int)size/4;
    if(f->step<kl_core_font_text_height(f->font))f->step=kl_core_font_text_height(f->font);
    f->overhead=(int)size/2+2;
    size_t bytes=0;
    for(size_t i=0;i<count;i++){
        if(!notes[i].text||notes[i].start>=notes[i].end||notes[i].end>length||
           (i&&notes[i].start<notes[i-1].end)||!kl_core_utf8_boundary(text,length,notes[i].start)||
           !kl_core_utf8_boundary(text,length,notes[i].end))goto fail;
        size_t len=strnlen(notes[i].text,4u*1024u*1024u+1);
        if(!len||len>4u*1024u*1024u-bytes)goto fail;bytes+=len;
        kl_core_layout_config wrap={.width=c->width,.height=c->height,.line_height=f->step,.font_size=(int)size,
                               .text_height=kl_core_font_text_height(f->font)};
        if(map_images(f,i,len)||kl_core_layout_build_content(notes[i].text,len,&wrap,note_advance,f,NULL,0,
            f->wrapped[i].markers,f->wrapped[i].count,&f->wrapped[i].wrap))goto fail;
    }
    kl_core_text_page *pages=NULL;size_t pc=0,capacity=0,line=0,introduced=0,pending=0;
    kl_core_text_line *positions=layout->line_count?malloc(layout->line_count*sizeof(*positions)):NULL;
    if(layout->line_count&&!positions)goto fail;
    if(positions)memcpy(positions,layout->lines,layout->line_count*sizeof(*positions));
    size_t source_start=layout->page_count?layout->pages[0].start:0,source_next=source_start;
    int result=-1;
    while(line<layout->line_count||pending<introduced){
        size_t start=line,end=line,new_to=introduced;int y=0,bottom=0,budget=c->height;
        while(end<layout->line_count){
            kl_core_text_line *current=&positions[end];
            size_t group_end=end+1;
            int top=current->y,group_ink=current->image_y+current->height;
            int group_advance=current->height+current->after;
            while(group_end<layout->line_count){
                const kl_core_text_line *next=&positions[group_end];
                if(!next->inline_continuation&&(!current->float_group||next->float_group!=current->float_group))break;
                int extent=next->y-top+next->height;
                if(extent+next->image_y>group_ink)group_ink=extent+next->image_y;
                if(extent+next->after>group_advance)group_advance=extent+next->after;
                group_end++;
            }
            int full=current->image&&current->image<=image_count&&(images[current->image-1].flags&KL_CORE_IMAGE_FULL_PAGE);
            /* Top-bleed art only has a negative offset at a page boundary. */
            if((full||(current->image&&current->before<0))&&(end>start||pending<introduced))break;
            size_t to=new_to;
            while(to<count&&notes[to].start<positions[group_end-1].end)to++;
            int cost=remaining_cost(f,pending,to);
            int reserved=cost?cost+f->overhead:0;if(reserved>c->height/2)reserved=c->height/2;
            if(to>introduced){
                int minimum=f->overhead+(int)(to-introduced)*(f->step+f->gap)
                    - (f->step-kl_core_font_text_height(f->font));
                if(reserved<minimum)reserved=minimum;
            }
            int placed=full?top:y+current->before;
            int ink=placed+group_ink;
            /* An overlarge image cannot share a page with a pending note. */
            if(ink>c->height-reserved&&end>start)break;
            if(ink>c->height-reserved&&pending<introduced)break;
            if(ink>c->height-reserved&&current->float_group&&to>introduced){result=1;goto flow_fail;}
            if(ink>c->height-reserved)reserved=c->height-ink;
            if(reserved<0)reserved=0;
            if(current->heading&&end>start&&end+1<layout->line_count&&positions[end+1].heading!=current->heading&&
               ink+current->after+positions[end+1].before+positions[end+1].height>c->height-reserved)break;
            for(size_t i=end;i<group_end;i++)positions[i].y+=placed-top;
            bottom=ink;y=placed+group_advance;new_to=to;end=group_end;
            budget=reserved;
            if(full)break;
        }
        note_page np={.top=-1};
        if(end==start){
            if(pending>=introduced)goto flow_fail;
            budget=c->height;
        }else{
            source_start=pc?positions[start].start:source_start;
            source_next=end<layout->line_count?positions[end].start:length;
            /* Body reservation chooses the body lines. Fit notes into all
               space actually left, so line rounding does not add a second
               unused band between the two sections. */
            budget=c->height-bottom-f->gap;
        }
        if(fill_notes(f,&np,&pending,introduced,new_to,budget))goto flow_fail;
        if(end==start&&!np.count)goto flow_fail;
        introduced=new_to;
        kl_core_text_page page={source_start,source_next,start,end-start};
        if(add_page(f,&pages,&capacity,&pc,page,np))goto flow_fail;
        line=end;
    }
    if(introduced!=count)goto flow_fail;
    free(layout->pages);free(layout->lines);layout->pages=pages;layout->page_count=pc;
    layout->lines=positions;layout->decoration=f;layout->free_decoration=free_flow;return 0;
flow_fail:
    free(pages);free(positions);free_flow(f);return result;
fail:
    free_flow(f);return -1;
}
static int draw_text(note_flow *f,const note_layout *note,const char *text,size_t start,size_t end,uint8_t *canvas,
                     int width,int height,int stride,int x,int baseline,int inverse_images){
    int em=kl_core_font_text_height(f->font);
    while(start<end){size_t at=start;uint32_t cp;if(kl_core_utf8_next(text,end,&start,&cp))return -1;
        size_t marker=note?kl_core_layout_marker_at(note->markers,note->count,at):SIZE_MAX;
        if(marker!=SIZE_MAX){
            const kl_core_layout_image *image=&f->images[note->images[marker]];int top=baseline-kl_core_font_ascender(f->font);
            if(x<0||top<0||x>width-em||top>height-em)return -1;
            if(image->pixels&&image->pixel_width>0&&image->pixel_height>0){
                int iw=image->pixel_width,ih=image->pixel_height,w=em,h=em;
                if(iw>ih)h=(int)((int64_t)em*ih/iw);else w=(int)((int64_t)em*iw/ih);
                if(w<1)w=1;if(h<1)h=1;
                for(int row=0;row<h;row++)for(int col=0;col<w;col++)
                    canvas[(size_t)(top+(em-h)/2+row)*stride+x+(em-w)/2+col]=image->pixels[(size_t)(row*ih/h)*iw+col*iw/w]^(inverse_images?255:0);
            }else{
                for(int row=2;row<em-2;row++){canvas[(size_t)(top+row)*stride+x+2]=150;canvas[(size_t)(top+row)*stride+x+em-3]=150;}
                memset(canvas+(size_t)(top+2)*stride+x+2,150,(size_t)(em-4));
                memset(canvas+(size_t)(top+em-3)*stride+x+2,150,(size_t)(em-4));
            }
            start=note->markers[marker].end;x+=em;continue;
        }
        if(kl_core_font_draw(f->font,cp,canvas,width,height,stride,x,baseline)<0)return -1;
        x+=kl_core_font_advance(f->font,cp);
    }
    return 0;
}
static const kl_core_reader_footnote *reference_at(const note_flow *f,size_t byte) {
    size_t lo=0,hi=f->note_count;
    while(lo<hi){size_t mid=lo+(hi-lo)/2;if(f->notes[mid].end<=byte)lo=mid+1;else hi=mid;}
    return lo<f->note_count&&byte>=f->notes[lo].start?&f->notes[lo]:NULL;
}

int kl_core_footnotes_marker_draw(const kl_core_layout *layout,kl_core_font *body,size_t byte,
                            const char *label,uint8_t *canvas,int width,int height,int stride,int x,int baseline) {
    if(!layout||!layout->decoration)return 0;
    note_flow *f=layout->decoration;
    const kl_core_reader_footnote *note=reference_at(f,byte);
    if(!note||note->start!=byte)return 0;
    int original=0,compact=0;
    size_t length=strlen(label);
    for(size_t at=0;at<length;){
        uint32_t cp;
        if(kl_core_utf8_next(label,length,&at,&cp))return -1;
        int old=kl_core_font_advance(body,cp),small=kl_core_font_advance(f->reference,cp);
        if(old<0||small<0)return -1;
        original+=old;
        compact+=small;
    }
    x+=(original-compact)/2;
    baseline+=kl_core_font_ascender(f->reference)-kl_core_font_ascender(body);
    for(size_t at=0;at<length;){
        uint32_t cp;
        if(kl_core_utf8_next(label,length,&at,&cp))return -1;
        int advance=kl_core_font_draw(f->reference,cp,canvas,width,height,stride,x,baseline);
        if(advance<0)return -1;
        x+=advance;
    }
    return original;
}

int kl_core_footnotes_reference_draw(const kl_core_layout *layout,const kl_core_text_line *line,kl_core_font *body,
                              size_t byte,uint32_t cp,uint8_t *canvas,int width,int height,int stride,
                              int x,int baseline,unsigned step){
    if(!layout||!layout->decoration)return 0;
    note_flow *f=layout->decoration;
    const kl_core_reader_footnote *note=reference_at(f,byte);
    if(!note)return 0;
    if(!line||!body)return -1;
    size_t start=note->start>line->start?note->start:line->start,end=note->end<line->end?note->end:line->end;
    if(byte<start||byte>=end)return -1;
    /* Justification counts glyph cells. Multibyte digits still take one cell. */
    unsigned before=0;
    for(size_t at=start;at<byte;before++){
        uint32_t ch;
        if(kl_core_utf8_next(f->source,byte,&at,&ch))return -1;
    }
    if(before>step)return -1;
    unsigned first=step-before;int original=0,small=0,old_before=0,new_before=0;
    for(size_t at=start;at<end;first++){
        size_t from=at;uint32_t ch;
        if(kl_core_utf8_next(f->source,end,&at,&ch))return -1;
        int a=kl_core_font_advance(body,ch),b=kl_core_font_advance(f->reference,ch);
        if(a<0||b<0)return -1;
        if(from==byte){old_before=original;new_before=small;}
        original+=a;small+=b;
        if(at<end)original+=kl_core_line_pad(layout,line,first);
    }
    int raised=baseline-kl_core_font_ascender(body)+kl_core_font_ascender(f->reference);
    return kl_core_font_draw(f->reference,cp,canvas,width,height,stride,
                       x-old_before+(original-small)/2+new_before,raised)<0?-1:1;
}
int kl_core_footnotes_draw_images(const kl_core_layout *layout,size_t page,uint8_t *canvas,int width,int height,int stride,int margin,int top,int inverse_images){
    if(!layout||!layout->decoration)return 0;
    note_flow *f=layout->decoration;if(page>=f->page_count||!canvas||stride<width||margin<0)return -1;
    const note_page *p=&f->pages[page];if(!p->count)return 0;
    int y=top+p->top,rule_width=f->width/4;
    if(y<0||y>=height||margin>width-rule_width)return -1;
    int rule_y=y+f->overhead/3;
    for(int row=0;row<2&&rule_y+row<height;row++)memset(canvas+(size_t)(rule_y+row)*stride+margin,90,(size_t)rule_width);
    y+=f->overhead;
    for(size_t i=0;i<p->count;i++){
        const note_fragment *part=&f->fragments[p->first+i];if(i)y+=f->gap;
        if(part->continued){
            const kl_core_reader_footnote *note=&f->notes[part->note];size_t n=note->end-note->start;
            if(n>16)n=0;
            int baseline=y+kl_core_font_ascender(f->font);
            if(draw_text(f,NULL,f->source,note->start,note->start+n,canvas,width,height,stride,margin,baseline,inverse_images))return -1;
            int x=margin;size_t at=note->start;uint32_t cp;
            while(at<note->start+n){if(kl_core_utf8_next(f->source,note->start+n,&at,&cp))return -1;x+=kl_core_font_advance(f->font,cp);}
            if(draw_text(f,NULL,"（续）",0,strlen("（续）"),canvas,width,height,stride,x,baseline,inverse_images))return -1;
            y+=f->step;
        }
        const kl_core_layout *wrap=&f->wrapped[part->note].wrap;
        for(size_t k=part->first;k<part->first+part->count;k++){
            const kl_core_text_line *line=&wrap->lines[k];
            if(y<0||y+kl_core_font_text_height(f->font)>height)return -1;
            if(draw_text(f,&f->wrapped[part->note],f->notes[part->note].text,line->start,line->end,canvas,width,height,stride,
                         margin+line->x,y+kl_core_font_ascender(f->font),inverse_images))return -1;
            y+=f->step;
        }
    }
    return 0;
}
int kl_core_footnotes_draw(const kl_core_layout *layout,size_t page,uint8_t *canvas,int width,int height,int stride,int margin,int top){
    return kl_core_footnotes_draw_images(layout,page,canvas,width,height,stride,margin,top,0);
}
int kl_core_footnotes_page_top(const kl_core_layout *layout,size_t page){
    if(!layout||!layout->decoration)return -1;note_flow *f=layout->decoration;
    return page<f->page_count?f->pages[page].top:-1;
}
size_t kl_core_footnotes_page_lines(const kl_core_layout *layout,size_t page){
    if(!layout||!layout->decoration)return 0;note_flow *f=layout->decoration;
    return page<f->page_count?(size_t)f->pages[page].lines:0;
}
size_t kl_core_footnotes_image_page(const kl_core_layout *layout,size_t image){
    if(!layout||!layout->decoration)return SIZE_MAX;note_flow *f=layout->decoration;
    for(size_t i=0;i<f->note_count;i++){
        const note_layout *note=&f->wrapped[i];
        for(size_t j=0;j<note->count;j++)if(note->images[j]==image){
            size_t line=0;while(line<note->wrap.line_count&&note->wrap.lines[line].end<=note->markers[j].start)line++;
            for(size_t p=0;p<f->page_count;p++)for(size_t k=0;k<f->pages[p].count;k++){
                const note_fragment *part=&f->fragments[f->pages[p].first+k];
                if(part->note==i&&line>=part->first&&line-part->first<part->count)return p;
            }
        }
    }
    return SIZE_MAX;
}
