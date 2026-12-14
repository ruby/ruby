// The memo table records how the matching went from the keys of the memo
// locations that it reached, in chunks of 64 positions. A value of a location
// with `d` atomic groups around it is 1 to `d` if the matching went to the end
// of the outermost of them, then failed below its beginning; `d + 1` if it
// failed; `d + 2` if it went to the end of the lookaround.
//
// Out of the atomic groups and the lookarounds, a matching that reaches a key
// again has failed from it the first time, so the key is recorded when it is
// reached. The other keys wait on the stack until the matching backtracks
// below them or goes to the end of the lookaround.
//
// A search again on the same string keeps the records, unless the program
// reads the end of the previous match.

#include <naraku/internal/allocator.h>
#include <naraku/internal/assertions.h>
#include <naraku/internal/engine/memo.h>
#include <naraku/internal/engine/nfa.h>
#include <naraku/internal/engine/read.h>

#include <string.h>

NARAKU_INLINE void memo_clear_records(ink_match_state_t* state) {
  ink_memo_table_t* memo = &state->extra->memo;
  size_t bytes = memo->chunk_words * sizeof(uint64_t);
  for (size_t c = memo->lo; c < memo->hi; c++) {
    if (memo->chunks[c] != NULL) {
      NARAKU_XFREE_SIZED(memo->chunks[c], bytes);
      memo->chunks[c] = NULL;
    }
  }
  memo->lo = 0;
  memo->hi = 0;
  if (memo->slots_used > 0) {
    for (size_t i = 0; i < memo->slots_cap; i++) {
      memo->slots[i].key = SIZE_MAX;
    }
    memo->slots_used = 0;
  }
  memo->values_len = 0;
  memo->hits = 0;
  memo->given_up = false;
  // The tables of the absence operators share its limit.
  memo->bytes = memo->chunks_cap * sizeof(uint64_t*) + memo->slots_cap * sizeof(ink_memo_slot_t) +
                memo->values_cap * sizeof(size_t) + memo->scratch_cap * sizeof(size_t) + state->extra->absences.bytes;
}

void ink_memo_clear(ink_match_state_t* state) {
  state->memo.active = false;
  state->memo.top = 0;
  if (state->extra == NULL) {
    return;
  }
  memo_clear_records(state);
  state->extra->memo.visits_from = 0;
  state->extra->memo.retry_after = 0;
}

void ink_memo_give_up(ink_match_state_t* state) {
  ink_memo_table_t* memo = &state->extra->memo;
  memo->given_up = true;
  if (memo->retry_after == 0) {
    memo->retry_after = INK_MEMO_GIVE_UP_VISITS;
  } else if (memo->retry_after <= SIZE_MAX / 2) {
    memo->retry_after *= 2;
  }
  state->visits_left = memo->retry_after;
}

bool ink_memo_retry(ink_match_state_t* state) {
  ink_memo_table_t* memo = &state->extra->memo;
  size_t top = state->memo.top;
  if (
    top > memo->stack_cap &&
    ink_match_state_reserve(state, (void**)&memo->stack, &memo->stack_cap, top, sizeof(ink_memo_entry_t)) != NK_SUCCESS
  ) {
    return false;
  }
  for (size_t i = 0; i < top; i++) {
    memo->stack[i].height = 0;
    memo->stack[i].location = INK_NO_MEMO;
    memo->stack[i].atomic = INK_NO_MEMO;
  }
  memo_clear_records(state);
  memo->visits_from = state->visits;
  return true;
}

void ink_memo_free(ink_memo_table_t* memo) {
  if (memo->chunks != NULL) {
    size_t bytes = memo->chunk_words * sizeof(uint64_t);
    for (size_t c = memo->lo; c < memo->hi; c++) {
      if (memo->chunks[c] != NULL) {
        NARAKU_XFREE_SIZED(memo->chunks[c], bytes);
      }
    }
    NARAKU_XFREE_SIZED(memo->chunks, memo->chunks_cap * sizeof(uint64_t*));
  }
  if (memo->stack != NULL) {
    NARAKU_XFREE_SIZED(memo->stack, memo->stack_cap * sizeof(ink_memo_entry_t));
  }
  if (memo->slots != NULL) {
    NARAKU_XFREE_SIZED(memo->slots, memo->slots_cap * sizeof(ink_memo_slot_t));
  }
  if (memo->values != NULL) {
    NARAKU_XFREE_SIZED(memo->values, memo->values_cap * sizeof(size_t));
  }
  if (memo->scratch != NULL) {
    NARAKU_XFREE_SIZED(memo->scratch, memo->scratch_cap * sizeof(size_t));
  }
}

void ink_memo_stop(ink_match_state_t* state) {
  ink_memo_table_t* memo = &state->extra->memo;
  NARAKU_XFREE_SIZED(memo->stack, memo->stack_cap * sizeof(ink_memo_entry_t));
  memo->stack = NULL;
  memo->stack_cap = 0;
}

