// eink.c — mxcfb EPDC 实现（Voyage 实测参数）
#include "eink.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#include <time.h>

#include "mxcfb.h"
#define KL_CORE_UPD_PARTIAL 0
#define KL_CORE_UPD_FULL 1
#define KL_CORE_MTK_GCC16 14u
#define KL_CORE_MTK_GLRC16 15u

static uint32_t wf_to_ioctl(kl_core_driver driver,kl_core_waveform wf) {
    if(driver==KL_CORE_DRIVER_CLASSIC)return (uint32_t)wf;
    /* Pearl has no REAGL waveform. Its quality partial is GL16_FAST (6),
       with the original k51 SEND layout and its own 4-byte WAIT ioctl. */
    if(driver==KL_CORE_DRIVER_PEARL)return wf==KL_CORE_WF_REAGL?6:(uint32_t)wf;
    switch(wf){
        case KL_CORE_WF_INIT:return 0;
        case KL_CORE_WF_DU:return 1;
        case KL_CORE_WF_GC16:return 2;
        case KL_CORE_WF_REAGL:return 4;
        case KL_CORE_WF_A2:return 6;
        case KL_CORE_WF_GC16_FAST:return 257; /* AUTO: no GC16_FAST on newer EPDC */
    }
    return 2;
}

static uint32_t waveform_for(const kl_core_eink *e,kl_core_waveform wf) {
    kl_core_driver driver=e->driver;
    /* KOReader's per-driver dark waveforms. The framebuffer mode stays unchanged. */
    if(e->night_mode){
        if(wf==KL_CORE_WF_GC16||wf==KL_CORE_WF_INIT)
            return (driver==KL_CORE_DRIVER_REX||driver==KL_CORE_DRIVER_ZELDA||driver==KL_CORE_DRIVER_MTK)&&!e->night_legacy?8:2;
        if(wf==KL_CORE_WF_REAGL){
            if(driver==KL_CORE_DRIVER_CLASSIC)return 11; /* GL16_INV */
            if(driver==KL_CORE_DRIVER_PEARL)return 2; /* no inverse-specific waveform */
            return e->night_legacy?3:9; /* GL16_INV / GLKW16 */
        }
    }
    return wf_to_ioctl(driver,wf);
}

static uint64_t refresh_ms(void) {
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}
enum { WAIT_RETRY=-1, WAIT_MARKER_CONSUMED=-2 };
static int wait_update(kl_core_eink *e,uint32_t marker) {
    if(!marker)return 0;
    struct kl_core_mxcfb_marker m={marker,0};
    int rc=e->driver==KL_CORE_DRIVER_PEARL?ioctl(e->fd,KL_CORE_MXCFB_WAIT_PEARL,&marker):ioctl(e->fd,KL_CORE_MXCFB_WAIT_UPDATE,&m);
    if(rc<0){
        int consumed=e->driver==KL_CORE_DRIVER_PEARL&&errno==ETIMEDOUT;
        perror("mxcfb wait");
        return consumed?WAIT_MARKER_CONSUMED:WAIT_RETRY;
    }
    return 0;
}
static int drain_updates(kl_core_eink *e,const uint32_t *markers,unsigned count){
    unsigned remaining=0;
    for(unsigned i=0;i<count;i++){
        int result=wait_update(e,markers[i]);
        /* The original Pearl driver frees the marker on timeout. The next
           wait on that ID would report success without a completion. */
        if(result==WAIT_MARKER_CONSUMED)e->update_completion_lost=1;
        else if(result==WAIT_RETRY)e->pending_markers[remaining++]=markers[i];
    }
    e->pending_count=remaining;
    return remaining||e->update_completion_lost?-1:0;
}
int kl_core_eink_flush(kl_core_eink *e){
    if(!e)return -1;unsigned count=e->pending_count;uint64_t start=refresh_ms();
    int failed=drain_updates(e,e->pending_markers,count);
    if(count)printf("eink deferred drain markers=%u remaining=%u wait_ms=%llu failed=%d\n",count,e->pending_count,(unsigned long long)(refresh_ms()-start),failed!=0);
    return failed;
}
static int waveform_requires_full(const kl_core_eink *e,kl_core_waveform wf){
    return wf==KL_CORE_WF_REAGL&&(e->night_mode?
        (!e->night_legacy&&(e->driver==KL_CORE_DRIVER_REX||e->driver==KL_CORE_DRIVER_ZELDA||e->driver==KL_CORE_DRIVER_MTK)):
        e->driver==KL_CORE_DRIVER_CLASSIC);
}
static int intersects(kl_core_rect a,kl_core_rect b){
    return a.width&&a.height&&b.width&&b.height&&
        a.left<b.left+b.width&&b.left<a.left+a.width&&a.top<b.top+b.height&&b.top<a.top+a.height;
}
static int color_update(const kl_core_eink *e,kl_core_rect area){
    return e->rgb_enabled&&(intersects(area,e->rgb_drawn)||intersects(area,e->rgb_shown));
}
static int page_inverted(const kl_core_eink *e,uint32_t page){
    return e->night_hardware&&(e->inverted_pages&(UINT64_C(1)<<page));
}
enum { UPDATE_NO_BUFFER=-2 };
static int submit_update_effect(kl_core_eink *e,kl_core_rect r,kl_core_waveform wf,int full,int swipe,uint32_t *marker) {
    *marker=0;
    if(e->update_completion_lost)return -1;
    // Clip first, then expand to even pixel boundaries within the screen.
    if (r.left >= e->xres || r.top >= e->yres || !r.width || !r.height) return 0;
    uint32_t right = (uint32_t)((uint64_t)r.left + r.width > e->xres ?
                     e->xres : (uint64_t)r.left + r.width);
    uint32_t bottom = (uint32_t)((uint64_t)r.top + r.height > e->yres ?
                      e->yres : (uint64_t)r.top + r.height);
    int color=color_update(e,(kl_core_rect){r.top,r.left,right-r.left,bottom-r.top});
    uint32_t panel_w=kl_core_eink_panel_width(e),panel_h=kl_core_eink_panel_height(e);
    if(e->orientation_flip||e->landscape){
        uint32_t x0,y0,x1,y1;
        kl_core_eink_panel_point(e,r.left,r.top,&x0,&y0);
        kl_core_eink_panel_point(e,right-1,bottom-1,&x1,&y1);
        r.left=x0<x1?x0:x1;right=(x0>x1?x0:x1)+1;
        r.top=y0<y1?y0:y1;bottom=(y0>y1?y0:y1)+1;
    }
    r.left &= ~1u; r.top &= ~1u;
    if ((right & 1u) && right < panel_w) right++;
    if ((bottom & 1u) && bottom < panel_h) bottom++;
    r.width = right - r.left; r.height = bottom - r.top;

    /* Drivers must never receive one-pixel regions (known EPDC kernel hazard). */
    if(r.width<=1 || r.height<=1)return 0;
    if(e->night_mode&&full&&wf!=KL_CORE_WF_REAGL)wf=KL_CORE_WF_GC16;
    uint32_t waveform=waveform_for(e,wf),id=++e->marker;
    /* Fixed KOReader k51 contract: classic REAGL uses FULL update mode,
       independently of its region size or the periodic GC16 clean policy. */
    uint32_t mode=full||color||waveform_requires_full(e,wf)?KL_CORE_UPD_FULL:KL_CORE_UPD_PARTIAL;
    if(color)waveform=full?KL_CORE_MTK_GCC16:KL_CORE_MTK_GLRC16; /* Kindle MTK GCC16 / GLRC16, no hardware dithering. */
    struct kl_core_mxcfb_rect region={r.top,r.left,r.width,r.height};
    uint32_t bw=wf==KL_CORE_WF_REAGL&&e->driver!=KL_CORE_DRIVER_PEARL?waveform:1;
    uint32_t gray=wf==KL_CORE_WF_REAGL?waveform:(e->driver==KL_CORE_DRIVER_CLASSIC||e->driver==KL_CORE_DRIVER_PEARL)?(wf==KL_CORE_WF_GC16?2:3):2;
    int rc;
    if(e->driver==KL_CORE_DRIVER_CLASSIC||e->driver==KL_CORE_DRIVER_PEARL){
        struct kl_core_mxcfb_update_data u={0};u.update_region=region;
        u.waveform_mode=waveform;u.update_mode=mode;u.update_marker=id;
        u.hist_bw_waveform_mode=bw;u.hist_gray_waveform_mode=gray;u.temp=0x1001;
        if(page_inverted(e,e->cur_page))u.flags|=KL_CORE_EPDC_ENABLE_INVERSION;
        rc=ioctl(e->fd,KL_CORE_MXCFB_SEND_UPDATE,&u);
    }else if(e->driver==KL_CORE_DRIVER_REX || e->driver==KL_CORE_DRIVER_ZELDA){
        struct kl_core_mxcfb_zelda u={0};u.base.update_region=region;
        u.base.waveform_mode=waveform;u.base.update_mode=mode;u.base.update_marker=id;
        u.base.hist_bw_waveform_mode=bw;u.base.hist_gray_waveform_mode=gray;u.base.temp=0x1000;
        rc=ioctl(e->fd,e->driver==KL_CORE_DRIVER_REX?KL_CORE_MXCFB_SEND_REX:KL_CORE_MXCFB_SEND_ZELDA,&u);
    }else if(e->driver==KL_CORE_DRIVER_MTK){
        struct kl_core_mxcfb_mtk u={0};u.update_region=region;
        u.waveform_mode=waveform;u.update_mode=mode;u.update_marker=id;u.temp=0x1000;
        u.hist_bw_waveform_mode=bw;u.hist_gray_waveform_mode=gray;u.swipe_steps=KL_CORE_MTK_SWIPE_STEPS;
        if(swipe && mode==KL_CORE_UPD_PARTIAL && r.width>=u.swipe_steps && r.height>=u.swipe_steps){
            if(e->orientation_flip)swipe=-swipe;
            u.flags=KL_CORE_MTK_ENABLE_SWIPE;
            u.swipe_direction=e->landscape==1?(swipe>0?KL_CORE_MTK_SWIPE_UP:KL_CORE_MTK_SWIPE_DOWN):
                              e->landscape==3?(swipe>0?KL_CORE_MTK_SWIPE_DOWN:KL_CORE_MTK_SWIPE_UP):
                              swipe>0?KL_CORE_MTK_SWIPE_LEFT:KL_CORE_MTK_SWIPE_RIGHT;
        }
        rc=ioctl(e->fd,KL_CORE_MXCFB_SEND_MTK,&u);
        if(rc<0&&u.flags&&(errno==EINVAL||errno==ENOTTY||errno==EOPNOTSUPP)){
            printf("eink native swipe disabled after ioctl rejection errno=%d\n",errno);
            e->native_swipe=0;u.flags=0;
            rc=ioctl(e->fd,KL_CORE_MXCFB_SEND_MTK,&u);
        }else if(rc==0&&u.flags)printf("eink native swipe direction=%u steps=%u\n",u.swipe_direction,u.swipe_steps);
    }else return -1;
    if(rc<0){
        int no_buffer=errno==ENOMEM;
        perror("mxcfb update");
        return no_buffer?UPDATE_NO_BUFFER:-1;
    }
    if(color)printf("eink Colorsoft update waveform=%u marker=%u\n",waveform,id);
    *marker=id;
    return 0;
}
static int submit_update(kl_core_eink *e,kl_core_rect r,kl_core_waveform wf,int full,uint32_t *marker){
    return submit_update_effect(e,r,wf,full,0,marker);
}
static int submit_transition_update(kl_core_eink *e,kl_core_rect r,kl_core_waveform wf,int full,uint32_t *marker,unsigned *retries){
    int result=submit_update(e,r,wf,full,marker);
    /* Keep the published pixels in place and retry only unqueued regions.
       All regions of a transition frame share the same retry budget. */
    while(result==UPDATE_NO_BUFFER&&*retries){
        const struct timespec delay={0,40000000};
        if(nanosleep(&delay,NULL))return -1;
        --*retries;
        puts("eink transition resubmitting after update buffer shortage");
        result=submit_update(e,r,wf,full,marker);
    }
    return result;
}
static int send_update(kl_core_eink *e,kl_core_rect r,kl_core_waveform wf,int full) {
    uint32_t marker;
    if(submit_update(e,r,wf,full,&marker))return -1;
    return drain_updates(e,&marker,marker?1:0);
}

