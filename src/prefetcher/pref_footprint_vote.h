#ifndef PREF_FOOTPRINT_VOTE_H
#define PREF_FOOTPRINT_VOTE_H

#include "prefetcher/pref_common.h"

/* Destination32 + processor8 per instance, and a shared byte-total64.
   Host pointers and allocation bookkeeping are simulator implementation details. */
#define FV_ADAPTER_INSTANCE_HARDWARE_BYTES 5U
#define FV_ADAPTER_SHARED_HARDWARE_BYTES 8U
#define FV_RETAINED_BASELINE_BYTES 77984U
#define FV_RETAINED_PCD_AMP_BYTES 135564U
#define FV_TOTAL_BUDGET_BYTES 256000U

void pref_footprint_vote_init(HWP* hwp);
void pref_footprint_vote_per_core_done(uns proc_id);
void pref_footprint_vote_dl0_miss(Addr line, Addr pc);
void pref_footprint_vote_dl0_hit(Addr line, Addr pc);
void pref_footprint_vote_dl0_pref_hit(Addr line, Addr pc);

#endif
