#include "selection.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

typedef struct {size_t from,to,line;int x,y,w,h;uint32_t cp;} glyph;
typedef int (*glyph_fn)(const glyph *,void *);
static int white(uint32_t cp) {
    return cp==' '||cp=='\t'||cp=='\n'||cp=='\r'||cp=='\f'||cp==11||cp==0xa0||cp==0x1680||
        (cp>=0x2000&&cp<=0x200a)||cp==0x2028||cp==0x2029||cp==0x202f||cp==0x205f||cp==0x3000||cp==0xfeff;
}
static int page_valid(const kl_core_reader *r) {
    if(!r||!r->body||!r->text||r->page>=r->layout.page_count)return 0;
    const kl_core_text_page *p=&r->layout.pages[r->page];
    return p->first_line<=r->layout.line_count&&p->line_count<=r->layout.line_count-p->first_line;
}
/* A source illustration still has a placeholder line when its bitmap is missing. */
static int picture_line(const kl_core_reader *r,const kl_core_text_line *line) {
    if(line->image)return 1;
    for(size_t i=0;i<r->prose_gap_count;i++) {
        const kl_core_prose_gap *g=&r->prose_gaps[i];
        if(line->start>=g->first&&line->end<=g->last)return 1;
    }
    return 0;
}
/* Callers first narrow by line geometry. There is no selection cache to retain
   borrowed chapter/layout/font pointers across a reflow or reader close. */
