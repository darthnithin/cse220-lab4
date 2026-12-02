/* Online access-map pattern matching. New implementation inspired by AMPM:
   Y. Ishii, M. Inaba, K. Hiraki, JILP 13 (2011), v13paper3.pdf.
   Only a bounded map of previously observed demand addresses is consumed. */
#include "accessmap_core.h"
#include <stdlib.h>
#include <string.h>
#define AM_WAYS 4
static uint64_t fold(uint64_t x) { x^=x>>33;x^=x>>17;x^=x>>9;return x; }
static int power2(uint32_t x) { return x && !(x&(x-1)); }
int am_config_valid(const Am_Config* c) {
  return power2(c->regions) && c->regions>=16 && c->regions<=1024 &&
    (c->region_lines==32 || c->region_lines==64) && c->degree<=16 &&
    c->distance<=16 && (c->evidence==2 || c->evidence==3) &&
    c->max_stride>=1 && c->max_stride<=64 && c->same_page<=1 &&
    c->admit_hits<=1 && c->duplicate_window<=1024;
}
size_t am_hardware_bytes(const Am_Config* c) {
  /* Full64-bit region tags and bitmaps; full-byte valid/LRU rank. Recent128
     lines: tag64+epoch32+valid8. Config9x32+epoch32+counters9x64. */
  size_t bits=(size_t)c->regions*(64+64+64+8+8) +
    128*(64+32+8) + 9*32 + 32 + 9*64;
  return (bits+7)/8;
}
int am_init(Am_State* s, const Am_Config* c) {
  if (!am_config_valid(c)) return 0;
  memset(s,0,sizeof(*s));s->config=*c;
  s->regions=(Am_Region*)calloc(c->regions,sizeof(*s->regions));
  return s->regions!=NULL;
}
void am_destroy(Am_State* s) { free(s->regions);memset(s,0,sizeof(*s)); }
static unsigned base_index(const Am_State* s, uint64_t tag) {
  return (unsigned)(fold(tag)&(s->config.regions/AM_WAYS-1))*AM_WAYS;
}
static Am_Region* lookup(Am_State* s, uint64_t tag) {
  unsigned base=base_index(s,tag);
  for (unsigned w=0;w<AM_WAYS;++w) {
    Am_Region* r=&s->regions[base+w];
    if (r->valid && r->tag==tag) return r;
  }
  return NULL;
}
static void touch(Am_State* s, Am_Region* target) {
  unsigned base=base_index(s,target->tag);
  unsigned old=target->age;
  for (unsigned w=0;w<AM_WAYS;++w) {
    Am_Region* r=&s->regions[base+w];
    if (r!=target && r->valid && r->age<old) ++r->age;
  }
  target->age=0;
}
static Am_Region* allocate(Am_State* s, uint64_t tag) {
  unsigned base=base_index(s,tag),victim=0;
  for (unsigned w=0;w<AM_WAYS;++w) {
    Am_Region* r=&s->regions[base+w];
    if (!r->valid) { victim=w;break; }
    if (r->age>s->regions[base+victim].age) victim=w;
  }
  Am_Region* r=&s->regions[base+victim];
  memset(r,0,sizeof(*r));r->tag=tag;r->valid=1;r->age=AM_WAYS;
  touch(s,r);++s->counters.admitted;return r;
}
static int shifted(uint64_t line, int offset, uint64_t* target) {
  if (offset>=0) {
    if (line>UINT64_MAX-(unsigned)offset) return 0;
    *target=line+(unsigned)offset;
  } else {
    uint64_t mag=(uint64_t)(-(int64_t)offset);
    if (line<mag) return 0;
    *target=line-mag;
  }
  /* Scarab's logical address reserves bits above byte address bit57. */
  return (*target>>52)==(line>>52);
}
static int accessed(Am_State* s, uint64_t line) {
  Am_Region* r=lookup(s,line/s->config.region_lines);
  return r && (r->accessed & (UINT64_C(1)<<(line%s->config.region_lines)));
}
static int predicted(Am_State* s, uint64_t line) {
  Am_Region* r=lookup(s,line/s->config.region_lines);
  uint64_t bit=UINT64_C(1)<<(line%s->config.region_lines);
  if (r && ((r->accessed|r->requested)&bit)) return 1;
  Am_Recent* recent=&s->recent[fold(line)&127];
  return recent->valid && recent->line==line &&
    (uint32_t)(s->epoch-recent->epoch)<s->config.duplicate_window;
}
void am_observe(Am_State* s, uint64_t line, int is_hit, Am_Emit emit, void* opaque) {
  ++s->counters.observations;++s->epoch;
  Am_Region* current=lookup(s,line/s->config.region_lines);
  if (!current) {
    if (is_hit && !s->config.admit_hits) return;
    current=allocate(s,line/s->config.region_lines);
  } else touch(s,current);
  uint64_t bit=UINT64_C(1)<<(line%s->config.region_lines);
  if (current->accessed&bit) { ++s->counters.repeats;return; }
  current->accessed|=bit;current->requested&=~bit;
  if (!s->config.degree) return;
  unsigned issued=0;
  for (unsigned magnitude=1;magnitude<=s->config.max_stride;++magnitude) {
    for (unsigned direction=0;direction<2;++direction) {
      int stride=direction ? -(int)magnitude : (int)magnitude;
      int matched=1;
      for (unsigned e=1;e<=s->config.evidence;++e) {
        uint64_t history;
        if (!shifted(line,-stride*(int)e,&history) || !accessed(s,history)) {
          matched=0;break;
        }
      }
      if (!matched) continue;
      ++s->counters.matches;
      /* A fixed bounded lookahead over the detected spatial stride. Distance0
         means the immediately following stride, not a zero-distance request. */
      uint64_t target;
      if (!shifted(line,stride*(int)(s->config.distance+1),&target) ||
          (s->config.same_page && target/64!=line/64)) {
        ++s->counters.boundary;continue;
      }
      ++s->counters.predictions;
      if (predicted(s,target)) { ++s->counters.duplicates;continue; }
      if (!emit(opaque,target)) { ++s->counters.queue_full;return; }
      ++s->counters.enqueued;
      Am_Region* target_region=lookup(s,target/s->config.region_lines);
      if (target_region) target_region->requested|=UINT64_C(1)<<(target%s->config.region_lines);
      Am_Recent* recent=&s->recent[fold(target)&127];
      recent->valid=1;recent->line=target;recent->epoch=s->epoch;
      if (++issued>=s->config.degree) return;
    }
  }
}
