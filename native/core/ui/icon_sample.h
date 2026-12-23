#ifndef KL_CORE_UI_ICON_SAMPLE_H
#define KL_CORE_UI_ICON_SAMPLE_H
#include <stdint.h>
#include <stddef.h>
/* 4x4 coverage at a rounded corner; x/y are the local pixel from its outer
   corner. Straight edges remain exact pixels, only the curve is blended. */
static inline unsigned kl_core_ui_corner_alpha(int radius,int x,int y){
    if(radius<1||x>=radius||y>=radius)return 255;
    int dx=(radius-x)*8-4,dy=(radius-y)*8-4,r=radius*8;
    int near_x=dx-3,near_y=dy-3;
    if(near_x*near_x+near_y*near_y>r*r)return 0;
    if((dx+3)*(dx+3)+(dy+3)*(dy+3)<=r*r)return 255;
    unsigned inside=0;
    for(int sy=-3;sy<=3;sy+=2)for(int sx=-3;sx<=3;sx+=2)
        if((dx+sx)*(dx+sx)+(dy+sy)*(dy+sy)<=r*r)inside++;
    return (inside*255+8)/16;
}
/* Integrate vector-mask coverage over each destination pixel, preserving
   narrow strokes and smooth diagonals when scaling down to UI sizes. */
static inline unsigned kl_core_ui_icon_alpha(const unsigned char *alpha,unsigned sw,unsigned sh,
                                       unsigned x,unsigned y,unsigned dw,unsigned dh){
    if(!alpha||!sw||!sh||!dw||!dh||x>=dw||y>=dh)return 0;
    uint64_t left=(uint64_t)x*sw,right=(uint64_t)(x+1)*sw;
    uint64_t top=(uint64_t)y*sh,bottom=(uint64_t)(y+1)*sh,sum=0;
    for(unsigned sy=(unsigned)(top/dh);(uint64_t)sy*dh<bottom;sy++){
        uint64_t a=(uint64_t)sy*dh,b=(uint64_t)(sy+1)*dh;
        uint64_t wy=(b<bottom?b:bottom)-(a>top?a:top);
        for(unsigned sx=(unsigned)(left/dw);(uint64_t)sx*dw<right;sx++){
            a=(uint64_t)sx*dw;b=(uint64_t)(sx+1)*dw;
            uint64_t wx=(b<right?b:right)-(a>left?a:left);
            sum+=(uint64_t)alpha[(size_t)sy*sw+sx]*wx*wy;
        }
    }
    uint64_t area=(uint64_t)sw*sh;return (unsigned)((sum+area/2)/area);
}
#endif
