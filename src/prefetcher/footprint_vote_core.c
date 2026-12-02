#include "footprint_vote_core.h"

#include <stdlib.h>

/* A generation tracks actual demands and an optional, immutable prediction.
 * Pending predictions never become evidence for the next generation. */
struct Fv_Active {
  uint64_t region, trigger_pc, demand, pending, need;
  uint32_t last;
  uint8_t trigger_offset, rank, issued;
  bool valid;
};

/* A fixed history row stores the upper 56 PC bits, the full encoded line
 * with rank/valid in its unused high bits, and the complete footprint. */
typedef struct {
  uint64_t line_and_state, demand;
  uint8_t trigger_pc_upper[7];
} Fv_History;

/* The H4096 single-core memtrace layout stores only the 52-bit line and
 * the upper 49 bits of the 58-bit PC. One PC bit shares the demand word
 * because the trigger bit of a closed generation is implied. */
typedef struct {
  uint8_t demand_and_pc[8];
  uint8_t line_and_state[7];
  uint8_t trigger_pc_upper[6];
} Fv_Packed_History;

struct Fv_Recent {
  uint64_t line;
  uint32_t tick;
  bool valid;
};

enum {
  FV_REGION_LINES = 64,
  FV_ACTIVE_BYTES = 48,
  FV_HISTORY_BYTES = 23,
  FV_PACKED_HISTORY_BYTES = 21,
  FV_RECENT_BYTES = 13,
  /* Stock controls and scratch, two 4-byte modes and four 64-bit counters. */
  FV_CONTROL_BYTES = 384 + 4 + 4 * 8 + 4,
  FV_HISTORY_RANK_SHIFT = 58,
  FV_HISTORY_VALID_SHIFT = 61,
  FV_PACKED_RANK_SHIFT = 4,
  FV_PACKED_VALID_BIT = 1U << 7
};

/* The adapter right-shifts an unsigned 64-bit Addr by six. Its resulting
 * line always fits in 58 bits, including the entire processor/address tag. */
#define FV_HISTORY_LINE_MASK (UINT64_MAX >> 6)
#define FV_HISTORY_RANK_MASK (UINT64_C(7) << FV_HISTORY_RANK_SHIFT)
#define FV_HISTORY_VALID_BIT (UINT64_C(1) << FV_HISTORY_VALID_SHIFT)
#define FV_PACKED_LINE_MASK (UINT64_MAX >> 12)
#define FV_PACKED_PC_MASK (UINT64_MAX >> 6)

typedef char Fv_History_Ledger_Check[
  sizeof(((Fv_History *)0)->line_and_state) + sizeof(((Fv_History *)0)->demand) +
  sizeof(((Fv_History *)0)->trigger_pc_upper) == FV_HISTORY_BYTES ? 1 : -1];
typedef char Fv_Packed_History_Ledger_Check[
  sizeof(Fv_Packed_History) == FV_PACKED_HISTORY_BYTES ? 1 : -1];

static bool power_of_two(uint32_t n, uint32_t min, uint32_t max) {
  return n >= min && n <= max && (n & (n - 1U)) == 0;
}

bool fv_config_valid(const Fv_Config *c) {
  return c && power_of_two(c->active_entries, FV_ACTIVE_WAYS, 512) &&
         power_of_two(c->history_entries, 2048, 4096) &&
         c->max_idle > 0 && c->max_idle <= 1048576 && c->degree <= 16 &&
         c->min_samples >= 2 && c->min_samples <= FV_HISTORY_WAYS &&
         c->vote_percent >= 1 && c->vote_percent <= 100 &&
         c->duplicate_window <= 1024 && c->need_mode <= FV_NEED_TRAIN &&
         (c->history_pack == 0 || (c->history_pack == 1 && c->history_entries == 4096));
}

size_t fv_hardware_bytes(const Fv_Config *c) {
  if (!fv_config_valid(c)) return 0;
  return FV_ACTIVE_BYTES * c->active_entries +
         (c->history_pack ? FV_PACKED_HISTORY_BYTES : FV_HISTORY_BYTES) * c->history_entries +
         FV_RECENT_BYTES * FV_RECENT_ENTRIES + FV_CONTROL_BYTES;
}

