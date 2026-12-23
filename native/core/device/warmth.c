#include "warmth.h"
#include "lipc.h"
int kl_core_warmth_read(kl_core_warmth *warmth) {
    if(!warmth)return -1;
    kl_core_warmth next={0,24};
    if(kl_core_lipc_get_int("currentAmberLevel",&next.level)||next.level>next.max)return -1;
    *warmth=next;return 0;
}
int kl_core_warmth_set(kl_core_warmth *warmth,int level) {
    if(!warmth||warmth->max!=24||level<0||level>warmth->max)return -1;
    /* Re-read capability; a stale UI snapshot must never authorize a blind write. */
    kl_core_warmth next;if(kl_core_warmth_read(&next)||kl_core_lipc_set_int("currentAmberLevel",level)||kl_core_warmth_read(&next))return -1;
    *warmth=next;return 0;
}