static int visit_line(kl_core_reader *r,size_t i,glyph_fn fn,void *context) {
    const kl_core_text_line *line=&r->layout.lines[i];if(picture_line(r,line))return 0;
    kl_core_font *face=kl_core_reader_line_font(r,line);if(!face)return -1;
    int height=line->height;
    size_t at=line->start;int x=r->margin+line->x,y=r->top+line->y;unsigned step=0;
    while(at<line->end) {
        size_t marker=kl_core_layout_marker_at(r->markers,r->marker_count,at);
        if(marker!=SIZE_MAX) {
            const kl_core_layout_marker *m=&r->markers[marker];size_t p=0,n=strlen(m->label);uint32_t cp;
            if(m->end<=at)return -1;
            if(!n){at=m->end;continue;}
            while(p<n){if(kl_core_utf8_next(m->label,n,&p,&cp))return -1;int width=kl_core_font_advance(face,cp);if(width<1||x>INT_MAX-width)return -1;x+=width;}
            x+=kl_core_line_pad(&r->layout,line,step++);
            at=m->end;continue;
        }
        size_t start=at;uint32_t cp;if(kl_core_utf8_next(r->text,line->end,&at,&cp))return -1;
        int width=kl_core_reader_glyph_advance(r,face,start,cp);
        if(width<0||(!width&&cp!=0xad)||x>INT_MAX-width)return -1;
        int visible=width+(at==line->end?line->hyphen_width:0);
        if(visible){
            glyph g={start,at,i,x,y,visible,height,cp};
            int rc=fn(&g,context);if(rc)return rc;
        }
        x+=width;x+=kl_core_line_pad(&r->layout,line,step++);
    }
    return 0;
}
static int selectable_line(kl_core_reader *r,const kl_core_text_line *line) {
    if(picture_line(r,line))return 0;
    size_t at=line->start;
    while(at<line->end) {
        size_t marker=kl_core_layout_marker_at(r->markers,r->marker_count,at);
        if(marker==SIZE_MAX)return 1;
        if(r->markers[marker].end<=at)return -1;
        at=r->markers[marker].end;
    }
    return 0;
}
static unsigned vertical_distance(int y,int top,int height) {
    return (unsigned)(y<top?top-y:y>top+height?y-top-height:0);
}
typedef struct {int x,y;size_t from,to;} hit_context;
static int hit_glyph(const glyph *g,void *context) {
    hit_context *c=context;
    if(c->x>=g->x&&c->x<g->x+g->w&&c->y>=g->y&&c->y<g->y+g->h){c->from=g->from;c->to=g->to;return 1;}
    return 0;
}
int kl_core_selection_hit(kl_core_reader *r,int x,int y,size_t *from,size_t *to) {
    if(!from||!to||!page_valid(r))return -1;hit_context c={.x=x,.y=y};
    const kl_core_text_page *page=&r->layout.pages[r->page];
    for(size_t i=page->first_line;i<page->first_line+page->line_count;i++) {
        const kl_core_text_line *line=&r->layout.lines[i];if(line->image)continue;
        /* A heading may have its own font metrics, distinct from line advance. */
        kl_core_font *face=kl_core_reader_line_font(r,line);if(!face)return -1;
        if(y<r->top+line->y||y>=r->top+line->y+line->height)continue;
        int rc=visit_line(r,i,hit_glyph,&c);if(rc<0)return -1;
        if(rc==1){*from=c.from;*to=c.to;return 0;}
    }
    return -1;
}
static int overlaps(size_t a,size_t b,size_t c,size_t d) {return c==d?(a<=c&&c<b):a<d&&c<b;}
static int range_valid(kl_core_reader *r,const kl_core_selection *s) {
    if(!s||!s->active||!page_valid(r)||s->page!=r->page||s->document_hash!=r->document_hash||
       s->start>=s->end||s->end>r->length||!kl_core_utf8_boundary(r->text,r->length,s->start)||!kl_core_utf8_boundary(r->text,r->length,s->end))return 0;
    const kl_core_text_page *p=&r->layout.pages[r->page];if(s->start>=p->next||s->end<=p->start)return 0;
    for(size_t i=0;i<r->image_count;i++) {
        const kl_core_layout_image *im=&r->images[i];
        if(!overlaps(s->start,s->end,im->start,im->end))continue;
        /* The reader can bridge an entire source illustration. Keep other
           image types and endpoints inside an image non-selectable. */
        size_t j=0;
        for(;j<r->prose_gap_count;j++) {
            const kl_core_prose_gap *g=&r->prose_gaps[j];
            if(s->start<g->first&&g->first<=im->start&&im->end<=g->last&&g->last<s->end)break;
        }
        if(j==r->prose_gap_count)return 0;
    }
    for(size_t i=0;i<r->marker_count;i++)if(overlaps(s->start,s->end,r->markers[i].start,r->markers[i].end)) {
        /* A visible note reference is atomic, but must not block a drag across
           surrounding body text. Hidden note definitions remain excluded. */
        const kl_core_layout_marker *m=&r->markers[i];
        if(!m->label[0]||s->start>m->start||s->end<m->end)return 0;
    }
    return 1;
}
static int word(unsigned char cp) {return (cp>='a'&&cp<='z')||(cp>='A'&&cp<='Z')||(cp>='0'&&cp<='9')||cp=='_'||cp=='\'';}
int kl_core_selection_text(kl_core_reader *r,const kl_core_selection *s,char out[KL_CORE_SELECTION_QUOTE_BYTES]){
    if(!out||!range_valid(r,s))return -1;
    char text[KL_CORE_SELECTION_QUOTE_BYTES];size_t length=0,first=SIZE_MAX,last=0;
    size_t gap=0;
    for(size_t at=s->start;at<s->end;){
        while(gap<r->prose_gap_count&&r->prose_gaps[gap].last<=at)gap++;
        if(gap<r->prose_gap_count&&r->prose_gaps[gap].first<=at) {
            const kl_core_prose_gap *g=&r->prose_gaps[gap++];
            if(g->join_length>=sizeof(text)-length)return -1;
            memcpy(text+length,g->join,g->join_length);
            length+=g->join_length;
            at=g->last;
            continue;
        }
        size_t marker=kl_core_layout_marker_at(r->markers,r->marker_count,at);
        if(marker!=SIZE_MAX){at=r->markers[marker].end;continue;}
        size_t start=at;uint32_t cp;if(kl_core_utf8_next(r->text,s->end,&at,&cp))return -1;
        size_t bytes=at-start;if(bytes>=sizeof(text)-length)return -1;
        memcpy(text+length,r->text+start,bytes);
        if(!white(cp)){if(first==SIZE_MAX)first=length;last=length+bytes;}
        length+=bytes;
    }
    if(first==SIZE_MAX)return -1;
    memcpy(out,text+first,last-first);out[last-first]=0;return 0;
}
int kl_core_selection_initial_word(kl_core_reader *r,int x,int y,kl_core_selection *selection) {
    if(!selection)return -1;size_t from,to;
    if(kl_core_selection_hit(r,x,y,&from,&to))return -1;
    size_t at=from;uint32_t cp;if(kl_core_utf8_next(r->text,r->length,&at,&cp)||white(cp))return -1;
    if(cp<128&&word((unsigned char)cp)) {
        const kl_core_text_page *p=&r->layout.pages[r->page];
        while(from>p->start&&word((unsigned char)r->text[from-1]))from--;
        while(to<p->next&&word((unsigned char)r->text[to]))to++;
    }
    kl_core_selection next={from,to,r->page,r->document_hash,1};if(!range_valid(r,&next))return -1;
    *selection=next;return 0;
}
typedef struct {int x,y;unsigned vertical,horizontal;size_t boundary;int found;} nearest_context;
static int nearest_glyph(const glyph *g,void *context) {
    nearest_context *c=context;
    unsigned vertical=vertical_distance(c->y,g->y,g->h);
    int right=g->x+g->w;unsigned left_distance=(unsigned)abs(c->x-g->x),right_distance=(unsigned)abs(c->x-right);
    unsigned distance=left_distance<right_distance?left_distance:right_distance;
    if(!c->found||vertical<c->vertical||(vertical==c->vertical&&distance<c->horizontal)) {
        c->found=1;c->vertical=vertical;c->horizontal=distance;c->boundary=left_distance<right_distance?g->from:g->to;
    }
    return 0;
}
int kl_core_selection_drag_update(kl_core_reader *r,kl_core_selection *s,int start_handle,int x,int y) {
    if(!range_valid(r,s))return -1;
    if(x<0)x=0;if(x>r->width)x=r->width;if(y<0)y=0;if(y>r->height)y=r->height;
    const kl_core_text_page *page=&r->layout.pages[r->page];unsigned nearest=UINT_MAX;
    /* Resolve the nearest selectable line without measuring every glyph on the
       page. Preserve equal-distance ties for the original horizontal ranking. */
    for(size_t i=page->first_line;i<page->first_line+page->line_count;i++) {
        const kl_core_text_line *line=&r->layout.lines[i];int selectable=selectable_line(r,line);
        if(selectable<0)return -1;if(!selectable)continue;
        kl_core_font *face=kl_core_reader_line_font(r,line);if(!face)return -1;
        unsigned distance=vertical_distance(y,r->top+line->y,line->height);
        if(distance<nearest)nearest=distance;
    }
    nearest_context c={.x=x,.y=y};
    for(size_t i=page->first_line;i<page->first_line+page->line_count;i++) {
        const kl_core_text_line *line=&r->layout.lines[i];if(line->image)continue;
        kl_core_font *face=kl_core_reader_line_font(r,line);if(!face)return -1;
        if(vertical_distance(y,r->top+line->y,line->height)!=nearest)continue;
        if(visit_line(r,i,nearest_glyph,&c)<0)return -1;
    }
    if(!c.found)return -1;
    kl_core_selection next=*s;if(start_handle)next.start=c.boundary;else next.end=c.boundary;
    if(!range_valid(r,&next))return -1;
    if(next.start==s->start&&next.end==s->end)return 0;
    /* Newline gaps have source-byte boundaries but no drawable glyph endpoint.
       Do not commit a drag that the next frame cannot render. */
    size_t count;kl_core_selection_box first,last;
    if(kl_core_selection_geometry(r,&next,NULL,0,&count,&first,&last))return -1;
    *s=next;return 1;
}
int kl_core_selection_drag(kl_core_reader *r,kl_core_selection *s,int start_handle,int x,int y) {
    return kl_core_selection_drag_update(r,s,start_handle,x,y)<0?-1:0;
}
typedef struct {const kl_core_selection *selection;kl_core_selection_box *boxes;size_t capacity,count,last_line;kl_core_selection_box start,end,first,last;int began,ended;} geometry_context;
static int geometry_glyph(const glyph *g,void *context) {
    geometry_context *c=context;const kl_core_selection *s=c->selection;if(g->from<s->start||g->to>s->end)return 0;
    if(!c->count)c->first=(kl_core_selection_box){g->x,g->y,g->w,g->h};
    c->last=(kl_core_selection_box){g->x+g->w,g->y,0,g->h};
    if(g->from==s->start){c->start=(kl_core_selection_box){g->x,g->y,g->w,g->h};c->began=1;}
    if(g->to==s->end){c->end=(kl_core_selection_box){g->x+g->w,g->y,0,g->h};c->ended=1;}
    if(!c->count||g->line!=c->last_line){
        if(c->count<c->capacity)c->boxes[c->count]=(kl_core_selection_box){g->x,g->y,g->w,g->h};
        c->count++;c->last_line=g->line;
    } else if(c->count<=c->capacity) {
        kl_core_selection_box *box=&c->boxes[c->count-1];box->w=g->x+g->w-box->x;if(g->h>box->h)box->h=g->h;
    }
    return 0;
}
static int handle_diameter(const kl_core_reader *r) {
    int diameter=r->width<1072?r->width*40/1072:40;
    return diameter<18?18:diameter;
}
static kl_core_selection_box handle(kl_core_reader *r,kl_core_selection_box endpoint,int start) {
    int diameter=handle_diameter(r),left=start?endpoint.x-diameter:endpoint.x;
    int top=endpoint.y+endpoint.h+2,right=left+diameter,bottom=top+diameter;
    if(left<0)left=0;if(right>r->width)right=r->width;
    if(top<0)top=0;if(bottom>r->height)bottom=r->height;
    return (kl_core_selection_box){left,top,right-left,bottom-top};
}

