#ifndef ACCESSMAP_CORE_H
#define ACCESSMAP_CORE_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint32_t regions, region_lines, degree, distance, evidence, max_stride;
  uint32_t same_page, admit_hits, duplicate_window;
} Am_Config;
typedef struct {
  uint64_t tag, accessed, requested;
  uint8_t valid, age;
} Am_Region;
typedef struct { uint64_t line; uint32_t epoch; uint8_t valid; } Am_Recent;
typedef struct {
  uint64_t observations, admitted, repeats, predictions, enqueued;
  uint64_t queue_full, duplicates, boundary, matches;
} Am_Counters;
typedef struct {
  Am_Config config;
  Am_Region* regions;
  Am_Recent recent[128];
  uint32_t epoch;
  Am_Counters counters;
} Am_State;
typedef int (*Am_Emit)(void* opaque, uint64_t line);
int am_config_valid(const Am_Config* c);
size_t am_hardware_bytes(const Am_Config* c);
int am_init(Am_State* s, const Am_Config* c);
void am_destroy(Am_State* s);
void am_observe(Am_State* s, uint64_t line, int is_hit, Am_Emit emit, void* opaque);
#endif