nk_error_t ink_memo_start(ink_match_state_t* state, const ink_program_body_t* prog, size_t len, bool* on) {
  *on = false;
  size_t need = (len >> INK_MEMO_CHUNK_SHIFT) + 1;
  if (prog->memo_keys > SIZE_MAX / sizeof(uint64_t) || need > SIZE_MAX / sizeof(uint64_t*)) {
    return state->memo.keeps ? NK_ERR_MATCH_MEMO_LIMIT_EXCEEDED : NK_SUCCESS;
  }
  ink_match_state_extra_t* extra;
  nk_error_t err = ink_match_state_extra(state, &extra);
  if (err != NK_SUCCESS) {
    return err;
  }
  ink_memo_table_t* memo = &extra->memo;
  if (memo->chunks_cap < need) {
    if (need * sizeof(uint64_t*) > state->memo.limit) {
      return state->memo.keeps ? NK_ERR_MATCH_MEMO_LIMIT_EXCEEDED : NK_SUCCESS;
    }
    uint64_t** chunks =
      NARAKU_XREALLOC_SIZED(memo->chunks, need * sizeof(uint64_t*), memo->chunks_cap * sizeof(uint64_t*));
    if (chunks == NULL) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    for (size_t c = memo->chunks_cap; c < need; c++) {
      chunks[c] = NULL;
    }
    memo->chunks = chunks;
    memo->bytes += (need - memo->chunks_cap) * sizeof(uint64_t*);
    memo->chunks_cap = need;
  }
  memo->chunk_words = prog->memo_keys;
  state->memo.active = true;
  *on = true;
  return NK_SUCCESS;
}

void ink_memo_free_chunks_below(ink_memo_table_t* memo, size_t pos) {
  size_t bytes = memo->chunk_words * sizeof(uint64_t);
  size_t end = pos >> INK_MEMO_CHUNK_SHIFT;
  while (memo->lo < memo->hi && memo->lo < end) {
    if (memo->chunks[memo->lo] != NULL) {
      NARAKU_XFREE_SIZED(memo->chunks[memo->lo], bytes);
      memo->chunks[memo->lo] = NULL;
      memo->bytes -= bytes;
    }
    memo->lo++;
  }
}

void ink_memo_free_chunks_from(ink_memo_table_t* memo, size_t pos) {
  size_t bytes = memo->chunk_words * sizeof(uint64_t);
  size_t end = (pos + 63) >> INK_MEMO_CHUNK_SHIFT;
  while (memo->lo < memo->hi && memo->hi > end) {
    memo->hi--;
    if (memo->chunks[memo->hi] != NULL) {
      NARAKU_XFREE_SIZED(memo->chunks[memo->hi], bytes);
      memo->chunks[memo->hi] = NULL;
      memo->bytes -= bytes;
    }
  }
}

// Drops the chunks of the first positions to fit, unless the matching keeps
// the records.
static ink_memo_result_t memo_make_chunk(ink_match_state_t* state, size_t c, nk_error_t* err) {
  ink_memo_table_t* memo = &state->extra->memo;
  size_t bytes = memo->chunk_words * sizeof(uint64_t);
  while (bytes > state->memo.limit || memo->bytes > state->memo.limit - bytes) {
    if (state->memo.keeps) {
      *err = NK_ERR_MATCH_MEMO_LIMIT_EXCEEDED;
      return INK_MEMO_OFF;
    }
    while (memo->lo < memo->hi && memo->chunks[memo->lo] == NULL) {
      memo->lo++;
    }
    if (memo->lo == memo->hi) {
      return INK_MEMO_OFF;
    }
    NARAKU_XFREE_SIZED(memo->chunks[memo->lo], bytes);
    memo->chunks[memo->lo] = NULL;
    memo->bytes -= bytes;
  }
  uint64_t* chunk = NARAKU_XMALLOC(bytes);
  if (chunk == NULL) {
    *err = NK_ERR_MEMORY_ALLOCATION_FAILED;
    return INK_MEMO_OFF;
  }
  memset(chunk, 0, bytes);
  memo->chunks[c] = chunk;
  memo->bytes += bytes;
  if (memo->lo == memo->hi) {
    memo->lo = c;
    memo->hi = c + 1;
  } else if (c < memo->lo) {
    memo->lo = c;
  } else if (c >= memo->hi) {
    memo->hi = c + 1;
  }
  return INK_MEMO_NEW;
}

static ink_memo_result_t memo_chunk(ink_match_state_t* state, size_t pos, uint64_t** words, nk_error_t* err) {
  ink_memo_table_t* memo = &state->extra->memo;
  size_t c = pos >> INK_MEMO_CHUNK_SHIFT;
  if (memo->chunks[c] == NULL) {
    ink_memo_result_t made = memo_make_chunk(state, c, err);
    if (made != INK_MEMO_NEW) {
      return made;
    }
  }
  *words = memo->chunks[c];
  return INK_MEMO_NEW;
}

static uint32_t memo_read(const uint64_t* words, size_t key, uint32_t bits, size_t pos) {
  uint32_t value = 0;
  for (uint32_t j = 0; j < bits; j++) {
    value |= (uint32_t)((words[key + j] >> (pos & 63)) & 1) << j;
  }
  return value;
}

static void memo_store(uint64_t* words, size_t key, uint32_t bits, size_t pos, uint32_t value) {
  uint64_t b = UINT64_C(1) << (pos & 63);
  for (uint32_t j = 0; j < bits; j++) {
    words[key + j] = ((value >> j) & 1) != 0 ? words[key + j] | b : words[key + j] & ~b;
  }
}

// Records the value unless the key has one.
static ink_memo_result_t memo_write(
  ink_match_state_t* state,
  const ink_program_body_t* prog,
  uint32_t m,
  size_t key,
  size_t pos,
  uint32_t value,
  nk_error_t* err
) {
  uint64_t* words;
  ink_memo_result_t got = memo_chunk(state, pos, &words, err);
  if (got != INK_MEMO_NEW) {
    return got;
  }
  uint32_t bits = prog->memo_value_bits[m];
  if (memo_read(words, key, bits, pos) == 0) {
    for (uint32_t j = 0; j < bits; j++) {
      words[key + j] |= (uint64_t)((value >> j) & 1) << (pos & 63);
    }
  }
  return INK_MEMO_NEW;
}