static size_t history_row_size(const Fv_Config *c) {
  return c->history_pack ? sizeof(Fv_Packed_History) : sizeof(Fv_History);
}

bool fv_init(Fv_State *s, const Fv_Config *c) {
  if (!s || !fv_config_valid(c)) return false;
  Fv_State fresh = {.config = *c};
  fresh.active = calloc(c->active_entries, sizeof(*fresh.active));
  fresh.history = calloc(c->history_entries, history_row_size(c));
  fresh.recent = calloc(FV_RECENT_ENTRIES, sizeof(*fresh.recent));
  if (!fresh.active || !fresh.history || !fresh.recent) {
    fv_destroy(&fresh);
    *s = (Fv_State){0};
    return false;
  }
  *s = fresh;
  return true;
}

void fv_destroy(Fv_State *s) {
  if (!s) return;
  free(s->active);
  free(s->history);
  free(s->recent);
  *s = (Fv_State){0};
}

static uint64_t fold(uint64_t value) {
  value ^= value >> 33;
  value ^= value >> 17;
  return value ^ (value >> 8);
}

static unsigned offset(uint64_t line) {
  return (unsigned)(line & (FV_REGION_LINES - 1U));
}

static uint64_t bit(unsigned index) {
  return UINT64_C(1) << index;
}

static uint32_t age(uint32_t now, uint32_t then) {
  return (uint32_t)(now - then);
}

static void *history_set(Fv_State *s, uint64_t pc, unsigned first) {
  unsigned sets = s->config.history_entries / FV_HISTORY_WAYS;
  uint64_t index = (fold(pc) ^ (first * UINT64_C(0x9d))) & (sets - 1U);
  return (unsigned char *)s->history + index * FV_HISTORY_WAYS * history_row_size(&s->config);
}

static void *history_row(void *set, unsigned way, bool packed) {
  if (packed) return &((Fv_Packed_History *)set)[way];
  return &((Fv_History *)set)[way];
}

static uint64_t load_bytes(const uint8_t *bytes, size_t count) {
  uint64_t value = 0;
  for (size_t i = 0; i < count; ++i) value |= (uint64_t)bytes[i] << (8U * i);
  return value;
}

static void store_bytes(uint8_t *bytes, size_t count, uint64_t value) {
  for (size_t i = 0; i < count; ++i) bytes[i] = (uint8_t)(value >> (8U * i));
}

static uint64_t history_line(const void *row, bool packed) {
  if (packed) {
    const Fv_Packed_History *entry = row;
    return load_bytes(entry->line_and_state, sizeof(entry->line_and_state)) & FV_PACKED_LINE_MASK;
  }
  const Fv_History *entry = row;
  return entry->line_and_state & FV_HISTORY_LINE_MASK;
}

static bool history_valid(const void *row, bool packed) {
  if (packed) {
    const Fv_Packed_History *entry = row;
    return (entry->line_and_state[6] & FV_PACKED_VALID_BIT) != 0;
  }
  const Fv_History *entry = row;
  return (entry->line_and_state & FV_HISTORY_VALID_BIT) != 0;
}

static unsigned history_rank(const void *row, bool packed) {
  if (packed) {
    const Fv_Packed_History *entry = row;
    return (entry->line_and_state[6] >> FV_PACKED_RANK_SHIFT) & 7U;
  }
  const Fv_History *entry = row;
  return (unsigned)((entry->line_and_state & FV_HISTORY_RANK_MASK) >> FV_HISTORY_RANK_SHIFT);
}

/* Only call after checking the set and trigger offset. For equal upper PC
 * bits, the old index retains the entire 8-bit difference d. H4096 retains
 * the 9-bit difference d ^ (d >> 8), which is zero only if d is zero. */
