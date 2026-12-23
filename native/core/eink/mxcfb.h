#ifndef KL_CORE_MXCFB_ABI_H
#define KL_CORE_MXCFB_ABI_H
#include <stdint.h>
#include <sys/ioctl.h>
/* Public kernel ABI layouts. */
struct kl_core_mxcfb_rect {uint32_t top,left,width,height;};
struct kl_core_mxcfb_alt {uint32_t phys_addr,width,height;struct kl_core_mxcfb_rect region;};
struct kl_core_mxcfb_update_data {
 struct kl_core_mxcfb_rect update_region;uint32_t waveform_mode,update_mode,update_marker;
 uint32_t hist_bw_waveform_mode,hist_gray_waveform_mode;int32_t temp;uint32_t flags;struct kl_core_mxcfb_alt alt;
};
struct kl_core_mxcfb_rex {
 struct kl_core_mxcfb_rect update_region;uint32_t waveform_mode,update_mode,update_marker;
 int32_t temp;uint32_t flags;int32_t dither_mode,quant_bit;struct kl_core_mxcfb_alt alt;
 uint32_t hist_bw_waveform_mode,hist_gray_waveform_mode;
};
struct kl_core_mxcfb_zelda {struct kl_core_mxcfb_rex base;uint32_t ts_pxp,ts_epdc;};
struct kl_core_mxcfb_mtk {
 struct kl_core_mxcfb_rect update_region;uint32_t waveform_mode,update_mode,update_marker;
 int32_t temp;uint32_t flags;int32_t dither_mode,quant_bit;struct kl_core_mxcfb_alt alt;
 uint32_t swipe_direction,swipe_steps,hist_bw_waveform_mode,hist_gray_waveform_mode,ts_pxp,ts_epdc;
};
enum { KL_CORE_EPDC_ENABLE_INVERSION=1, KL_CORE_MTK_ENABLE_SWIPE=0x10000, KL_CORE_MTK_SWIPE_DOWN=0, KL_CORE_MTK_SWIPE_UP=1,
       KL_CORE_MTK_SWIPE_LEFT=2, KL_CORE_MTK_SWIPE_RIGHT=3, KL_CORE_MTK_SWIPE_STEPS=12 };
struct kl_core_mxcfb_panel_info {char waveform_file[100];int32_t vcom,temp,zone;};
#define KL_CORE_MXCFB_GET_PANEL_INFO _IOR('F',0x30,struct kl_core_mxcfb_panel_info)
struct kl_core_mxcfb_marker {uint32_t marker,collision_test;};
#define KL_CORE_MXCFB_SEND_UPDATE _IOW('F',0x2E,struct kl_core_mxcfb_update_data)
#define KL_CORE_MXCFB_SEND_REX _IOW('F',0x2E,struct kl_core_mxcfb_rex)
#define KL_CORE_MXCFB_SEND_ZELDA _IOW('F',0x2E,struct kl_core_mxcfb_zelda)
#define KL_CORE_MXCFB_SEND_MTK _IOW('F',0x2E,struct kl_core_mxcfb_mtk)
#define KL_CORE_MXCFB_WAIT_UPDATE _IOWR('F',0x2F,struct kl_core_mxcfb_marker)
/* PW1 final 5.6.1.1 GPL include/linux/mxcfb.h: one input uint32_t. */
#define KL_CORE_MXCFB_WAIT_PEARL _IOW('F',0x2F,uint32_t)
typedef char kl_core_abi_classic_size[sizeof(struct kl_core_mxcfb_update_data)==72?1:-1];
typedef char kl_core_abi_rex_size[sizeof(struct kl_core_mxcfb_rex)==80?1:-1];
typedef char kl_core_abi_zelda_size[sizeof(struct kl_core_mxcfb_zelda)==88?1:-1];
typedef char kl_core_abi_mtk_size[sizeof(struct kl_core_mxcfb_mtk)==96?1:-1];
#ifdef __linux__
typedef char kl_core_abi_classic_ioctl[KL_CORE_MXCFB_SEND_UPDATE==0x4048462e?1:-1];
typedef char kl_core_abi_rex_ioctl[KL_CORE_MXCFB_SEND_REX==0x4050462e?1:-1];
typedef char kl_core_abi_zelda_ioctl[KL_CORE_MXCFB_SEND_ZELDA==0x4058462e?1:-1];
typedef char kl_core_abi_mtk_ioctl[KL_CORE_MXCFB_SEND_MTK==0x4060462e?1:-1];
typedef char kl_core_abi_wait_ioctl[KL_CORE_MXCFB_WAIT_UPDATE==0xc008462f?1:-1];
typedef char kl_core_abi_pearl_wait_ioctl[KL_CORE_MXCFB_WAIT_PEARL==0x4004462f?1:-1];
#endif
#endif