uint32_t ink_memo_atomics(const ink_program_body_t* prog, uint32_t m, uint32_t level, uint32_t* count) {
  const ink_memo_location_t* loc = &prog->memo_locations[m];
  uint32_t n = 0;
  uint32_t found = INK_NO_MEMO;
  for (size_t i = loc->dep_begin; i < loc->dep_begin + loc->num_deps; i++) {
    if (prog->memo_deps[i].kind == INK_MEMO_DEP_ATOMIC && ++n == level) {
      found = prog->memo_deps[i].index;
    }
  }
  *count = n;
  return found;
}

// 0 if the atomic group of `entry` is not around the location.
static uint32_t memo_failed_value(const ink_program_body_t* prog, const ink_memo_entry_t* entry) {
  const ink_memo_location_t* loc = &prog->memo_locations[entry->location];
  uint32_t level = 0;
  uint32_t found = 0;
  for (size_t i = loc->dep_begin; i < loc->dep_begin + loc->num_deps; i++) {
    if (prog->memo_deps[i].kind == INK_MEMO_DEP_ATOMIC) {
      level++;
      if (found == 0 && prog->memo_deps[i].index == entry->atomic) {
        found = level;
      }
    }
  }
  return entry->atomic == INK_NO_MEMO ? level + 1 : found;
}

static bool memo_fits(const ink_match_state_t* state, size_t extra) {
  ink_memo_table_t* memo = &state->extra->memo;
  return extra <= state->memo.limit && memo->bytes <= state->memo.limit - extra;
}

static ink_memo_result_t memo_full(ink_match_state_t* state, nk_error_t* err) {
  if (state->memo.keeps) {
    *err = NK_ERR_MATCH_MEMO_LIMIT_EXCEEDED;
    return INK_MEMO_OFF;
  }
  if (state->memo.gives_up) {
    ink_memo_give_up(state);
    return INK_MEMO_OFF;
  }
  return INK_MEMO_SKIP;
}

static uint64_t memo_hash(size_t key, size_t pos, const size_t* vals, uint32_t nvals) {
  uint64_t h = (uint64_t)key * UINT64_C(0x9E3779B97F4A7C15) ^ (uint64_t)pos * UINT64_C(0xC2B2AE3D27D4EB4F);
  for (uint32_t i = 0; i < nvals; i++) {
    h = (h ^ (uint64_t)vals[i]) * UINT64_C(0x9E3779B97F4A7C15);
    h ^= h >> 32;
  }
  return h ^ (h >> 29);
}

static size_t memo_slot(const ink_match_state_t* state, size_t key, size_t pos, const size_t* vals, uint32_t nvals) {
  ink_memo_table_t* memo = &state->extra->memo;
  size_t mask = memo->slots_cap - 1;
  size_t i = (size_t)memo_hash(key, pos, vals, nvals) & mask;
  for (;;) {
    const ink_memo_slot_t* slot = &memo->slots[i];
    if (
      slot->key == SIZE_MAX || (slot->key == key && slot->pos == pos && slot->nvals == nvals &&
                                (nvals == 0 || memcmp(memo->values + slot->vals, vals, nvals * sizeof(size_t)) == 0))
    ) {
      return i;
    }
    i = (i + 1) & mask;
  }
}

static size_t memo_find(const ink_match_state_t* state, size_t key, size_t pos, const size_t* vals, uint32_t nvals) {
  ink_memo_table_t* memo = &state->extra->memo;
  if (memo->slots_cap == 0) {
    return SIZE_MAX;
  }
  size_t i = memo_slot(state, key, pos, vals, nvals);
  return memo->slots[i].key == SIZE_MAX ? SIZE_MAX : i;
}

static ink_memo_result_t memo_reserve_slot(ink_match_state_t* state, nk_error_t* err) {
  ink_memo_table_t* memo = &state->extra->memo;
  if (memo->slots_used < memo->slots_cap / 2) {
    return INK_MEMO_NEW;
  }
  size_t old_cap = memo->slots_cap;
  size_t cap = old_cap == 0 ? 64 : 2 * old_cap;
  if (cap < old_cap || cap > SIZE_MAX / sizeof(ink_memo_slot_t) || !memo_fits(state, cap * sizeof(ink_memo_slot_t))) {
    return memo_full(state, err);
  }
  ink_memo_slot_t* slots = NARAKU_XMALLOC(cap * sizeof(ink_memo_slot_t));
  if (slots == NULL) {
    *err = NK_ERR_MEMORY_ALLOCATION_FAILED;
    return INK_MEMO_OFF;
  }
  for (size_t i = 0; i < cap; i++) {
    slots[i].key = SIZE_MAX;
  }
  ink_memo_slot_t* old = memo->slots;
  memo->slots = slots;
  memo->slots_cap = cap;
  for (size_t i = 0; i < old_cap; i++) {
    if (old[i].key != SIZE_MAX) {
      slots[memo_slot(state, old[i].key, old[i].pos, memo->values + old[i].vals, old[i].nvals)] = old[i];
    }
  }
  NARAKU_XFREE_SIZED(old, old_cap * sizeof(ink_memo_slot_t));
  memo->bytes += cap * sizeof(ink_memo_slot_t) - old_cap * sizeof(ink_memo_slot_t);
  return INK_MEMO_NEW;
}

