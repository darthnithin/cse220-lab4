#ifndef FOOTPRINT_VOTE_CORE_H
#define FOOTPRINT_VOTE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FV_ACTIVE_WAYS 4U
#define FV_HISTORY_WAYS 8U
#define FV_RECENT_ENTRIES 256U

enum {
  FV_NEED_OFF = 0,
  FV_NEED_OBSERVE = 1,
  FV_NEED_TRAIN = 2,
};

typedef struct {
  uint32_t active_entries, history_entries, max_idle, degree;
  uint32_t min_samples, vote_percent, duplicate_window;
  uint32_t need_mode, history_pack;
} Fv_Config;

typedef struct {
  uint64_t observations, allocations, active_hits;
  uint64_t idle_closures, replacement_closures, history_updates;
  uint64_t exact_hits, vote_hits, vote_samples, predicted_lines;
  uint64_t enqueued, queue_full, duplicates;
  /* Closed generations only. Both masks include the required trigger. */
  uint64_t need_generations, need_full_bits, need_mask_bits, need_trigger_only_generations;
} Fv_Counters;

typedef struct Fv_Active Fv_Active;
typedef struct Fv_Recent Fv_Recent;

typedef struct {
  Fv_Config config;
  Fv_Counters counters;
  uint32_t tick;
  Fv_Active *active;
  void *history;
  Fv_Recent *recent;
} Fv_State;

typedef int (*Fv_Emit)(void *opaque, uint64_t line);

bool fv_config_valid(const Fv_Config *config);
size_t fv_hardware_bytes(const Fv_Config *config);
bool fv_init(Fv_State *state, const Fv_Config *config);
void fv_destroy(Fv_State *state);

/* One real demand observation. The address is a 64-byte line number. */
void fv_observe(Fv_State *state, uint64_t line, uint64_t pc,
                Fv_Emit emit, void *opaque);

/* cache_need is true for a D-cache miss or first demand hit on a prefetched
 * line. The unclassified callback above represents an ordinary hit. */
void fv_observe_need(Fv_State *state, uint64_t line, uint64_t pc,
                     bool cache_need, Fv_Emit emit, void *opaque);

#endif
