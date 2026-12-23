/* Refresh the stock framebuffer after the runner restores its pixels. */
#include "eink/eink.h"
#include <stdio.h>
#include <string.h>
int main(int argc,char **argv){
    int retain=argc==2&&!strcmp(argv[1],"--retain-frame");
    int partial=argc==2&&!strcmp(argv[1],"--partial");
    if(argc!=1&&!retain&&!partial)return 2;
    kl_core_eink e;if(kl_core_eink_open(&e))return 1;
    kl_core_rect screen={.width=e.xres,.height=e.yres};
    int rc=retain?kl_core_eink_retain_frame(&e):kl_core_eink_refresh_now(&e,partial?&screen:NULL,partial?KL_CORE_WF_GC16_FAST:KL_CORE_WF_GC16);
    if(partial&&!rc)puts("stock refresh mode=partial");
    kl_core_eink_close(&e);return rc?1:0;
}
