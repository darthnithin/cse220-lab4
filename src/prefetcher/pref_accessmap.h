#ifndef PREF_ACCESSMAP_H
#define PREF_ACCESSMAP_H
#include "prefetcher/pref_common.h"
void pref_accessmap_init(HWP* hwp);
void pref_accessmap_per_core_done(uns proc_id);
void pref_accessmap_dl0_miss(Addr line, Addr pc);
void pref_accessmap_dl0_hit(Addr line, Addr pc);
void pref_accessmap_umlc_miss(uns8 proc_id, Addr line, Addr pc, uns32 history);
void pref_accessmap_umlc_hit(uns8 proc_id, Addr line, Addr pc, uns32 history);
#endif
