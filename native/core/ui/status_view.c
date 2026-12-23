#include "reader_chrome.h"
#include "ui/painter.h"
#include <math.h>
#include <stdio.h>
#include <limits.h>
static int text_bounds(kl_core_font *font,const char *text,int *left,int *top,int *right,int *bottom){
    int x=0;*left=*top=INT_MAX;*right=*bottom=INT_MIN;
    size_t at=0,length=strlen(text);uint32_t cp;
    while(at<length){
        if(kl_core_utf8_next(text,length,&at,&cp))return -1;
        int l,t,w,h,a=kl_core_font_advance(font,cp);
        if(a<0||kl_core_font_bounds(font,cp,&l,&t,&w,&h))return -1;
        if(w&&h){if(x+l<*left)*left=x+l;if(t<*top)*top=t;if(x+l+w>*right)*right=x+l+w;if(t+h>*bottom)*bottom=t+h;}
        x+=a;
    }
    return *left==INT_MAX?-1:0;
}
static double wifi_distance(double dx,double dy,double outer,int bands){
    double distance=1000,r=sqrt(dx*dx+dy*dy);
    for(int band=1;band<=bands;band++){
        double radius=outer*band/3,d;
        if(dy<=0&&fabs(dx)<=-dy)d=fabs(r-radius);
        else{double cap=radius*0.7071067811865476,ex=fabs(dx)-cap,ey=dy+cap;d=sqrt(ex*ex+ey*ey);}
        if(d<distance)distance=d;
    }
    return distance;
}
static unsigned wifi_coverage(int row,int col,int size,int bands){
    double cx=size/2.0,cy=size*0.8,half=size*0.05,dot=size*0.075;
    if(half<0.8)half=0.8;if(dot<1.0)dot=1.0;
    double outer=(cx-half-1)*1.4142135623730951;
    unsigned hits=0;
    for(int sy=0;sy<4;sy++)for(int sx=0;sx<4;sx++){
        double dx=col+(sx+0.5)/4-cx,dy=row+(sy+0.5)/4-cy;
        if(dx*dx+dy*dy<=dot*dot||wifi_distance(dx,dy,outer,bands)<=half)hits++;
    }
    return hits;
}
static void wifi_icon(painter *p, int x, int center2, int size, int state) {
    enum { WIFI_CACHE_MAX = 64 };
    int bands = state == 1 || state == 2 ? 3 : state == 3 ? 2 : state == 4 ? 1 : 0;
    static _Thread_local struct {
        int size, bands, first, last;
        uint8_t coverage[WIFI_CACHE_MAX * WIFI_CACHE_MAX];
    } mask;
    int cached = size > 0 && size <= WIFI_CACHE_MAX;
    if (cached && (mask.size != size || mask.bands != bands)) {
        mask.first = size;
        mask.last = -1;
        for (int row = 0; row < size; row++) {
            for (int col = 0; col < size; col++) {
                unsigned hits = wifi_coverage(row, col, size, bands);
                mask.coverage[row * size + col] = (uint8_t)hits;
                if (!hits) continue;
                if (row < mask.first) mask.first = row;
                mask.last = row;
            }
        }
        mask.size = size;
        mask.bands = bands;
    }
    /* The smaller arc sets use fewer rows. Center their ink on the battery outline. */
    int y = (center2 - (size - 1)) / 2;
    if (cached && mask.first <= mask.last)
        y = (center2 - mask.first - mask.last) / 2;
    for (int row = 0; row < size; row++) {
        for (int col = 0; col < size; col++) {
            unsigned hits = cached ? mask.coverage[row * size + col] : wifi_coverage(row, col, size, bands);
            int px = x + col, py = y + row;
            if (!hits || px < 0 || py < 0 || px >= p->w || py >= p->h) continue;
            uint8_t *v = p->c + (size_t)py * p->s + px;
            *v = (uint8_t)((16 - hits) * (*v) / 16);
        }
    }
    if (state == 1) {
        int top = (center2 - (size - 1)) / 2;
        stroke(p, x + 2, top + 2, x + size - 2, top + size - 2, 0, 2);
    }
}
static void bluetooth_icon(painter *p,int x,int y,int size,int enabled){
    int left=x+size/5,middle=x+size/2,right=x+size*4/5,top=y+1,bottom=y+size-1;
    int t=2;
    stroke(p,middle,top,middle,bottom,0,t);stroke(p,middle,top,right,y+size/4,0,t);
    stroke(p,right,y+size/4,left,y+size*3/4,0,t);stroke(p,left,y+size/4,right,y+size*3/4,0,t);
    stroke(p,right,y+size*3/4,middle,bottom,0,t);
    if(!enabled)stroke(p,left,top,right,bottom,0,1);
}
static int status_width(const kl_core_device_status *s,kl_core_font *font,int w,int *nl,int *nt,int *nr,int *nb){
    char number[16];if(s->battery>=0)snprintf(number,sizeof(number),"%d%%",s->battery);else snprintf(number,sizeof(number),"—");
    if(text_bounds(font,number,nl,nt,nr,nb))return -1;
    int unit=kl_core_ui_unit(w,30),gap=kl_core_ui_unit(w,12);
    return unit+gap+kl_core_ui_unit(w,38)+gap+*nr-*nl+(s->bluetooth>=0?unit+gap:0);
}
static int render_at(const kl_core_device_status *s,kl_core_font *font,uint8_t *canvas,int w,int h,int stride,int center,int right,unsigned px){
    if(!s||!font||!canvas||w<400||h<600||stride<w||s->battery< -1||s->battery>100||s->charging< -1||s->charging>1||s->wifi< -1||s->wifi>4||s->bluetooth< -1||s->bluetooth>1)return -1;
    if(kl_core_font_size(font,kl_core_ui_text_size(w,px)))return -1;
    char number[16];if(s->battery>=0)snprintf(number,sizeof(number),"%d%%",s->battery);else snprintf(number,sizeof(number),"—");
    int nl,nt,nr,nb,width=status_width(s,font,w,&nl,&nt,&nr,&nb);if(width<0)return -1;
    int unit=kl_core_ui_unit(w,30),gap=kl_core_ui_unit(w,12),battery_w=kl_core_ui_unit(w,38);
    int left=w-right-width,top=center-unit/2;
    int ink_top=center-(nb-nt)/2,ink_bottom=ink_top+nb-nt;
    int clear_top=ink_top<top?ink_top:top,clear_bottom=ink_bottom>top+unit?ink_bottom:top+unit;
    painter p={canvas,w,h,stride,font};fill(&p,(kl_core_ui_box){left-gap,clear_top-3,width+gap,clear_bottom-clear_top+6},255);
    int bh=kl_core_ui_unit(w,21),by=top+(unit-bh)/2;
    wifi_icon(&p,left,2*by+bh-1,unit,s->wifi);left+=unit+gap;
    if(s->bluetooth>=0){bluetooth_icon(&p,left,top,unit,s->bluetooth);left+=unit+gap;}
    kl_core_ui_box b={left,by,battery_w,bh};outline(&p,b,kl_core_ui_unit(w,3),0);
    fill(&p,(kl_core_ui_box){left+battery_w,by+bh/3,3,bh/3},0);
    if(s->battery>0){int fillw=(battery_w-8)*s->battery/100;if(fillw<1)fillw=1;fill(&p,(kl_core_ui_box){left+4,by+4,fillw,bh-8},0);}
    if(s->charging==1){
        int cx=left+battery_w/2,mid=by+bh/2;
        fill(&p,(kl_core_ui_box){cx-4,by+3,9,bh-6},255);
        stroke(&p,cx+2,by+3,cx-3,mid,0,2);
        stroke(&p,cx-3,mid,cx+3,mid,0,2);
        stroke(&p,cx+3,mid,cx-2,by+bh-3,0,2);
    }
    int x=left+battery_w+gap-nl,baseline=center-(nt+nb)/2;
    size_t at=0,length=strlen(number);uint32_t cp;
    while(at<length){if(kl_core_utf8_next(number,length,&at,&cp))return -1;int advance=kl_core_font_draw(font,cp,canvas,w,h,stride,x,baseline);if(advance<0)return -1;x+=advance;}
    return 0;
}
int kl_reader_status_draw(const kl_core_device_status *status,kl_core_font *font,uint8_t *canvas,
                          int width,int height,int stride,int center,int right){
    unsigned previous=kl_core_font_current_size(font);
    int nl,nt,nr,nb;
    if(kl_core_font_size(font,kl_core_ui_text_size(width,24)))return -1;
    int used=status_width(status,font,width,&nl,&nt,&nr,&nb);
    int result=used<0?-1:render_at(status,font,canvas,width,height,stride,center,right,24);
    if(kl_core_font_size(font,previous)||result)return -1;
    return used+kl_core_ui_unit(width,12);
}
