#include "prefetcher/pref_footprint_vote.h"
#include "prefetcher/pref_footprint_vote.param.h"
#include "prefetcher/footprint_vote_core.h"
#include "prefetcher/pref.param.h"
#include "core.param.h"
#include "frontend/frontend_intf.h"
#include "general.param.h"
#include "globals/assert.h"
#include "globals/utils.h"
#include "memory/memory.param.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct {
  Fv_State state;
  HWP_Info* info;
  HWP_Type destination;
  uns8 proc;
} Fv_Instance;

static Fv_Instance* dcache_instance;
static size_t total_hardware_bytes;

static int issue(void* opaque, uint64_t line) {
  const Fv_Instance* instance = opaque;
  /* A fresh enqueue and a match in the destination queue both return TRUE. */
  return pref_addto_dest_req_queue(instance->proc, instance->destination,
                                  (Addr)line, instance->info->id);
}

static void observe(Addr line, Addr pc, bool cache_need) {
  if (!dcache_instance) return;
  if (dcache_instance->state.config.history_pack) {
    ASSERTUM(0, ((uint64_t)line >> 58) == 0,
             "FOOTPRINTVOTE packed history received a nonzero DCACHE address prefix\n");
    ASSERTUM(0, pc == UINT64_MAX || ((uint64_t)pc >> 58) == 0,
             "FOOTPRINTVOTE packed history received a nonzero PC prefix\n");
  }
  fv_observe_need(&dcache_instance->state, (uint64_t)(line >> LOG2(DCACHE_LINE_SIZE)),
                  (uint64_t)pc, cache_need, issue, dcache_instance);
}

void pref_footprint_vote_init(HWP* hwp) {
  if (!pref_hwp_enabled(hwp)) return;
  ASSERTUM(0, !dcache_instance, "FOOTPRINTVOTE may initialize only once\n");
  ASSERTUM(0, NUM_CORES == 1, "FOOTPRINTVOTE requires a single core\n");
  ASSERTUM(0, DCACHE_LINE_SIZE == 64, "FOOTPRINTVOTE requires 64-byte cache lines\n");
  ASSERTUM(0, pref_hwp_instance_enabled(hwp, PREF_TRAIN_LEVEL_DCACHE) &&
             !pref_hwp_instance_enabled(hwp, PREF_TRAIN_LEVEL_UMLC) &&
             !pref_hwp_instance_enabled(hwp, PREF_TRAIN_LEVEL_UL1),
           "FOOTPRINTVOTE supports exactly one DCACHE training instance\n");

  HWP_Type destination = pref_hwp_instance_dest(hwp, PREF_TRAIN_LEVEL_DCACHE);
  ASSERTUM(0, destination == PREF_TO_DCACHE || destination == PREF_TO_UMLC,
           "FOOTPRINTVOTE supports only DCACHE/MLC destinations\n");
  Fv_Config config = {
    .active_entries = PREF_FOOTPRINT_VOTE_ACTIVE_ENTRIES,
    .history_entries = PREF_FOOTPRINT_VOTE_HISTORY_ENTRIES,
    .max_idle = PREF_FOOTPRINT_VOTE_MAX_IDLE,
    .degree = PREF_FOOTPRINT_VOTE_DEGREE,
    .min_samples = PREF_FOOTPRINT_VOTE_MIN_SAMPLES,
    .vote_percent = PREF_FOOTPRINT_VOTE_VOTE_PERCENT,
    .duplicate_window = PREF_FOOTPRINT_VOTE_DUPLICATE_WINDOW,
    .need_mode = PREF_FOOTPRINT_VOTE_NEED_MODE,
    .history_pack = PREF_FOOTPRINT_VOTE_HISTORY_PACK,
  };
  ASSERTUM(0, fv_config_valid(&config), "FOOTPRINTVOTE parameter bounds exceeded\n");
  if (config.history_pack) {
#ifdef ENABLE_PT_MEMTRACE
    ASSERTUM(0, FRONTEND == FE_MEMTRACE, "FOOTPRINTVOTE packed history requires the memtrace frontend\n");
#else
    ASSERTUM(0, FALSE, "FOOTPRINTVOTE packed history requires a memtrace-enabled build\n");
#endif
  }
  if (config.need_mode != FV_NEED_OFF) {
    ASSERTUM(0, PREF_DL0_MISS_ON && PREF_DL0_HIT_ON,
             "FOOTPRINTVOTE need mode requires DCACHE miss and hit callbacks\n");
  }
  total_hardware_bytes = fv_hardware_bytes(&config) +
    FV_ADAPTER_INSTANCE_HARDWARE_BYTES + FV_ADAPTER_SHARED_HARDWARE_BYTES;
  ASSERTUM(0, total_hardware_bytes <= FV_TOTAL_BUDGET_BYTES - FV_RETAINED_PCD_AMP_BYTES,
           "FOOTPRINTVOTE exceeds the metadata budget reserved for the composition\n");

  Fv_Instance* instance = calloc(1, sizeof(*instance));
  ASSERTUM(0, instance, "FOOTPRINTVOTE instance allocation failed\n");
  int initialized = fv_init(&instance->state, &config);
  ASSERTUM(0, initialized, "FOOTPRINTVOTE core allocation failed\n");
  instance->info = hwp->hwp_info;
  instance->destination = destination;
  instance->proc = 0;
  dcache_instance = instance;
  hwp->hwp_info->enabled = TRUE;
}

