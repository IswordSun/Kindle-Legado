// Portable, clipped grayscale drawing; shared by host tests and device backend.
#include "eink.h"
#include <string.h>
#include <stdlib.h>

uint8_t *kl_core_eink_page_ptr(const kl_core_eink *e, uint32_t page) {
    uint32_t stride = e->fb_stride ? e->fb_stride : e->line_length;
    uint32_t height=kl_core_eink_panel_height(e);
    if (!height || e->line_length < e->xres || !stride || stride > SIZE_MAX / height) return NULL;
    size_t bytes = (size_t)height * stride;
    if (!e->mm || !bytes || page >= e->page_count ||
        bytes > e->mapped_length || page > (e->mapped_length - bytes) / bytes) return NULL;
    return e->mm + (size_t)page * bytes;
}
uint8_t *kl_core_eink_draw_page(kl_core_eink *e) {
    if (!e->page_count) return NULL;
    if (e->render_buffer) return e->render_buffer;
    return kl_core_eink_page_ptr(e, (e->cur_page + 1) % e->page_count);
}
uint8_t *kl_core_eink_show_page(kl_core_eink *e) {
    return e->shown_buffer ? e->shown_buffer : kl_core_eink_page_ptr(e, e->cur_page);
}
int kl_core_eink_rgb_plane(kl_core_eink *e,unsigned plane){
    if(!plane){e->rgb_drawn=(kl_core_rect){0};return 0;}
    if(!e->rgb_enabled||!e->render_buffer||plane>3||!e->yres||e->xres>SIZE_MAX/sizeof(uint32_t)/e->yres)return -1;
    if(!e->rgb_buffer){
        e->rgb_buffer=malloc((size_t)e->xres*e->yres*sizeof(*e->rgb_buffer));
        if(!e->rgb_buffer)return -1;
    }
    unsigned shift=e->rgb_shift[plane-1];
    uint32_t left=e->xres,top=e->yres,right=0,bottom=0;
    for(uint32_t y=0;y<e->yres;y++){
        uint8_t *row=e->render_buffer+(size_t)y*e->line_length;
        uint32_t *pixels=e->rgb_buffer+(size_t)y*e->xres;
        for(uint32_t x=0;x<e->xres;x++){
            uint32_t value=(uint32_t)row[x]<<shift;
            if(plane==1)pixels[x]=e->gray_lut[0]|value;
            else pixels[x]|=value;
            if(plane==3){
                unsigned r=(pixels[x]>>e->rgb_shift[0])&255u,g=(pixels[x]>>e->rgb_shift[1])&255u,b=row[x];
                row[x]=(uint8_t)((77u*r+150u*g+29u*b+128)/256);
                if(r==g&&g==b)continue;
                if(x<left)left=x;if(x>=right)right=x+1;
                if(y<top)top=y;bottom=y+1;
            }
        }
    }
    if(right)e->rgb_drawn=(kl_core_rect){top,left,right-left,bottom-top};
    return 0;
}
int kl_core_eink_rgb_background(kl_core_eink *e,unsigned plane){
    if(!e->rgb_shown.width||plane<1||plane>3)return 0;
    const uint8_t *page=kl_core_eink_page_ptr(e,e->cur_page);
    if(!page||!e->render_buffer)return -1;
    unsigned channel=e->rgb_shift[plane-1]/8;
    for(uint32_t y=0;y<e->yres;y++){
        uint8_t *dest=e->render_buffer+(size_t)y*e->line_length;
        for(uint32_t x=0;x<e->xres;x++){
            uint32_t px,py;kl_core_eink_panel_point(e,x,y,&px,&py);
            dest[x]=page[(size_t)py*e->fb_stride+4u*px+channel];
        }
    }
    return 1;
}
/* A color transition can have the same luma on both sides. Compare the
   pending native pixel to the current mapped page inside the color rows. */
