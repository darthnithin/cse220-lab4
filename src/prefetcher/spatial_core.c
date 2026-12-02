/* SMS-inspired online region footprints. No trace/model-private inputs. */
#include "spatial_core.h"
#include <stdlib.h>
#include <string.h>

enum {
  SPATIAL_GATE_WINDOW = 1024,
  SPATIAL_GATE_MIN_STARTS = 32,
  SPATIAL_GATE_MIN_ATTEMPTS = 16,
  SPATIAL_GATE_PROBE_PERIOD = 32,
  SPATIAL_GATE_BYTES = 64,
  ACTIVE_FOOTPRINT = 0,
  ACTIVE_PENDING = 1,
  ACTIVE_MASKS = 2,
  HISTORY_LOW = 0,
  HISTORY_HIGH = 1,
  HISTORY_MASKS = 2,
  SPATIAL_HISTORY_PACK_MIN_ROWS = 512,
  SPATIAL_HISTORY_4WAY_MIN_ROWS = 2048,
  SPATIAL_HISTORY_2WAY_PC_BITS = 56,
  SPATIAL_HISTORY_4WAY_PC_BITS = 55,
  SPATIAL_HISTORY_OFFSET_BITS = 6
};

static int packed_history(const Spatial_Config* c) {
  return c->history_entries >= SPATIAL_HISTORY_PACK_MIN_ROWS;
}

static size_t history_tag_storage_bytes(const Spatial_Config* c) {
  return packed_history(c) ? sizeof(uint64_t) : sizeof(Spatial_History);
}

static uint64_t fold(uint64_t x) { x^=x>>33; x^=x>>17; x^=x>>9; return x; }
static int power2(uint32_t x) { return x && !(x&(x-1)); }
int spatial_config_valid(const Spatial_Config* c) {
  return power2(c->active_entries) && c->active_entries>=16 && c->active_entries<=512 &&
    power2(c->history_entries) && c->history_entries>=64 && c->history_entries<=4096 &&
    (c->history_ways==0 || c->history_ways==2 ||
     (c->history_ways==4 && c->history_entries>=SPATIAL_HISTORY_4WAY_MIN_ROWS)) &&
    (c->region_lines==32 || c->region_lines==64) && c->degree<=32 &&
    c->threshold>=1 && c->threshold<=3 && c->rotate<=1 &&
    c->generation_window>=16 && c->generation_window<=65536 && c->pressure_gate<=2;
}
size_t spatial_hardware_bytes(const Spatial_Config* c) {
  /* Active tags use 23 bytes and history tags use 8/11 bytes according to
     geometry. Each mask has exactly region_lines bits. Controls have nine
     32-bit settings, epoch32, and ten 64-bit diagnostic counters. The enabled
     gate adds 12 bytes of window and cooldown fields, four 64-bit counters,
     and 20 bytes of decision scratch. */
  size_t mask_bytes = c->region_lines / 8U;
  return (size_t)c->active_entries * (23U + ACTIVE_MASKS * mask_bytes) +
         (size_t)c->history_entries * ((packed_history(c) ? 8U : 11U) + HISTORY_MASKS * mask_bytes) +
         120U + (c->pressure_gate ? SPATIAL_GATE_BYTES : 0U);
}
int spatial_init(Spatial_State* s,const Spatial_Config* c) {
  if (!spatial_config_valid(c)) return 0;
  memset(s,0,sizeof(*s));s->config=*c;
  size_t mask_bytes = c->region_lines / 8U;
  /* One allocation per table. The tag arrays are naturally uint64_t-aligned
     and their sizes preserve that alignment at the start of the mask tail.
     Only the selected width is stored. The tails have no padded row strides. */
  s->active=calloc(c->active_entries,sizeof(*s->active) + ACTIVE_MASKS * mask_bytes);
  s->history=calloc(c->history_entries,history_tag_storage_bytes(c) + HISTORY_MASKS * mask_bytes);
  if (!s->active || !s->history) { spatial_destroy(s); return 0; }
  return 1;
}
void spatial_destroy(Spatial_State* s) {
  free(s->active);free(s->history);memset(s,0,sizeof(*s));
}
static uint64_t load_mask(const Spatial_State* s,const void* masks,size_t index) {
  if (s->config.region_lines==32) return ((const uint32_t*)masks)[index];
  return ((const uint64_t*)masks)[index];
}
static void store_mask(const Spatial_State* s,void* masks,size_t index,uint64_t bits) {
  if (s->config.region_lines==32) ((uint32_t*)masks)[index]=(uint32_t)bits;
  else ((uint64_t*)masks)[index]=bits;
}
static void* active_masks(const Spatial_State* s) {
  return s->active+s->config.active_entries;
}
static size_t active_index(const Spatial_State* s,const Spatial_Active* a) {
  return (size_t)(a-s->active)*ACTIVE_MASKS;
}
static void* history_masks(const Spatial_State* s) {
  return (uint8_t*)s->history + s->config.history_entries * history_tag_storage_bytes(&s->config);
}
static uint64_t mask(const Spatial_State* s) {
  return s->config.region_lines==64 ? UINT64_MAX : UINT64_C(0xffffffff);
}
static uint64_t rotate_left(const Spatial_State* s,uint64_t bits,unsigned n) {
  unsigned width=s->config.region_lines;n&=width-1;
  bits&=mask(s);return n ? ((bits<<n)|(bits>>(width-n)))&mask(s) : bits;
}
static uint64_t rotate_right(const Spatial_State* s,uint64_t bits,unsigned n) {
  return rotate_left(s,bits,s->config.region_lines-(n&(s->config.region_lines-1)));
}
static unsigned history_pc_bits(const Spatial_Config* c) {
  return c->history_ways == 4 ? SPATIAL_HISTORY_4WAY_PC_BITS : SPATIAL_HISTORY_2WAY_PC_BITS;
}

