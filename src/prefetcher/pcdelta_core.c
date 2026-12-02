/* Bounded online PC/line-address history. No model-private state is consumed. */
#include "pcdelta_core.h"
#include <stdlib.h>
#include <string.h>

enum {
  PCD_CONFIDENCE_MASK = 7,
  PCD_PC_HISTORY_SHIFT = 3,
  PCD_PC_HISTORY_MASK = 3 << PCD_PC_HISTORY_SHIFT,
  PCD_PC_VALID = 1 << 5,
  PCD_PATTERN_VALID = 1 << 3,
  PCD_PATTERN_FLAG_BITS = 4,
  PCD_PATTERN_PACK_MIN_ROWS = 2048,
  PCD_PATTERN_PACK_KEY_BYTES = 7,
  PCD_MIXED_SET_BITS = 9,
  PCD_MIXED_ENTRIES = 2 << PCD_MIXED_SET_BITS,
  PCD_MIXED_MAX_DELTA = 64,
  PCD_MIXED_TAG_BYTES = 7,
  PCD_PC_DELTA_COUNT = 3
};

static uint64_t mix64(uint64_t x) {
  /* A small XOR-fold network, not a multiplier-based software hash. */
  x ^= x >> 33; x ^= x >> 17; x ^= x >> 9;
  return x;
}
static int power2(uint32_t x) { return x && !(x & (x - 1)); }
int pcd_config_valid(const Pcd_Config* c) {
  return power2(c->entries) && c->entries >= 64 && c->entries <= 2048 &&
    power2(c->patterns) && c->patterns >= 128 && c->patterns <= 4096 &&
    c->degree <= 8 && c->distance <= 16 && c->confidence >= 1 &&
    c->confidence <= 7 && c->max_delta >= 1 && c->max_delta <= 32767 &&
    c->mode <= 1 && c->same_page <= 1 && power2(c->page_lines) &&
    c->duplicate_window <= 1024;
}
static int mixed_layout(const Pcd_Config* c) {
  return c->entries==PCD_MIXED_ENTRIES && c->max_delta<=PCD_MIXED_MAX_DELTA;
}
static size_t pc_tag_width(const Pcd_Config* c) {
  return mixed_layout(c) ? PCD_MIXED_TAG_BYTES : sizeof(uint64_t);
}
static size_t pc_delta_width(const Pcd_Config* c) {
  return mixed_layout(c) ? PCD_PC_DELTA_COUNT * sizeof(int8_t) : sizeof(Pcd_PC_Deltas);
}
static size_t pattern_delta_width(const Pcd_Config* c) {
  return mixed_layout(c) ? sizeof(int8_t) : sizeof(int16_t);
}
static size_t pattern_key_bytes(uint32_t patterns) {
  if (patterns < PCD_PATTERN_PACK_MIN_ROWS) return (size_t)patterns * sizeof(uint64_t);
  size_t rows = (size_t)patterns * PCD_PATTERN_PACK_KEY_BYTES;
  return rows + (patterns == PCD_PATTERN_PACK_MIN_ROWS ? patterns / 8U : 0U);
}
size_t pcd_hardware_bytes(const Pcd_Config* c) {
  /* PC rows: exact tag, full line, three signed deltas and one flag byte.
     Pattern rows: exact tag, flags and one signed delta.
     LRU: one bit per two-way PC set. Recent/control fields are intact. */
  return (size_t)c->entries*(pc_tag_width(c)+sizeof(uint64_t)+pc_delta_width(c)+1U) +
    pattern_key_bytes(c->patterns) + (size_t)c->patterns*pattern_delta_width(c) +
    c->entries/16 +
    128*(8+4+1) + 10*4 + 4 + 10*8;
}
int pcd_init(Pcd_State* s, const Pcd_Config* c) {
  if (!pcd_config_valid(c)) return 0;
  memset(s,0,sizeof(*s)); s->config=*c;
  s->pc_tags=calloc(c->entries,pc_tag_width(c));
  s->pc_lines=calloc(c->entries,sizeof(*s->pc_lines));
  s->pc_deltas=calloc(c->entries,pc_delta_width(c));
  s->pc_flags=calloc(c->entries,sizeof(*s->pc_flags));
  s->pattern_keys=calloc(pattern_key_bytes(c->patterns),1);
  s->pattern_deltas=calloc(c->patterns,pattern_delta_width(c));
  s->lru=calloc(c->entries/16,sizeof(*s->lru));
  if (!s->pc_tags || !s->pc_lines || !s->pc_deltas || !s->pc_flags ||
      !s->pattern_keys || !s->pattern_deltas || !s->lru) {
    pcd_destroy(s);
    return 0;
  }
  return 1;
}
void pcd_destroy(Pcd_State* s) {
  free(s->pc_tags);
  free(s->pc_lines);
  free(s->pc_deltas);
  free(s->pc_flags);
  free(s->pattern_keys);
  free(s->pattern_deltas);
  free(s->lru);
  memset(s,0,sizeof(*s));
}
static uint64_t load_short_key(const uint8_t* bytes,unsigned len) {
  uint64_t key=0;
  for (unsigned i=0;i<len;++i) key|=(uint64_t)bytes[i] << (8U*i);
  return key;
}
static void store_short_key(uint8_t* bytes,unsigned len,uint64_t key) {
  for (unsigned i=0;i<len;++i) bytes[i]=(uint8_t)(key >> (8U*i));
}
static uint64_t pc_tag(uint64_t pc) {
  /* Drop the low nine bits of pc>>2 which the set fixes given its other
     bits. The three XOR shifts are all at least nine, so their low-nine-bit
     contributions depend only on the stored high bits. Retain PC bits 0-1. */
  return ((pc >> (PCD_MIXED_SET_BITS+2U)) << 2U) | (pc & 3U);
}
static uint64_t load_pc_tag(const Pcd_State* s,unsigned index) {
  if (!mixed_layout(&s->config)) return ((const uint64_t*)s->pc_tags)[index];
  return load_short_key(s->pc_tags+index*PCD_MIXED_TAG_BYTES,PCD_MIXED_TAG_BYTES);
}
static void store_pc_tag(Pcd_State* s,unsigned index,uint64_t tag) {
  if (!mixed_layout(&s->config)) {
    ((uint64_t*)s->pc_tags)[index]=tag;
    return;
  }
  store_short_key(s->pc_tags+index*PCD_MIXED_TAG_BYTES,PCD_MIXED_TAG_BYTES,tag);
}
static uint64_t load_pc(const Pcd_State* s,unsigned index) {
  uint64_t tag=load_pc_tag(s,index);
  if (!mixed_layout(&s->config)) return tag;
  uint64_t high=(tag & ~UINT64_C(3)) << PCD_MIXED_SET_BITS;
  uint64_t low=(index/2U) ^ (mix64(high >> 2U)&(PCD_MIXED_ENTRIES/2U-1U));
  return high | (low << 2U) | (tag & 3U);
}
static Pcd_PC_Deltas load_pc_deltas(const Pcd_State* s,unsigned index) {
  if (!mixed_layout(&s->config)) return ((const Pcd_PC_Deltas*)s->pc_deltas)[index];
  const int8_t* d=(const int8_t*)s->pc_deltas+index*PCD_PC_DELTA_COUNT;
  return (Pcd_PC_Deltas){.stride=d[0],.delta1=d[1],.delta2=d[2]};
}
static void store_pc_deltas(Pcd_State* s,unsigned index,Pcd_PC_Deltas deltas) {
  if (!mixed_layout(&s->config)) {
    ((Pcd_PC_Deltas*)s->pc_deltas)[index]=deltas;
    return;
  }
  int8_t* d=(int8_t*)s->pc_deltas+index*PCD_PC_DELTA_COUNT;
  d[0]=(int8_t)deltas.stride;
  d[1]=(int8_t)deltas.delta1;
  d[2]=(int8_t)deltas.delta2;
}
static int16_t load_pattern_delta(const Pcd_State* s,size_t index) {
  if (mixed_layout(&s->config)) return ((const int8_t*)s->pattern_deltas)[index];
  return ((const int16_t*)s->pattern_deltas)[index];
}
static void store_pattern_delta(Pcd_State* s,size_t index,int16_t delta) {
  if (mixed_layout(&s->config)) ((int8_t*)s->pattern_deltas)[index]=(int8_t)delta;
  else ((int16_t*)s->pattern_deltas)[index]=delta;
}
static uint64_t signature(uint64_t pc, int16_t d1, int16_t d2) {
  return mix64(pc ^ ((uint64_t)(uint16_t)d1 << 32) ^ ((uint64_t)(uint16_t)d2 << 48));
}
static uint64_t pattern_tag(uint64_t tag,uint32_t patterns) {
  /* Selection by the low log2(patterns) bits already identifies those bits.
     Keep every remaining bit of the full uint64 tag, including its top bit.
     The 2048/4096-row payloads use 53/52 bits, followed by four flag bits. */
  if (patterns == 2048U) return (tag >> 11) << PCD_PATTERN_FLAG_BITS;
  if (patterns == 4096U) return (tag >> 12) << PCD_PATTERN_FLAG_BITS;
  return tag & ~((uint64_t)patterns-1U);
}
static size_t pattern_tail_byte(const Pcd_State* s,size_t index) {
  return (size_t)s->config.patterns * PCD_PATTERN_PACK_KEY_BYTES + index/8U;
}
static uint64_t load_pattern_key(const Pcd_State* s,size_t index) {
  if (s->config.patterns < PCD_PATTERN_PACK_MIN_ROWS)
    return ((const uint64_t*)s->pattern_keys)[index];
  const uint8_t* bytes=s->pattern_keys+index*PCD_PATTERN_PACK_KEY_BYTES;
  uint64_t key=load_short_key(bytes,PCD_PATTERN_PACK_KEY_BYTES);
  if (s->config.patterns == PCD_PATTERN_PACK_MIN_ROWS) {
    unsigned upper=s->pattern_keys[pattern_tail_byte(s,index)] >> (index%8U);
    key |= (uint64_t)(upper & 1U) << (PCD_PATTERN_PACK_KEY_BYTES*8U);
  }
  return key;
}
static void store_pattern_key(Pcd_State* s,size_t index,uint64_t key) {
  if (s->config.patterns < PCD_PATTERN_PACK_MIN_ROWS) {
    ((uint64_t*)s->pattern_keys)[index]=key;
    return;
  }
  uint8_t* bytes=s->pattern_keys+index*PCD_PATTERN_PACK_KEY_BYTES;
  store_short_key(bytes,PCD_PATTERN_PACK_KEY_BYTES,key);
  if (s->config.patterns == PCD_PATTERN_PACK_MIN_ROWS) {
    uint8_t* group=&s->pattern_keys[pattern_tail_byte(s,index)];
    uint8_t bit=(uint8_t)(1U << (index%8U));
    if (key >> (PCD_PATTERN_PACK_KEY_BYTES*8U)) *group|=bit;
    else *group&=(uint8_t)~bit;
  }
}
static int pattern_matches(uint64_t key,uint64_t encoded_tag) {
  const uint64_t flags=(UINT64_C(1) << PCD_PATTERN_FLAG_BITS)-1U;
  return (key & PCD_PATTERN_VALID) && (key & ~flags)==encoded_tag;
}
static void train_pattern(Pcd_State* s,uint64_t pc,int16_t d1,int16_t d2,int16_t delta) {
  uint64_t tag=signature(pc,d1,d2);
  size_t index=(size_t)(tag & (s->config.patterns-1U));
  uint64_t key=load_pattern_key(s,index);
  uint64_t encoded_tag=pattern_tag(tag,s->config.patterns);
  unsigned confidence=(unsigned)(key & PCD_CONFIDENCE_MASK);
  if (!pattern_matches(key,encoded_tag)) {
    store_pattern_key(s,index,encoded_tag | PCD_PATTERN_VALID | 1U);
    store_pattern_delta(s,index,delta);
  } else if (load_pattern_delta(s,index)==delta) {
    if (confidence<PCD_CONFIDENCE_MASK) store_pattern_key(s,index,key+1U);
  } else if (confidence) {
    store_pattern_key(s,index,key-1U);
  } else {
    store_pattern_delta(s,index,delta);
    store_pattern_key(s,index,key | 1U);
  }
}
static int16_t predict(const Pcd_State* s,unsigned pc_index,int16_t d1,int16_t d2,unsigned history) {
  if (s->config.mode && history>=2) {
    uint64_t tag=signature(load_pc(s,pc_index),d1,d2);
    size_t index=(size_t)(tag & (s->config.patterns-1U));
    uint64_t key=load_pattern_key(s,index);
    if (pattern_matches(key,pattern_tag(tag,s->config.patterns)) &&
        (key & PCD_CONFIDENCE_MASK)>=s->config.confidence)
      return load_pattern_delta(s,index);
  }
  unsigned stride_conf=s->pc_flags[pc_index] & PCD_CONFIDENCE_MASK;
  return stride_conf>=s->config.confidence ? load_pc_deltas(s,pc_index).stride : 0;
}
static unsigned lru_way(const Pcd_State* s,uint32_t set) {
  return (s->lru[set/8] >> (set%8)) & 1U;
}
static void set_lru_way(Pcd_State* s,uint32_t set,unsigned way) {
  uint8_t bit=(uint8_t)(1U << (set%8));
  uint8_t* group=&s->lru[set/8];
  if (way) *group|=bit;
  else *group&=(uint8_t)~bit;
}
static int add_delta(uint64_t line, int16_t d, uint64_t* result) {
  if (d>0) {
    if (line>UINT64_MAX-(uint16_t)d) return 0;
    *result=line+(uint16_t)d;
  } else {
    uint64_t mag=(uint64_t)(-(int32_t)d);
    if (line<mag) return 0;
    *result=line-mag;
  }
  return d!=0;
}
void pcd_observe(Pcd_State* s, uint64_t line, uint64_t pc, int is_hit,
                 Pcd_Emit emit, void* opaque) {
  uint32_t set=(uint32_t)mix64(pc>>2)&(s->config.entries/2-1);
  unsigned base=2*set;
  unsigned selected=2;
  uint64_t tag=mixed_layout(&s->config) ? pc_tag(pc) : pc;
  ++s->counters.observations; ++s->epoch;
  if (!pc || pc==UINT64_MAX) { ++s->counters.rejected_pc; return; }
  for (unsigned way=0;way<2;++way) {
    unsigned index=base+way;
    if ((s->pc_flags[index] & PCD_PC_VALID) && load_pc_tag(s,index)==tag) {
      selected=way;
      break;
    }
  }
  if (selected==2) {
    if (is_hit) return; /* Admit miss-producing PCs; continue learning on hits. */
    selected=lru_way(s,set);
    if (!(s->pc_flags[base] & PCD_PC_VALID)) selected=0;
    else if (!(s->pc_flags[base+1] & PCD_PC_VALID)) selected=1;
    unsigned index=base+selected;
    store_pc_tag(s,index,tag);
    s->pc_lines[index]=line;
    store_pc_deltas(s,index,(Pcd_PC_Deltas){0});
    s->pc_flags[index]=PCD_PC_VALID;
    set_lru_way(s,set,1-selected);
    ++s->counters.admitted; return;
  }
  set_lru_way(s,set,1-selected);
  unsigned index=base+selected;
  uint64_t previous=s->pc_lines[index];
  if (line==previous) { ++s->counters.same_line; return; }
  s->pc_lines[index]=line;
  uint64_t magnitude=line>previous ? line-previous : previous-line;
  if (magnitude>s->config.max_delta) {
    s->pc_flags[index]=PCD_PC_VALID;
    ++s->counters.rejected_delta;
    return;
  }
  int16_t delta=(int16_t)(line>previous ? (int32_t)magnitude : -(int32_t)magnitude);
  unsigned history=(s->pc_flags[index] & PCD_PC_HISTORY_MASK) >> PCD_PC_HISTORY_SHIFT;
  unsigned stride_conf=s->pc_flags[index] & PCD_CONFIDENCE_MASK;
  Pcd_PC_Deltas deltas=load_pc_deltas(s,index);
  if (history>=2 && s->config.mode) train_pattern(s,pc,deltas.delta1,deltas.delta2,delta);
  if (deltas.stride==delta) { if (stride_conf<PCD_CONFIDENCE_MASK) ++stride_conf; }
  else if (stride_conf) --stride_conf;
  else { deltas.stride=delta; stride_conf=1; }
  deltas.delta2=deltas.delta1;
  deltas.delta1=delta;
  store_pc_deltas(s,index,deltas);
  if (history<2) ++history;
  s->pc_flags[index]=(uint8_t)(PCD_PC_VALID | (history << PCD_PC_HISTORY_SHIFT) | stride_conf);
  if (!s->config.degree) return;
  {
    uint64_t target=line;
    int16_t d1=deltas.delta1,d2=deltas.delta2;
    for (unsigned step=1;step<=s->config.distance+s->config.degree;++step) {
      int16_t d=predict(s,index,d1,d2,history);
      if (!d || !add_delta(target,d,&target)) break;
      /* Preserve Scarab's core-address prefix (58 address bits / 64B line). */
      if ((target>>52)!=(line>>52) ||
          (s->config.same_page && target/s->config.page_lines!=line/s->config.page_lines)) {
        ++s->counters.boundary; break;
      }
      d2=d1;d1=d;if (history<2) ++history;
      if (step<=s->config.distance) continue;
      ++s->counters.predictions;
      Pcd_Recent* r=&s->recent[mix64(target)&127];
      if (r->valid && r->line==target && (uint32_t)(s->epoch-r->epoch)<s->config.duplicate_window) {
        ++s->counters.duplicates;continue;
      }
      if (!emit(opaque,target)) { ++s->counters.queue_full; break; }
      ++s->counters.enqueued;r->valid=1;r->line=target;r->epoch=s->epoch;
    }
  }
}
