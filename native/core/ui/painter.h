#ifndef KL_CORE_UI_PAINTER_H
#define KL_CORE_UI_PAINTER_H
#include "chrome.h"
#include "icon_sample.h"
#include <stdlib.h>
#include <string.h>
typedef struct { uint8_t *c; int w,h,s; kl_core_font *font; } painter;
static inline void fill(painter *p,kl_core_ui_box b,uint8_t gray) {
    int x=b.x<0?0:b.x,y=b.y<0?0:b.y,right=b.x+b.w,bottom=b.y+b.h;
    if(right>p->w)right=p->w;if(bottom>p->h)bottom=p->h;
    if(x>=right || y>=bottom)return;
    for(;y<bottom;y++)memset(p->c+(size_t)y*p->s+x,gray,(size_t)(right-x));
}
static inline void stroke(painter *p,int x0,int y0,int x1,int y1,uint8_t gray,int thickness) {
    int dx=abs(x1-x0),sx=x0<x1?1:-1,dy=-abs(y1-y0),sy=y0<y1?1:-1,err=dx+dy;
    for(;;) {fill(p,(kl_core_ui_box){x0-thickness/2,y0-thickness/2,thickness,thickness},gray);if(x0==x1&&y0==y1)break;int e=2*err;if(e>=dy){err+=dy;x0+=sx;}if(e<=dx){err+=dx;y0+=sy;}}
}
static inline void rounded(painter *p,kl_core_ui_box b,int radius,uint8_t gray) {
    if(b.w<=0||b.h<=0)return;
    if(radius>b.w/2)radius=b.w/2;if(radius>b.h/2)radius=b.h/2;
    for(int y=0;y<b.h;y++) {
        int cy=y<b.h-1-y?y:b.h-1-y;
        if(cy>=radius||radius<1){fill(p,(kl_core_ui_box){b.x,b.y+y,b.w,1},gray);continue;}
        fill(p,(kl_core_ui_box){b.x+radius,b.y+y,b.w-2*radius,1},gray);
        for(int x=0;x<radius;x++){
            unsigned alpha=kl_core_ui_corner_alpha(radius,x,cy);if(!alpha)continue;
            for(int side=0;side<2;side++){
                int px=b.x+(side?b.w-1-x:x),py=b.y+y;if(px<0||py<0||px>=p->w||py>=p->h)continue;
                uint8_t *pixel=p->c+(size_t)py*p->s+px;*pixel=(uint8_t)((*pixel*(255-alpha)+gray*alpha+127)/255);
            }
        }
    }
}
static inline void outline(painter *p,kl_core_ui_box b,int radius,uint8_t gray) {
    rounded(p,b,radius,gray);rounded(p,(kl_core_ui_box){b.x+2,b.y+2,b.w-4,b.h-4},radius>2?radius-2:0,255);
}
static inline int label(painter *p,kl_core_ui_box b,const char *s,int centered,uint8_t gray) {
    /* Only an explicitly reversed label uses white. Keep grayscale for
       glyph coverage, photos and control backgrounds, not foreground text. */
    gray = gray == 255 ? 255 : 0;
    if(!s)return 0;size_t at=0,len=strlen(s);uint32_t cp;int width=0;
    while(at<len){if(kl_core_utf8_next(s,len,&at,&cp))return -1;int advance=kl_core_font_advance(p->font,cp);if(advance<0)return -1;if(width+advance>b.w)break;width+=advance;}
    size_t end=at; /* Drawing also clips a final overwide glyph below. */
    int x=b.x+(centered?(b.w-width)/2:0),baseline=b.y+(b.h-kl_core_font_height(p->font))/2+kl_core_font_ascender(p->font);at=0;
    while(at<end){if(kl_core_utf8_next(s,len,&at,&cp))return -1;int advance=kl_core_font_advance(p->font,cp);if(x+advance>b.x+b.w)break;if(kl_core_font_draw_gray(p->font,cp,p->c,p->w,p->h,p->s,x,baseline,gray)<0)return -1;x+=advance;}
    return 0;
}

static inline int wrapped(painter *p,kl_core_ui_box box,const char *text,int max_lines,uint8_t gray){
    size_t at=0,n=strlen(text?text:"");int line_height=kl_core_font_height(p->font)+kl_core_ui_unit(p->w,8);
    if(max_lines>box.h/line_height)max_lines=box.h/line_height;
    for(int line=0;line<max_lines&&at<n&&line_height<=box.h;line++){
        size_t begin=at,end=at;int width=0;uint32_t cp;
        while(at<n){size_t before=at;if(kl_core_utf8_next(text,n,&at,&cp))return -1;if(cp=='\r')continue;if(cp=='\n'){end=before;break;}int step=kl_core_font_advance(p->font,cp);if(step<0)return -1;if(width+step>box.w){at=before;break;}width+=step;end=at;}
        char row[4096];size_t len=end-begin;if(len>=sizeof(row))return -1;memcpy(row,text+begin,len);row[len]=0;
        if(line+1==max_lines&&at<n&&len>3){size_t cut=len;unsigned removed=0;while(cut&&removed<2){cut--;while(cut&&((unsigned char)row[cut]&0xc0)==0x80)cut--;removed++;}memcpy(row+cut,"…",4);}
        if(label(p,(kl_core_ui_box){box.x,box.y,box.w,line_height},row,0,gray))return -1;
        box.y+=line_height;box.h-=line_height;
    }return 0;
}

#endif