static bool history_pc_matches(const void *row, bool packed, uint64_t pc) {
  if (packed) {
    const Fv_Packed_History *entry = row;
    uint64_t upper_pc = load_bytes(entry->trigger_pc_upper, sizeof(entry->trigger_pc_upper));
    upper_pc |= (uint64_t)(entry->demand_and_pc[7] >> 7) << 48;
    return upper_pc == (pc >> 9);
  }
  const Fv_History *entry = row;
  for (size_t i = 0; i < sizeof(entry->trigger_pc_upper); ++i) {
    pc >>= 8;
    if ((uint8_t)pc != entry->trigger_pc_upper[i]) return false;
  }
  return true;
}

static void history_store(void *row, bool packed, uint64_t pc, unsigned first,
                          uint64_t demand) {
  if (packed) {
    Fv_Packed_History *entry = row;
    uint64_t below = bit(first) - 1;
    uint64_t compact = (demand & below) | ((demand >> 1) & ~below);
    store_bytes(entry->demand_and_pc, sizeof(entry->demand_and_pc),
                compact | ((pc >> 57) << 63));
    store_bytes(entry->trigger_pc_upper, sizeof(entry->trigger_pc_upper), pc >> 9);
    return;
  }
  Fv_History *entry = row;
  store_bytes(entry->trigger_pc_upper, sizeof(entry->trigger_pc_upper), pc >> 8);
  entry->demand = demand;
}

static uint64_t history_demand(const void *row, bool packed, unsigned first) {
  if (packed) {
    const Fv_Packed_History *entry = row;
    uint64_t compact = load_bytes(entry->demand_and_pc, sizeof(entry->demand_and_pc))
                       & (UINT64_MAX >> 1);
    uint64_t below = bit(first) - 1;
    return (compact & below) | ((compact & ~below) << 1) | bit(first);
  }
  const Fv_History *entry = row;
  return entry->demand;
}

static void history_touch(void *set, void *entry, bool packed, uint64_t line) {
  unsigned old_rank = history_valid(entry, packed) ? history_rank(entry, packed) : FV_HISTORY_WAYS;
  for (unsigned i = 0; i < FV_HISTORY_WAYS; ++i) {
    void *row = history_row(set, i, packed);
    if (row == entry || !history_valid(row, packed) || history_rank(row, packed) >= old_rank)
      continue;
    if (packed)
      ((Fv_Packed_History *)row)->line_and_state[6] += 1U << FV_PACKED_RANK_SHIFT;
    else
      ((Fv_History *)row)->line_and_state += UINT64_C(1) << FV_HISTORY_RANK_SHIFT;
  }
  if (packed) {
    Fv_Packed_History *touched = entry;
    store_bytes(touched->line_and_state, sizeof(touched->line_and_state),
                line | ((uint64_t)FV_PACKED_VALID_BIT << 48));
  } else {
    ((Fv_History *)entry)->line_and_state = line | FV_HISTORY_VALID_BIT;
  }
}

static unsigned count_bits(uint64_t bits) {
  unsigned count = 0;
  while (bits) {
    bits &= bits - 1;
    ++count;
  }
  return count;
}

static void learn(Fv_State *s, const Fv_Active *entry) {
  bool packed = s->config.history_pack != 0;
  uint64_t line = (entry->region << 6) | entry->trigger_offset;
  void *set = history_set(s, entry->trigger_pc, entry->trigger_offset);
  void *victim = NULL;
  for (unsigned i = 0; i < FV_HISTORY_WAYS; ++i) {
    void *row = history_row(set, i, packed);
    bool valid = history_valid(row, packed);
    if (valid && history_line(row, packed) == line && history_pc_matches(row, packed, entry->trigger_pc)) {
      victim = row;
      break;
    }
    if (!victim || (history_valid(victim, packed) &&
                    (!valid || history_rank(row, packed) > history_rank(victim, packed))))
      victim = row;
  }
  history_touch(set, victim, packed, line);
  if (s->config.need_mode != FV_NEED_OFF) {
    ++s->counters.need_generations;
    s->counters.need_full_bits += count_bits(entry->demand);
    s->counters.need_mask_bits += count_bits(entry->need);
    if (entry->need == bit(entry->trigger_offset))
      ++s->counters.need_trigger_only_generations;
  }
  /* Trigger-only rows stay valid, including in the vote denominator. */
  uint64_t demand = s->config.need_mode == FV_NEED_TRAIN ? entry->need : entry->demand;
  history_store(victim, packed, entry->trigger_pc, entry->trigger_offset, demand);
  ++s->counters.history_updates;
}

