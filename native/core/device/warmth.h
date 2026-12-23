#ifndef KL_CORE_WARMTH_H
#define KL_CORE_WARMTH_H
typedef struct { int level,max; } kl_core_warmth;
/* Native powerd currentAmberLevel scale (0..24), as used by KOReader.
   Read must succeed before offering controls; unsupported returns -1 unchanged. */
int kl_core_warmth_read(kl_core_warmth *warmth);
int kl_core_warmth_set(kl_core_warmth *warmth,int level);
#endif