static int rgb_row(const kl_core_eink *e,uint32_t y){
    return (e->rgb_drawn.width&&y>=e->rgb_drawn.top&&y-e->rgb_drawn.top<e->rgb_drawn.height)||
           (e->rgb_shown.width&&y>=e->rgb_shown.top&&y-e->rgb_shown.top<e->rgb_shown.height);
}
static int row_equal(const kl_core_eink *e,const uint8_t *a,const uint8_t *b,
                     uint32_t y,uint32_t left,uint32_t width,int color){
    size_t offset=(size_t)y*e->line_length+left;
    if(!color)return !memcmp(a+offset,b+offset,width);
    const uint8_t *fb=kl_core_eink_page_ptr(e,e->cur_page);
    if(!fb)return 0;
    const uint32_t *rgb=e->rgb_buffer+(size_t)y*e->xres;
    if(e->rgb_drawn.width&&!e->orientation_flip&&!e->landscape)return !memcmp(fb+(size_t)y*e->fb_stride+4u*left,rgb+left,(size_t)width*4);
    for(uint32_t x=left;x<left+width;x++){
        uint32_t shown,px,py;kl_core_eink_panel_point(e,x,y,&px,&py);
        memcpy(&shown,fb+(size_t)py*e->fb_stride+4u*px,sizeof(shown));
        uint32_t target=e->rgb_drawn.width?rgb[x]:e->gray_lut[b[(size_t)y*e->line_length+x]];
        if(shown!=target)return 0;
    }
    return 1;
}
int kl_core_eink_damage_area(kl_core_eink *e,kl_core_rect area,kl_core_rect *r,size_t *changed) {
    if(!e || !r || !changed || !e->xres || !e->yres)return -1;
    if(area.left>=e->xres || area.top>=e->yres || !area.width || !area.height)return -1;
    if(area.width>e->xres-area.left)area.width=e->xres-area.left;
    if(area.height>e->yres-area.top)area.height=e->yres-area.top;
    const uint8_t *a=kl_core_eink_show_page(e),*b=kl_core_eink_draw_page(e);
    if(!a || !b)return -1;
    uint32_t left=e->xres,top=e->yres,right=0,bottom=0;*changed=0;
    for(uint32_t y=area.top;y<area.top+area.height;y++) {
        int color=rgb_row(e,y);
        if(row_equal(e,a,b,y,area.left,area.width,color))continue;
        uint32_t row_left=area.left, row_right=area.left+area.width;
        if(!color) {
            const uint8_t *old=a+(size_t)y*e->line_length, *drawn=b+(size_t)y*e->line_length;
            while(old[row_left]==drawn[row_left])row_left++;
            while(old[row_right-1]==drawn[row_right-1])row_right--;
            size_t row_changes=0;
            for(uint32_t x=row_left;x<row_right;x++)row_changes+=old[x]!=drawn[x];
            *changed+=row_changes;
        } else {
            row_left=e->xres;row_right=0;
            for(uint32_t x=area.left;x<area.left+area.width;x++)if(!row_equal(e,a,b,y,x,1,1)) {
                (*changed)++;
                if(x<row_left)row_left=x;
                row_right=x+1;
            }
        }
        if(row_left<left)left=row_left;
        if(row_right>right)right=row_right;
        if(y<top)top=y;
        bottom=y+1;
    }
    *r=*changed?(kl_core_rect){top,left,right-left,bottom-top}:(kl_core_rect){0};
    return *changed?1:0;
}
int kl_core_eink_damage(kl_core_eink *e,kl_core_rect *r,size_t *changed) {
    if(!e)return -1;
    return kl_core_eink_damage_area(e,(kl_core_rect){0,0,e->xres,e->yres},r,changed);
}
int kl_core_eink_damage_page(kl_core_eink *e,uint32_t top,uint32_t bottom,kl_core_eink_page_damage *damage) {
    if(!e||!damage||top>=bottom||bottom>e->yres)return -1;
    *damage=(kl_core_eink_page_damage){0};
    kl_core_eink_change *regions[]={&damage->header,&damage->body,&damage->footer};
    const uint32_t boundaries[]={0,top,bottom,e->yres};
    uint32_t left=e->xres,right=0,first=e->yres,last=0;
    for(unsigned i=0;i<3;i++) {
        uint32_t y=boundaries[i],height=boundaries[i+1]-y;
        if(!height)continue;
        kl_core_eink_change *part=regions[i];
        int rc=kl_core_eink_damage_area(e,(kl_core_rect){y,0,e->xres,height},&part->rect,&part->pixels);
        if(rc<0)return -1;
        if(!rc)continue;
        kl_core_rect r=part->rect;
        if(r.left<left)left=r.left;
        if(r.left+r.width>right)right=r.left+r.width;
        if(r.top<first)first=r.top;
        last=r.top+r.height;
        damage->full.pixels+=part->pixels;
    }
    if(!damage->full.pixels)return 0;
    damage->full.rect=(kl_core_rect){first,left,right-left,last-first};
    return 1;
}
int kl_core_eink_damage_bands(kl_core_eink *e,kl_core_rect rects[KL_CORE_EINK_DAMAGE_BANDS]) {
    if(!e || !rects || !e->xres || !e->yres)return -1;
    const uint8_t *a=kl_core_eink_show_page(e),*b=kl_core_eink_draw_page(e);
    if(!a || !b)return -1;
    int count=0;
    for(uint32_t y=0;y<e->yres;y++) {
        int color=rgb_row(e,y);
        if(row_equal(e,a,b,y,0,e->xres,color))continue;
        uint32_t left=0,right=e->xres;
        while(row_equal(e,a,b,y,left,1,color))left++;
        while(row_equal(e,a,b,y,right-1,1,color))right--;
        if(!count || (count<KL_CORE_EINK_DAMAGE_BANDS && y>rects[count-1].top+rects[count-1].height+24))
            rects[count++]=(kl_core_rect){y,left,right-left,1};
        else {
            kl_core_rect *r=&rects[count-1];uint32_t end=r->left+r->width;
            if(left<r->left)r->left=left;if(right>end)end=right;
            r->width=end-r->left;r->height=y+1-r->top;
        }
    }
    for(int i=0;i<count;i++) {
        kl_core_rect *r=&rects[i];uint32_t right=r->left+r->width,bottom=r->top+r->height;
        r->left=r->left>4?r->left-4:0;r->top=r->top>4?r->top-4:0;
        right=e->xres-right>4?right+4:e->xres;bottom=e->yres-bottom>4?bottom+4:e->yres;
        r->width=right-r->left;r->height=bottom-r->top;
    }
    return count;
}
static int clip(kl_core_eink *e, kl_core_rect *r) {
    if (r->left >= e->xres || r->top >= e->yres || !r->width || !r->height) return 0;
    if (r->width > e->xres - r->left) r->width = e->xres - r->left;
    if (r->height > e->yres - r->top) r->height = e->yres - r->top;
    return 1;
}
void kl_core_eink_fill(kl_core_eink *e, kl_core_rect r, uint8_t gray) {
    uint8_t *p = kl_core_eink_draw_page(e);
    if (!p || !clip(e, &r)) return;
    for (uint32_t y = 0; y < r.height; y++)
        memset(p + (size_t)(r.top + y) * e->line_length + r.left, gray, r.width);
}
void kl_core_eink_clear(kl_core_eink *e, uint8_t gray) {
    kl_core_eink_fill(e, (kl_core_rect){0, 0, e->xres, e->yres}, gray);
}
void kl_core_eink_blit8(kl_core_eink *e, kl_core_rect dst, const uint8_t *src, size_t src_len, uint32_t src_w) {
    uint8_t *p = kl_core_eink_draw_page(e);
    if (!p || !src || !src_w || !clip(e, &dst)) return;
    /* Consume complete rows only; division avoids a size multiplication overflow. */
    size_t rows = src_len / src_w;
    if (rows < dst.height) dst.height = (uint32_t)rows;
    if (dst.width > src_w) dst.width = src_w;
    for (uint32_t y = 0; y < dst.height; y++)
        memcpy(p + (size_t)(dst.top + y) * e->line_length + dst.left,
               src + (size_t)y * src_w, dst.width);
}
void kl_core_eink_rect(kl_core_eink *e, kl_core_rect r, uint8_t gray, uint32_t t) {
    if (!t || !r.width || !r.height) return;
    if (t >= r.width || t >= r.height || t >= (r.width + 1ull) / 2 || t >= (r.height + 1ull) / 2) {
        kl_core_eink_fill(e, r, gray);
        return;
    }
    // Avoid overflow of offscreen edge positions; clip only at the fill boundary.
    uint64_t right = (uint64_t)r.left + r.width - t;
    uint64_t bottom = (uint64_t)r.top + r.height - t;
    uint64_t middle = (uint64_t)r.top + t;
    kl_core_eink_fill(e, (kl_core_rect){r.top, r.left, r.width, t}, gray);
    if (bottom <= UINT32_MAX)
        kl_core_eink_fill(e, (kl_core_rect){(uint32_t)bottom, r.left, r.width, t}, gray);
    if (middle <= UINT32_MAX) {
        kl_core_eink_fill(e, (kl_core_rect){(uint32_t)middle, r.left, t, r.height - 2*t}, gray);
        if (right <= UINT32_MAX)
            kl_core_eink_fill(e, (kl_core_rect){(uint32_t)middle, (uint32_t)right, t, r.height - 2*t}, gray);
    }
}