static uint64_t predict(Fv_State *s, uint64_t line, uint64_t pc) {
  bool packed = s->config.history_pack != 0;
  unsigned first = offset(line);
  void *set = history_set(s, pc, first);
  uint64_t footprints[FV_HISTORY_WAYS];
  unsigned samples = 0;
  for (unsigned i = 0; i < FV_HISTORY_WAYS; ++i) {
    void *entry = history_row(set, i, packed);
    if (!history_valid(entry, packed)) continue;
    uint64_t stored_line = history_line(entry, packed);
    if (offset(stored_line) != first || !history_pc_matches(entry, packed, pc))
      continue;
    if (stored_line == line) {
      ++s->counters.exact_hits;
      history_touch(set, entry, packed, line);
      return history_demand(entry, packed, first) & ~bit(first);
    }
    footprints[samples++] = history_demand(entry, packed, first);
  }

  if (samples < s->config.min_samples) return 0;
  ++s->counters.vote_hits;
  s->counters.vote_samples += samples;
  unsigned required = (samples * s->config.vote_percent + 99U) / 100U;
  /* Each bit position has a four-bit counter stored across these planes.
   * An entire footprint can increment its selected counters in parallel. */
  uint64_t planes[4] = {0};
  for (unsigned sample = 0; sample < samples; ++sample) {
    uint64_t carry = footprints[sample];
    for (unsigned plane = 0; plane < 4; ++plane) {
      uint64_t next = carry & planes[plane];
      planes[plane] ^= carry;
      carry = next;
    }
  }

  /* From low to high, threshold bit 0 adds counts with a higher current
   * bit; threshold bit 1 keeps only counts that satisfy the lower bits too. */
  uint64_t prediction = UINT64_MAX;
  for (unsigned plane = 0; plane < 4; ++plane) {
    if (required & (1U << plane)) prediction &= planes[plane];
    else prediction |= planes[plane];
  }
  return prediction & ~bit(first);
}

static Fv_Active *active_set(Fv_State *s, uint64_t index) {
  unsigned sets = s->config.active_entries / FV_ACTIVE_WAYS;
  return s->active + (index & (sets - 1U)) * FV_ACTIVE_WAYS;
}

static void active_touch(Fv_Active *set, Fv_Active *entry) {
  unsigned old_rank = entry->valid ? entry->rank : FV_ACTIVE_WAYS;
  for (unsigned i = 0; i < FV_ACTIVE_WAYS; ++i) {
    if (&set[i] != entry && set[i].valid && set[i].rank < old_rank)
      ++set[i].rank;
  }
  entry->rank = 0;
  entry->valid = true;
}

static void close_generation(Fv_State *s, Fv_Active *set, Fv_Active *entry,
                             bool idle) {
  learn(s, entry);
  if (idle) ++s->counters.idle_closures;
  else ++s->counters.replacement_closures;
  entry->valid = false;
  for (unsigned i = 0; i < FV_ACTIVE_WAYS; ++i) {
    if (set[i].valid && set[i].rank > entry->rank) --set[i].rank;
  }
}

static void expire_active_set(Fv_State *s, Fv_Active *set) {
  for (unsigned i = 0; i < FV_ACTIVE_WAYS; ++i) {
    if (set[i].valid && age(s->tick, set[i].last) >= s->config.max_idle)
      close_generation(s, set, &set[i], true);
  }
}

/* Prefer nearby lines and break equal-distance ties toward higher offsets. */
static unsigned next_offset(uint64_t pending, unsigned first) {
  for (unsigned distance = 1; distance < FV_REGION_LINES; ++distance) {
    if (first + distance < FV_REGION_LINES && (pending & bit(first + distance)))
      return first + distance;
    if (distance <= first && (pending & bit(first - distance)))
      return first - distance;
  }
  return first;
}