static ink_memo_result_t
memo_reserve_values(ink_match_state_t* state, size_t** items, size_t* cap, size_t need, nk_error_t* err) {
  ink_memo_table_t* memo = &state->extra->memo;
  if (need <= *cap) {
    return INK_MEMO_NEW;
  }
  size_t new_cap = *cap < 64 ? 64 : *cap;
  while (new_cap < need && new_cap <= SIZE_MAX / 2) {
    new_cap *= 2;
  }
  if (new_cap < need || new_cap > SIZE_MAX / sizeof(size_t) || !memo_fits(state, (new_cap - *cap) * sizeof(size_t))) {
    return memo_full(state, err);
  }
  size_t* grown = NARAKU_XREALLOC_SIZED(*items, new_cap * sizeof(size_t), *cap * sizeof(size_t));
  if (grown == NULL) {
    *err = NK_ERR_MEMORY_ALLOCATION_FAILED;
    return INK_MEMO_OFF;
  }
  memo->bytes += (new_cap - *cap) * sizeof(size_t);
  *items = grown;
  *cap = new_cap;
  return INK_MEMO_NEW;
}

static ink_memo_result_t memo_add_values(ink_match_state_t* state, size_t n, size_t* at, nk_error_t* err) {
  ink_memo_table_t* memo = &state->extra->memo;
  if (n > SIZE_MAX - memo->values_len) {
    return memo_full(state, err);
  }
  ink_memo_result_t reserved = memo_reserve_values(state, &memo->values, &memo->values_cap, memo->values_len + n, err);
  if (reserved != INK_MEMO_NEW) {
    return reserved;
  }
  *at = memo->values_len;
  memo->values_len += n;
  return INK_MEMO_NEW;
}

// The key has no slot, and `vals` are not in the values of the memo table.
NARAKU_INLINE ink_memo_result_t memo_insert(
  ink_match_state_t* state,
  size_t key,
  size_t pos,
  const size_t* vals,
  uint32_t nvals,
  size_t* index,
  nk_error_t* err
) {
  ink_memo_table_t* memo = &state->extra->memo;
  ink_memo_result_t reserved = memo_reserve_slot(state, err);
  if (reserved != INK_MEMO_NEW) {
    return reserved;
  }
  size_t at = 0;
  reserved = memo_add_values(state, nvals, &at, err);
  if (reserved != INK_MEMO_NEW) {
    return reserved;
  }
  if (nvals > 0) {
    memcpy(memo->values + at, vals, nvals * sizeof(size_t));
  }
  size_t i = memo_slot(state, key, pos, vals, nvals);
  ink_memo_slot_t* slot = &memo->slots[i];
  slot->key = key;
  slot->pos = pos;
  slot->vals = at;
  slot->nvals = nvals;
  slot->value = 0;
  slot->at = SIZE_MAX;
  slot->count = 0;
  memo->slots_used++;
  *index = i;
  return INK_MEMO_NEW;
}

// `list` has 4 times each group, plus 1 if it was set last at its end at the
// depth of the key, plus 2 if backward. Such a group not entered there after
// the key begins where it was entered at the key: a matching that reaches the
// key again takes that from its own registers.
static ink_memo_result_t memo_record_groups(
  ink_match_state_t* state,
  size_t i,
  const size_t* list,
  size_t count,
  const size_t* entered,
  size_t stamp,
  const size_t* caps,
  nk_error_t* err
) {
  ink_memo_table_t* memo = &state->extra->memo;
  if (memo->slots[i].at != SIZE_MAX) {
    // Recorded before: the matching from the key set the same groups.
    return INK_MEMO_NEW;
  }
  size_t at;
  if (count > SIZE_MAX / 3) {
    return memo_full(state, err);
  }
  ink_memo_result_t added = memo_add_values(state, 3 * count, &at, err);
  if (added != INK_MEMO_NEW) {
    return added;
  }
  size_t* values = memo->values + at;
  for (size_t j = 0; j < count; j++) {
    size_t n = list[j] / 4;
    values[3 * j] = entered[n] == stamp ? 4 * n : list[j];
    values[3 * j + 1] = caps[2 * n];
    values[3 * j + 2] = caps[2 * n + 1];
  }
  memo->slots[i].at = at;
  memo->slots[i].count = count;
  return INK_MEMO_NEW;
}

// Makes a slot only for a key with no values.
static ink_memo_result_t memo_entry_slot(
  ink_match_state_t* state,
  const ink_program_body_t* prog,
  const ink_memo_entry_t* entry,
  size_t* index,
  nk_error_t* err
) {
  ink_memo_table_t* memo = &state->extra->memo;
  uint32_t nvals = 2 * prog->memo_location_groups[entry->location];
  // The values of the memo table do not move while the slot is found.
  const size_t* vals = nvals == 0 ? NULL : memo->values + entry->vals;
  *index = memo_find(state, entry->key, entry->pos, vals, nvals);
  if (*index != SIZE_MAX) {
    return INK_MEMO_NEW;
  }
  if (nvals != 0) {
    return INK_MEMO_SKIP;
  }
  return memo_insert(state, entry->key, entry->pos, NULL, 0, index, err);
}