int kl_core_selection_geometry(kl_core_reader *r,const kl_core_selection *s,kl_core_selection_box *boxes,size_t capacity,size_t *count,kl_core_selection_box *start_handle,kl_core_selection_box *end_handle) {
    if(!count||!start_handle||!end_handle||(capacity&&!boxes)||!range_valid(r,s))return -1;
    geometry_context c={.selection=s,.boxes=boxes,.capacity=capacity};
    const kl_core_text_page *page=&r->layout.pages[r->page];
    for(size_t i=page->first_line;i<page->first_line+page->line_count;i++) {
        const kl_core_text_line *line=&r->layout.lines[i];
        if(line->end<=s->start||line->start>=s->end)continue;
        if(visit_line(r,i,geometry_glyph,&c)<0)return -1;
    }
    if(!c.count)return -1;
    /* A selected endpoint inside the current page must still be a real glyph
       boundary. Only an endpoint outside this page may be clipped. */
    if((!c.began&&s->start>=page->start)||(!c.ended&&s->end<=page->next))return -1;
    *count=c.count;
    *start_handle=c.began?handle(r,c.start,1):(kl_core_selection_box){c.first.x,c.first.y,0,0};
    *end_handle=c.ended?handle(r,c.end,0):(kl_core_selection_box){c.last.x,c.last.y,0,0};
    return capacity&&c.count>capacity?-1:0;
}
typedef struct {size_t first,first_end,last_start,last;int found;} edge_context;
static int edge_glyph(const glyph *g,void *context) {
    edge_context *c=context;if(white(g->cp))return 0;
    if(!c->found){c->first=g->from;c->first_end=g->to;}
    c->last_start=g->from;c->last=g->to;c->found=1;return 0;
}
int kl_core_selection_turn(kl_core_reader *r,kl_core_selection *s,int direction,int start_handle) {
    if((direction!=-1&&direction!=1)||!range_valid(r,s))return -1;
    size_t old_page=r->page,old_anchor=r->anchor;
    if(kl_core_reader_turn(r,direction)!=1)return 0;
    edge_context edge={0};const kl_core_text_page *page=&r->layout.pages[r->page];
    for(size_t i=page->first_line;i<page->first_line+page->line_count;i++)
        if(visit_line(r,i,edge_glyph,&edge)<0)goto invalid;
    if(!edge.found)goto invalid;
    kl_core_selection next=*s;next.page=r->page;
    /* Begin with the nearest complete character across the page boundary.
       Further dragging keeps the same opposite endpoint, even off-screen. */
    if(start_handle)next.start=direction<0?edge.last_start:edge.first;
    else next.end=direction>0?edge.first_end:edge.last;
    size_t count;kl_core_selection_box first,last;
    if(kl_core_selection_geometry(r,&next,NULL,0,&count,&first,&last))goto invalid;
    *s=next;return 1;
invalid:
    r->page=old_page;r->anchor=old_anchor;return -1;
}
static void fill(kl_core_reader *r,uint8_t *canvas,int stride,int x,int y,int w,int h) {
    int right=x+w,bottom=y+h;if(x<0)x=0;if(y<0)y=0;if(right>r->width)right=r->width;if(bottom>r->height)bottom=r->height;
    for(int row=y;row<bottom;row++)if(right>x)memset(canvas+(size_t)row*stride+x,0,(size_t)(right-x));
}
static void draw_handle(kl_core_reader *r,uint8_t *canvas,int stride,kl_core_selection_box b,int start) {
    if(!b.w||!b.h)return;
    int diameter=handle_diameter(r),radius=diameter/2;
    int left=start?b.x+b.w-diameter:b.x,top=b.y;
    /* A circular drop with its top inner quadrant squared off. The corner is
       anchored at the text endpoint; the round body sits outside the selection. */
    for(int y=0;y<diameter;y++)for(int x=0;x<diameter;x++) {
        int dx=x-radius,dy=y-radius;
        if(dx*dx+dy*dy<=radius*radius || (y<radius&&(start?x>=radius:x<radius)))
            fill(r,canvas,stride,left+x,top+y,1,1);
    }
}

