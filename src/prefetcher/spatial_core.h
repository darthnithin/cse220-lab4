#ifndef SPATIAL_CORE_H
#define SPATIAL_CORE_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint32_t active_entries, history_entries, region_lines, degree;
  uint32_t threshold, rotate, generation_window, pressure_gate;
  uint32_t history_ways;
} Spatial_Config;
typedef struct {
  uint64_t region, trigger_pc;
  uint32_t last_epoch;
  uint8_t trigger_offset, valid, age;
} Spatial_Active;
typedef struct {
  uint64_t pc;
  uint8_t offset, valid, age;
} Spatial_History;
typedef struct {
  uint64_t observations, rejected_pc, generations, learned, history_hits;
  uint64_t predictions, enqueued, queue_full, duplicates, timeout;
  /* Evaluated windows, throttled windows that started, pending callbacks
     blocked by cooldown, and actual gated enqueue API calls. */
  uint64_t gate_windows, gate_throttled_windows, gate_suppressed, gate_probes;
} Spatial_Counters;
typedef struct {
  uint16_t observations, starts, timeouts, attempts, refusals;
  uint8_t throttled, probe_cooldown;
} Spatial_Gate;
typedef struct {
  Spatial_Config config;
  /* Each allocation has these tags first, then width-specific mask words. */
  Spatial_Active* active;
  Spatial_History* history;
  uint32_t epoch;
  Spatial_Counters counters;
  Spatial_Gate gate;
} Spatial_State;
typedef int (*Spatial_Emit)(void* opaque, uint64_t line);
int spatial_config_valid(const Spatial_Config* config);
size_t spatial_hardware_bytes(const Spatial_Config* config);
int spatial_init(Spatial_State* state, const Spatial_Config* config);
void spatial_destroy(Spatial_State* state);
void spatial_observe(Spatial_State* state, uint64_t line, uint64_t pc,
                     int is_hit, Spatial_Emit emit, void* opaque);
#endif
