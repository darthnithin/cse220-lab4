#ifndef PREF_PCDELTA_H
#define PREF_PCDELTA_H
#include "prefetcher/pref_common.h"
void pref_pcdelta_init(HWP* hwp);
void pref_pcdelta_per_core_done(uns proc_id);
void pref_pcdelta_dl0_miss(Addr line, Addr pc);
void pref_pcdelta_dl0_hit(Addr line, Addr pc);
void pref_pcdelta_umlc_miss(uns8 proc_id, Addr line, Addr pc, uns32 history);
void pref_pcdelta_umlc_hit(uns8 proc_id, Addr line, Addr pc, uns32 history);
#endif