int kl_core_selection_draw(kl_core_reader *r,const kl_core_selection *s,uint8_t *canvas,int stride) {
    if(!canvas||!page_valid(r)||stride<r->width)return -1;
    size_t lines=r->layout.pages[r->page].line_count;if(!lines||lines>4096)return -1;
    kl_core_selection_box *boxes=calloc(lines,sizeof(*boxes));if(!boxes)return -1;
    size_t count=0;kl_core_selection_box first,last;int rc=kl_core_selection_geometry(r,s,boxes,lines,&count,&first,&last);
    if(!rc){int thickness=r->width*6/1404;if(thickness<2)thickness=2;
        for(size_t i=0;i<count;i++)fill(r,canvas,stride,boxes[i].x,boxes[i].y+boxes[i].h+1,boxes[i].w,thickness);
        draw_handle(r,canvas,stride,first,1);draw_handle(r,canvas,stride,last,0);}
    free(boxes);return rc;
}
typedef struct {size_t from,to;int x,y,right,height,found;} shade_context;
static int shade_glyph(const glyph *g,void *context){
    shade_context *c=context;if(g->from<c->from||g->to>c->to)return 0;
    if(!c->found){c->x=g->x;c->y=g->y;c->height=g->h;c->found=1;}
    c->right=g->x+g->w;if(g->h>c->height)c->height=g->h;return 0;
}
int kl_core_reader_shade_range(kl_core_reader *r,size_t from,size_t to,uint8_t *canvas,int stride,unsigned alpha){
    if(!page_valid(r)||!canvas||stride<r->width||from>=to||to>r->length||alpha>255||
       !kl_core_utf8_boundary(r->text,r->length,from)||!kl_core_utf8_boundary(r->text,r->length,to))return -1;
    const kl_core_text_page *page=&r->layout.pages[r->page];
    for(size_t i=page->first_line;i<page->first_line+page->line_count;i++){
        const kl_core_text_line *line=&r->layout.lines[i];if(line->end<=from||line->start>=to)continue;
        shade_context c={.from=from,.to=to};if(visit_line(r,i,shade_glyph,&c)<0)return -1;if(!c.found)continue;
        int left=c.x<0?0:c.x,right=c.right>r->width?r->width:c.right,top=c.y<0?0:c.y,bottom=c.y+c.height;
        if(bottom>r->height)bottom=r->height;
        for(int y=top;y<bottom;y++)for(int x=left;x<right;x++){size_t at=(size_t)y*stride+x;canvas[at]=(uint8_t)(((unsigned)canvas[at]*(255-alpha)+127)/255);}
    }return 0;
}