ink_memo_result_t ink_memo_settle(
  ink_match_state_t* state,
  const ink_program_body_t* prog,
  size_t height,
  bool ended,
  const ink_trail_t* trail,
  size_t ttop,
  const size_t* caps,
  nk_error_t* err
) {
  ink_memo_table_t* memo = &state->extra->memo;
  // The groups set after the keys are read back in the trail: listed in the
  // last third of the scratch, stamped in its first, and in its second if
  // entered at the depth of the keys. `deeper` counts the depths of the calls
  // below the keys.
  size_t scanned = ttop;
  size_t deeper = 0;
  size_t listed = 0;
  size_t groups = prog->num_captures + 1;
  if (ended) {
    memo->stamp++;
  }
  while (state->memo.top > height) {
    const ink_memo_entry_t* entry = &memo->stack[state->memo.top - 1];
    if (entry->location == INK_NO_MEMO) {
      state->memo.top--;
      continue;
    }
    const ink_memo_location_t* loc = &prog->memo_locations[entry->location];
    bool in_slot = prog->memo_location_groups[entry->location] != 0;
    uint32_t value;
    if (ended) {
      uint32_t count;
      ink_memo_atomics(prog, entry->location, 0, &count);
      value = loc->look_end == INK_NO_MEMO ? 0 : count + 2;
      if (value != 0 && loc->look_captures) {
        if (memo->scratch_groups != groups) {
          // Laid out for another number of the groups, the scratch may have
          // a value equal to the stamp where the stamps are now.
          ink_memo_result_t reserved = memo_reserve_values(state, &memo->scratch, &memo->scratch_cap, 3 * groups, err);
          if (reserved != INK_MEMO_NEW) {
            return reserved == INK_MEMO_SKIP ? INK_MEMO_OFF : reserved;
          }
          memset(memo->scratch, 0, 2 * groups * sizeof(size_t));
          memo->scratch_groups = groups;
        }
        size_t* stamps = memo->scratch;
        size_t* entered = memo->scratch + groups;
        size_t* list = memo->scratch + 2 * groups;
        INK_ASSERT(entry->trail <= scanned);
        for (size_t t = scanned; t > entry->trail; t--) {
          const ink_trail_t* e = &trail[t - 1];
          if (e->kind == INK_TRAIL_RETURN) {
            deeper++;
          } else if (e->kind == INK_TRAIL_CALL) {
            deeper--;
          } else if (e->kind == INK_TRAIL_CAPTURE || e->kind == INK_TRAIL_CAPTURE_ENTER) {
            size_t n = e->index;
            if (stamps[n] != memo->stamp) {
              // Its last change: at its end at the depth of the keys, or to a
              // range of its own (deeper, or replayed).
              stamps[n] = memo->stamp;
              bool at_end = e->kind == INK_TRAIL_CAPTURE && deeper == 0 && e->c != INK_TRAIL_SET_REPLAYED;
              list[listed++] = 4 * n + (at_end ? (e->c == INK_TRAIL_SET_BACKWARD ? 3 : 1) : 0);
            }
            if (e->kind == INK_TRAIL_CAPTURE_ENTER && deeper == 0) {
              entered[n] = memo->stamp;
            }
          }
        }
        if (entry->trail < scanned) {
          scanned = entry->trail;
        }
        size_t i;
        ink_memo_result_t recorded = memo_entry_slot(state, prog, entry, &i, err);
        if (recorded == INK_MEMO_NEW) {
          recorded = memo_record_groups(state, i, list, listed, entered, memo->stamp, caps, err);
        }
        if (recorded == INK_MEMO_SKIP) {
          value = 0;
        } else if (recorded != INK_MEMO_NEW) {
          return recorded;
        }
      }
    } else {
      value = memo_failed_value(prog, entry);
    }
    if (value != 0) {
      if (in_slot) {
        size_t i;
        ink_memo_result_t found = memo_entry_slot(state, prog, entry, &i, err);
        if (found == INK_MEMO_NEW && memo->slots[i].value == 0) {
          memo->slots[i].value = value;
        } else if (found != INK_MEMO_NEW && found != INK_MEMO_SKIP) {
          return found;
        }
      } else {
        ink_memo_result_t written = memo_write(state, prog, entry->location, entry->key, entry->pos, value, err);
        if (written != INK_MEMO_NEW) {
          return written;
        }
      }
    }
    state->memo.top--;
  }
  return INK_MEMO_NEW;
}

ink_memo_result_t
ink_memo_settle_failed(ink_match_state_t* state, const ink_program_body_t* prog, size_t ctop, nk_error_t* err) {
  ink_memo_table_t* memo = &state->extra->memo;
  size_t height = state->memo.top;
  while (height > 0 && memo->stack[height - 1].height > ctop) {
    height--;
  }
  return ink_memo_settle(state, prog, height, false, NULL, 0, NULL, err);
}

void ink_memo_commit(ink_match_state_t* state, size_t height, uint32_t atomic, size_t cut) {
  ink_memo_table_t* memo = &state->extra->memo;
  for (size_t i = height; i < state->memo.top; i++) {
    ink_memo_entry_t* entry = &memo->stack[i];
    entry->atomic = atomic;
    if (cut < entry->height) {
      entry->height = cut;
    }
  }
}

static ink_memo_result_t memo_replay_of(ink_match_state_t* state, size_t i) {
  ink_memo_table_t* memo = &state->extra->memo;
  if (i == SIZE_MAX || memo->slots[i].at == SIZE_MAX) {
    return INK_MEMO_SKIP;
  }
  memo->replay = memo->slots[i].at;
  memo->replay_count = memo->slots[i].count;
  return INK_MEMO_HIT;
}