static int submit_frame_update(kl_core_eink *e,kl_core_rect r,kl_core_waveform wf,int full,
                               uint32_t *markers,unsigned *count) {
    /* The Pearl driver can select a LUT whose completion IRQ is still
       pending. Wait for each accepted update before submitting another. */
    if(e->driver==KL_CORE_DRIVER_PEARL){
        if(e->pending_count&&kl_core_eink_flush(e))return -1;
        return send_update(e,r,wf,full);
    }
    uint32_t marker;
    if(submit_update(e,r,wf,full,&marker))return -1;
    if(marker)markers[(*count)++]=marker;
    return 0;
}

static void build_gray_lut(kl_core_eink *e,struct fb_var_screeninfo v) {
        unsigned ro=v.red.offset,go=v.green.offset,bo=v.blue.offset;
        unsigned rl=v.red.length>=8?8:v.red.length,gl=v.green.length>=8?8:v.green.length,bl=v.blue.length>=8?8:v.blue.length;
        unsigned ao=v.transp.offset,al=v.transp.length>8?8:v.transp.length;
        /* Some 32bpp drivers omit channel metadata. Invalid layouts must not
           produce a black LUT or undefined shifts. Use conventional RGB888. */
        if(!v.red.length || !v.green.length || !v.blue.length ||
           v.red.length>32 || v.green.length>32 || v.blue.length>32 ||
           ro>=32 || go>=32 || bo>=32 ||
           v.red.length>32-ro || v.green.length>32-go || v.blue.length>32-bo) {
            ro=16;go=8;bo=0;rl=gl=bl=8;ao=24;al=0;
        }
        if(ao>=32 || v.transp.length>32 || v.transp.length>32-ao) al=0;
        e->fb_grey_byte=(uint8_t)(go/8);
        for(unsigned i=0;i<256;i++) {
            uint32_t w=((uint32_t)((i>>(8-rl))&((1u<<rl)-1))<<ro) |
                       ((uint32_t)((i>>(8-gl))&((1u<<gl)-1))<<go) |
                       ((uint32_t)((i>>(8-bl))&((1u<<bl)-1))<<bo);
            if(al) w|=(uint32_t)(((1u<<al)-1)<<ao);
            e->gray_lut[i]=w;
        }
}