static size_t unit_at(const kl_core_document *d,size_t byte) {
    size_t lo=0,hi=d->unit_count;while(lo<hi){size_t m=lo+(hi-lo)/2;if(d->units[m].text<byte)lo=m+1;else hi=m;}return lo;
}
static int trim(const char *text,size_t length,size_t *from,size_t *to) {
    if(*from>*to||*to>length||!kl_core_utf8_boundary(text,length,*from)||!kl_core_utf8_boundary(text,length,*to))return -1;
    size_t at=*from,first=SIZE_MAX,last=0;uint32_t cp;
    while(at<*to){size_t start=at;if(kl_core_utf8_next(text,*to,&at,&cp))return -1;if(!white(cp)){if(first==SIZE_MAX)first=start;last=at;}}
    if(first==SIZE_MAX)return -1;*from=first;*to=last;return 0;
}
static int source_width(const char *html,size_t length,size_t from,size_t to,uint32_t *width) {
    if(from>=to||to>length)return -1;uint64_t n=0;uint32_t cp;
    while(from<to){if(kl_core_utf8_next(html,to,&from,&cp))return -1;n+=cp>0xffff?2u:1u;}
    if(n>=KL_CORE_CLOUD_UNSUPPORTED)return -1;*width=(uint32_t)n;return 0;
}
/* A gap may contain whitespace or formatting tags, never suppressed actual text.
   Quotes in attributes must not terminate a tag. Comments are conservative fail. */