ink_memo_result_t ink_memo_visit(
  ink_match_state_t* state,
  const ink_program_body_t* prog,
  uint32_t m,
  const size_t* counts,
  const size_t* loop_pos,
  const size_t* caps,
  const size_t* starts,
  const size_t* nearest,
  size_t nearest_stride,
  size_t pos,
  size_t height,
  size_t trail,
  uint32_t* value,
  nk_error_t* err
) {
  ink_memo_table_t* memo = &state->extra->memo;
  const ink_memo_location_t* loc = &prog->memo_locations[m];
  size_t x = 0;
  // `left` is 0 under the lower bound.
  const ink_memo_dep_t* remaining = NULL;
  size_t offset = 0;
  size_t left = 0;
  for (size_t i = loc->dep_begin; i < loc->dep_begin + loc->num_deps; i++) {
    const ink_memo_dep_t* dep = &prog->memo_deps[i];
    if (dep->kind == INK_MEMO_DEP_COUNT) {
      size_t n = counts[dep->index];
      x += (n < dep->radix ? n : dep->radix - 1) * prog->memo_strides[i];
    } else if (dep->kind == INK_MEMO_DEP_REMAINING) {
      const ink_repeat_t* rep = &prog->repeats[dep->index];
      size_t n = counts[dep->index];
      remaining = dep;
      if (n >= rep->min && n < rep->max) {
        offset = dep->radix - 1;
        left = (size_t)(rep->max - n);
      } else if (n < (size_t)dep->radix - 1) {
        offset = n;
      } else {
        // Not in the programs of the compiler.
        return INK_MEMO_SKIP;
      }
    } else if (dep->kind == INK_MEMO_DEP_EMPTY && loop_pos[dep->index] == pos) {
      x += prog->memo_strides[i];
    } else if (dep->kind == INK_MEMO_DEP_EMPTY_SKIP && loop_pos[dep->index] == pos) {
      return INK_MEMO_SKIP;
    } else if (dep->kind == INK_MEMO_DEP_GROUP_EMPTY) {
      // A group not entered has no beginning (`NK_UNSET`).
      const size_t* cap = &caps[2 * dep->index];
      if (cap[0] == NK_UNSET ? starts[dep->index] == pos : cap[0] == pos && cap[1] == pos) {
        x += prog->memo_strides[i];
      }
    } else if (dep->kind == INK_MEMO_DEP_GROUP_SET && caps[2 * dep->index] != NK_UNSET) {
      x += prog->memo_strides[i];
    }
  }
  uint32_t bits = prog->memo_value_bits[m];
  size_t key = remaining == NULL ? prog->memo_bases[m] + x * bits
                                 : prog->memo_bases[m] + x * ((size_t)remaining->radix - 1 + bits) + offset;
  size_t slot = SIZE_MAX;
  size_t vals_at = 0;
  if (prog->memo_location_groups[m] == 0) {
    uint64_t* words;
    ink_memo_result_t got = memo_chunk(state, pos, &words, err);
    if (got != INK_MEMO_NEW) {
      return got;
    }
    if (remaining != NULL) {
      // The matching fails from the key with as many iterations left as it
      // failed with, or fewer; a number under the lower bound is a bit.
      uint32_t width = left == 0 ? 1 : bits;
      uint32_t need = left == 0 ? 1 : (uint32_t)left;
      if (memo_read(words, key, width, pos) >= need) {
        *value = 1;
        return INK_MEMO_HIT;
      }
      memo_store(words, key, width, pos, need);
      return INK_MEMO_NEW;
    }
    *value = memo_read(words, key, bits, pos);
    if (*value == 0 && bits == 1) {
      words[key] |= UINT64_C(1) << (pos & 63);
      return INK_MEMO_NEW;
    }
  } else {
    // A group not set has the value it gets at its end.
    size_t vals[2 * INK_MEMO_MAX_GROUPS];
    uint32_t nvals = 0;
    for (size_t i = loc->dep_begin; i < loc->dep_begin + loc->num_deps; i++) {
      const ink_memo_dep_t* dep = &prog->memo_deps[i];
      if (dep->kind == INK_MEMO_DEP_GROUP) {
        size_t n = dep->index;
        vals[nvals++] = caps[2 * n];
        vals[nvals++] = caps[2 * n] == NK_UNSET ? starts[n] : caps[2 * n + 1];
      } else if (dep->kind == INK_MEMO_DEP_GROUP_ENTERED) {
        // A pair as for a group.
        vals[nvals++] = starts[dep->index];
        vals[nvals++] = NK_UNSET;
      } else if (dep->kind == INK_MEMO_DEP_NEAREST_END) {
        vals[nvals++] = nearest[nearest_stride * dep->index];
        vals[nvals++] = NK_UNSET;
      }
    }
    slot = memo_find(state, key, pos, vals, nvals);
    if (slot == SIZE_MAX) {
      ink_memo_result_t inserted = memo_insert(state, key, pos, vals, nvals, &slot, err);
      if (inserted != INK_MEMO_NEW) {
        return inserted;
      }
    }
    *value = memo->slots[slot].value;
    vals_at = memo->slots[slot].vals;
  }
  if (*value != 0) {
    if (loc->look_captures) {
      uint32_t count;
      ink_memo_atomics(prog, m, 0, &count);
      if (*value == count + 2) {
        return memo_replay_of(state, slot != SIZE_MAX ? slot : memo_find(state, key, pos, NULL, 0));
      }
    }
    return INK_MEMO_HIT;
  }
  if (state->memo.top == memo->stack_cap) {
    nk_error_t grown = ink_match_state_grow(state, (void**)&memo->stack, &memo->stack_cap, sizeof(ink_memo_entry_t));
    if (grown != NK_SUCCESS && (grown != NK_ERR_MATCH_STACK_LIMIT_EXCEEDED || state->memo.keeps)) {
      *err = grown;
    }
    if (grown != NK_SUCCESS) {
      return INK_MEMO_OFF;
    }
  }
  ink_memo_entry_t* entry = &memo->stack[state->memo.top++];
  entry->key = key;
  entry->pos = pos;
  entry->height = height;
  entry->trail = trail;
  entry->vals = vals_at;
  entry->location = m;
  entry->atomic = INK_NO_MEMO;
  return INK_MEMO_NEW;
}