int kl_core_eink_open(kl_core_eink *e) {
    memset(e, 0, sizeof(*e));
    e->fd=-1;
    const char *driver=getenv("KL_CORE_EINK_DRIVER");
    if(driver && kl_core_device_driver_parse(driver,&e->driver))return -1;
    const char *model=getenv("KL_CORE_DEVICE_MODEL");
    e->night_legacy=model&&!strcmp(model,"Basic2019");
    e->native_swipe=e->driver==KL_CORE_DRIVER_MTK&&kl_core_device_model_ppi(model)!=0;
    e->fd = open("/dev/fb0", O_RDWR|O_CLOEXEC);
    if (e->fd < 0) { perror("open fb0"); return -1; }
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    if (ioctl(e->fd, FBIOGET_VSCREENINFO, &v) < 0 ||
        ioctl(e->fd, FBIOGET_FSCREENINFO, &f) < 0) {
        perror("fbinfo");
        close(e->fd);
        e->fd = -1;
        return -1;
    }
    unsigned bytes_per_pixel=v.bits_per_pixel/8;
    e->rotation=v.rotate;
    if ((v.bits_per_pixel!=8 && v.bits_per_pixel!=32) || !v.xres || !v.yres ||
        f.line_length < (size_t)v.xres*bytes_per_pixel) {
        fprintf(stderr, "eink: 不支持的 framebuffer %ubpp stride=%u xres=%u\n",
                v.bits_per_pixel, f.line_length, v.xres);
        close(e->fd);
        e->fd = -1;
        return -1;
    }
    e->xres = v.xres; e->yres = v.yres;
    e->xres_virt = v.xres_virtual; e->yres_virt = v.yres_virtual;
    e->bpp = v.bits_per_pixel;
    e->fb_stride = f.line_length;
    /* Rendering stays 8bpp; a 32bpp colour panel is expanded when a page is
       written. The panel's own channel offsets build the grey LUT, so BGRA and
       ARGB orderings both work without guessing. */
    e->line_length = e->bpp==32 ? v.xres : f.line_length;
    if(e->bpp==32) build_gray_lut(e,v);
    const int color_model=kl_core_device_model_has_color(model);
    if(e->driver==KL_CORE_DRIVER_MTK&&e->bpp==32&&color_model&&f.line_length%4==0&&
       v.red.length==8&&v.green.length==8&&v.blue.length==8&&
       v.red.offset<=24&&v.green.offset<=24&&v.blue.offset<=24&&
       !(v.red.offset%8||v.green.offset%8||v.blue.offset%8)&&
       v.red.offset!=v.green.offset&&v.red.offset!=v.blue.offset&&v.green.offset!=v.blue.offset&&
       !v.red.msb_right&&!v.green.msb_right&&!v.blue.msb_right&&
       (!v.transp.length||(v.transp.length==8&&v.transp.offset<=24&&v.transp.offset%8==0&&
           v.transp.offset!=v.red.offset&&v.transp.offset!=v.green.offset&&v.transp.offset!=v.blue.offset))){
        e->rgb_enabled=1;e->rgb_shift[0]=v.red.offset;e->rgb_shift[1]=v.green.offset;e->rgb_shift[2]=v.blue.offset;
    }
    if(color_model)
        printf("eink Colorsoft color=%u rgb_offsets=%u,%u,%u\n",e->rgb_enabled,v.red.offset,v.green.offset,v.blue.offset);
    // 实际显存可能小于 line*yres_virt（yres_virt 还含对齐余量）
    size_t want = (size_t)f.line_length * e->yres_virt;
    size_t len = f.smem_len && f.smem_len < want ? f.smem_len : want;
    e->page_count = (uint32_t)(len / ((size_t)f.line_length * e->yres));
    if (e->page_count < 2) { // 至少需要双缓冲
        fprintf(stderr, "eink: 可用页数不足(%u) smem_len=%zu want=%zu\n",
                e->page_count, (size_t)f.smem_len, want);
        close(e->fd);
        e->fd = -1;
        return -1;
    }
    e->night_hardware=e->driver==KL_CORE_DRIVER_CLASSIC&&model&&!strcmp(model,"Voyage")&&
        e->bpp==8&&v.grayscale==1&&e->page_count<=64;
    e->cur_page = (v.yoffset / e->yres) % e->page_count;
    e->original_xoffset=v.xoffset; e->original_yoffset=v.yoffset;
    e->mapped_length = len;
    e->mm = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, e->fd, 0);
    if (e->mm == MAP_FAILED) { perror("mmap"); close(e->fd); e->fd = -1; return -1; }
    fprintf(stderr, "eink: smem_len=%zu mapped=%zu pages=%u mm=%p\n",
            (size_t)f.smem_len, len, e->page_count, (void*)e->mm);
    return 0;
}

static void copy_polarity(uint8_t *dst,const uint8_t *src,size_t bytes,int inverted){
    if(inverted){for(size_t i=0;i<bytes;i++)dst[i]=src[i]^255u;}
    else if(dst!=src)memcpy(dst,src,bytes);
}
/* The render and saved-page caches keep their original polarity. Encode only
   frames published to the panel so the update flag yields the composed pixels. */
static int page_store(kl_core_eink *e,uint32_t page,const uint8_t *src,int scanout) {
    uint8_t *target=kl_core_eink_page_ptr(e,page);
    if(!target||!src)return -1;
    int inverted=scanout&&e->night_hardware&&e->night_mode;
    if(e->night_hardware){
        uint64_t bit=UINT64_C(1)<<page;
        if(inverted)e->inverted_pages|=bit;else e->inverted_pages&=~bit;
    }
    unsigned mask=inverted?255u:0u;
    if(e->landscape){
        const int rgb=e->rgb_drawn.width&&src==e->render_buffer;
        for(uint32_t y=0;y<e->yres;y++)for(uint32_t x=0;x<e->xres;x++){
            uint32_t px,py;kl_core_eink_panel_point(e,x,y,&px,&py);
            uint8_t *row=target+(size_t)py*e->fb_stride;
            uint8_t gray=src[(size_t)y*e->line_length+x];
            if(e->bpp==32)((uint32_t *)row)[px]=rgb?e->rgb_buffer[(size_t)y*e->xres+x]:e->gray_lut[gray];
            else row[px]=gray^mask;
        }
        return 0;
    }
    if(e->bpp!=32) {
        if(!e->orientation_flip)copy_polarity(target,src,(size_t)e->line_length*e->yres,inverted);
        else for(uint32_t y=0;y<e->yres;y++){
            const uint8_t *s=src+(size_t)y*e->line_length;
            uint8_t *d=target+(size_t)(e->yres-1-y)*e->line_length;
            for(uint32_t x=0;x<e->xres;x++)d[e->xres-1-x]=s[x]^mask;
        }
        return 0;
    }
    for(uint32_t y=0;y<e->yres;y++) {
        const uint8_t *s=src+(size_t)y*e->line_length;
        uint32_t row=e->orientation_flip?e->yres-1-y:y;
        uint32_t *d=(uint32_t *)(target+(size_t)row*e->fb_stride);
        if(e->rgb_drawn.width&&src==e->render_buffer&&!e->orientation_flip)
            memcpy(d,e->rgb_buffer+(size_t)y*e->xres,(size_t)e->xres*sizeof(*d));
        else for(uint32_t x=0;x<e->xres;x++) {
            uint32_t pixel=e->rgb_drawn.width&&src==e->render_buffer?e->rgb_buffer[(size_t)y*e->xres+x]:e->gray_lut[s[x]];
            d[e->orientation_flip?e->xres-1-x:x]=pixel;
        }
    }
    return 0;
}
/* Read a framebuffer page back into the 8bpp render frame. Only the initial
   buffer copy, viewport changes and saved-page restore use this. */