static int markup_gap(const char *html,size_t length,size_t from,size_t to) {
    if(from>to||to>length)return 0;
    while(from<to){
        if(html[from]=='<') {
            if(from+1>=to||html[from+1]=='!'||html[from+1]=='?')return 0;
            size_t at=from+1;if(html[at]=='/')at++;
            if(at>=to||!((html[at]>='a'&&html[at]<='z')||(html[at]>='A'&&html[at]<='Z')))return 0;
            char quote=0;int ended=0;
            while(at<to){char c=html[at++];if(quote){if(c==quote)quote=0;}else if(c=='\''||c=='"')quote=c;else if(c=='>'){ended=1;break;}}
            if(!ended||quote)return 0;from=at;
        } else {uint32_t cp;if(kl_core_utf8_next(html,to,&from,&cp)||!white(cp))return 0;}
    }
    return 1;
}
static int source_scalar(const char *html,size_t to,size_t *at,uint32_t *cp) {
    size_t begin=*at;
    if(begin>=to)return -1;
    if(html[begin]!='&')return kl_core_utf8_next(html,to,at,cp);
    size_t end=begin+1;while(end<to&&end-begin<32&&html[end]!=';')end++;
    if(end>=to||html[end]!=';')return -1;
    if(begin+2<end&&html[begin+1]=='#') {
        size_t p=begin+2;unsigned base=10;uint32_t value=0;
        if(html[p]=='x'||html[p]=='X'){base=16;p++;}if(p>=end)return -1;
        for(;p<end;p++){unsigned char c=(unsigned char)html[p];unsigned digit;
            if(c>='0'&&c<='9')digit=c-'0';else if(base==16&&c>='a'&&c<='f')digit=c-'a'+10;else if(base==16&&c>='A'&&c<='F')digit=c-'A'+10;else return -1;
            if(value>(0x10ffffu-digit)/base)return -1;value=value*base+digit;}
        if(!value||value>0x10ffff||(value>=0xd800&&value<=0xdfff))return -1;*cp=value;
    } else {
        static const struct {const char *name;uint32_t value;} names[]={
            {"amp",38},{"lt",60},{"gt",62},{"quot",34},{"apos",39},{"nbsp",0xa0},{"ensp",0x2002},{"emsp",0x2003},
            {"ndash",0x2013},{"mdash",0x2014},{"lsquo",0x2018},{"rsquo",0x2019},{"ldquo",0x201c},{"rdquo",0x201d},
            {"hellip",0x2026},{"copy",0xa9},{"reg",0xae},{"trade",0x2122},{"times",0xd7},{"divide",0xf7},{"bull",0x2022},{"middot",0xb7}};
        int found=0;for(size_t i=0;i<sizeof(names)/sizeof(names[0]);i++)if(strlen(names[i].name)==end-begin-1&&!memcmp(html+begin+1,names[i].name,end-begin-1)){*cp=names[i].value;found=1;break;}
        if(!found)return -1;
    }
    *at=end+1;return 0;
}
static int unit_source(const char *html,size_t length,const kl_core_document_unit *u,uint32_t cp) {
    if(u->source>=u->end||u->end>length)return 0;
    size_t at=u->source;uint32_t actual;
    if(cp!=' ')return !source_scalar(html,u->end,&at,&actual)&&at==u->end&&actual==cp;
    /* A collapsed blank may straddle inline markup. Only blank decoded content
       is allowed; a hidden nonblank inside the original span is not selected. */
    while(at<u->end) {
        if(html[at]=='<') {
            size_t end=at+1;char quote=0;while(end<u->end){char c=html[end++];if(quote){if(c==quote)quote=0;}else if(c=='\''||c=='"')quote=c;else if(c=='>')break;}
            if(!markup_gap(html,length,at,end))return 0;at=end;
        } else if(source_scalar(html,u->end,&at,&actual)||(actual!=' '&&actual!='\t'&&actual!='\n'&&actual!='\r'&&actual!='\f'))return 0;
    }
    return 1;
}
static int note_icon_source(const kl_core_document *d,const char *html,size_t length,const kl_core_document_unit *u,uint32_t cp){
    /* The EPUB parser emits exactly one 注 for an img inside a noteref. Its
       original tag has a real source span; never generalize this to images or
       arbitrary generated text. Keep the source-width and roundtrip checks. */
    if(cp!=0x6ce8||u->source>=u->end||u->end>length||u->end-u->source<5||memcmp(html+u->source,"<img",4)||
       (html[u->source+4]!=' '&&html[u->source+4]!='\t'&&html[u->source+4]!='\n'&&html[u->source+4]!='\r'&&html[u->source+4]!='/'&&html[u->source+4]!='>')||
       !markup_gap(html,length,u->source,u->end))return 0;
    if(kl_core_document_note_image_at(d,u->text))return 1;
    for(size_t i=0;i<d->resource_count;i++){
        const kl_core_document_resource *r=&d->resources[i];
        if(r->kind==KL_CORE_RESOURCE_NOTEREF&&r->start==u->text&&r->end==u->text+3)return 1;
    }
    return 0;
}
static int export_failed(kl_core_selection_export_error *error,kl_core_selection_export_error reason){if(error)*error=reason;return -1;}
static int literal_gap(const char *source,size_t length,size_t from,size_t to){
    if(from>to||to>length)return 0;
    while(from<to){uint32_t cp;if(kl_core_utf8_next(source,to,&from,&cp)||
        (!white(cp)&&cp!=1&&cp!=14&&cp!=15))return 0;}
    return 1;
}
static int literal_unit(const char *source,size_t length,const kl_core_document_unit *unit,uint32_t cp){
    if(unit->source>=unit->end||unit->end>length)return 0;
    if(white(cp)&&literal_gap(source,length,unit->source,unit->end))return 1;
    size_t at=unit->source;uint32_t actual;
    return !kl_core_utf8_next(source,unit->end,&at,&actual)&&at==unit->end&&actual==cp;
}
typedef enum { WEB_SELECTION,NATIVE_SELECTION,NATIVE_UNDERLINE } selection_protocol;
static kl_core_selection_export_error epub_selection_bounds(const kl_core_document *d,const kl_core_cht2s_anchor *anchors,
    size_t first,size_t end,uint32_t *start,uint32_t *finish){
    *start=anchors[first].start;*finish=anchors[end-1].end;
    if(!*start||*finish<=*start||*finish-1>d->source_utf16_length)return KL_CORE_SELECTION_EXPORT_RANGE;
    uint32_t prior=*start;
    uint16_t group=anchors[first].group;
    for(size_t i=first;i<end;i++){
        if(d->text[d->units[i].text]=='\n')continue;
        const kl_core_cht2s_anchor *point=&anchors[i];
        if(point->group!=group||point->start<prior||point->end<=point->start)return KL_CORE_SELECTION_EXPORT_SOURCE;
        prior=point->end;
    }
    return KL_CORE_SELECTION_EXPORT_OK;
}
static int selection_export(const kl_core_document *d,const char *html,size_t html_length,size_t from,size_t to,
    char quote[KL_CORE_SELECTION_QUOTE_BYTES],char range[KL_CORE_SELECTION_RANGE_BYTES],kl_core_selection_export_error *error,selection_protocol native,int literal) {
    if(error)*error=KL_CORE_SELECTION_EXPORT_OK;
    if(!quote||!range)return export_failed(error,KL_CORE_SELECTION_EXPORT_INPUT);quote[0]=range[0]=0;
    if(!d||!d->text||!d->units||!html||html_length!=d->html_length)return export_failed(error,KL_CORE_SELECTION_EXPORT_INPUT);
    if((d->warnings&KL_CORE_DOC_UNSUPPORTED)||
       (native?((!literal&&d->source_reordered)||(d->warnings&KL_CORE_DOC_MARKUP_RECOVERED)):!d->cloud_supported))
        return export_failed(error,KL_CORE_SELECTION_EXPORT_DOCUMENT);
    if(trim(d->text,d->length,&from,&to)||to-from>=KL_CORE_SELECTION_QUOTE_BYTES)return export_failed(error,KL_CORE_SELECTION_EXPORT_BOUNDARY);
    /* UNKNOWN_ENTITY is a chapter warning. Only selected source units must
       decode exactly; an unselected entity cannot invalidate their mapping. */
    for(size_t i=0;i<d->resource_count;i++)if(overlaps(from,to,d->resources[i].start,d->resources[i].end)) {
        const kl_core_document_resource *r=&d->resources[i];
        if(r->kind==KL_CORE_RESOURCE_LINK||r->kind==KL_CORE_RESOURCE_TEXT_NOTE)continue;
        if(r->kind!=KL_CORE_RESOURCE_NOTEREF||from>r->start||to<r->end)return export_failed(error,KL_CORE_SELECTION_EXPORT_RESOURCE);
        /* Keep the original label and its exact UTF-16 source span in the
           quote. The strict unit/source roundtrip below still rejects icons
           or generated labels that cannot be mapped without guessing. */
    }
    for(size_t i=0;i<d->block_count;i++)if(d->blocks[i].kind==KL_CORE_BLOCK_NOTE&&overlaps(from,to,d->blocks[i].start,d->blocks[i].end))return export_failed(error,KL_CORE_SELECTION_EXPORT_NOTE);
    size_t first=unit_at(d,from),end=unit_at(d,to);
    if(first==d->unit_count||d->units[first].text!=from||(to<d->length&&(end==d->unit_count||d->units[end].text!=to))||first>=end)return export_failed(error,KL_CORE_SELECTION_EXPORT_BOUNDARY);
    if(!native){
        if(d->units[first].cloud>=KL_CORE_CLOUD_UNSUPPORTED||d->units[end-1].cloud>=KL_CORE_CLOUD_UNSUPPORTED)return export_failed(error,KL_CORE_SELECTION_EXPORT_DOCUMENT);
        if(first&&d->units[first-1].cloud==d->units[first].cloud)return export_failed(error,KL_CORE_SELECTION_EXPORT_GROUP);
        if(end<d->unit_count&&d->units[end].cloud==d->units[end-1].cloud)return export_failed(error,KL_CORE_SELECTION_EXPORT_GROUP);
    }else if((first&&d->units[first-1].end<=html_length&&d->units[first-1].end>d->units[first].source)||
             (end<d->unit_count&&d->units[end].source<d->units[end-1].end))
        return export_failed(error,KL_CORE_SELECTION_EXPORT_GROUP);
    int (*gap)(const char *,size_t,size_t,size_t)=literal?literal_gap:markup_gap;
    int note_image=0;
    uint64_t cloud_end=0;uint32_t group=KL_CORE_CLOUD_SKIP;size_t previous=SIZE_MAX;
    for(size_t i=first;i<end;i++) {
        const kl_core_document_unit *u=&d->units[i];size_t at=u->text;uint32_t cp;
        if(kl_core_utf8_next(d->text,d->length,&at,&cp)||at!=(i+1<d->unit_count?d->units[i+1].text:d->length))return export_failed(error,KL_CORE_SELECTION_EXPORT_BOUNDARY);
        if(native?(white(cp)&&gap(html,html_length,u->source,u->end)):u->cloud==KL_CORE_CLOUD_SKIP){
            if(!white(cp))return export_failed(error,KL_CORE_SELECTION_EXPORT_SOURCE);
            continue;
        }
        if(!native&&u->cloud>=KL_CORE_CLOUD_UNSUPPORTED)return export_failed(error,KL_CORE_SELECTION_EXPORT_DOCUMENT);
        if(previous!=SIZE_MAX&&!gap(html,html_length,d->units[previous].end,u->source))return export_failed(error,KL_CORE_SELECTION_EXPORT_SOURCE);
        int exact=literal?literal_unit(html,html_length,u,cp):unit_source(html,html_length,u,cp);
        if(!literal&&!exact&&note_icon_source(d,html,html_length,u,cp)){note_image=1;exact=1;}
        uint32_t width;if(!exact||source_width(html,html_length,u->source,u->end,&width))return export_failed(error,KL_CORE_SELECTION_EXPORT_SOURCE);
        if(native){previous=i;continue;}
        if(u->cloud!=group){if(previous!=SIZE_MAX&&u->cloud<cloud_end)return export_failed(error,KL_CORE_SELECTION_EXPORT_RANGE);group=u->cloud;cloud_end=group;}
        cloud_end+=width;if(cloud_end>=KL_CORE_CLOUD_UNSUPPORTED||cloud_end>d->source_utf16_length)return export_failed(error,KL_CORE_SELECTION_EXPORT_RANGE);previous=i;
    }
    uint32_t cloud_start=d->units[first].cloud;
    if(native){
        uint32_t selected_width;
        cloud_start=0;
        if(previous!=end-1||
           (d->units[first].source&&source_width(html,html_length,0,d->units[first].source,&cloud_start))||
           source_width(html,html_length,d->units[first].source,d->units[end-1].end,&selected_width))
            return export_failed(error,KL_CORE_SELECTION_EXPORT_RANGE);
        cloud_end=(uint64_t)cloud_start+selected_width;
        if(native==NATIVE_UNDERLINE&&!literal){
            kl_core_cht2s_anchor *anchors=kl_core_document_epub_annotation_anchors(d,html,html_length);
            uint32_t start,finish;
            int mapped=anchors&&!epub_selection_bounds(d,anchors,first,end,&start,&finish);
            free(anchors);
            if(mapped){
                cloud_start=start-1;
                cloud_end=finish-1;
            }else if(d->mark_shift_count){
                cloud_start=kl_core_document_epub_mark_offset(d,cloud_start);
                cloud_end=(uint64_t)kl_core_document_epub_mark_offset(d,(uint32_t)cloud_end-1)+1;
            }
        }
    }
    if(cloud_end<=cloud_start)return export_failed(error,KL_CORE_SELECTION_EXPORT_RANGE);
    /* Simulate the strict cloud path of kl_core_annotation_locate, then require the
       exact normalized text endpoints (never its unique-quote fallback). */
    if(!native){
        size_t mapped_from=SIZE_MAX,mapped_to=SIZE_MAX;
        for(size_t i=0;i<d->unit_count;i++){
            const kl_core_document_unit *u=&d->units[i];if(u->cloud>=KL_CORE_CLOUD_UNSUPPORTED)continue;
            if(u->cloud==cloud_start&&mapped_from==SIZE_MAX)mapped_from=u->text;
            if(u->cloud>=cloud_end){mapped_to=u->text;break;}
        }
        if(mapped_to==SIZE_MAX)mapped_to=d->length;
        if(mapped_from==SIZE_MAX||trim(d->text,d->length,&mapped_from,&mapped_to)||mapped_from!=from||mapped_to!=to)return export_failed(error,KL_CORE_SELECTION_EXPORT_ROUNDTRIP);
    }
    int n=snprintf(range,KL_CORE_SELECTION_RANGE_BYTES,"%u-%u",cloud_start,(unsigned)cloud_end);
    if(n<0||n>=KL_CORE_SELECTION_RANGE_BYTES){range[0]=0;return export_failed(error,KL_CORE_SELECTION_EXPORT_RANGE);}
    if(native==NATIVE_UNDERLINE&&note_image){
        if(kl_core_document_native_review_excerpt(d,from,to,quote,KL_CORE_SELECTION_QUOTE_BYTES)){
            quote[0]=range[0]=0;return export_failed(error,KL_CORE_SELECTION_EXPORT_RANGE);
        }
    }else{memcpy(quote,d->text+from,to-from);quote[to-from]=0;}
    return 0;
}
int kl_core_selection_export_checked(const kl_core_document *d,const char *html,size_t html_length,size_t from,size_t to,char quote[KL_CORE_SELECTION_QUOTE_BYTES],char range[KL_CORE_SELECTION_RANGE_BYTES],kl_core_selection_export_error *error){
    return selection_export(d,html,html_length,from,to,quote,range,error,WEB_SELECTION,0);
}
int kl_core_selection_export_native(const kl_core_document *d,const char *html,size_t html_length,size_t from,size_t to,char quote[KL_CORE_SELECTION_QUOTE_BYTES],char range[KL_CORE_SELECTION_RANGE_BYTES]){
    return selection_export(d,html,html_length,from,to,quote,range,NULL,NATIVE_SELECTION,0);
}
int kl_core_selection_export(const kl_core_document *d,const char *html,size_t html_length,size_t from,size_t to,char quote[KL_CORE_SELECTION_QUOTE_BYTES],char range[KL_CORE_SELECTION_RANGE_BYTES]){
    return kl_core_selection_export_checked(d,html,html_length,from,to,quote,range,NULL);
}
int kl_core_selection_export_native_underline(const kl_core_document *d,const char *source,size_t length,
    int literal,size_t from,size_t to,char quote[KL_CORE_SELECTION_QUOTE_BYTES],char range[KL_CORE_SELECTION_RANGE_BYTES],
    kl_core_selection_export_error *error){
    if(selection_export(d,source,length,from,to,quote,range,error,NATIVE_UNDERLINE,literal))return -1;
    char *write=quote;
    for(const char *read=quote;*read;read++)if(*read!='\r'&&*read!='\n')*write++=*read;
    *write=0;
    return 0;
}
int kl_core_selection_export_styled_epub_underline(const kl_core_document *d,size_t from,size_t to,
    char quote[KL_CORE_SELECTION_QUOTE_BYTES],char range[KL_CORE_SELECTION_RANGE_BYTES],int *mode,kl_core_selection_export_error *error){
    if(error)*error=KL_CORE_SELECTION_EXPORT_OK;
    if(mode)*mode=KL_CORE_MARK_NO_TRANSLATION;
    if(!quote||!range)return export_failed(error,KL_CORE_SELECTION_EXPORT_INPUT);
    quote[0]=range[0]=0;
    if(!d||!d->cht2s_anchors||d->source_reordered)return export_failed(error,KL_CORE_SELECTION_EXPORT_DOCUMENT);
    if(trim(d->text,d->length,&from,&to)||to-from>=KL_CORE_SELECTION_QUOTE_BYTES)return export_failed(error,KL_CORE_SELECTION_EXPORT_BOUNDARY);
    for(size_t i=0;i<d->resource_count;i++)if(d->resources[i].kind!=KL_CORE_RESOURCE_LINK&&d->resources[i].kind!=KL_CORE_RESOURCE_TEXT_NOTE&&
        overlaps(from,to,d->resources[i].start,d->resources[i].end))return export_failed(error,KL_CORE_SELECTION_EXPORT_RESOURCE);
    for(size_t i=0;i<d->block_count;i++)if(d->blocks[i].kind==KL_CORE_BLOCK_NOTE&&
        overlaps(from,to,d->blocks[i].start,d->blocks[i].end))return export_failed(error,KL_CORE_SELECTION_EXPORT_NOTE);
    size_t first=unit_at(d,from),end=unit_at(d,to);
    if(first>=end||d->units[first].text!=from||(end<d->unit_count&&d->units[end].text!=to))
        return export_failed(error,KL_CORE_SELECTION_EXPORT_BOUNDARY);
    uint32_t start,finish;
    kl_core_selection_export_error bound_error=epub_selection_bounds(d,d->cht2s_anchors,first,end,&start,&finish);
    if(bound_error!=KL_CORE_SELECTION_EXPORT_OK)return export_failed(error,bound_error);
    snprintf(range,KL_CORE_SELECTION_RANGE_BYTES,"%u-%u",start-1,finish-1);
    char *write=quote;
    for(size_t at=from;at<to;at++)if(d->text[at]!='\r'&&d->text[at]!='\n')*write++=d->text[at];
    *write=0;
    if(mode){
        /* CSSMap scans the unfiltered selection, including a hidden variant
           that falls between the two painted endpoints. */
        size_t lo=0,hi=d->cht2s_style_count;
        while(lo<hi){size_t mid=lo+(hi-lo)/2;if(d->cht2s_styles[mid].end<start)lo=mid+1;else hi=mid;}
        if(lo<d->cht2s_style_count&&d->cht2s_styles[lo].start<finish-1)*mode=d->cht2s_styles[lo].mode;
    }
    return 0;
}