// ============================================================================
//
// The nearest ends of the shortest matches of the absence operators
//
// ============================================================================

// Frees the tables, not the DFAs.
static void absences_clear(ink_match_state_extra_t* extra) {
  ink_absences_t* a = &extra->absences;
  for (size_t k = 0; k < a->cap; k++) {
    if (a->tables[k].ends != NULL) {
      NARAKU_XFREE_SIZED(a->tables[k].ends, (a->len + 1) * sizeof(size_t));
    }
    a->tables[k] = (ink_absence_table_t){.ends = NULL};
  }
  extra->memo.bytes -= a->bytes;
  a->bytes = 0;
  a->reads = 0;
}

void ink_absences_free(ink_absences_t* a) {
  for (size_t k = 0; k < a->cap; k++) {
    if (a->tables[k].ends != NULL) {
      NARAKU_XFREE_SIZED(a->tables[k].ends, (a->len + 1) * sizeof(size_t));
    }
  }
  NARAKU_XFREE_SIZED(a->tables, a->cap * sizeof(ink_absence_table_t));
}

nk_error_t ink_absences_begin_search(
  ink_match_state_t* state,
  const ink_program_body_t* prog,
  size_t len,
  size_t start,
  bool again
) {
  ink_match_state_extra_t* extra;
  nk_error_t err = ink_match_state_extra(state, &extra);
  if (err != NK_SUCCESS) {
    return err;
  }
  ink_absences_t* a = &extra->absences;
  if (!again || a->prog != prog) {
    absences_clear(extra);
    a->prog = prog;
    a->len = len;
  }
  a->start = start < len ? start : len;
  return NK_SUCCESS;
}

// NULL if it does not fit in the limit of the memo table, or on an error.
static ink_absence_table_t*
absence_table(ink_match_state_t* state, const ink_program_body_t* prog, uint32_t k, nk_error_t* err) {
  ink_memo_table_t* memo = &state->extra->memo;
  ink_absences_t* a = &state->extra->absences;
  if (a->cap < prog->num_shortest_matches) {
    size_t n = prog->num_shortest_matches;
    ink_absence_table_t* tables =
      NARAKU_XREALLOC_SIZED(a->tables, n * sizeof(ink_absence_table_t), a->cap * sizeof(ink_absence_table_t));
    if (tables == NULL) {
      *err = NK_ERR_MEMORY_ALLOCATION_FAILED;
      return NULL;
    }
    for (size_t i = a->cap; i < n; i++) {
      tables[i] = (ink_absence_table_t){.ends = NULL};
    }
    a->tables = tables;
    a->cap = n;
  }
  ink_absence_table_t* t = &a->tables[k];
  if (t->ends == NULL) {
    if (a->len >= SIZE_MAX / sizeof(size_t)) {
      return NULL;
    }
    size_t bytes = (a->len + 1) * sizeof(size_t);
    if (bytes > state->memo.limit || memo->bytes > state->memo.limit - bytes) {
      return NULL;
    }
    size_t* ends = NARAKU_XMALLOC(bytes);
    if (ends == NULL) {
      *err = NK_ERR_MEMORY_ALLOCATION_FAILED;
      return NULL;
    }
    a->bytes += bytes;
    memo->bytes += bytes;
    *t = (ink_absence_table_t){.ends = ends, .set_lo = a->start, .set_hi = a->start, .lo = a->start, .hi = a->start};
  }
  return t;
}

static size_t absence_value(const ink_absence_table_t* t, size_t pos) {
  return pos >= t->set_lo && pos < t->set_hi ? t->ends[pos] : INK_ABSENCE_UNKNOWN;
}

static void absence_set(ink_absence_table_t* t, size_t from, size_t to) {
  if (t->set_lo == t->set_hi) {
    t->set_lo = from;
    t->set_hi = from;
  }
  while (t->set_lo > from) {
    t->ends[--t->set_lo] = INK_ABSENCE_UNKNOWN;
  }
  while (t->set_hi <= to) {
    t->ends[t->set_hi++] = INK_ABSENCE_UNKNOWN;
  }
}

typedef struct {
  const uint8_t* str;
  size_t len;
  nk_scheme_t s;
  bool ascii;
} absence_string_t;

static void absence_fill(ink_absence_table_t* t, const absence_string_t* x, size_t from, size_t to, size_t end) {
  absence_set(t, from, to);
  for (size_t q = from; q <= to; q = ink_char_end(x->s, x->ascii, x->str, x->len, q)) {
    t->ends[q] = end;
    if (q == x->len) {
      break;
    }
  }
}