static uint64_t history_pc_tag(const Spatial_Config* c, uint64_t pc) {
  /* The 2-way layout has at least 256 sets, and the 4-way layout at least
     512. Omit eight or nine bits, respectively, starting at PC bit 2.
     For fixed stored PC bits and offset, differences are confined to those
     low bits of fold's input. All shifts in fold discard the differences,
     so the set distinguishes every omitted bit. The extra bit in 4-way
     mode holds the second LRU rank bit. */
  if (!packed_history(c)) return pc;
  unsigned omitted = 64U - history_pc_bits(c);
  return ((pc >> (omitted + 2U)) << 2) | (pc & UINT64_C(3));
}

static Spatial_History history_tag_read(const Spatial_State* s, size_t index) {
  if (!packed_history(&s->config)) return s->history[index];
  const uint64_t* tags = (const uint64_t*)s->history;
  uint64_t tag = tags[index];
  unsigned pc_bits = history_pc_bits(&s->config);
  unsigned valid_shift = pc_bits + SPATIAL_HISTORY_OFFSET_BITS;
  return (Spatial_History){
    .pc = tag & ((UINT64_C(1) << pc_bits) - 1),
    .offset = (uint8_t)((tag >> pc_bits) & 63U),
    .valid = (uint8_t)((tag >> valid_shift) & 1U),
    .age = (uint8_t)(tag >> (valid_shift + 1U)),
  };
}

static void history_tag_write(Spatial_State* s, size_t index, Spatial_History row) {
  if (!packed_history(&s->config)) {
    s->history[index] = row;
    return;
  }
  uint64_t* tags = (uint64_t*)s->history;
  unsigned pc_bits = history_pc_bits(&s->config);
  unsigned valid_shift = pc_bits + SPATIAL_HISTORY_OFFSET_BITS;
  tags[index] = row.pc | ((uint64_t)row.offset << pc_bits) |
    ((uint64_t)row.valid << valid_shift) | ((uint64_t)row.age << (valid_shift + 1U));
}

static void history_age_other(Spatial_State* s, size_t index) {
  Spatial_History row = history_tag_read(s, index);
  if (row.age < 1) {
    ++row.age;
    history_tag_write(s, index, row);
  }
}

static void history_install(Spatial_State* s, size_t index, uint64_t tag, unsigned keyoff) {
  history_tag_write(s, index, (Spatial_History){.pc=tag, .offset=(uint8_t)keyoff, .valid=1});
  void* masks=history_masks(s);
  store_mask(s, masks, index * HISTORY_MASKS + HISTORY_LOW, 0);
  store_mask(s, masks, index * HISTORY_MASKS + HISTORY_HIGH, 0);
}

static void history_four_promote(Spatial_State* s, size_t base, unsigned way, unsigned old_age) {
  /* When the selected row becomes MRU, only rows previously newer than it
     move back. A newly allocated row was older than every surviving row. */
  for (unsigned other = 0; other < 4; ++other) {
    if (other == way) continue;
    Spatial_History row = history_tag_read(s, base + other);
    if (row.valid && row.age < old_age) {
      ++row.age;
      history_tag_write(s, base + other, row);
    }
  }
}