static int page_load(kl_core_eink *e,uint32_t page,uint8_t *dst) {
    const uint8_t *source=kl_core_eink_page_ptr(e,page);
    if(!source||!dst)return -1;
    int inverted=page_inverted(e,page);
    unsigned mask=inverted?255u:0u;
    if(e->landscape){
        for(uint32_t y=0;y<e->yres;y++)for(uint32_t x=0;x<e->xres;x++){
            uint32_t px,py;kl_core_eink_panel_point(e,x,y,&px,&py);
            const uint8_t *row=source+(size_t)py*e->fb_stride;
            dst[(size_t)y*e->line_length+x]=row[e->bpp==32?4u*px+e->fb_grey_byte:px]^mask;
        }
        return 0;
    }
    if(e->bpp!=32) {
        if(!e->orientation_flip)copy_polarity(dst,source,(size_t)e->line_length*e->yres,inverted);
        else for(uint32_t y=0;y<e->yres;y++){
            const uint8_t *s=source+(size_t)(e->yres-1-y)*e->line_length;
            uint8_t *d=dst+(size_t)y*e->line_length;
            for(uint32_t x=0;x<e->xres;x++)d[x]=s[e->xres-1-x]^mask;
        }
        return 0;
    }
    for(uint32_t y=0;y<e->yres;y++) {
        uint32_t row=e->orientation_flip?e->yres-1-y:y;
        const uint8_t *s=source+(size_t)row*e->fb_stride+e->fb_grey_byte;
        uint8_t *d=dst+(size_t)y*e->line_length;
        for(uint32_t x=0;x<e->xres;x++) d[x]=s[(size_t)(e->orientation_flip?e->xres-1-x:x)*4];
    }
    return 0;
}
int kl_core_eink_buffered(kl_core_eink *e) {
    if(!e||!e->yres||!e->line_length||e->line_length>SIZE_MAX/e->yres)return -1;
    if(e->render_buffer&&e->shown_buffer)return 0;
    size_t bytes=(size_t)e->line_length*e->yres;
    uint8_t *a=malloc(bytes),*b=malloc(bytes);
    if(!a||!b){free(a);free(b);return -1;}
    if(page_load(e,e->cur_page,a)){free(a);free(b);return -1;}
    memcpy(b,a,bytes);
    e->render_buffer=a;e->shown_buffer=b;return 0;
}
int kl_core_eink_orientation(kl_core_eink *e,unsigned rotation){
    if(!e||(rotation!=0&&rotation!=2)||(e->rotation!=0&&e->rotation!=2)||
       !e->render_buffer||!e->shown_buffer)return -1;
    int flip=rotation!=e->rotation;
    if(flip==e->orientation_flip)return 0;
    if(kl_core_eink_animation_finish(e)||kl_core_eink_flush(e))return -1;
    e->orientation_flip=flip;e->have_dirty=0;e->selection_fast=0;
    e->animation.requested=0;e->selection_damage=(kl_core_rect){0};
    return 1;
}
int kl_core_eink_landscape(kl_core_eink *e,unsigned rotation){
    if(!e||(rotation!=0&&rotation!=1&&rotation!=3)||!e->render_buffer||!e->shown_buffer)return -1;
    if(rotation==e->landscape)return 0;
    if(kl_core_eink_animation_finish(e)||kl_core_eink_flush(e))return -1;
    if(!e->fb_stride||!kl_core_eink_page_ptr(e,e->cur_page))return -1;
    uint32_t panel_w=kl_core_eink_panel_width(e),panel_h=kl_core_eink_panel_height(e);
    e->landscape=rotation;
    e->xres=rotation?panel_h:panel_w;e->yres=rotation?panel_w:panel_h;
    e->line_length=rotation||e->bpp==32?e->xres:e->fb_stride;
    e->have_dirty=0;e->partial_changes=0;e->selection_fast=0;
    e->selection_damage=(kl_core_rect){0};e->rgb_shown=e->rgb_drawn=(kl_core_rect){0};
    e->animation.requested=0;
    page_load(e,e->cur_page,e->shown_buffer);
    return 1;
}
static void commit_buffer(kl_core_eink *e) {
    e->rgb_shown=e->rgb_drawn;e->rgb_drawn=(kl_core_rect){0};
    if(e->render_buffer){uint8_t *old=e->shown_buffer;e->shown_buffer=e->render_buffer;e->render_buffer=old;}
}
/* MTK framebuffer rejects FBIOPAN_DISPLAY even when two pages are advertised.
   Publish into the active backing page and let MXCFB_SEND_UPDATE_MTK do the
   visible refresh; classic/zelda/rex keep the proven page-flip path. */
static int publish_current(kl_core_eink *e,const uint8_t *source) {
    if(!e||!source)return -1;
    return page_store(e,e->cur_page,source,1);
}
/* Convert already-fenced backing pages to their display polarity for the
   native framework. No inherited inversion flag or refresh is involved. */
static void restore_page_polarity(kl_core_eink *e){
    if(!e->inverted_pages)return;
    size_t bytes=(size_t)e->fb_stride*kl_core_eink_panel_height(e);
    for(uint32_t i=0;i<e->page_count;i++)if(page_inverted(e,i)){
        uint8_t *page=kl_core_eink_page_ptr(e,i);
        if(page)copy_polarity(page,page,bytes,1);
    }
    e->inverted_pages=0;
}

int kl_core_eink_retain_frame(kl_core_eink *e){
    if(!e||!e->yres||kl_core_eink_flush(e))return -1;
    size_t stride=e->fb_stride?e->fb_stride:e->line_length;
    uint32_t panel_h=kl_core_eink_panel_height(e);
    if(!stride||stride>SIZE_MAX/panel_h)return -1;
    size_t bytes=stride*panel_h;const uint8_t *source=kl_core_eink_page_ptr(e,e->cur_page);if(!source)return -1;
    for(uint32_t i=0;i<e->page_count;i++)if(!kl_core_eink_page_ptr(e,i))return -1;
    restore_page_polarity(e);
    for(uint32_t i=0;i<e->page_count;i++)if(i!=e->cur_page)memcpy(kl_core_eink_page_ptr(e,i),source,bytes);
    puts("eink last frame retained across backing pages; no physical update");return 0;
}
void kl_core_eink_close(kl_core_eink *e) {
    if (e->fd >= 0) {
        int unfinished=kl_core_eink_flush(e);
        if(!unfinished)restore_page_polarity(e);
        if(!unfinished&&e->retain_on_close)unfinished=kl_core_eink_retain_frame(e);
        if(unfinished)fputs("FB viewport restore deferred to runner after update wait failure\n",stderr);
        if(!unfinished&&e->driver!=KL_CORE_DRIVER_MTK && e->mm && e->mm!=MAP_FAILED) {
            struct fb_var_screeninfo v;
            if(ioctl(e->fd,FBIOGET_VSCREENINFO,&v)<0) perror("FB viewport read on close");
            else {
                v.xoffset=e->original_xoffset; v.yoffset=e->original_yoffset;
                if(ioctl(e->fd,FBIOPAN_DISPLAY,&v)<0) perror("FB viewport restore on close");
            }
        }
        if (e->mm && e->mm != MAP_FAILED)
            munmap(e->mm, e->mapped_length);
        close(e->fd);
    }
    free(e->render_buffer);free(e->shown_buffer);free(e->rgb_buffer);
    memset(e, 0, sizeof(*e));
    e->fd = -1;
}

static int pan_page_to(kl_core_eink *e,uint32_t next,int upload) {
    if(next>=e->page_count)return -1;
    struct fb_var_screeninfo v;
    if(ioctl(e->fd,FBIOGET_VSCREENINFO,&v)<0)return -1;
    v.yoffset=next*kl_core_eink_panel_height(e);
    if(e->render_buffer&&upload){
        if(page_store(e,next,e->render_buffer,1))return -1;
    }
    if(ioctl(e->fd,FBIOPAN_DISPLAY,&v)<0){perror("FBIOPAN");return -1;}
    e->cur_page=next;return 0;
}
static int pan_page(kl_core_eink *e){return pan_page_to(e,(e->cur_page+1)%e->page_count,1);}
int kl_core_eink_save_page(kl_core_eink *e,uint32_t page){
    if(!e||!e->render_buffer||page==e->cur_page)return -1;
    return page_store(e,page,e->render_buffer,0);
}