// Finds the nearest end N from `pos` and the last beginning A of a match of X
// that ends at N: the positions from `pos` to A have N.
static nk_error_t absence_ahead(
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const ink_program_body_t* prog,
  uint32_t k,
  ink_absence_table_t* t,
  const absence_string_t* x,
  size_t pos,
  size_t* next,
  bool* gave_up
) {
  ink_absences_t* a = &state->extra->absences;
  const ink_program_body_t* automata = prog->absences_data;
  const ink_absence_t* absence = &prog->absences[k];
  size_t end;
  ink_dfa_result_t result;
  nk_error_t err = ink_dfa_first(
    automata,
    &cache->dfas[INK_DFA_ABSENCE_FORWARD],
    state,
    x->str,
    x->len,
    false,
    absence->search,
    pos,
    pos,
    &end,
    &result
  );
  if (err != NK_SUCCESS || result == INK_DFA_GAVE_UP) {
    *gave_up = true;
    return err;
  }
  if (result == INK_DFA_NO_MATCH) {
    a->reads += x->len - pos;
    absence_fill(t, x, pos, x->len, NK_UNSET);
    *next = x->len + 1;
    return NK_SUCCESS;
  }
  a->reads += end - pos;
  size_t begin;
  err = ink_dfa_first(
    automata,
    &cache->dfas[INK_DFA_ABSENCE_REVERSE],
    state,
    x->str,
    x->len,
    true,
    absence->start,
    end,
    pos,
    &begin,
    &result
  );
  if (err != NK_SUCCESS || result != INK_DFA_MATCH || begin < pos || begin > end) {
    *gave_up = true;
    return err;
  }
  a->reads += end - begin;
  absence_fill(t, x, pos, begin, end);
  *next = begin < x->len ? ink_char_end(x->s, x->ascii, x->str, x->len, begin) : x->len + 1;
  return NK_SUCCESS;
}

// The same backward, over the whole string from its end.
static nk_error_t absence_behind(
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const ink_program_body_t* prog,
  uint32_t k,
  ink_absence_table_t* t,
  const absence_string_t* x
) {
  ink_absences_t* a = &state->extra->absences;
  const ink_program_body_t* automata = prog->absences_data;
  const ink_absence_t* absence = &prog->absences[k];
  size_t pos = x->len;
  nk_error_t err;
  for (;;) {
    size_t end;
    ink_dfa_result_t result;
    err = ink_dfa_first(
      automata,
      &cache->dfas[INK_DFA_ABSENCE_REVERSE],
      state,
      x->str,
      x->len,
      true,
      absence->search,
      pos,
      0,
      &end,
      &result
    );
    if (err != NK_SUCCESS || result == INK_DFA_GAVE_UP) {
      t->gave_up = true;
      return err;
    }
    size_t from = 0;
    if (result == INK_DFA_NO_MATCH) {
      a->reads += pos;
      end = NK_UNSET;
    } else {
      a->reads += pos - end;
      err = ink_dfa_first(
        automata,
        &cache->dfas[INK_DFA_ABSENCE_FORWARD],
        state,
        x->str,
        x->len,
        false,
        absence->start,
        end,
        end,
        &from,
        &result
      );
      if (err != NK_SUCCESS || result != INK_DFA_MATCH || from < end || from > pos) {
        t->gave_up = true;
        return err;
      }
      a->reads += from - end;
    }
    absence_fill(t, x, from, pos, end);
    if (from == 0) {
      break;
    }
    pos = nk_scheme_char_head_inline(x->s, x->str, x->len, from - 1);
  }
  t->lo = 0;
  t->hi = x->len + 1;
  return NK_SUCCESS;
}

bool ink_absence_nearest(
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const ink_program_body_t* prog,
  uint32_t k,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t* end,
  nk_error_t* err
) {
  const ink_absence_t* absence = &prog->absences[k];
  if ((absence->flags & (INK_ABSENCE_DFA | INK_ABSENCE_REUSABLE)) == 0) {
    return false;
  }
  ink_absence_table_t* t = absence_table(state, prog, k, err);
  if (t == NULL) {
    return false;
  }
  *end = absence_value(t, pos);
  if (*end != INK_ABSENCE_UNKNOWN || (absence->flags & INK_ABSENCE_DFA) == 0 || t->gave_up) {
    return *end != INK_ABSENCE_UNKNOWN;
  }
  nk_scheme_t s = prog->enc->scheme;
  absence_string_t x = {
    .str = str,
    .len = len,
    .s = s,
    .ascii = (prog->scheme_flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0,
  };
  if ((absence->flags & INK_ABSENCE_BACKWARD) != 0) {
    if (t->lo != 0 || t->hi != len + 1) {
      *err = absence_behind(state, cache, prog, k, t, &x);
    }
  } else if (pos < t->lo || pos >= t->hi) {
    bool before = pos < t->lo;
    size_t from = before ? 0 : t->hi;
    size_t until = before ? t->lo : pos + 1;
    bool gave_up = false;
    while (from < until && !gave_up && *err == NK_SUCCESS) {
      *err = absence_ahead(state, cache, prog, k, t, &x, from, &from, &gave_up);
    }
    t->gave_up = gave_up;
    if (!gave_up && *err == NK_SUCCESS) {
      t->hi = before && t->hi > from ? t->hi : from;
      t->lo = before ? 0 : t->lo;
    }
  }
  if (*err != NK_SUCCESS) {
    return false;
  }
  *end = absence_value(t, pos);
  return *end != INK_ABSENCE_UNKNOWN;
}

nk_error_t
ink_absence_keep(ink_match_state_t* state, const ink_program_body_t* prog, uint32_t k, size_t pos, size_t end) {
  if ((prog->absences[k].flags & INK_ABSENCE_REUSABLE) == 0) {
    return NK_SUCCESS;
  }
  nk_error_t err = NK_SUCCESS;
  ink_absence_table_t* t = absence_table(state, prog, k, &err);
  if (t != NULL && pos <= state->extra->absences.len) {
    absence_set(t, pos, pos);
    t->ends[pos] = end;
  }
  return err;
}