static size_t history_lookup_four(Spatial_State* s, uint32_t hash, uint64_t tag,
                                  unsigned keyoff, int allocate) {
  size_t base = (size_t)(hash & (s->config.history_entries / 4U - 1U)) * 4U;
  unsigned vacant = 4, oldest = 0, oldest_age = 0;
  for (unsigned way = 0; way < 4; ++way) {
    Spatial_History row = history_tag_read(s, base + way);
    if (!row.valid) {
      if (vacant == 4) vacant = way;
      continue;
    }
    if (row.pc == tag && row.offset == keyoff) {
      history_four_promote(s, base, way, row.age);
      row.age = 0;
      history_tag_write(s, base + way, row);
      return base + way;
    }
    if (row.age > oldest_age) {
      oldest = way;
      oldest_age = row.age;
    }
  }
  if (!allocate) return SIZE_MAX;
  unsigned way = vacant < 4 ? vacant : oldest;
  history_four_promote(s, base, way, 3);
  history_install(s, base + way, tag, keyoff);
  return base + way;
}

static size_t history_lookup(Spatial_State* s,uint64_t pc,unsigned off,int allocate) {
  unsigned keyoff=s->config.rotate ? 0 : off;
  uint32_t hash=(uint32_t)fold((pc>>2)^((uint64_t)keyoff<<48));
  uint64_t tag = history_pc_tag(&s->config, pc);
  if (s->config.history_ways == 4) return history_lookup_four(s, hash, tag, keyoff, allocate);
  size_t base = (size_t)(hash & (s->config.history_entries / 2 - 1)) * 2;
  unsigned victim=0;
  for (unsigned i=0;i<2;++i) {
    Spatial_History row = history_tag_read(s, base + i);
    if (row.valid && row.pc == tag && row.offset == keyoff) {
      history_age_other(s, base + (1U - i));
      row.age = 0;
      history_tag_write(s, base + i, row);
      return base + i;
    }
    if (!row.valid || row.age > history_tag_read(s, base + victim).age) victim=i;
  }
  if (!allocate)return SIZE_MAX;
  for(unsigned i=0;i<2;++i)if(!history_tag_read(s, base+i).valid){victim=i;break;}
  history_age_other(s, base + (1U - victim));
  size_t selected = base + victim;
  history_install(s, selected, tag, keyoff);
  return selected;
}
static void learn(Spatial_State* s,const Spatial_Active* a) {
  if (!a->valid)return;
  uint64_t footprint=load_mask(s,active_masks(s),active_index(s,a)+ACTIVE_FOOTPRINT);
  uint64_t bits=s->config.rotate ? rotate_right(s,footprint,a->trigger_offset) : footprint;
  size_t h=history_lookup(s,a->trigger_pc,a->trigger_offset,0);
  void* masks=history_masks(s);
  if (h == SIZE_MAX) {
    h=history_lookup(s,a->trigger_pc,a->trigger_offset,1);
    store_mask(s,masks,h*HISTORY_MASKS+HISTORY_HIGH,bits);
  } else {
    /* Saturating increment on observed offsets, decrement on unobserved.
       Bitplanes implement all32/64 two-bit counters in parallel. */
    size_t index=h*HISTORY_MASKS;
    uint64_t low=load_mask(s,masks,index+HISTORY_LOW);
    uint64_t high=load_mask(s,masks,index+HISTORY_HIGH);
    uint64_t inc=bits&~(low&high);
    uint64_t carry=low&inc;
    low^=inc;high^=carry;
    uint64_t dec=(~bits)&mask(s)&(low|high);
    uint64_t borrow=(~low)&dec;
    store_mask(s,masks,index+HISTORY_LOW,low^dec);
    store_mask(s,masks,index+HISTORY_HIGH,high^borrow);
  }
  ++s->counters.learned;
}
static void begin(Spatial_State* s,Spatial_Active* a,uint64_t region,uint64_t pc,unsigned off) {
  memset(a,0,sizeof(*a));a->region=region;a->trigger_pc=pc;
  a->trigger_offset=(uint8_t)off;a->valid=1;a->last_epoch=s->epoch;
  const uint64_t footprint=UINT64_C(1)<<off;
  void* masks=active_masks(s);size_t index=active_index(s,a);
  store_mask(s,masks,index+ACTIVE_FOOTPRINT,footprint);
  ++s->counters.generations;
  if (s->config.pressure_gate) ++s->gate.starts;
  size_t h=history_lookup(s,pc,off,0);
  uint64_t pending=0;
  if (h != SIZE_MAX) {
    void* planes=history_masks(s);size_t history=h*HISTORY_MASKS;
    uint64_t low=load_mask(s,planes,history+HISTORY_LOW);
    uint64_t high=load_mask(s,planes,history+HISTORY_HIGH);
    uint64_t bits=s->config.threshold==1 ? low|high :
      s->config.threshold==2 ? high : low&high;
    if(s->config.rotate)bits=rotate_left(s,bits,off);
    pending=bits&~footprint;++s->counters.history_hits;
  }
  store_mask(s,masks,index+ACTIVE_PENDING,pending);
}
static void gate_observe(Spatial_State* s, Spatial_Gate* gate) {
  if (gate->observations==SPATIAL_GATE_WINDOW) {
    int churn = gate->starts>=SPATIAL_GATE_MIN_STARTS && 4U*gate->timeouts>gate->starts;
    int congestion = s->config.pressure_gate==2 && gate->attempts>=SPATIAL_GATE_MIN_ATTEMPTS &&
      4U*gate->refusals>gate->attempts;
    uint8_t throttle = (uint8_t)(churn || congestion);
    uint8_t cooldown = throttle && gate->throttled ? gate->probe_cooldown : 0;
    ++s->counters.gate_windows;
    s->counters.gate_throttled_windows += throttle;
    *gate = (Spatial_Gate){.throttled=throttle,.probe_cooldown=cooldown};
  }
  ++gate->observations;
  if (gate->probe_cooldown) --gate->probe_cooldown;
}
void spatial_observe(Spatial_State* s,uint64_t line,uint64_t pc,int is_hit,
                     Spatial_Emit emit,void* opaque) {
  (void)is_hit; /* All ordinary demand callbacks train, without oracle filtering. */
  ++s->counters.observations;++s->epoch;
  if (!pc || pc==UINT64_MAX) { ++s->counters.rejected_pc;return; }
  Spatial_Gate* gate = s->config.pressure_gate ? &s->gate : NULL;
  if (gate) gate_observe(s,gate);
  uint64_t region=line/s->config.region_lines;
  unsigned off=(unsigned)(line&(s->config.region_lines-1));
  uint32_t set=(uint32_t)fold(region)&(s->config.active_entries/4-1);
  Spatial_Active* entries=&s->active[set*4];Spatial_Active* a=NULL;unsigned selected=0;
  for(unsigned i=0;i<4;++i) {
    if(entries[i].valid && entries[i].region==region){a=&entries[i];selected=i;break;}
  }
  if(a && (uint32_t)(s->epoch-a->last_epoch)>s->config.generation_window) {
    learn(s,a);begin(s,a,region,pc,off);++s->counters.timeout;
    if (gate) ++gate->timeouts;
  } else if(!a) {
    for(unsigned i=0;i<4;++i)if(entries[i].age>entries[selected].age)selected=i;
    for(unsigned i=0;i<4;++i)if(!entries[i].valid){selected=i;break;}
    a=&entries[selected];learn(s,a);begin(s,a,region,pc,off);
  }
  for(unsigned i=0;i<4;++i)if(i!=selected && entries[i].valid && entries[i].age<3)++entries[i].age;
  a->age=0;a->last_epoch=s->epoch;
  uint64_t current=UINT64_C(1)<<off;
  void* masks=active_masks(s);size_t index=active_index(s,a);
  uint64_t footprint=load_mask(s,masks,index+ACTIVE_FOOTPRINT)|current;
  uint64_t pending=load_mask(s,masks,index+ACTIVE_PENDING)&~current;
  store_mask(s,masks,index+ACTIVE_FOOTPRINT,footprint);
  store_mask(s,masks,index+ACTIVE_PENDING,pending);
  /* Accepted targets leave pending immediately, and nothing adds bits
     to pending until the next generation. */
  uint64_t todo=pending&~footprint;
  unsigned degree = s->config.degree;
  int throttled = gate && gate->throttled;
  if (throttled && todo && degree) {
    if (gate->probe_cooldown) {
      ++s->counters.gate_suppressed;
      return;
    }
    degree = 1;
  }
  unsigned sent=0;
  for(unsigned d=1;d<s->config.region_lines && sent<degree;++d) {
    unsigned targetoff=(off+d)&(s->config.region_lines-1);
    uint64_t bit=UINT64_C(1)<<targetoff;if(!(todo&bit))continue;
    uint64_t target=region*s->config.region_lines+targetoff;
    /* Regions are32/64 lines aligned inside4KB, so page/core prefix is preserved. */
    if((target>>52)!=(line>>52))continue;
    ++s->counters.predictions;
    int accepted = emit(opaque,target);
    if (gate && s->config.pressure_gate==2) {
      /* At most 1024 observations times degree32 fit in a 16-bit count. */
      ++gate->attempts;
      if (!accepted) ++gate->refusals;
    }
    if (throttled) {
      ++s->counters.gate_probes;
      gate->probe_cooldown = SPATIAL_GATE_PROBE_PERIOD;
    }
    if(!accepted){++s->counters.queue_full;break;}
    ++s->counters.enqueued;++sent;
    pending&=~bit;
    store_mask(s,masks,index+ACTIVE_PENDING,pending);
  }
}