uint8_t *kl_core_eink_flip(kl_core_eink *e,kl_core_rect *rect,kl_core_waveform wf) {
    if(kl_core_eink_animation_finish(e)||kl_core_eink_flush(e))return NULL;
    if(e->driver==KL_CORE_DRIVER_MTK) {
        const uint8_t *source=e->render_buffer?e->render_buffer:kl_core_eink_draw_page(e);
        if(publish_current(e,source))return NULL;
    } else if(pan_page(e))return NULL;
    kl_core_rect full={0,0,e->xres,e->yres};
    if(send_update(e,rect?*rect:full,wf,rect==NULL)<0)return NULL;
    commit_buffer(e);
    return kl_core_eink_draw_page(e);
}

int kl_core_eink_refresh_now(kl_core_eink *e, kl_core_rect *rect, kl_core_waveform wf) {
    if(kl_core_eink_animation_finish(e))return -1;
    if(kl_core_eink_flush(e))return -1;
    kl_core_rect full = {0, 0, e->xres, e->yres};
    return send_update(e, rect ? *rect : full, wf, rect == NULL);
}

int kl_core_eink_clean_interval(kl_core_eink *e,unsigned pages){
    if(!e||pages<1||pages>60)return -1;
    if(e->clean_interval!=pages){e->clean_interval=pages;e->partial_changes=0;}
    return 0;
}
int kl_core_eink_night_mode(kl_core_eink *e,unsigned enabled){
    if(!e||enabled>1)return -1;
    if(e->night_mode==(int)enabled)return 0;
    if(kl_core_eink_animation_finish(e)||kl_core_eink_flush(e))return -1;
    e->night_mode=(int)enabled;e->night_mode_changed=1;e->animation.requested=0;
    return 0;
}
int kl_core_eink_reading_mode(kl_core_eink *e,unsigned mode,int has_images){
    if(!e||mode>2)return -1;
    if(e->reading_mode!=mode){e->reading_mode=mode;e->reading_mode_changed=1;e->partial_changes=0;}
    e->frame_has_images=!!has_images;return 0;
}
static const char *waveform_name(kl_core_waveform waveform){
    switch(waveform){case KL_CORE_WF_DU:return "DU";case KL_CORE_WF_GC16_FAST:return "GC16_FAST";case KL_CORE_WF_REAGL:return "REAGL";default:return "GC16";}
}
void kl_core_eink_animation_request(kl_core_eink *e,int direction){
    if(e)e->animation.requested=direction==1||direction==-1?direction:0;
}
static int animation_submit(kl_core_eink *e,kl_core_rect region){
    if(!region.width||!region.height)return 0;
    if(e->pending_count>=KL_CORE_EINK_PENDING_MARKERS)return -1;
    return submit_frame_update(e,region,KL_CORE_WF_GC16_FAST,0,e->pending_markers,&e->pending_count);
}
static int animation_chrome(kl_core_eink *e){
    kl_core_rect regions[]={e->animation.header,e->animation.footer};
    for(;e->animation.chrome<2;e->animation.chrome++)if(animation_submit(e,regions[e->animation.chrome]))return -1;
    return 0;
}
static void animation_queued(kl_core_eink *e){
    printf("eink animation queued frames=%u/%u elapsed_ms=%llu pending=%u trailing_refresh=0\n",e->animation.step,e->animation.steps,(unsigned long long)(refresh_ms()-e->animation.started_ms),e->pending_count);
    e->animation.active=0;e->animation.due_ms=0;
}
int kl_core_eink_animation_finish(kl_core_eink *e){
    if(!e)return -1;if(!e->animation.active)return 0;
    if(animation_chrome(e))return -1;
    if(e->animation.step<e->animation.steps){
        /* The target is already published. An interrupt only needs to reveal
           the as-yet-unsubmitted remainder, not refresh the whole page again. */
        unsigned index=e->animation.direction>0?e->animation.steps-e->animation.step:e->animation.step;
        uint32_t cut=index==e->animation.steps?e->xres:(uint32_t)((uint64_t)e->xres*index/e->animation.steps)&~1u;
        kl_core_rect rest=e->animation.body;rest.left=e->animation.direction>0?0:cut;
        rest.width=e->animation.direction>0?cut:e->xres-cut;
        if(animation_submit(e,rest))return -1;
        e->animation.step=e->animation.steps;e->animation.interrupted=1;
    }
    uint64_t began=refresh_ms();if(kl_core_eink_flush(e))return -1;
    int periodic_clean=e->animation.clean_after!=0;
    if(e->animation.clean_after==1){
        uint32_t marker=0;
        if(submit_update(e,(kl_core_rect){0,0,e->xres,e->yres},KL_CORE_WF_GC16,1,&marker))return -1;
        if(marker)e->pending_markers[e->pending_count++]=marker;
        e->animation.clean_after=2;
    }
    if(e->animation.clean_after){
        if(kl_core_eink_flush(e))return -1;
        e->animation.clean_after=0;e->partial_changes=0;
        puts("eink animation periodic clean fenced after complete target");
    }
    printf("eink animation done frames=%u/%u interrupted=%d elapsed_ms=%llu drain_ms=%llu trailing_refresh=%d\n",e->animation.step,e->animation.steps,e->animation.interrupted,(unsigned long long)(refresh_ms()-e->animation.started_ms),(unsigned long long)(refresh_ms()-began),periodic_clean);
    e->animation.active=0;e->animation.due_ms=0;return 0;
}
static int animation_frame(kl_core_eink *e,uint64_t at){
    unsigned step=e->animation.step,steps=e->animation.steps;
    /* Never rewrite or repan the published framebuffer between queued strips.
       Non-overlapping submissions can run while earlier waveforms complete. */
    unsigned index=e->animation.direction>0?steps-1-step:step;
    uint32_t left=(uint32_t)((uint64_t)e->xres*index/steps)&~1u;
    uint32_t right=index+1==steps?e->xres:(uint32_t)((uint64_t)e->xres*(index+1)/steps)&~1u;
    kl_core_rect strip=e->animation.body;strip.left=left;strip.width=right-left;
    if(animation_submit(e,strip))return -1;
    e->animation.step++;
    if(!step)printf("eink animation first_submit_ms=%llu\n",(unsigned long long)(refresh_ms()-e->animation.started_ms));
    if(animation_chrome(e))return -1;
    /* Completion is fenced by the next publication/refresh/close. Returning
       here lets input and unused neighbour buffers proceed during scanout. */
    if(e->animation.step==steps){if(e->animation.clean_after)return kl_core_eink_animation_finish(e);animation_queued(e);return 0;}
    e->animation.due_ms=at>UINT64_MAX-e->animation.delay?UINT64_MAX:at+e->animation.delay;
    return 0;
}
int kl_core_eink_animation_tick(kl_core_eink *e,uint64_t at){
    if(!e)return -1;if(!e->animation.active||at<e->animation.due_ms)return 0;
    return (e->animation.step==e->animation.steps?kl_core_eink_animation_finish(e):animation_frame(e,at))?-1:1;
}
static int animation_begin(kl_core_eink *e,int direction,kl_core_rect body,kl_core_rect header,kl_core_rect footer,int clean_after){
    unsigned steps=e->xres>e->yres?6:8;
    if(!e->render_buffer||!e->shown_buffer||e->xres<2*steps||body.height<2)return 1;
    if(e->native_swipe&&!e->frame_has_images){
        if(clean_after||e->night_mode||body.width<KL_CORE_MTK_SWIPE_STEPS||body.height<KL_CORE_MTK_SWIPE_STEPS)return 1;
        if(publish_current(e,e->render_buffer))return -1;
        uint32_t marker;
        if(submit_update_effect(e,body,KL_CORE_WF_GC16_FAST,0,direction,&marker))return -1;
        if(marker)e->pending_markers[e->pending_count++]=marker;
        if(animation_submit(e,header)||animation_submit(e,footer))return -1;
        commit_buffer(e);
        return 0;
    }
    uint64_t began=refresh_ms();
    if(e->driver==KL_CORE_DRIVER_MTK?publish_current(e,e->render_buffer):pan_page(e))return -1;
    commit_buffer(e);
    e->animation.body=body;e->animation.header=header;e->animation.footer=footer;
    e->animation.step=0;e->animation.chrome=0;e->animation.steps=steps;e->animation.direction=direction;e->animation.active=1;e->animation.interrupted=0;e->animation.clean_after=clean_after;
    e->animation.delay=e->xres>e->yres?10:20;e->animation.started_ms=began;
    printf("eink animation start direction=%d steps=%u body=%u,%u,%u,%u\n",direction,steps,body.left,body.top,body.width,body.height);
    return animation_frame(e,e->animation.started_ms)?-1:0;
}
static int present_frame(kl_core_eink *e,int intent,uint32_t content_top,uint32_t footer_top,int saved,uint32_t page) {
    if(!e)return -1;
    uint64_t started=refresh_ms();
    int animate=e->animation.requested;e->animation.requested=0;
    if(e->rgb_drawn.width||e->rgb_shown.width)animate=0; /* no CFA updates on animation strips */
    if(kl_core_eink_animation_finish(e))return -1;
    unsigned limit=e->clean_interval?e->clean_interval:e->reading_mode==0?6u:e->reading_mode==2?24u:12u;
    /* An explicit adjacent page request already establishes body damage.
       Inspect only chrome; scanning the full frame and body again delays the
       first strip. First/UI/mode/clean boundaries keep their dedicated paths. */
    if(animate&&!e->night_mode_changed&&!saved&&!(intent&~(KL_CORE_EINK_READER_TEXT|KL_CORE_EINK_PAGE_TURN))&&e->have_dirty&&!e->last_ui_update&&!e->reading_mode_changed&&
       e->render_buffer&&e->shown_buffer&&footer_top>0&&footer_top<e->yres&&content_top<footer_top&&e->partial_changes<limit-1){
        kl_core_rect header={0},footer={0},body={content_top,0,e->xres,footer_top-content_top};size_t count=0;
        if(content_top&&kl_core_eink_damage_area(e,(kl_core_rect){0,0,e->xres,content_top},&header,&count)<0)return -1;
        if(kl_core_eink_damage_area(e,(kl_core_rect){footer_top,0,e->xres,e->yres-footer_top},&footer,&count)<0||kl_core_eink_flush(e))return -1;
        int result=animation_begin(e,animate,body,header,footer,0);
        if(result<=0){
            if(result)return -1;
            e->have_dirty=1;e->dirty=(kl_core_rect){0,0,e->xres,e->yres};e->partial_changes++;e->last_ui_update=0;
            e->selection_fast=0;e->reading_mode_changed=0;return 0;
        }
    }
    /* A menu disappearing is still UI work, not a reader page turn. */
    int ui_update=(intent&KL_CORE_EINK_UI)!=0;
    int ui_region=ui_update||e->last_ui_update;
    int split=!ui_region&&footer_top>0&&footer_top<e->yres;
    uint32_t reading_top=split&&content_top<footer_top?content_top:0;
    kl_core_rect damage={0};size_t pixels=0;kl_core_eink_page_damage page_damage;
    int changed=split?kl_core_eink_damage_page(e,reading_top,footer_top,&page_damage):kl_core_eink_damage(e,&damage,&pixels);
    if(changed<0)return -1;
    if(split){damage=page_damage.full.rect;pixels=page_damage.full.pixels;}
    int page_turn=(intent&KL_CORE_EINK_PAGE_TURN)!=0;
    unsigned next=e->partial_changes+(page_turn!=0);
    int page_clean=page_turn&&next>=limit;
    int explicit_clear=(intent&KL_CORE_EINK_CLEAR_UI)!=0;
    if(!changed&&e->have_dirty&&!explicit_clear&&!animate&&!e->night_mode_changed&&!page_clean){
        e->partial_changes=next;
        if(e->driver==KL_CORE_DRIVER_CLASSIC&&(intent&KL_CORE_EINK_RESTORE_UI)&&!(intent&KL_CORE_EINK_UI))e->last_ui_update=0;
        return 0;
    }
    if(kl_core_eink_flush(e))return -1;
    int defer_ui=(intent&KL_CORE_EINK_DEFER_UI)&&ui_update&&!explicit_clear&&!saved&&e->render_buffer&&e->shown_buffer;
    /* Pearl cannot submit a second band while the first is in flight. Use
       one damage rectangle so the complete UI frame can be fenced later. */
    int defer_pearl=defer_ui&&e->driver==KL_CORE_DRIVER_PEARL;
    int restore_ui=e->driver==KL_CORE_DRIVER_CLASSIC&&!ui_update&&e->last_ui_update&&(intent&KL_CORE_EINK_RESTORE_UI);
    uint64_t screen=(uint64_t)e->xres*e->yres;
    int cover_change=(intent&KL_CORE_EINK_COVER_UI)&&pixels>=screen/200;
    int large_ui=ui_region&&((intent&(KL_CORE_EINK_FLASH_UI|KL_CORE_EINK_SCENE_UI))||cover_change||pixels>=screen/8);
    int flash_ui=e->driver==KL_CORE_DRIVER_CLASSIC&&ui_region&&(intent&KL_CORE_EINK_FLASH_UI);
    /* Count substantial scene changes, not clocks, sliders or progress ticks.
       This independent six-transition budget is our policy, not KOReader's. */
    int substantial_ui=e->driver==KL_CORE_DRIVER_CLASSIC&&large_ui&&pixels>=screen/200;
    unsigned ui_next=e->ui_changes+(substantial_ui!=0);
    kl_core_rect body=damage,footer={0},header={0};size_t body_pixels=pixels,footer_pixels=0,header_pixels=0;
    if(split) {
        header=page_damage.header.rect;header_pixels=page_damage.header.pixels;
        body=page_damage.body.rect;body_pixels=page_damage.body.pixels;
        footer=page_damage.footer.rect;footer_pixels=page_damage.footer.pixels;
    }
    /* A confirmed page turn is still a page when successive text happens
       to rasterize identically (e.g. repeated paragraphs). */
    if(animate&&!saved&&!ui_region&&!body_pixels)body_pixels=1;
    int clear_mode=e->reading_mode==0;
    int full_clean=e->night_mode_changed || explicit_clear || !e->have_dirty || (e->driver==KL_CORE_DRIVER_CLASSIC&&substantial_ui&&ui_next>=6) || (clear_mode&&(e->reading_mode_changed||(!ui_update&&e->last_ui_update&&!restore_ui)));
    if(page_clean)full_clean=1;
    int clean=full_clean;
    kl_core_waveform reading=KL_CORE_WF_REAGL;
    if(!e->frame_has_images&&!e->reading_mode_changed){
        if(e->reading_mode==1)reading=KL_CORE_WF_GC16_FAST;
        else if(e->reading_mode==2&&next%6)reading=KL_CORE_WF_DU;
    }
    kl_core_waveform wf=clean?KL_CORE_WF_GC16:restore_ui&&e->night_mode?KL_CORE_WF_REAGL:ui_region?KL_CORE_WF_GC16_FAST:reading;
    if(clear_mode&&!ui_region&&body_pixels)body=(kl_core_rect){reading_top,0,e->xres,(split?footer_top:e->yres)-reading_top};
    else if(split&&body_pixels&&content_top>0&&content_top<footer_top)body=(kl_core_rect){content_top,0,e->xres,footer_top-content_top};
    if(animate&&!saved&&!full_clean&&!ui_region&&body_pixels&&!e->reading_mode_changed&&!e->last_ui_update&&e->render_buffer&&e->shown_buffer){
        kl_core_rect area={reading_top,0,e->xres,(split?footer_top:e->yres)-reading_top};
        int animated=animation_begin(e,animate,area,header,footer,clean);
        if(animated<=0){
            if(animated)return -1;
            e->have_dirty=1;e->dirty=damage;e->partial_changes=next;e->last_ui_update=0;e->ui_changes=ui_next;
            e->selection_fast=0;e->reading_mode_changed=0;return 0;
        }
    }
    kl_core_rect bands[KL_CORE_EINK_DAMAGE_BANDS];int count=1;bands[0]=body_pixels?body:(header_pixels?header:footer);
    if(ui_region && !clean){
        /* Submit the changed area together when replacing an MTK screen. */
        /* Adjacent composition and candidate rows fit a single update. Avoid
           scanning the whole screen again for a gap between the two rows. */
        int nearby_keys = (intent & KL_CORE_EINK_TEXT_ENTRY) && damage.height <= e->yres / 6;
        if(nearby_keys||flash_ui||defer_pearl||(e->driver==KL_CORE_DRIVER_MTK&&(intent&KL_CORE_EINK_SCENE_UI))){
            bands[0]=damage;count=1;
        }
        else {count=kl_core_eink_damage_bands(e,bands);if(count<1)return -1;}
    }
    if(!clean && !ui_region && !body_pixels&&!header_pixels)wf=e->reading_mode==2&&!e->frame_has_images&&!e->reading_mode_changed?KL_CORE_WF_DU:KL_CORE_WF_GC16_FAST;
    /* Keep the selected framebuffer page immutable until every accepted
       marker completes. Queue disjoint regions together instead of spending
       a full waveform wait before the next region can even begin. */
    kl_core_rect regions[KL_CORE_EINK_DAMAGE_BANDS+1];kl_core_waveform waveforms[KL_CORE_EINK_DAMAGE_BANDS+1];
    uint32_t markers[KL_CORE_EINK_DAMAGE_BANDS+1];int updates=0,failed=0;unsigned accepted=0;
    for(int i=0;i<count;i++){regions[updates]=full_clean||(clean&&!reading_top)?(kl_core_rect){0,0,e->xres,e->yres}:bands[i];waveforms[updates++]=wf;}
    if(!full_clean&&!(clean&&!reading_top)&&!ui_region){
        if(header_pixels&&count==1&&bands[0].top==header.top&&bands[0].height==header.height)
            waveforms[0]=KL_CORE_WF_GC16_FAST;
        if(footer_pixels&&(body_pixels||header_pixels)){regions[updates]=footer;waveforms[updates++]=wf==KL_CORE_WF_DU?KL_CORE_WF_DU:KL_CORE_WF_GC16_FAST;}
        if(header_pixels&&(count>1||bands[0].top!=header.top||bands[0].height!=header.height)){
            regions[updates]=header;waveforms[updates++]=KL_CORE_WF_GC16_FAST;
        }
    }
    if(explicit_clear){
        /* An explicit shelf refresh clears to the current palette background
           before redrawing. Work only on the fenced scanout page. */
        uint8_t *background=kl_core_eink_page_ptr(e,e->cur_page);if(!background)return -1;
        unsigned shade=e->night_mode?0u:255u;
        if(page_inverted(e,e->cur_page))shade^=255u;
        if(e->bpp==32){
            for(uint32_t y=0;y<kl_core_eink_panel_height(e);y++){
                uint32_t *row=(uint32_t *)(background+(size_t)y*e->fb_stride);
                for(uint32_t x=0;x<kl_core_eink_panel_width(e);x++)row[x]=e->gray_lut[shade];
            }
        }else memset(background,(int)shade,(size_t)(e->fb_stride?e->fb_stride:e->line_length)*kl_core_eink_panel_height(e));
        if(send_update(e,(kl_core_rect){0,0,e->xres,e->yres},KL_CORE_WF_GC16,1))return -1;
        puts("eink explicit clear completed; redrawing composed frame");
    }
    if(e->driver==KL_CORE_DRIVER_MTK) {
        if(saved) {
            if(page_load(e,page,e->render_buffer)||publish_current(e,e->render_buffer))return -1;
        } else {
            const uint8_t *source=e->render_buffer?e->render_buffer:kl_core_eink_draw_page(e);
            if(publish_current(e,source))return -1;
        }
    } else if(saved?pan_page_to(e,page,e->night_hardware):pan_page(e))return -1;
    uint64_t submitted=refresh_ms();
    unsigned transition_retries=2;
    for(int i=0;i<updates;i++){
        int full=(clean&&(full_clean||i==0))||flash_ui;
        if(defer_ui){
            uint32_t marker;
            failed=submit_transition_update(e,regions[i],waveforms[i],full,&marker,&transition_retries)!=0;
            if(!failed&&marker)markers[accepted++]=marker;
        }else failed=submit_frame_update(e,regions[i],waveforms[i],full,markers,&accepted)!=0;
        if(failed)break;
    }
    uint64_t waiting=refresh_ms();
    /* Keep the backing page immutable until the next publication or close.
       PW3 text can use the same fence without changing its REAGL waveform.
       Mode changes, images, periodic cleans and failures still wait here. */
    int text=e->defer_text&&(intent&KL_CORE_EINK_READER_TEXT)&&!ui_region&&
        !e->frame_has_images&&!e->reading_mode_changed&&!e->night_mode;
    int deferred=!failed&&accepted&&e->render_buffer&&e->shown_buffer&&
        (defer_ui||(e->driver==KL_CORE_DRIVER_CLASSIC&&!clean&&!flash_ui&&!saved&&((e->defer_ui&&ui_update)||text)));
    /* Text input may accept another key while the previous region settles.
       The next publication still drains all markers before reusing scanout.
       Pearl keeps its serial waits in submit_frame_update. */
    if((intent&KL_CORE_EINK_TEXT_ENTRY)&&ui_update&&!(intent&KL_CORE_EINK_SCENE_UI)&&
       (e->driver==KL_CORE_DRIVER_CLASSIC||e->driver==KL_CORE_DRIVER_MTK||
        e->driver==KL_CORE_DRIVER_REX||e->driver==KL_CORE_DRIVER_ZELDA)&&
       !failed&&accepted&&!clean&&!flash_ui&&!saved&&e->render_buffer&&e->shown_buffer)
        deferred=1;

    if(deferred){memcpy(e->pending_markers,markers,(size_t)accepted*sizeof(*markers));e->pending_count=accepted;}
    else if((accepted||!failed)&&drain_updates(e,markers,accepted))failed=1;
    if(failed)return -1;
    commit_buffer(e);
    uint64_t finished=refresh_ms();
    e->have_dirty=1;e->dirty=damage;e->partial_changes=clean?0:next;
    e->last_ui_update=ui_update;e->ui_changes=clean?0:ui_next;
    e->selection_fast=0;e->night_mode_changed=0;
    if(page_clean)printf("reader full refresh pages=%u region=%u,%u,%u,%u updates=%d\n",
                         limit,regions[0].left,regions[0].top,regions[0].width,regions[0].height,updates);
    if(clean||(!ui_region&&body_pixels))e->reading_mode_changed=0;
    printf("eink present clean=%d waveform=%s bands=%d region=%u,%u,%u,%u changed=%zu footer=%zu updates=%d submit_ms=%llu wait_ms=%llu total_ms=%llu primary_mode=%s ioctl_waveform=%u night=%d ui_flash=%d ui_changes=%u deferred=%d reader_restore=%d hw_invert=%d\n",clean,waveform_name(wf),count,damage.left,damage.top,damage.width,damage.height,pixels,footer_pixels,updates,(unsigned long long)(waiting-submitted),(unsigned long long)(finished-waiting),(unsigned long long)(finished-started),(clean||flash_ui||waveform_requires_full(e,wf))?"FULL":"PARTIAL",waveform_for(e,e->night_mode&&flash_ui?KL_CORE_WF_GC16:wf),e->night_mode,flash_ui,e->ui_changes,deferred,restore_ui,page_inverted(e,e->cur_page));
    return 0;
}


