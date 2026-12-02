#ifndef PCDELTA_CORE_H
#define PCDELTA_CORE_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint32_t entries, patterns, degree, distance, confidence, max_delta, mode;
  uint32_t same_page, page_lines, duplicate_window;
} Pcd_Config;
typedef struct {
  int16_t stride, delta1, delta2;
} Pcd_PC_Deltas;
typedef struct { uint64_t line; uint32_t epoch; uint8_t valid; } Pcd_Recent;
typedef struct {
  uint64_t observations, admitted, same_line, rejected_pc, rejected_delta;
  uint64_t predictions, enqueued, queue_full, duplicates, boundary;
} Pcd_Counters;
typedef struct {
  Pcd_Config config;
  /* Select seven-byte tags and signed-byte deltas or their full-width
     counterparts. Line addresses always retain all 64 bits. */
  uint8_t* pc_tags;
  uint64_t* pc_lines;
  void* pc_deltas;
  uint8_t* pc_flags;
  /* One key allocation. Large geometries store 7-byte rows and, for 2048
     rows, a one-bit-per-row tail. Smaller geometries retain 8-byte keys. */
  uint8_t* pattern_keys;
  void* pattern_deltas;
  uint8_t* lru;
  Pcd_Recent recent[128];
  uint32_t epoch;
  Pcd_Counters counters;
} Pcd_State;
typedef int (*Pcd_Emit)(void* opaque, uint64_t line);

int pcd_config_valid(const Pcd_Config* config);
size_t pcd_hardware_bytes(const Pcd_Config* config);
int pcd_init(Pcd_State* state, const Pcd_Config* config);
void pcd_destroy(Pcd_State* state);
void pcd_observe(Pcd_State* state, uint64_t line, uint64_t pc, int is_hit,
                 Pcd_Emit emit, void* opaque);
#endif
