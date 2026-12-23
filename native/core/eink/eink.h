// eink.h — 墨水屏显示抽象层
// 目标: Voyage (mxc_epdc_fb, 8bpp Y8, 4帧虚拟缓冲)
// 设计: 双缓冲 yoffset 翻转 + 区域刷新 + 波形策略
#ifndef KL_CORE_EINK_H
#define KL_CORE_EINK_H

#include <stdint.h>
#include <stddef.h>
#include "device/profile.h"

// 波形模式（按场景选择）
typedef enum {
    KL_CORE_WF_INIT = 0,     // 清屏（白）
    KL_CORE_WF_DU,           // 快速灰→白/灰→黑（翻页、菜单高频）
    KL_CORE_WF_GC16,         // 高保真带闪（首次整页、图片）
    KL_CORE_WF_GC16_FAST,    // 中等保真（普通文本页）
    KL_CORE_WF_A2,           // 极速低保真（动画/滚动区域）
    KL_CORE_WF_REAGL = 8,    // Voyage 翻页灰阶／残影补偿波形
} kl_core_waveform;

typedef struct {
    uint32_t top, left, width, height;
} kl_core_rect;

/* Presentation intent, separate from the EPDC waveform. Small ui=1
   changes retain partial updates. Quality hints affect classic EPDC only.
   DEFER_UI lets a buffered UI frame return after submission. The caller
   must flush it before allowing input against the new frame. */
enum { KL_CORE_EINK_UI=1, KL_CORE_EINK_FLASH_UI=2, KL_CORE_EINK_COVER_UI=4, KL_CORE_EINK_SCENE_UI=8, KL_CORE_EINK_CLEAR_UI=16,
       KL_CORE_EINK_RESTORE_UI=32, KL_CORE_EINK_READER_TEXT=64, KL_CORE_EINK_DEFER_UI=128 };
#define KL_CORE_EINK_DAMAGE_BANDS 4
#define KL_CORE_EINK_PAGE_TURN 256
#define KL_CORE_EINK_TEXT_ENTRY 512
#define KL_CORE_EINK_PENDING_MARKERS 10 /* eight animation strips plus header/footer */
typedef struct kl_core_eink {
    int fd;
    kl_core_driver driver; // selected by read-only launcher preflight
    uint32_t xres, yres;        // 可见区
    uint32_t rotation;          // entry FB_ROTATE value; kernel rotation stays unchanged
    int orientation_flip;      // software 180 degrees relative to the entry FB
    unsigned landscape;        // logical frame rotated clockwise by 0, 1 or 3 quarter turns
    int native_swipe;
    uint32_t xres_virt, yres_virt;
    uint32_t line_length;       // 内部 8bpp 行跨度（32bpp 面板仍按 1 字节/像素渲染）
    uint32_t fb_stride;         // 真实 framebuffer 行跨度；8bpp 下等于 line_length
    unsigned bpp;               // framebuffer 位深：8 或 32
    uint8_t fb_grey_byte;       // 32bpp 下取灰阶的通道字节偏移
    uint32_t *rgb_buffer;       // native packed RGB frame in logical screen order
    kl_core_rect rgb_drawn,rgb_shown;
    unsigned rgb_enabled, rgb_shift[3];
    uint32_t gray_lut[256];     // 32bpp 下灰阶到本机像素字的映射
    uint32_t page_count;        // yres_virt / yres = 4
    uint32_t cur_page;          // 当前显示的缓冲页
    uint32_t original_xoffset, original_yoffset; // hand back the entry viewport
    size_t mapped_length;      // actual mmap length, may be below virtual geometry
    uint8_t *render_buffer, *shown_buffer; // optional cached RAM frames; EPDC still reads mmap
    uint8_t *mm;                // mmap 基址（整个虚拟屏）
    uint32_t marker;
    /* Opt-in buffered classic updates: keep the submitted mmap page immutable until
       flush, before the next publication/viewport change or close. */
    uint32_t pending_markers[KL_CORE_EINK_PENDING_MARKERS];unsigned pending_count;
    int update_completion_lost; /* Pearl consumed a timed-out marker. Runner owns recovery. */
    int defer_ui,defer_text;
    int retain_on_close; /* entry-window sessions hand their final frame to runner */
    // 帧状态
    kl_core_rect dirty;              // 上一帧脏区（用于精确刷新）
    int have_dirty;
    unsigned clean_interval;   // 0 preserves the legacy per-mode threshold
    unsigned ui_changes;       // substantial UI transitions since last GC16 clean
    unsigned partial_changes;  // substantial partial updates since last clean
    int last_ui_update;
    unsigned reading_mode;int reading_mode_changed,frame_has_images;
    int night_mode,night_mode_changed,night_legacy;
    int night_hardware;         // Voyage Y8 supports inversion on individual updates
    uint64_t inverted_pages;   // backing pages written in EPDC input polarity
    kl_core_rect selection_damage;int selection_fast;
    /* The published target stays immutable until all accepted strips drain.
       Frames only submit regions; RAM render buffers remain available. */
    struct {
        kl_core_rect body,header,footer;
        unsigned step,steps,delay,chrome;int active,direction,requested,interrupted,clean_after; /* 1 due, 2 submitted and awaiting fence */
        uint64_t due_ms,started_ms;
    } animation;
#ifdef KL_CORE_KOBO_SAGE
    void *platform; /* Kobo-only backend; Kindle layout and driver remain unchanged. */
#endif
} kl_core_eink;