int kl_core_eink_present(kl_core_eink *e,int ui_update,uint32_t footer_top){return present_frame(e,ui_update,0,footer_top,0,0);}
int kl_core_eink_present_area(kl_core_eink *e,int ui_update,uint32_t content_top,uint32_t footer_top){return present_frame(e,ui_update,content_top,footer_top,0,0);}
int kl_eink_restore_reader_menu(kl_core_eink *e,uint32_t header,uint32_t footer){
    if(!e||kl_core_eink_animation_finish(e))return -1;
    kl_core_rect changed;size_t pixels=0;
    int middle_changed=1;
    if(e->have_dirty&&e->render_buffer&&e->shown_buffer&&header>1&&header<footer&&footer<e->yres-1)
        middle_changed=kl_core_eink_damage_area(e,(kl_core_rect){header,0,e->xres,footer-header},&changed,&pixels);
    if(middle_changed<0)return -1;
    if(middle_changed||e->night_mode_changed||e->reading_mode_changed){
        /* A page or palette change needs a single clean of the new scene. */
        e->have_dirty=0;
        puts("eink menu restore GC16 full page");
        return kl_core_eink_present(e,0,0);
    }
    if(kl_core_eink_flush(e)||page_store(e,e->cur_page,e->render_buffer,1))return -1;
    kl_core_rect bands[2]={{0,0,e->xres,header},{footer,0,e->xres,e->yres-footer}};
    uint32_t markers[2];unsigned accepted=0;int failed=0;
    for(int i=0;i<2;i++){
        if(submit_frame_update(e,bands[i],KL_CORE_WF_GC16,1,markers,&accepted)){failed=1;break;}
    }
    if(drain_updates(e,markers,accepted)||failed)return -1;
    commit_buffer(e);
    e->dirty=(kl_core_rect){0,0,e->xres,e->yres};
    e->last_ui_update=0;
    e->selection_fast=0;
    printf("eink menu restore GC16 header=%u footer=%u height=%u updates=2\n",header,footer,e->yres);
    return 0;
}