void pref_footprint_vote_dl0_miss(Addr line, Addr pc) {
  observe(line, pc, true);
}

void pref_footprint_vote_dl0_hit(Addr line, Addr pc) {
  observe(line, pc, false);
}

void pref_footprint_vote_dl0_pref_hit(Addr line, Addr pc) {
  observe(line, pc, true);
}

void pref_footprint_vote_per_core_done(uns proc_id) {
  if (proc_id != 0 || !dcache_instance) return;
  FILE* output = fopen("footprint_vote.0.json", "w");
  if (!output) return;
  fprintf(output,
          "{\"schema\":1,\"scope\":\"cumulative including warmup\","
          "\"total_new_hardware_bytes\":%zu,\"standalone_total_hardware_bound_bytes\":%zu,"
          "\"with_pcd_amp_total_hardware_bound_bytes\":%zu,\"budget_bytes\":%u,"
          "\"instances\":[{\"training\":\"DCACHE\",\"destination\":\"%s\"",
          total_hardware_bytes, FV_RETAINED_BASELINE_BYTES + total_hardware_bytes,
          FV_RETAINED_PCD_AMP_BYTES + total_hardware_bytes, FV_TOTAL_BUDGET_BYTES,
          dcache_instance->destination == PREF_TO_DCACHE ? "DCACHE" : "MLC");

  const Fv_Counters* counters = &dcache_instance->state.counters;
#define FV_COUNTER(name) fprintf(output, ",\"" #name "\":%" PRIu64, counters->name)
  FV_COUNTER(observations);
  FV_COUNTER(allocations);
  FV_COUNTER(active_hits);
  FV_COUNTER(idle_closures);
  FV_COUNTER(replacement_closures);
  FV_COUNTER(history_updates);
  FV_COUNTER(exact_hits);
  FV_COUNTER(vote_hits);
  FV_COUNTER(vote_samples);
  FV_COUNTER(predicted_lines);
  fprintf(output, ",\"enqueued_or_matched\":%" PRIu64, counters->enqueued);
  FV_COUNTER(queue_full);
  FV_COUNTER(duplicates);
  if (dcache_instance->state.config.history_pack)
    fprintf(output, ",\"history_pack\":%" PRIu32, dcache_instance->state.config.history_pack);
  if (dcache_instance->state.config.need_mode != FV_NEED_OFF) {
    fprintf(output, ",\"need_mode\":%" PRIu32, dcache_instance->state.config.need_mode);
    FV_COUNTER(need_generations);
    FV_COUNTER(need_full_bits);
    FV_COUNTER(need_mask_bits);
    FV_COUNTER(need_trigger_only_generations);
  }
#undef FV_COUNTER
  fputs("}]}\n", output);
  fclose(output);
}
