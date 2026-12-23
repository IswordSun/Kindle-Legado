#include "frontlight.h"
#include "lipc.h"
int kl_core_frontlight_read(kl_core_frontlight *light) {
    if(!light)return -1;kl_core_frontlight next={0};
    if(kl_core_lipc_get_int("flMaxIntensity",&next.max)||next.max<1||
       kl_core_lipc_get_int("flIntensity",&next.level)||next.level>next.max)return -1;
    *light=next;return 0;
}
int kl_core_frontlight_set(kl_core_frontlight *light,int level) {
    if(!light||light->max<1||light->max>255||level<0||level>light->max)return -1;
    if(kl_core_lipc_set_int("flIntensity",level))return -1;
    int actual;if(kl_core_lipc_get_int("flIntensity",&actual)||actual>light->max)return -1;
    light->level=actual;return 0;
}