static kl_core_rect rect_union(kl_core_rect a,kl_core_rect b){
    uint32_t right=a.left+a.width,bottom=a.top+a.height;
    if(b.left+b.width>right)right=b.left+b.width;
    if(b.top+b.height>bottom)bottom=b.top+b.height;
    if(b.left<a.left)a.left=b.left;if(b.top<a.top)a.top=b.top;
    a.width=right-a.left;a.height=bottom-a.top;return a;
}
/* Late annotations contain gray ink. Use a grayscale waveform on the
   changed bands so thin dotted underlines render on the current page. */
int kl_core_eink_present_annotation(kl_core_eink *e) {
    if(!e||!e->have_dirty)return 0;
    if(kl_core_eink_animation_finish(e))return -1;
    kl_core_rect damage;size_t pixels=0;
    int changed=kl_core_eink_damage(e,&damage,&pixels);if(changed<0)return -1;
    if(!changed)return 0;
    kl_core_rect bands[KL_CORE_EINK_DAMAGE_BANDS];int count=kl_core_eink_damage_bands(e,bands);
    if(count<1)return 0;
    uint64_t began=refresh_ms();
    /* Update the page currently on screen in place. Panning here would risk
       overwriting a physical frame that the body-only prerender cache owns. */
    if(kl_core_eink_flush(e))return -1;
    const uint8_t *source=kl_core_eink_draw_page(e);
    if(!source||page_store(e,e->cur_page,source,1))return -1;
    uint32_t markers[KL_CORE_EINK_DAMAGE_BANDS];unsigned accepted=0;int failed=0;
    for(int i=0;i<count;i++){
        if(submit_frame_update(e,bands[i],KL_CORE_WF_GC16_FAST,0,markers,&accepted)){failed=1;break;}
    }
    if((accepted||!failed)&&drain_updates(e,markers,accepted))failed=1;
    if(failed)return -1;
    commit_buffer(e);
    unsigned before=e->partial_changes;
    e->have_dirty=1;e->dirty=damage;e->last_ui_update=0;e->selection_fast=0;e->reading_mode_changed=0;
    /* Late annotations do not spend a page or erase earlier page debt. */
    printf("eink annotation waveform=GC16_FAST bands=%d region=%u,%u,%u,%u changed=%zu partial=%u->%u total_ms=%llu\n",count,damage.left,damage.top,damage.width,damage.height,pixels,before,e->partial_changes,(unsigned long long)(refresh_ms()-began));
    return 0;
}
int kl_core_eink_present_selection(kl_core_eink *e,int dragging,int page_changed){
    if(kl_core_eink_animation_finish(e))return -1;
    if(!e||!e->have_dirty)return e?kl_core_eink_present(e,1,0):-1;
    uint64_t began=refresh_ms();kl_core_rect damage={0};size_t pixels=0;
    int changed=kl_core_eink_damage(e,&damage,&pixels);if(changed<0)return -1;
    if(page_changed)damage=(kl_core_rect){0,0,e->xres,e->yres};
    else if(!dragging&&e->selection_fast)damage=changed?rect_union(damage,e->selection_damage):e->selection_damage;
    else if(!changed)return 0;
    if(kl_core_eink_flush(e))return -1;
    kl_core_waveform wf=page_changed?KL_CORE_WF_REAGL:dragging?KL_CORE_WF_DU:KL_CORE_WF_GC16_FAST;
    if(e->driver==KL_CORE_DRIVER_MTK) {
        const uint8_t *source=e->render_buffer?e->render_buffer:kl_core_eink_draw_page(e);
        if(publish_current(e,source)||send_update(e,damage,wf,!dragging&&e->driver==KL_CORE_DRIVER_CLASSIC))return -1;
    } else if(pan_page(e)||send_update(e,damage,wf,!dragging&&e->driver==KL_CORE_DRIVER_CLASSIC))return -1;
    commit_buffer(e);e->dirty=damage;e->last_ui_update=1;
    if(dragging&&!page_changed){e->selection_damage=e->selection_fast?rect_union(e->selection_damage,damage):damage;e->selection_fast=1;}
    else {e->selection_fast=0;e->selection_damage=(kl_core_rect){0};}
    printf("eink selection drag=%d page=%d waveform=%s region=%u,%u,%u,%u changed=%zu total_ms=%llu\n",!!dragging,!!page_changed,waveform_name(wf),damage.left,damage.top,damage.width,damage.height,pixels,(unsigned long long)(refresh_ms()-began));
    return 0;
}
int kl_core_eink_present_saved(kl_core_eink *e,uint32_t page,int ui_update,uint32_t footer_top){
    return kl_core_eink_present_saved_area(e,page,ui_update,0,footer_top);
}
int kl_core_eink_present_saved_area(kl_core_eink *e,uint32_t page,int ui_update,uint32_t content_top,uint32_t footer_top){
    if(!e||!e->render_buffer||page==e->cur_page)return -1;
    if(page_load(e,page,e->render_buffer))return -1;
    return present_frame(e,ui_update,content_top,footer_top,1,page);
}