static inline uint32_t kl_core_eink_panel_height(const kl_core_eink *e){return e->landscape?e->xres:e->yres;}
static inline uint32_t kl_core_eink_panel_width(const kl_core_eink *e){return e->landscape?e->yres:e->xres;}
static inline void kl_core_eink_panel_point(const kl_core_eink *e,uint32_t x,uint32_t y,uint32_t *px,uint32_t *py){
    *px=e->landscape==1?e->yres-1-y:e->landscape==3?y:x;
    *py=e->landscape==1?x:e->landscape==3?e->xres-1-x:y;
    if(e->orientation_flip){*px=kl_core_eink_panel_width(e)-1-*px;*py=kl_core_eink_panel_height(e)-1-*py;}
}

// 打开/关闭
int  kl_core_eink_open(kl_core_eink *e);
void kl_core_eink_close(kl_core_eink *e);
int kl_core_eink_flush(kl_core_eink *e);
/* Exclusive-owner handoff only: copy the currently visible raw frame to the
   other backing pages without panning, drawing a new scene or sending EPDC. */
int kl_core_eink_retain_frame(kl_core_eink *e);
// Keep pixel drawing/comparison in cached RAM; enable before the first frame.
int kl_core_eink_buffered(kl_core_eink *e);
/* Called after painting each 8-bit color plane; plane zero resets staging. */
int kl_core_eink_rgb_plane(kl_core_eink *e,unsigned plane);
/* Load a plane from the displayed frame for a transparent sleep wallpaper. */
int kl_core_eink_rgb_background(kl_core_eink *e,unsigned plane);
/* Oasis portrait hand switch; never changes the system-wide FB rotation.
   1 changed (caller invalidates saved frames), 0 unchanged, -1 failure. */
int kl_core_eink_orientation(kl_core_eink *e,unsigned rotation);
int kl_core_eink_landscape(kl_core_eink *e,unsigned rotation);
int kl_core_eink_clean_interval(kl_core_eink *e,unsigned pages);
int kl_core_eink_reading_mode(kl_core_eink *e,unsigned mode,int has_images);
/* Pixels are already composed in the requested palette. Drain old work before
   switching waveforms; the next publication must perform one full clean. */
int kl_core_eink_night_mode(kl_core_eink *e,unsigned enabled);
uint8_t *kl_core_eink_page_ptr(const kl_core_eink *e, uint32_t page);

// 当前可绘制页（不等于显示页——先画再翻转）
uint8_t *kl_core_eink_draw_page(kl_core_eink *e);
// 显示页（正在上屏的内容）
uint8_t *kl_core_eink_show_page(kl_core_eink *e);