static void issue(Fv_State *s, Fv_Active *entry, Fv_Emit emit, void *opaque) {
  entry->pending &= ~entry->demand;
  if (!emit) return;
  while (entry->pending && entry->issued < s->config.degree) {
    unsigned target = next_offset(entry->pending, entry->trigger_offset);
    uint64_t line = (entry->region << 6) | target;
    Fv_Recent *recent = &s->recent[fold(line) & (FV_RECENT_ENTRIES - 1U)];
    if (recent->valid && recent->line == line &&
        age(s->tick, recent->tick) < s->config.duplicate_window) {
      ++s->counters.duplicates;
    } else {
      if (!emit(opaque, line)) {
        ++s->counters.queue_full;
        break;
      }
      if (s->config.duplicate_window)
        *recent = (Fv_Recent){.line = line, .tick = s->tick, .valid = true};
      ++entry->issued;
      ++s->counters.enqueued;
    }
    entry->pending &= ~bit(target);
  }
  if (entry->issued == s->config.degree) entry->pending = 0;
}

void fv_observe_need(Fv_State *s, uint64_t line, uint64_t pc,
                     bool cache_need, Fv_Emit emit, void *opaque) {
  if (!s || !s->active || line > FV_HISTORY_LINE_MASK) return;
  if (s->config.history_pack &&
      (line > FV_PACKED_LINE_MASK || (pc > FV_PACKED_PC_MASK && pc != UINT64_MAX))) return;
  ++s->tick;
  ++s->counters.observations;

  /* Aging one set/slot per observation prevents an untouched tag from
   * looking young again when the bounded timestamp wraps. */
  Fv_Active *sweep_set = active_set(s, s->tick);
  expire_active_set(s, sweep_set);
  Fv_Recent *sweep_recent = &s->recent[s->tick & (FV_RECENT_ENTRIES - 1U)];
  if (sweep_recent->valid && age(s->tick, sweep_recent->tick) >= s->config.duplicate_window)
    sweep_recent->valid = false;

  uint64_t region = line >> 6;
  Fv_Active *set = active_set(s, fold(region));
  if (set != sweep_set) expire_active_set(s, set);
  unsigned first = offset(line);
  uint64_t demand = bit(first);
  Fv_Active *victim = NULL;
  for (unsigned i = 0; i < FV_ACTIVE_WAYS; ++i) {
    Fv_Active *entry = &set[i];
    if (entry->valid && entry->region == region) {
      ++s->counters.active_hits;
      bool distinct = !(entry->demand & demand);
      entry->demand |= demand;
      /* A line first seen as a hit can later miss in the same generation. */
      if (cache_need && s->config.need_mode != FV_NEED_OFF) entry->need |= demand;
      entry->last = s->tick;
      active_touch(set, entry);
      if (distinct) issue(s, entry, emit, opaque);
      return;
    }
    if (!victim || (victim->valid && (!entry->valid || entry->rank > victim->rank)))
      victim = entry;
  }

  /* A sentinel PC cannot open a keyed generation, but any real demand in
   * an already active region contributes to its demand footprint. */
  if (!pc || pc == UINT64_MAX) return;
  if (victim->valid) close_generation(s, set, victim, false);

  *victim = (Fv_Active){.region = region, .trigger_pc = pc, .demand = demand,
                        .need = s->config.need_mode == FV_NEED_OFF ? 0 : demand,
                        .last = s->tick, .trigger_offset = (uint8_t)first};
  active_touch(set, victim);
  ++s->counters.allocations;
  if (s->config.degree) {
    victim->pending = predict(s, line, pc);
    s->counters.predicted_lines += count_bits(victim->pending);
    issue(s, victim, emit, opaque);
  }
}

void fv_observe(Fv_State *s, uint64_t line, uint64_t pc,
                Fv_Emit emit, void *opaque) {
  fv_observe_need(s, line, pc, false, emit, opaque);
}
