#ifndef PREF_SPATIAL_H
#define PREF_SPATIAL_H
#include "prefetcher/pref_common.h"
void pref_spatial_init(HWP* hwp);
void pref_spatial_per_core_done(uns proc_id);
void pref_spatial_dl0_miss(Addr line,Addr pc);
void pref_spatial_dl0_hit(Addr line,Addr pc);
void pref_spatial_umlc_miss(uns8 proc,Addr line,Addr pc,uns32 history);
void pref_spatial_umlc_hit(uns8 proc,Addr line,Addr pc,uns32 history);
#endif
