#ifndef KL_CORE_FRONTLIGHT_H
#define KL_CORE_FRONTLIGHT_H
typedef struct { int level,max; } kl_core_frontlight;
/* Uses powerd's device scale; unsupported/failing devices return -1 unchanged. */
int kl_core_frontlight_read(kl_core_frontlight *light);
int kl_core_frontlight_set(kl_core_frontlight *light,int level);
#endif