// 翻转到刚画完的页（页号 = cur_page+1 mod page_count）并刷新
// rect==NULL 或全屏 → 全屏刷新；否则区域刷新
// 返回新的可绘制页指针（翻转后的下一页）
uint8_t *kl_core_eink_flip(kl_core_eink *e, kl_core_rect *rect, kl_core_waveform wf);

// 不翻转，直接在显示页上刷新一块区域（局部更新，如状态栏）
int kl_core_eink_refresh_now(kl_core_eink *e, kl_core_rect *rect, kl_core_waveform wf);

// Compare complete rendered/show pages, ignoring stride padding. 0=no change.
int kl_core_eink_damage(kl_core_eink *e, kl_core_rect *rect, size_t *changed_pixels);
int kl_core_eink_damage_area(kl_core_eink *e, kl_core_rect area, kl_core_rect *rect, size_t *changed_pixels);
typedef struct { kl_core_rect rect; size_t pixels; } kl_core_eink_change;
typedef struct { kl_core_eink_change full, header, body, footer; } kl_core_eink_page_damage;
/* Compare the frame once, partitioned at the body boundaries. */
int kl_core_eink_damage_page(kl_core_eink *e, uint32_t top, uint32_t bottom, kl_core_eink_page_damage *damage);
// Separate distant changed row bands (e.g. top/bottom menus), with 4px padding.
int kl_core_eink_damage_bands(kl_core_eink *e, kl_core_rect rects[KL_CORE_EINK_DAMAGE_BANDS]);
// First frame/full clean periodically; otherwise update only changed bounds.
int kl_core_eink_present(kl_core_eink *e, int ui_update, uint32_t footer_top);
int kl_core_eink_present_area(kl_core_eink *e,int ui_update,uint32_t content_top,uint32_t footer_top);
/* Only an explicit ordinary one-page turn requests animation. Full clean,
   image/UI/unbuffered frames keep the normal presentation path. */
void kl_core_eink_animation_request(kl_core_eink *e,int direction);
/* 1 submitted one due region, 0 idle/not due, -1 failure. Completion remains
   in pending_markers after the final strip, fenced before any publication. */
int kl_core_eink_animation_tick(kl_core_eink *e,uint64_t at_ms);
/* Submit any remaining region, then drain before another publication. No
   trailing whole-page refresh and no change to a freshly drawn render buffer. */
int kl_core_eink_animation_finish(kl_core_eink *e);
/* Selection ink only: DU while dragging, one gray settle after release.
   A page change uses REAGL for the complete new text and resets old drag ink.
   Each call still drains its marker before reusing the framebuffer. */
int kl_core_eink_present_selection(kl_core_eink *e,int dragging,int page_changed);
/* Background underline overlay: changed row bands only, fast DU waveform. */
int kl_core_eink_present_annotation(kl_core_eink *e);
// Store an idle-rendered frame in an unused physical page; never pans or refreshes.
int kl_core_eink_save_page(kl_core_eink *e,uint32_t page);
// Display a stored page with the usual diff/waveform/drain policy.
int kl_core_eink_present_saved(kl_core_eink *e,uint32_t page,int ui_update,uint32_t footer_top);
int kl_core_eink_present_saved_area(kl_core_eink *e,uint32_t page,int ui_update,uint32_t content_top,uint32_t footer_top);

// 便捷绘图（均在“可绘制页”上操作）
void kl_core_eink_fill(kl_core_eink *e, kl_core_rect r, uint8_t gray);
void kl_core_eink_clear(kl_core_eink *e, uint8_t gray);      // 整页填充
// 位图拷贝（8bpp 源）
void kl_core_eink_blit8(kl_core_eink *e, kl_core_rect dst, const uint8_t *src, size_t src_len, uint32_t src_w);
// 矩形描框
void kl_core_eink_rect(kl_core_eink *e, kl_core_rect r, uint8_t gray, uint32_t thickness);

#endif
