#include <naraku/internal/allocator.h>
#include <naraku/internal/assertions.h>
#include <naraku/internal/engine/engine.h>
#include <naraku/internal/engine/nfa.h>
#include <naraku/internal/engine/prefilter.h>
#include <naraku/internal/scheme.h>
#include <naraku/scheme.h>

#include <naraku/internal/engine/insns.h>

#include <string.h>

// ============================================================================
//
// The instructions
//
// ============================================================================

typedef struct {
  const char* name;
  uint8_t num_operands;
  uint8_t units;
  uint8_t kinds[3];
  uint8_t slots[3];
} insn_info_t;

#define INSN_INFO(NAME, name, n, units, k0, k1, k2, s0, s1, s2) {#name, n, units, {k0, k1, k2}, {s0, s1, s2}},
static const insn_info_t insn_infos[INK_OP_ALL_COUNT] = {INK_INSNS(INSN_INFO)};
#undef INSN_INFO

#define OPERAND_KIND_NAME(NAME, name) #name,
static const char* const operand_kind_names[] = {NULL, INK_OPERAND_KINDS(OPERAND_KIND_NAME)};
#undef OPERAND_KIND_NAME

size_t ink_insn_count(void) {
  return INK_OP_COUNT;
}

const char* ink_insn_name(size_t op) {
  return op < INK_OP_COUNT ? insn_infos[op].name : NULL;
}

const char* ink_insn_operand_kind(size_t op, size_t i) {
  if (op >= INK_OP_COUNT || i >= insn_infos[op].num_operands) {
    return NULL;
  }
  return operand_kind_names[insn_infos[op].kinds[i]];
}

bool ink_insn_encode(size_t op, const uint32_t* operands, ink_insn_t* out) {
  if (op >= INK_OP_COUNT) {
    return false;
  }
  const insn_info_t* info = &insn_infos[op];
  memset(out, 0, info->units * sizeof(ink_insn_t));
  out[0].words[0] = (uint32_t)op;
  for (size_t i = 0; i < info->num_operands; i++) {
    switch ((ink_insn_slot_t)info->slots[i]) {
      case INK_SLOT_A:
        if (operands[i] > INK_SLOT_A_MAX) {
          return false;
        }
        out[0].words[0] |= operands[i] << 8;
        break;
      case INK_SLOT_B:
        out[0].words[1] = operands[i];
        break;
      case INK_SLOT_C:
        out[1].words[0] = operands[i];
        break;
    }
  }
  return true;
}

uint32_t ink_insn_operand(const ink_insn_t* insn, size_t i) {
  uint32_t op = ink_insn_op(insn);
  if (op >= INK_OP_COUNT || i >= insn_infos[op].num_operands) {
    return 0;
  }
  return ink_insn_slot(insn, (ink_insn_slot_t)insn_infos[op].slots[i]);
}

static const char* const nfa_op_names[INK_NFA_OP_COUNT] = {
  "code",
  "set",
  "split",
  "begin_line",
  "end_line",
  "begin_string",
  "end_string",
  "end_string_loose",
  "end_previous_match",
  "word_boundary",
  "not_word_boundary",
  "peek",
  "save",
  "match",
  "fail",
};

const char* ink_nfa_op_name(size_t op) {
  op &= INK_NFA_OP_MASK;
  return op < INK_NFA_OP_COUNT ? nfa_op_names[op] : NULL;
}

// ============================================================================
//
// The verifier
//
// ============================================================================

#define NUM_BOTTOM_INSNS 3

static bool bit_get(const uint64_t* bits, size_t i) {
  return ((bits[i >> 6] >> (i & 63)) & 1) != 0;
}

static void bit_set(uint64_t* bits, size_t i) {
  bits[i >> 6] |= UINT64_C(1) << (i & 63);
}

static bool label_valid(const ink_program_body_t* prog, const uint64_t* starts, uint32_t value) {
  return value < prog->num_insns && bit_get(starts, value);
}

static bool falls_through(uint32_t op) {
  return op != INK_OP_MATCH && op != INK_OP_FAIL && op != INK_OP_JUMP && op != INK_OP_REPEAT_END &&
         op != INK_OP_NEG_LOOK_END && op != INK_OP_RETURN && op != INK_OP_SHORTEST_MATCH_END;
}

static bool peek_valid(const ink_program_body_t* prog, size_t i) {
  if (prog->strs[i].len != INK_PEEK_SIZE) {
    return false;
  }
  const uint8_t* entries = ink_str_bytes(prog, i);
  for (size_t b = 0; b < INK_PEEK_SIZE; b++) {
    if (entries[b] > 3) {
      return false;
    }
  }
  return true;
}

static bool operand_valid(const ink_program_body_t* prog, const uint64_t* starts, uint8_t kind, uint32_t value) {
  switch ((ink_operand_kind_t)kind) {
    case INK_OPERAND_NONE:
      return value == 0;
    case INK_OPERAND_LABEL:
      return label_valid(prog, starts, value);
    case INK_OPERAND_STR:
      return value < prog->num_strs;
    case INK_OPERAND_FOLD_STR:
      return value < prog->num_fold_strs;
    case INK_OPERAND_FOLD:
      return value < prog->num_folds;
    case INK_OPERAND_SET:
      return value < prog->num_sets;
    case INK_OPERAND_GROUPS:
      return value < prog->num_group_lists;
    case INK_OPERAND_CAPTURE:
      return value >= 1 && value <= prog->num_captures;
    case INK_OPERAND_REPEAT:
      return value < prog->num_repeats;
    case INK_OPERAND_ATOMIC:
      return value < prog->num_atomics;
    case INK_OPERAND_LOOK:
      return value < prog->num_looks;
    case INK_OPERAND_SHORTEST_MATCH:
      return value < prog->num_shortest_matches;
    case INK_OPERAND_MODE:
      return value <= NK_CHARSET_CONSISTENT;
    case INK_OPERAND_LEVEL:
      return true;
    case INK_OPERAND_PEEK:
      return value < prog->num_strs && peek_valid(prog, value);
    case INK_OPERAND_MEMO:
      return value == INK_NO_MEMO || value < prog->num_memo_locations;
  }
  return false;
}

static bool set_valid(const ink_code_set_t* set) {
  for (size_t i = 0; i < set->num_ranges; i++) {
    uint32_t first = set->ranges[2 * i];
    uint32_t last = set->ranges[2 * i + 1];
    if (first > last) {
      return false;
    }
    if (i > 0 && (set->ranges[2 * i - 1] == UINT32_MAX || first <= set->ranges[2 * i - 1] + 1)) {
      return false;
    }
  }
  return true;
}

static bool nfa_valid(const ink_program_body_t* prog, const ink_nfa_t* nfa) {
  size_t n = nfa->num_states;
  if (n == 0) {
    return true;
  }
  if (n > UINT32_MAX || nfa->start >= n || nfa->search_start >= n) {
    return false;
  }
  for (size_t i = 0; i < n; i++) {
    const ink_nfa_state_t* st = &nfa->states[i];
    bool arg_valid;
    bool has_next = true;
    switch (st->op & INK_NFA_OP_MASK) {
      case INK_NFA_CODE:
        arg_valid = true;
        break;
      case INK_NFA_SET:
      case INK_NFA_WORD_BOUNDARY:
      case INK_NFA_NOT_WORD_BOUNDARY:
        arg_valid = st->arg < prog->num_sets;
        break;
      case INK_NFA_PEEK:
        arg_valid = st->arg < prog->num_strs && peek_valid(prog, st->arg);
        break;
      case INK_NFA_SAVE:
        arg_valid = st->arg < 2 * (prog->num_captures + 1);
        break;
      case INK_NFA_SPLIT:
        arg_valid = st->arg < n;
        break;
      case INK_NFA_MATCH:
      case INK_NFA_FAIL:
        has_next = false;
        arg_valid = st->arg == 0;
        break;
      case INK_NFA_BEGIN_LINE:
      case INK_NFA_END_LINE:
      case INK_NFA_BEGIN_STRING:
      case INK_NFA_END_STRING:
      case INK_NFA_END_STRING_LOOSE:
      case INK_NFA_END_PREVIOUS_MATCH:
        arg_valid = st->arg == 0;
        break;
      default:
        return false;
    }
    if (!arg_valid || (has_next ? st->next >= n : st->next != 0)) {
      return false;
    }
  }
  return true;
}

// The classes of an invalid character, of the end, and of the final newline
// (unless it is the class of the newline) are not those of the ranges.
static bool alphabet_valid(const ink_program_body_t* prog) {
  const ink_alphabet_t* a = &prog->alphabet;
  uint32_t n = a->num_classes;
  if (n == 0) {
    return a->num_ranges == 0;
  }
  if (
    prog->nfa.num_states == 0 || n > INK_MAX_CLASSES || a->invalid >= n || a->end >= n || a->final_newline >= n ||
    a->invalid == a->end || a->num_ranges == 0 || a->ranges[0] != 0
  ) {
    return false;
  }
  uint32_t newline = n;
  for (size_t i = 0; i < a->num_ranges; i++) {
    uint32_t first = a->ranges[2 * i];
    uint32_t c = a->ranges[2 * i + 1];
    if ((i > 0 && first <= a->ranges[2 * (i - 1)]) || c >= n || c == a->invalid || c == a->end) {
      return false;
    }
    if (first <= 0x0A) {
      newline = c;
    }
  }
  if (a->final_newline != newline) {
    for (size_t i = 0; i < a->num_ranges; i++) {
      if (a->ranges[2 * i + 1] == a->final_newline) {
        return false;
      }
    }
    return a->final_newline != a->invalid && a->final_newline != a->end;
  }
  return true;
}

static void set_classes(ink_program_body_t* prog) {
  const ink_alphabet_t* a = &prog->alphabet;
  for (uint32_t c = 0; c < a->num_classes; c++) {
    prog->class_codes[c] = 0;
  }
  for (size_t i = a->num_ranges; i > 0; i--) {
    const uint32_t* r = &a->ranges[2 * (i - 1)];
    uint32_t end = i < a->num_ranges ? r[2] : UINT32_MAX;
    prog->class_codes[r[1]] = r[0];
    for (uint32_t code = r[0]; code < end && code < 0x80; code++) {
      prog->ascii_classes[code] = (uint16_t)r[1];
    }
  }
  if (a->num_classes > 0) {
    prog->class_codes[a->final_newline] = 0x0A;
    prog->class_codes[a->invalid] = 0;
    prog->class_codes[a->end] = 0;
  }
}

// The byte of a set of one byte, or the greater of two that differ in a bit.
static int set_fold(const uint8_t* set, uint8_t* mask) {
  int first = -1;
  int second = -1;
  for (int b = 0; b < 256; b++) {
    if (((set[b >> 3] >> (b & 7)) & 1) != 0) {
      if (first < 0) {
        first = b;
      } else if (second < 0) {
        second = b;
      } else {
        return -1;
      }
    }
  }
  if (second < 0) {
    *mask = 0;
    return first;
  }
  int diff = first ^ second;
  if ((diff & (diff - 1)) != 0) {
    return -1;
  }
  *mask = (uint8_t)diff;
  return second;
}

static bool prefilter_valid(const ink_program_body_t* prog) {
  const ink_prefilter_t* pf = &prog->prefilter;
  const ink_prefilter_flag_t flags = INK_PREFILTER_HEAD | INK_PREFILTER_LINE_HEAD | INK_PREFILTER_NEXT_LINE |
                                     INK_PREFILTER_ONCE | INK_PREFILTER_LOOP_BEFORE_NEEDLE |
                                     INK_PREFILTER_HEAD_BY_UNITS | INK_PREFILTER_SET_LITERALS;
  if ((pf->flags & ~flags) != 0) {
    return false;
  }
  bool set_literals = (pf->flags & INK_PREFILTER_SET_LITERALS) != 0;
  if (set_literals && pf->kind != INK_PREFILTER_LITERALS) {
    return false;
  }
  bool by_units = (pf->flags & INK_PREFILTER_HEAD_BY_UNITS) != 0;
  if (by_units && ((pf->flags & INK_PREFILTER_HEAD) != 0 || !ink_heads_by_units(prog->enc->scheme))) {
    return false;
  }
  bool loop = (pf->flags & INK_PREFILTER_LOOP_BEFORE_NEEDLE) != 0;
  if (loop && (pf->flags & INK_PREFILTER_HEAD) == 0) {
    return false;
  }
  if (
    (pf->flags & INK_PREFILTER_HEAD) != 0 || by_units
      ? pf->head >= prog->num_strs || prog->strs[pf->head].len != INK_PEEK_SIZE
      : pf->head != 0
  ) {
    return false;
  }
  switch (pf->kind) {
    case INK_PREFILTER_NONE:
    case INK_PREFILTER_BEGIN_STRING:
    case INK_PREFILTER_END_PREVIOUS_MATCH:
      return !loop && pf->str == 0 && pf->offset == 0 && pf->offset2 == 0 && pf->min_distance == 0 &&
             pf->max_distance == 0;
    case INK_PREFILTER_LITERAL:
    case INK_PREFILTER_SETS:
    case INK_PREFILTER_LITERALS:
      break;
    default:
      return false;
  }
  if (pf->str >= prog->num_strs || pf->min_distance > pf->max_distance) {
    return false;
  }
  size_t len = prog->strs[pf->str].len;
  if (pf->kind == INK_PREFILTER_LITERAL) {
    return pf->offset < len && pf->offset2 < len;
  }
  if (pf->kind == INK_PREFILTER_LITERALS) {
    return pf->offset == 0 && pf->offset2 == 0 &&
           (set_literals ? ink_teddy_valid_sets(ink_str_bytes(prog, pf->str), len)
                         : ink_teddy_valid(ink_str_bytes(prog, pf->str), len));
  }
  size_t n = len / 32;
  if (len == 0 || len % 32 != 0 || n > INK_PREFILTER_MAX_SETS) {
    return false;
  }
  if (pf->offset == n && pf->offset2 == n) {
    return true;
  }
  const uint8_t* sets = ink_str_bytes(prog, pf->str);
  uint8_t mask;
  return pf->offset < n && pf->offset2 < n && set_fold(sets + 32 * pf->offset, &mask) >= 0 &&
         set_fold(sets + 32 * pf->offset2, &mask) >= 0;
}

static bool ascii_only(const ink_code_set_t* set) {
  for (size_t i = 0; i < set->num_ranges; i++) {
    if (set->ranges[2 * i + 1] >= 0x80) {
      return false;
    }
  }
  return true;
}

static bool bytes_are_ascii_set(const bool* bytes, const ink_code_set_t* set) {
  for (uint32_t b = 0; b < 256; b++) {
    if (bytes[b] != (b < 0x80 && ink_set_has(set, b))) {
      return false;
    }
  }
  return true;
}

static bool needle_is_ascii_set(const ink_program_body_t* prog, const ink_code_set_t* set) {
  const ink_prefilter_t* pf = &prog->prefilter;
  if ((prog->scheme_flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) == 0) {
    return false;
  }
  if (!ascii_only(set)) {
    return false;
  }
  bool bytes[256] = {false};
  if (pf->kind == INK_PREFILTER_NONE) {
    if (
      prog->search_next != INK_SEARCH_NEXT_TABLE || pf->max_to_end != INK_PREFILTER_NO_BOUND ||
      prog->prefilter_table[INK_PEEK_SIZE - 1] != 0
    ) {
      return false;
    }
    for (size_t b = 0; b < 256; b++) {
      bytes[b] = prog->prefilter_table[b] != 0;
    }
    return bytes_are_ascii_set(bytes, set);
  }
  if (prog->search_next != INK_SEARCH_NEXT_PREFILTER) {
    return false;
  }
  const uint8_t* s = ink_str_bytes(prog, pf->str);
  size_t len = prog->strs[pf->str].len;
  if (pf->kind == INK_PREFILTER_SETS && pf->flags == 0 && len == 32) {
    for (size_t b = 0; b < 256; b++) {
      bytes[b] = ((s[b >> 3] >> (b & 7)) & 1) != 0;
    }
  } else if (pf->kind == INK_PREFILTER_LITERALS && (pf->flags & INK_PREFILTER_SET_LITERALS) != 0) {
    for (size_t i = 0; i < len; i += 1 + 32 * (size_t)s[i]) {
      if (s[i] != 1) {
        return false;
      }
      for (size_t b = 0; b < 256; b++) {
        bytes[b] = bytes[b] || ((s[i + 1 + (b >> 3)] >> (b & 7)) & 1) != 0;
      }
    }
  } else if (pf->kind == INK_PREFILTER_LITERALS && pf->flags == 0) {
    for (size_t i = 0; i < len; i += 1 + (size_t)s[i]) {
      if (s[i] != 1) {
        return false;
      }
      bytes[s[i + 1]] = true;
    }
  } else {
    return false;
  }
  return bytes_are_ascii_set(bytes, set);
}

// The bytes that each let a search try where they are: those of the head for a
// search by it alone, and the literals or the set of one byte.
static bool prefilter_weak(const ink_program_body_t* prog) {
  const ink_prefilter_t* pf = &prog->prefilter;
  if (prog->search_next == INK_SEARCH_NEXT_TABLE || prog->search_next == INK_SEARCH_NEXT_NEEDLE) {
    return prog->prefilter_num_bytes > INK_PREFILTER_WEAK_BYTES;
  }
  if (prog->search_next != INK_SEARCH_NEXT_PREFILTER) {
    return false;
  }
  const uint8_t* s =
    pf->kind == INK_PREFILTER_LITERALS || pf->kind == INK_PREFILTER_SETS ? ink_str_bytes(prog, pf->str) : NULL;
  size_t len = s == NULL ? 0 : prog->strs[pf->str].len;
  bool bytes[256] = {false};
  size_t num_bytes = 0;
  if (pf->kind == INK_PREFILTER_LITERALS && (pf->flags & INK_PREFILTER_SET_LITERALS) != 0) {
    for (size_t i = 0; i < len; i += 1 + 32 * (size_t)s[i]) {
      for (size_t b = 0; s[i] == 1 && b < 256; b++) {
        if (((s[i + 1 + (b >> 3)] >> (b & 7)) & 1) != 0 && !bytes[b]) {
          bytes[b] = true;
          num_bytes++;
        }
      }
    }
  } else if (pf->kind == INK_PREFILTER_LITERALS) {
    for (size_t i = 0; i < len; i += 1 + (size_t)s[i]) {
      if (s[i] == 1 && !bytes[s[i + 1]]) {
        bytes[s[i + 1]] = true;
        num_bytes++;
      }
    }
  } else if (pf->kind == INK_PREFILTER_SETS && len == 32) {
    for (size_t b = 0; b < 256; b++) {
      num_bytes += (s[b >> 3] >> (b & 7)) & 1;
    }
  }
  return num_bytes > INK_PREFILTER_WEAK_BYTES;
}

// A program of another scheme has these in its block.
struct ink_scheme_bytes {
  bool heads[256];
  uint8_t entries[INK_PEEK_SIZE];
  // The bytes below 256 whose entries are not 0: their number and the first three.
  uint16_t num_bytes;
  uint8_t bytes[3];
};
typedef ink_scheme_bytes_t scheme_bytes_t;

// `entries` is NULL if the table is `scheme->entries`, and may be the bytes of
// the head.
static void set_prefilter_tables(ink_program_body_t* prog, uint8_t* entries, const scheme_bytes_t* scheme) {
  const ink_prefilter_t* pf = &prog->prefilter;
  if (entries != NULL) {
    const uint8_t* head = (pf->flags & INK_PREFILTER_HEAD) != 0 ? ink_str_bytes(prog, pf->head) : NULL;
    // By blocks, as `entries` may be `head`.
    for (size_t b = 0; b < 256; b += 16) {
      uint8_t block[16];
      uint8_t heads[16];
      memcpy(heads, prog->heads + b, sizeof(heads));
      if (head == NULL) {
        memset(block, 1, sizeof(block));
      } else {
        memcpy(block, head + b, sizeof(block));
      }
      for (size_t k = 0; k < 16; k++) {
        block[k] = (uint8_t)((block[k] != 0) * (2 - heads[k]));
      }
      memcpy(entries + b, block, sizeof(block));
    }
    entries[INK_PEEK_SIZE - 1] = head != NULL && head[INK_PEEK_SIZE - 1] == 0 ? 0 : 1;
  }
  if (entries == NULL) {
    prog->prefilter_num_bytes = scheme->num_bytes;
    memcpy(prog->prefilter_bytes, scheme->bytes, sizeof(prog->prefilter_bytes));
  } else {
    uint16_t num_bytes = 0;
    for (size_t b = 0; b < 256; b++) {
      num_bytes = (uint16_t)(num_bytes + (entries[b] != 0));
    }
    prog->prefilter_num_bytes = num_bytes;
    memset(prog->prefilter_bytes, 0, sizeof(prog->prefilter_bytes));
    for (size_t b = 0, k = 0; k < 3 && k < num_bytes; b++) {
      if (entries[b] != 0) {
        prog->prefilter_bytes[k++] = (uint8_t)b;
      }
    }
  }
  prog->newline_byte = (prog->scheme_flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0 && prog->heads['\n'];
  bool only_head = (pf->flags & ~(uint32_t)(INK_PREFILTER_HEAD | INK_PREFILTER_LOOP_BEFORE_NEEDLE |
                                            INK_PREFILTER_HEAD_BY_UNITS | INK_PREFILTER_SET_LITERALS)) == 0;
  bool needle =
    pf->kind == INK_PREFILTER_LITERAL || pf->kind == INK_PREFILTER_SETS || pf->kind == INK_PREFILTER_LITERALS;
  if ((pf->flags & (INK_PREFILTER_NEXT_LINE | INK_PREFILTER_ONCE)) != 0) {
    prog->search_next = INK_SEARCH_NEXT_SKIP;
  } else if (pf->kind == INK_PREFILTER_NONE && only_head) {
    prog->search_next = INK_SEARCH_NEXT_TABLE;
  } else if (only_head && needle && pf->max_distance == INK_PREFILTER_NO_BOUND) {
    prog->search_next = INK_SEARCH_NEXT_NEEDLE;
  } else {
    prog->search_next = INK_SEARCH_NEXT_PREFILTER;
  }
  prog->prefilter_weak = prefilter_weak(prog);
  if (pf->kind == INK_PREFILTER_SETS) {
    const uint8_t* sets = ink_str_bytes(prog, pf->str);
    size_t n = prog->strs[pf->str].len / 32;
    uint16_t* shift = prog->prefilter_needle.shift;
    uint16_t* back_shift = shift + 256;
    for (size_t b = 0; b < 256; b++) {
      shift[b] = (uint16_t)(n + 1);
      back_shift[b] = (uint16_t)(n + 1);
      for (size_t i = 0; i < n; i++) {
        if ((sets[32 * i + (b >> 3)] >> (b & 7)) & 1) {
          shift[b] = (uint16_t)(n - i);
        }
        size_t j = n - 1 - i;
        if ((sets[32 * j + (b >> 3)] >> (b & 7)) & 1) {
          back_shift[b] = (uint16_t)(j + 1);
        }
      }
    }
    prog->prefilter_pair_mask[0] = 0;
    prog->prefilter_pair_mask[1] = 0;
    if (pf->offset < n) {
      prog->prefilter_pair[0] = (uint8_t)set_fold(sets + 32 * pf->offset, &prog->prefilter_pair_mask[0]);
      prog->prefilter_pair[1] = (uint8_t)set_fold(sets + 32 * pf->offset2, &prog->prefilter_pair_mask[1]);
    }
  }
  prog->prefilter_num_literal_bytes = 0;
  if (pf->kind == INK_PREFILTER_LITERALS && (pf->flags & INK_PREFILTER_SET_LITERALS) != 0) {
    ink_teddy_init_sets(prog->prefilter_needle.teddy, ink_str_bytes(prog, pf->str), prog->strs[pf->str].len);
  } else if (pf->kind == INK_PREFILTER_LITERALS) {
    ink_teddy_init(prog->prefilter_needle.teddy, ink_str_bytes(prog, pf->str), prog->strs[pf->str].len);
    const uint8_t* literals = ink_str_bytes(prog, pf->str);
    size_t len = prog->strs[pf->str].len;
    bool bytes = len <= 6;
    for (size_t i = 0; bytes && i < len; i += 2) {
      bytes = literals[i] == 1;
    }
    prog->prefilter_num_literal_bytes = bytes ? (uint8_t)(len / 2) : 0;
  }
}

// A memo location is in at most one instruction.
static bool program_valid(const ink_program_body_t* prog, uint64_t* starts, uint64_t* memos) {
  // A label and a memo location are in 24 bits.
  if (prog->num_insns == 0 || prog->num_insns > (size_t)INK_SLOT_A_MAX + 1 || prog->num_memo_locations > INK_NO_MEMO) {
    return false;
  }
  for (size_t pc = 0; pc < prog->num_insns; pc += insn_infos[ink_insn_op(&prog->insns[pc])].units) {
    uint32_t op = ink_insn_op(&prog->insns[pc]);
    if (op >= INK_OP_COUNT || insn_infos[op].units > prog->num_insns - pc) {
      return false;
    }
    bit_set(starts, pc);
  }
  for (size_t pc = 0; pc < prog->num_insns; pc += insn_infos[ink_insn_op(&prog->insns[pc])].units) {
    const ink_insn_t* insn = &prog->insns[pc];
    uint32_t op = ink_insn_op(insn);
    const insn_info_t* info = &insn_infos[op];
    uint32_t operands[3];
    for (size_t i = 0; i < info->num_operands; i++) {
      operands[i] = ink_insn_operand(insn, i);
      if (!operand_valid(prog, starts, info->kinds[i], operands[i])) {
        return false;
      }
      if (info->kinds[i] == INK_OPERAND_MEMO && operands[i] != INK_NO_MEMO) {
        if (bit_get(memos, operands[i])) {
          return false;
        }
        bit_set(memos, operands[i]);
      }
    }
    // The bits of the units that are not of the operands are 0.
    ink_insn_t units[2];
    ink_insn_encode(op, operands, units);
    if (memcmp(units, insn, info->units * sizeof(ink_insn_t)) != 0) {
      return false;
    }
    if (op == INK_OP_STR && prog->strs[operands[0]].len == 0) {
      return false;
    }
    if (op == INK_OP_STR_BACK && prog->strs[operands[0]].len == 0) {
      return false;
    }
    if (op == INK_OP_STR_FOLD && prog->fold_strs[operands[0]].len == 0) {
      return false;
    }
    if (op == INK_OP_STR_FOLD_BACK && prog->fold_strs[operands[0]].len == 0) {
      return false;
    }
    if (falls_through(op) && pc + info->units >= prog->num_insns) {
      return false;
    }
    // A repetition moves to its body, the second unit after it.
    if ((op == INK_OP_REPEAT_GREEDY || op == INK_OP_REPEAT_RELUCTANT) && !label_valid(prog, starts, (uint32_t)pc + 2)) {
      return false;
    }
  }
  for (size_t i = 0; i < prog->num_sets; i++) {
    if (!set_valid(&prog->sets[i])) {
      return false;
    }
  }
  for (size_t i = 0; i < prog->num_group_lists; i++) {
    const ink_groups_t* groups = &prog->group_lists[i];
    if (groups->len == 0) {
      return false;
    }
    for (size_t j = 0; j < groups->len; j++) {
      if (groups->nums[j] == 0 || groups->nums[j] > prog->num_captures) {
        return false;
      }
    }
  }
  for (size_t i = 0; i < prog->num_repeats; i++) {
    const ink_repeat_t* rep = &prog->repeats[i];
    if (
      rep->min > rep->max || (rep->max != INK_REPEAT_INFINITE && rep->max > UINT32_MAX) ||
      !label_valid(prog, starts, rep->exit)
    ) {
      return false;
    }
  }
  return true;
}

// Also sets the keys and the strides; the keys of the locations with groups
// come after those in the bits. The labels are not checked if `starts` is NULL.
static bool memo_locations_valid(ink_program_body_t* prog, const uint64_t* starts) {
  // The keys of the countdown saturate at `SIZE_MAX`.
  size_t keys = 0;
  size_t bits_keys = 0;
  size_t countdown_keys = 0;
  for (size_t m = 0; m < prog->num_memo_locations; m++) {
    const ink_memo_location_t* loc = &prog->memo_locations[m];
    if (loc->look_end != INK_NO_MEMO) {
      if (starts != NULL && !label_valid(prog, starts, loc->look_end)) {
        return false;
      }
      uint32_t end_op = ink_insn_op(&prog->insns[loc->look_end]);
      if (end_op != INK_OP_LOOK_END && end_op != INK_OP_NEG_LOOK_END) {
        return false;
      }
    }
    if (
      loc->look_captures > 1 || (loc->look_captures && (loc->look_end == INK_NO_MEMO ||
                                                        ink_insn_op(&prog->insns[loc->look_end]) != INK_OP_LOOK_END))
    ) {
      return false;
    }
    if (loc->dep_begin > prog->num_memo_deps || loc->num_deps > prog->num_memo_deps - loc->dep_begin) {
      return false;
    }
    // The order of the strides: the dependencies on the number of the
    // iterations and the bits, then the one on emptiness, then the value.
    size_t stride = 1;
    size_t empty = 0;
    // The largest value: below the atomic groups, at the location, at the end
    // of the lookaround; or the most iterations left.
    size_t largest = 1 + (loc->look_end != INK_NO_MEMO);
    uint32_t groups = 0;
    uint32_t atomics = 0;
    const ink_memo_dep_t* remaining = NULL;
    for (size_t i = loc->dep_begin; i < loc->dep_begin + loc->num_deps; i++) {
      const ink_memo_dep_t* dep = &prog->memo_deps[i];
      prog->memo_strides[i] = 0;
      if (dep->kind == INK_MEMO_DEP_ATOMIC) {
        if (dep->index >= prog->num_atomics) {
          return false;
        }
        largest++;
        atomics++;
        continue;
      }
      if (dep->kind == INK_MEMO_DEP_GROUP || dep->kind == INK_MEMO_DEP_GROUP_ENTERED) {
        if (dep->index > prog->num_captures || groups == INK_MEMO_MAX_GROUPS) {
          return false;
        }
        groups++;
        continue;
      }
      if (dep->kind == INK_MEMO_DEP_NEAREST_END) {
        if (dep->index >= prog->num_shortest_matches || groups == INK_MEMO_MAX_GROUPS) {
          return false;
        }
        groups++;
        continue;
      }
      if (dep->kind == INK_MEMO_DEP_GROUP_EMPTY || dep->kind == INK_MEMO_DEP_GROUP_SET) {
        if (dep->index > prog->num_captures || dep->radix != 2 || stride > INK_MEMO_MAX_KEYS / 2) {
          return false;
        }
        prog->memo_strides[i] = stride;
        stride *= 2;
        continue;
      }
      if (dep->index >= prog->num_repeats) {
        return false;
      }
      const ink_repeat_t* rep = &prog->repeats[dep->index];
      switch (dep->kind) {
        case INK_MEMO_DEP_COUNT:
          if (dep->radix == 0 || stride > INK_MEMO_MAX_KEYS / dep->radix) {
            return false;
          }
          prog->memo_strides[i] = stride;
          stride *= dep->radix;
          break;
        case INK_MEMO_DEP_EMPTY:
        case INK_MEMO_DEP_EMPTY_SKIP:
          if (!rep->checks_empty) {
            return false;
          }
          empty += dep->kind == INK_MEMO_DEP_EMPTY;
          break;
        case INK_MEMO_DEP_REMAINING:
          if (
            remaining != NULL || rep->max == INK_REPEAT_INFINITE || rep->max <= rep->min ||
            (dep->radix != 1 && dep->radix != (size_t)rep->min + 1)
          ) {
            return false;
          }
          remaining = dep;
          break;
        default:
          return false;
      }
    }
    if (remaining != NULL) {
      if (loc->look_end != INK_NO_MEMO || atomics > 0 || groups > 0) {
        return false;
      }
      const ink_repeat_t* rep = &prog->repeats[remaining->index];
      largest = (size_t)(rep->max - rep->min);
    }
    uint32_t bits = 0;
    while ((largest >> bits) != 0) {
      bits++;
    }
    prog->memo_value_bits[m] = bits;
    prog->memo_location_groups[m] = groups;
    if (remaining != NULL && remaining->radix - 1 > INK_MEMO_MAX_KEYS - bits) {
      return false;
    }
    size_t words = remaining != NULL ? (size_t)(remaining->radix - 1) + bits : bits;
    for (size_t i = loc->dep_begin; i < loc->dep_begin + loc->num_deps; i++) {
      if (prog->memo_deps[i].kind == INK_MEMO_DEP_EMPTY) {
        prog->memo_strides[i] = stride;
      }
    }
    // `empty` is at most the dependencies of the program, below `SIZE_MAX`.
    if (stride > INK_MEMO_MAX_KEYS / (empty + 1) || stride * (empty + 1) > INK_MEMO_MAX_KEYS / words) {
      return false;
    }
    // Counted as many as a larger upper bound, the iterations left would delay
    // the memo table by backtracking in proportion to the bound.
    size_t counted = words;
    if (remaining != NULL && prog->repeats[remaining->index].max <= INK_MEMO_COUNTDOWN_FOLD_ABOVE) {
      counted = (size_t)prog->repeats[remaining->index].max;
    }
    size_t location_keys = stride * (empty + 1);
    location_keys = location_keys > SIZE_MAX / counted ? SIZE_MAX : location_keys * counted;
    countdown_keys = location_keys > SIZE_MAX - countdown_keys ? SIZE_MAX : countdown_keys + location_keys;
    stride *= (empty + 1) * words;
    if (stride > INK_MEMO_MAX_KEYS - keys) {
      return false;
    }
    // Shifted by the keys in the bits after the loop.
    prog->memo_bases[m] = groups == 0 ? bits_keys : keys - bits_keys;
    keys += stride;
    if (groups == 0) {
      bits_keys += stride;
    }
  }
  for (size_t m = 0; m < prog->num_memo_locations; m++) {
    if (prog->memo_location_groups[m] != 0) {
      prog->memo_bases[m] += bits_keys;
    }
    bool plain = prog->memo_locations[m].num_deps == 0 && prog->memo_value_bits[m] == 1;
    prog->memo_plain_keys[m] = plain ? prog->memo_bases[m] : SIZE_MAX;
  }
  prog->memo_keys = bits_keys;
  prog->memo_all_keys = keys;
  prog->memo_countdown_keys = countdown_keys;
  return true;
}

static bool no_backtrack_valid(const ink_program_body_t* prog) {
  return !prog->no_backtrack || prog->nfa.num_states > 0;
}

static bool options_valid(const nk_match_options_t* options) {
  switch (options->memo_table) {
    case NK_MEMO_TABLE_STRATEGY_AUTO:
    case NK_MEMO_TABLE_STRATEGY_KEEP_ALL:
    case NK_MEMO_TABLE_STRATEGY_EVICT:
    case NK_MEMO_TABLE_STRATEGY_NONE:
      return true;
  }
  return false;
}

// ============================================================================
//
// Making a program
//
// ============================================================================

#ifdef NARAKU_ASSERTIONS
#define VERIFY_COMPILED true
#else
#define VERIFY_COMPILED false
#endif

// `align` is a power of 2; the division is only for the counts that may overflow.
// Always inlined, because gcc does not inline most of the calls even if it is `static inline`.
NARAKU_INLINE bool reserve(size_t* offset, size_t count, size_t size, size_t align, size_t* at) {
  size_t begin = (*offset + align - 1) & ~(align - 1);
  size_t small_limit = (size_t)1 << (sizeof(size_t) * 4 - 2);
  bool small = count < small_limit && size < small_limit && begin <= SIZE_MAX / 2;
  if (begin < *offset || (!small && size != 0 && count > (SIZE_MAX - begin) / size)) {
    return false;
  }
  *at = begin;
  *offset = begin + count * size;
  return true;
}

// The arrays of a program are in its block from the widest alignment to the
// narrowest, so that none is padded.
#define ALIGN 8
#define ALIGN_32 4

#define R4(f, b) f(b), f((b) + 1), f((b) + 2), f((b) + 3)
#define R16(f, b) R4(f, b), R4(f, (b) + 4), R4(f, (b) + 8), R4(f, (b) + 12)
#define R64(f, b) R16(f, b), R16(f, (b) + 16), R16(f, (b) + 32), R16(f, (b) + 48)
#define R256(f) R64(f, 0), R64(f, 64), R64(f, 128), R64(f, 192)
#define ALL_HEAD(b) true
#define UTF_8_HEAD(b) (((b) & 0xC0) != 0x80)
#define NO_HEAD(b) false
#define ALL_ENTRY(b) 1
#define UTF_8_ENTRY(b) (UTF_8_HEAD(b) ? 1 : 2)
#define NO_ENTRY(b) 2

static const scheme_bytes_t scheme_bytes[] = {
  {{R256(ALL_HEAD)}, {R256(ALL_ENTRY), 1}, 256, {0, 1, 2}},
  {{R256(UTF_8_HEAD)}, {R256(UTF_8_ENTRY), 1}, 256, {0, 1, 2}},
  {{R256(NO_HEAD)}, {R256(NO_ENTRY), 1}, 256, {0, 1, 2}},
};

#undef R256
#undef ALL_HEAD
#undef UTF_8_HEAD
#undef NO_HEAD
#undef ALL_ENTRY
#undef UTF_8_ENTRY
#undef NO_ENTRY

// Those of the schemes whose heads are of `scheme_bytes`, which `scheme_bytes_of` would find.
static const scheme_bytes_t* shared_scheme_bytes(nk_scheme_t s) {
  switch (s) {
    case NK_SCHEME_SINGLE_BYTE:
    case NK_SCHEME_US_ASCII:
      return &scheme_bytes[0];
    case NK_SCHEME_UTF_8:
    case NK_SCHEME_WTF_8:
      return &scheme_bytes[1];
    case NK_SCHEME_UTF_16LE:
    case NK_SCHEME_UTF_16BE:
    case NK_SCHEME_WTF_16LE:
    case NK_SCHEME_WTF_16BE:
    case NK_SCHEME_UTF_32LE:
    case NK_SCHEME_UTF_32BE:
      return &scheme_bytes[2];
    default:
      return NULL;
  }
}

static const scheme_bytes_t* scheme_bytes_of(const bool* heads) {
  for (size_t i = 0; i < sizeof(scheme_bytes) / sizeof(scheme_bytes[0]); i++) {
    if (memcmp(scheme_bytes[i].heads, heads, 256) == 0) {
      return &scheme_bytes[i];
    }
  }
  return NULL;
}

#define LOWER(c) ((c) >= 'A' && (c) <= 'Z' ? (c) + 0x20 : (c))
#define TURKIC(c) ((c) == 'I' ? 0x131 : LOWER(c))

static const uint32_t shared_ascii_folds[][0x80] = {
  {R64(LOWER, 0), R64(LOWER, 64)},
  {R64(TURKIC, 0), R64(TURKIC, 64)},
};

#undef R4
#undef R16
#undef R64
#undef LOWER
#undef TURKIC

static void ascii_folds_of(const nk_encoding_t* enc, const ink_fold_t* fold, uint32_t* out) {
  for (uint32_t c = 0; c < 0x80; c++) {
    uint32_t folded[NK_MAX_FOLD_LEN];
    size_t n = nk_encoding_fold(enc, fold->mode, fold->case_fold, c, folded);
    out[c] = n == 1 ? folded[0] : INK_FOLD_MULTI;
  }
}

static const uint32_t* shared_ascii_folds_of(const uint32_t* folds) {
  for (size_t i = 0; i < sizeof(shared_ascii_folds) / sizeof(shared_ascii_folds[0]); i++) {
    if (memcmp(shared_ascii_folds[i], folds, sizeof(shared_ascii_folds[i])) == 0) {
      return shared_ascii_folds[i];
    }
  }
  return NULL;
}

static const uint32_t all_codes[] = {0, UINT32_MAX};

bool ink_program_all_codes(const uint32_t* ranges, size_t num_ranges) {
  return num_ranges == 1 && ranges[0] == 0 && ranges[1] == UINT32_MAX;
}

static bool all_codes_set(const ink_code_set_t* set) {
  return ink_program_all_codes(set->ranges, set->num_ranges);
}

void ink_program_body_put_set(ink_program_body_t* prog, size_t i, size_t num_ranges, bool shared, uint32_t** ranges) {
  ink_code_set_t* set = &prog->sets[i];
  set->num_ranges = num_ranges;
  if (shared) {
    set->ranges = all_codes;
    return;
  }
  set->ranges = *ranges;
  *ranges += 2 * num_ranges;
}

bool ink_program_str_read_apart_from_head(
  const ink_insn_t* insns,
  size_t num_insns,
  const ink_nfa_t* nfa,
  const ink_nfa_t* reverse_nfa,
  const ink_prefilter_t* prefilter,
  uint32_t str
) {
  for (size_t pc = 0; pc < num_insns;) {
    const ink_insn_t* insn = &insns[pc];
    uint32_t op = ink_insn_op(insn);
    if (op >= INK_OP_COUNT || insn_infos[op].units > num_insns - pc) {
      return true;
    }
    const insn_info_t* info = &insn_infos[op];
    for (size_t i = 0; i < info->num_operands; i++) {
      if (
        (info->kinds[i] == INK_OPERAND_STR || info->kinds[i] == INK_OPERAND_PEEK) && ink_insn_operand(insn, i) == str
      ) {
        return true;
      }
    }
    pc += info->units;
  }
  const ink_nfa_t* nfas[] = {nfa, reverse_nfa};
  for (size_t k = 0; k < 2; k++) {
    for (size_t i = 0; i < nfas[k]->num_states; i++) {
      if ((nfas[k]->states[i].op & INK_NFA_OP_MASK) == INK_NFA_PEEK && nfas[k]->states[i].arg == str) {
        return true;
      }
    }
  }
  ink_prefilter_kind_t kind = prefilter->kind;
  return (kind == INK_PREFILTER_LITERAL || kind == INK_PREFILTER_SETS || kind == INK_PREFILTER_LITERALS) &&
         prefilter->str == str;
}

bool ink_program_count_fold(
  const nk_encoding_t* enc,
  const ink_fold_t* fold,
  size_t i,
  ink_program_kept_folds_t* kept,
  ink_program_body_counts_t* counts
) {
  if ((uint32_t)fold->mode > NK_CHARSET_CONSISTENT || !nk_case_fold_valid(fold->case_fold)) {
    return false;
  }
  uint32_t folds[0x80];
  uint32_t* ascii = i < INK_PROGRAM_KEPT_FOLDS ? kept->own[i] : folds;
  ascii_folds_of(enc, fold, ascii);
  const uint32_t* shared = shared_ascii_folds_of(ascii);
  counts->num_own_folds += shared == NULL;
  if (i < INK_PROGRAM_KEPT_FOLDS) {
    kept->ascii[i] = shared != NULL ? shared : ascii;
  }
  return true;
}

void ink_program_body_put_folds(
  ink_program_body_t* prog,
  const ink_program_body_layout_t* layout,
  const ink_program_kept_folds_t* kept
) {
  uint32_t* own_ascii_folds = (uint32_t*)(void*)((uint8_t*)prog + layout->ascii_folds_at);
  for (size_t i = 0; i < prog->num_folds; i++) {
    ink_fold_t* fold = &prog->folds[i];
    uint32_t folds[0x80];
    const uint32_t* ascii = folds;
    if (i < INK_PROGRAM_KEPT_FOLDS) {
      ascii = kept->ascii[i];
      fold->ascii = ascii == kept->own[i] ? NULL : ascii;
    } else {
      ascii_folds_of(prog->enc, fold, folds);
      fold->ascii = shared_ascii_folds_of(folds);
    }
    if (fold->ascii == NULL) {
      memcpy(own_ascii_folds, ascii, sizeof(folds));
      fold->ascii = own_ascii_folds;
      own_ascii_folds += 0x80;
    }
  }
}

static void set_ascii_bitmap(ink_code_set_t* set) {
  memset(set->ascii, 0, sizeof(set->ascii));
  for (size_t i = 0; i < set->num_ranges; i++) {
    uint32_t first = set->ranges[2 * i];
    if (first > 0x7F) {
      break;
    }
    uint32_t last = set->ranges[2 * i + 1] < 0x7F ? set->ranges[2 * i + 1] : 0x7F;
    for (uint32_t c = first; c <= last;) {
      uint32_t end = (c | 31) < last ? c | 31 : last;
      set->ascii[c >> 5] |= (uint32_t)(((UINT64_C(2) << (end - c)) - 1) << (c & 31));
      c = end + 1;
    }
  }
}

static void body_free(ink_program_body_t* body) {
  if (body != NULL) {
    body_free(body->absences_data);
    NARAKU_XFREE_SIZED(body, body->size);
  }
}

static size_t body_size(const ink_program_body_t* body) {
  return body->size + (body->absences_data != NULL ? body_size(body->absences_data) : 0);
}

static void copy_nfa(ink_nfa_t* to, const ink_nfa_t* from) {
  if (from->num_states > 0) {
    memcpy((ink_nfa_state_t*)(uintptr_t)to->states, from->states, from->num_states * sizeof(ink_nfa_state_t));
  }
  to->num_states = from->num_states;
}

// The program of the automata of the absence operators has the sets and the
// strings of `prog`, and its instructions FAIL.
nk_error_t ink_program_body_absences(
  ink_program_body_t* prog,
  const ink_nfa_t* nfa,
  const ink_nfa_t* reverse_nfa,
  const ink_alphabet_t* alphabet,
  bool compiled
) {
  bool any = false;
  for (size_t i = 0; i < prog->num_shortest_matches; i++) {
    any = any || (prog->absences[i].flags & INK_ABSENCE_DFA) != 0;
    if ((prog->absences[i].flags & ~(uint32_t)(INK_ABSENCE_BACKWARD | INK_ABSENCE_DFA | INK_ABSENCE_REUSABLE)) != 0) {
      return NK_ERR_INVALID_PROGRAM;
    }
  }
  if (!any) {
    return alphabet->num_classes == 0 ? NK_SUCCESS : NK_ERR_INVALID_PROGRAM;
  }
  ink_program_body_counts_t counts = {
    .num_insns = 1,
    .num_strs = prog->num_strs,
    .num_sets = prog->num_sets,
    .num_nfa_states = nfa->num_states,
    .num_reverse_nfa_states = reverse_nfa->num_states,
    .num_alphabet_ranges = alphabet->num_ranges,
    .num_alphabet_classes = alphabet->num_classes,
  };
  for (size_t i = 0; i < prog->num_strs; i++) {
    counts.num_bytes += prog->strs[i].len;
  }
  for (size_t i = 0; i < prog->num_sets; i++) {
    counts.num_ranges += all_codes_set(&prog->sets[i]) ? 0 : prog->sets[i].num_ranges;
  }
  ink_program_body_layout_t layout;
  if (!ink_program_body_layout(prog->enc, &counts, &layout)) {
    return NK_ERR_INVALID_PROGRAM;
  }
  uint8_t* block = NARAKU_XMALLOC(layout.size);
  if (block == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  ink_program_body_t* sub = ink_program_body_init(block, prog->enc, &layout);
  sub->num_captures = prog->num_captures;
  sub->insns[0] = (ink_insn_t){.words = {INK_OP_FAIL, 0}};
  if (prog->num_strs > 0) {
    memcpy(sub->strs, prog->strs, prog->num_strs * sizeof(ink_str_t));
  }
  if (counts.num_bytes > 0) {
    memcpy(block + layout.bytes_at, prog->str_bytes, counts.num_bytes);
  }
  uint32_t* ranges = (uint32_t*)(void*)(block + layout.ranges_at);
  for (size_t i = 0; i < prog->num_sets; i++) {
    const ink_code_set_t* set = &prog->sets[i];
    bool shared = all_codes_set(set);
    if (!shared && set->num_ranges > 0) {
      memcpy(ranges, set->ranges, 2 * set->num_ranges * sizeof(uint32_t));
    }
    ink_program_body_put_set(sub, i, set->num_ranges, shared, &ranges);
  }
  copy_nfa(&sub->nfa, nfa);
  copy_nfa(&sub->reverse_nfa, reverse_nfa);
  if (alphabet->num_ranges > 0) {
    memcpy((uint32_t*)(uintptr_t)sub->alphabet.ranges, alphabet->ranges, 2 * alphabet->num_ranges * sizeof(uint32_t));
  }
  const uint32_t* alphabet_ranges = sub->alphabet.ranges;
  sub->alphabet = *alphabet;
  sub->alphabet.ranges = alphabet_ranges;
  nk_error_t err = ink_program_body_finish(sub, &layout, compiled, 0);
  if (err != NK_SUCCESS) {
    return err;
  }
  for (size_t i = 0; i < prog->num_shortest_matches; i++) {
    const ink_absence_t* a = &prog->absences[i];
    bool backward = (a->flags & INK_ABSENCE_BACKWARD) != 0;
    if (
      (a->flags & INK_ABSENCE_DFA) != 0 &&
      (sub->alphabet.num_classes == 0 || a->search >= (backward ? sub->reverse_nfa : sub->nfa).num_states ||
       a->start >= (backward ? sub->nfa : sub->reverse_nfa).num_states)
    ) {
      body_free(sub);
      return NK_ERR_INVALID_PROGRAM;
    }
  }
  prog->absences_data = sub;
  return NK_SUCCESS;
}

bool ink_program_body_layout(
  const nk_encoding_t* enc,
  const ink_program_body_counts_t* counts,
  ink_program_body_layout_t* out
) {
  const ink_program_body_counts_t* c = counts;
  out->counts = *counts;
  size_t size =
    offsetof(ink_program_body_t, ascii_classes) + (c->num_alphabet_classes > 0 ? 0x80 * sizeof(uint16_t) : 0);
  const scheme_bytes_t* scheme = shared_scheme_bytes(enc->scheme);
  if (scheme == NULL) {
    ink_scheme_heads(enc->scheme, out->heads);
    scheme = scheme_bytes_of(out->heads);
  }
  out->scheme = scheme;
  out->own_entries = scheme == NULL || c->has_head;
  if (
    !reserve(&size, c->num_fold_strs, sizeof(ink_codes_t), ALIGN, &out->fold_strs_at) ||
    !reserve(&size, c->num_folds, sizeof(ink_fold_t), ALIGN, &out->folds_at) ||
    !reserve(&size, c->num_sets, sizeof(ink_code_set_t), ALIGN, &out->sets_at) ||
    !reserve(&size, c->num_group_lists, sizeof(ink_groups_t), ALIGN, &out->group_lists_at) ||
    !reserve(&size, c->num_repeats, sizeof(ink_repeat_t), ALIGN, &out->repeats_at) ||
    !reserve(&size, c->num_memo_locations, sizeof(size_t), ALIGN, &out->memo_bases_at) ||
    !reserve(&size, c->num_memo_locations, sizeof(size_t), ALIGN, &out->memo_plain_keys_at) ||
    !reserve(&size, c->num_memo_deps, sizeof(size_t), ALIGN, &out->memo_strides_at) ||
    c->num_insns > SIZE_MAX - NUM_BOTTOM_INSNS ||
    !reserve(&size, c->num_insns + NUM_BOTTOM_INSNS, sizeof(ink_insn_t), ALIGN_32, &out->insns_at) ||
    !reserve(&size, c->num_strs, sizeof(ink_str_t), ALIGN_32, &out->strs_at) ||
    !reserve(&size, 0x80 * c->num_own_folds, sizeof(uint32_t), ALIGN_32, &out->ascii_folds_at) ||
    !reserve(&size, c->num_memo_locations, sizeof(ink_memo_location_t), ALIGN_32, &out->memo_locations_at) ||
    !reserve(&size, c->num_memo_deps, sizeof(ink_memo_dep_t), ALIGN_32, &out->memo_deps_at) ||
    !reserve(&size, c->num_memo_locations, sizeof(uint32_t), ALIGN_32, &out->memo_value_bits_at) ||
    !reserve(&size, c->num_memo_locations, sizeof(uint32_t), ALIGN_32, &out->memo_location_groups_at) ||
    !reserve(&size, c->num_shortest_matches, sizeof(ink_absence_t), ALIGN_32, &out->absences_at) ||
    !reserve(
      &size,
      c->prefilter_kind == INK_PREFILTER_SETS ? 2 * 256 : 0,
      sizeof(uint16_t),
      ALIGN_32,
      &out->prefilter_shift_at
    ) ||
    !reserve(
      &size,
      c->prefilter_kind == INK_PREFILTER_LITERALS,
      sizeof(ink_teddy_t),
      ALIGN_32,
      &out->prefilter_teddy_at
    ) ||
    !reserve(&size, c->num_nfa_states, sizeof(ink_nfa_state_t), ALIGN_32, &out->nfa_at) ||
    !reserve(&size, c->num_reverse_nfa_states, sizeof(ink_nfa_state_t), ALIGN_32, &out->reverse_nfa_at) ||
    c->num_alphabet_ranges > SIZE_MAX / 2 ||
    !reserve(&size, 2 * c->num_alphabet_ranges, sizeof(uint32_t), ALIGN_32, &out->alphabet_at) ||
    !reserve(&size, c->num_alphabet_classes, sizeof(uint32_t), ALIGN_32, &out->class_codes_at) ||
    !reserve(&size, c->num_codes, sizeof(uint32_t), ALIGN_32, &out->codes_at) ||
    !reserve(&size, c->num_nums, sizeof(uint32_t), ALIGN_32, &out->nums_at) || c->num_ranges > SIZE_MAX / 2 ||
    !reserve(&size, 2 * c->num_ranges, sizeof(uint32_t), ALIGN_32, &out->ranges_at) ||
    !reserve(&size, c->num_bytes, 1, 1, &out->bytes_at) ||
    !reserve(&size, scheme == NULL ? 256 : 0, 1, 1, &out->heads_at) ||
    !reserve(&size, out->own_entries && !c->entries_in_head ? INK_PEEK_SIZE : 0, 1, 1, &out->prefilter_table_at)
  ) {
    return false;
  }
  if (c->entries_in_head) {
    out->prefilter_table_at = out->bytes_at + c->head_offset;
  }
  out->size = size;
  return true;
}

ink_program_body_t*
ink_program_body_init(uint8_t* block, const nk_encoding_t* enc, const ink_program_body_layout_t* layout) {
  const ink_program_body_counts_t* c = &layout->counts;
  ink_program_body_t* prog = (ink_program_body_t*)(void*)block;
  prog->enc = enc;
  prog->scheme_flags = nk_scheme_info(enc->scheme)->flags;
  prog->insns = (ink_insn_t*)(void*)(block + layout->insns_at);
  prog->num_insns = c->num_insns;
  prog->strs = (ink_str_t*)(void*)(block + layout->strs_at);
  prog->str_bytes = block + layout->bytes_at;
  prog->num_strs = c->num_strs;
  prog->fold_strs = (ink_codes_t*)(void*)(block + layout->fold_strs_at);
  prog->num_fold_strs = c->num_fold_strs;
  prog->folds = (ink_fold_t*)(void*)(block + layout->folds_at);
  prog->num_folds = c->num_folds;
  prog->sets = (ink_code_set_t*)(void*)(block + layout->sets_at);
  prog->num_sets = c->num_sets;
  prog->group_lists = (ink_groups_t*)(void*)(block + layout->group_lists_at);
  prog->num_group_lists = c->num_group_lists;
  prog->repeats = (ink_repeat_t*)(void*)(block + layout->repeats_at);
  prog->num_repeats = c->num_repeats;
  prog->num_atomics = 0;
  prog->num_looks = 0;
  prog->num_shortest_matches = c->num_shortest_matches;
  prog->num_captures = 0;
  prog->memo_locations = (ink_memo_location_t*)(void*)(block + layout->memo_locations_at);
  prog->num_memo_locations = c->num_memo_locations;
  prog->memo_deps = (ink_memo_dep_t*)(void*)(block + layout->memo_deps_at);
  prog->num_memo_deps = c->num_memo_deps;
  prog->memo_linear = false;
  prog->no_backtrack = false;
  prog->memo_backward = false;
  prog->prefilter = (ink_prefilter_t){.kind = c->prefilter_kind};
  prog->prefilter_needle.shift = NULL;
  if (c->prefilter_kind == INK_PREFILTER_SETS) {
    prog->prefilter_needle.shift = (uint16_t*)(void*)(block + layout->prefilter_shift_at);
  } else if (c->prefilter_kind == INK_PREFILTER_LITERALS) {
    prog->prefilter_needle.teddy = (ink_teddy_t*)(void*)(block + layout->prefilter_teddy_at);
  }
  if (layout->scheme == NULL) {
    memcpy(block + layout->heads_at, layout->heads, sizeof(layout->heads));
    prog->heads = (const bool*)(void*)(block + layout->heads_at);
  } else {
    prog->heads = layout->scheme->heads;
  }
  prog->prefilter_table = layout->own_entries ? block + layout->prefilter_table_at : layout->scheme->entries;
  prog->memo_bases = (size_t*)(void*)(block + layout->memo_bases_at);
  prog->memo_value_bits = (uint32_t*)(void*)(block + layout->memo_value_bits_at);
  prog->memo_location_groups = (uint32_t*)(void*)(block + layout->memo_location_groups_at);
  prog->memo_plain_keys = (size_t*)(void*)(block + layout->memo_plain_keys_at);
  prog->memo_strides = (size_t*)(void*)(block + layout->memo_strides_at);
  prog->absences = (ink_absence_t*)(void*)(block + layout->absences_at);
  prog->absences_data = NULL;
  prog->fast_compile = false;
  prog->memo_keys = 0;
  prog->memo_all_keys = 0;
  prog->memo_countdown_keys = 0;
  prog->size = layout->size;
  prog->nfa = (ink_nfa_t){.states = (ink_nfa_state_t*)(void*)(block + layout->nfa_at)};
  prog->reverse_nfa = (ink_nfa_t){.states = (ink_nfa_state_t*)(void*)(block + layout->reverse_nfa_at)};
  prog->alphabet = (ink_alphabet_t){.ranges = (uint32_t*)(void*)(block + layout->alphabet_at)};
  prog->class_codes = (uint32_t*)(void*)(block + layout->class_codes_at);
  return prog;
}

// Whether the reverse NFA checks `\z` before it reads on every path.
static bool ends_at_end(const ink_nfa_t* nfa) {
  uint32_t stack[64];
  size_t top = 0;
  stack[top++] = nfa->start;
  while (top > 0) {
    const ink_nfa_state_t* st = &nfa->states[stack[--top]];
    switch (st->op & INK_NFA_OP_MASK) {
      case INK_NFA_END_STRING:
      case INK_NFA_FAIL:
        break;
      case INK_NFA_SPLIT:
        if (top + 2 > sizeof(stack) / sizeof(stack[0])) {
          return false;
        }
        stack[top++] = st->next;
        stack[top++] = st->arg;
        break;
      default:
        return false;
    }
  }
  return true;
}

static bool peek_has_both_ways(const ink_program_body_t* prog, uint32_t peek) {
  const uint8_t* table = ink_str_bytes(prog, peek);
  for (size_t i = 0; i < INK_PEEK_SIZE; i++) {
    if (table[i] == 3) {
      return true;
    }
  }
  return false;
}

// Whether the instructions from `pc` reach the match without a check that may fail.
static bool unfailing_from(const ink_program_body_t* prog, size_t pc) {
  for (; pc < prog->num_insns; pc += insn_infos[ink_insn_op(&prog->insns[pc])].units) {
    switch (ink_insn_op(&prog->insns[pc])) {
      case INK_OP_MATCH:
        return true;
      case INK_OP_CAPTURE_BEGIN:
      case INK_OP_CAPTURE_END:
      case INK_OP_MEMO:
        break;
      default:
        return false;
    }
  }
  return false;
}

static bool one_pass_of(const ink_program_body_t* prog) {
  if (prog->absences_data != NULL || prog->has_levels) {
    return false;
  }
  for (size_t pc = 0; pc < prog->num_insns; pc += insn_infos[ink_insn_op(&prog->insns[pc])].units) {
    const ink_insn_t* insn = &prog->insns[pc];
    switch (ink_insn_op(insn)) {
      case INK_OP_MATCH:
      case INK_OP_FAIL:
      case INK_OP_MEMO:
      case INK_OP_STR:
      case INK_OP_SET:
      case INK_OP_ANY:
      case INK_OP_ANY_BUT_NEWLINE:
      case INK_OP_STR_FOLD:
      case INK_OP_BEGIN_LINE:
      case INK_OP_END_LINE:
      case INK_OP_BEGIN_STRING:
      case INK_OP_END_STRING:
      case INK_OP_END_STRING_LOOSE:
      case INK_OP_END_PREVIOUS_MATCH:
      case INK_OP_WORD_BOUNDARY:
      case INK_OP_NOT_WORD_BOUNDARY:
      case INK_OP_CAPTURE_BEGIN:
      case INK_OP_CAPTURE_END:
      case INK_OP_PEEK:
        break;
      case INK_OP_JUMP:
        // A jump back would loop without the memo table to stop it.
        if (ink_insn_slot(insn, INK_ARG_JUMP_TARGET) <= pc) {
          return false;
        }
        break;
      case INK_OP_LOOP_SET:
        if (
          peek_has_both_ways(prog, ink_insn_slot(insn, INK_ARG_LOOP_SET_PEEK)) &&
          !unfailing_from(prog, pc + insn_infos[INK_OP_LOOP_SET].units)
        ) {
          return false;
        }
        break;
      case INK_OP_SPLIT_PEEK:
        if (
          ink_insn_slot(insn, INK_ARG_SPLIT_PEEK_TARGET) <= pc ||
          peek_has_both_ways(prog, ink_insn_slot(insn, INK_ARG_SPLIT_PEEK_PEEK))
        ) {
          return false;
        }
        break;
      default:
        return false;
    }
  }
  return true;
}

static bool loops_end_at_match(const ink_program_body_t* prog) {
  for (size_t pc = 0; pc < prog->num_insns; pc += insn_infos[ink_insn_op(&prog->insns[pc])].units) {
    if (
      ink_insn_op(&prog->insns[pc]) == INK_OP_LOOP_SET && !unfailing_from(prog, pc + insn_infos[INK_OP_LOOP_SET].units)
    ) {
      return false;
    }
  }
  return true;
}

// Whether the search by the body is linear and would be no faster by a full compile.
static bool needs_no_full_compile(const ink_program_body_t* prog) {
  return prog->search_method == INK_SEARCH_LITERAL;
}

nk_error_t ink_program_body_finish(
  ink_program_body_t* prog,
  const ink_program_body_layout_t* layout,
  bool compiled,
  size_t num_places
) {
  ink_insn_t* bottom = prog->insns + prog->num_insns;
  memset(bottom, 0, NUM_BOTTOM_INSNS * sizeof(ink_insn_t));
  bottom[0].words[0] = INK_OP_SEARCH_NEXT;
  bottom[1].words[0] = INK_OP_NO_MATCH;
  bottom[2].words[0] = INK_OP_RUN_BACK;
  bool valid;
  if (!compiled || VERIFY_COMPILED) {
    size_t starts_words = prog->num_insns / 64 + 1;
    size_t bits_size = (starts_words + prog->num_memo_locations / 64 + 1) * sizeof(uint64_t);
    uint64_t* bits = NARAKU_XMALLOC(bits_size);
    if (bits == NULL) {
      body_free(prog);
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    memset(bits, 0, bits_size);
    valid = program_valid(prog, bits, bits + starts_words) && memo_locations_valid(prog, bits) &&
            prefilter_valid(prog) && nfa_valid(prog, &prog->nfa) && nfa_valid(prog, &prog->reverse_nfa) &&
            alphabet_valid(prog) && no_backtrack_valid(prog);
    NARAKU_XFREE_SIZED(bits, bits_size);
    INK_ASSERT(valid || !compiled);
  } else {
    valid = memo_locations_valid(prog, NULL);
  }
  if (!valid) {
    body_free(prog);
    return NK_ERR_INVALID_PROGRAM;
  }
  if (!ink_reg_layout(prog, &prog->layout)) {
    body_free(prog);
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  set_prefilter_tables(prog, layout->own_entries ? (uint8_t*)prog + layout->prefilter_table_at : NULL, layout->scheme);
  set_classes(prog);
  for (size_t i = 0; i < prog->num_sets; i++) {
    set_ascii_bitmap(&prog->sets[i]);
  }
  prog->nfa_saves = false;
  prog->nfa_keeps = false;
  prog->nfa_unbounded_before_match = false;
  for (size_t i = 0; i < prog->nfa.num_states; i++) {
    uint32_t op = prog->nfa.states[i].op;
    bool save = (op & INK_NFA_OP_MASK) == INK_NFA_SAVE;
    prog->nfa_saves = prog->nfa_saves || save;
    prog->nfa_keeps = prog->nfa_keeps || (save && prog->nfa.states[i].arg == 0);
    prog->nfa_unbounded_before_match = prog->nfa_unbounded_before_match || (op & INK_NFA_UNBOUNDED_BEFORE_MATCH) != 0;
  }
  // Not by the DFA: a search tried once, a search in a scheme not read
  // backward, a matching that records groups, which the virtual machine
  // would find again, and a one-pass matching.
  bool dfa = prog->alphabet.num_classes > 0;
  bool backward = prog->reverse_nfa.num_states > 0 && (prog->scheme_flags & NK_SCHEME_FLAG_SELF_SYNC) != 0;
  uint32_t dot_star = prog->prefilter.flags & (INK_PREFILTER_NEXT_LINE | INK_PREFILTER_ONCE);
  prog->auto_dfa_search = dfa && ink_dfa_finds_begin(prog) && (dot_star & INK_PREFILTER_ONCE) == 0;
  prog->has_levels = false;
  prog->reads_begin = false;
  for (size_t pc = 0; pc < prog->num_insns; pc += insn_infos[ink_insn_op(&prog->insns[pc])].units) {
    switch (ink_insn_op(&prog->insns[pc])) {
      case INK_OP_BACK_REF_LEVEL:
      case INK_OP_BACK_REF_LEVEL_BACK:
      case INK_OP_BACK_REF_LEVEL_FOLD:
      case INK_OP_BACK_REF_LEVEL_FOLD_BACK:
      case INK_OP_JUMP_IF_SET_LEVEL:
        prog->has_levels = true;
        break;
      case INK_OP_END_PREVIOUS_MATCH:
        prog->reads_begin = true;
        break;
      default:
        break;
    }
  }
  prog->one_pass = one_pass_of(prog);
  prog->one_pass_exists = prog->one_pass && loops_end_at_match(prog);
  prog->auto_dfa_match = dfa && !prog->nfa_saves && !prog->one_pass;
  const ink_prefilter_t* pf = &prog->prefilter;
  bool literal = prog->num_insns == 2 && ink_insn_op(&prog->insns[0]) == INK_OP_STR &&
                 ink_insn_op(&prog->insns[1]) == INK_OP_MATCH && prog->num_captures == 0 &&
                 prog->absences_data == NULL && pf->kind == INK_PREFILTER_LITERAL &&
                 pf->str == ink_insn_slot(&prog->insns[0], INK_ARG_STR_STR) && pf->min_distance == 0 &&
                 pf->max_distance == 0 && pf->flags == 0 && prog->search_next == INK_SEARCH_NEXT_PREFILTER;
  bool set_char = prog->num_insns == 2 && ink_insn_op(&prog->insns[0]) == INK_OP_SET &&
                  ink_insn_op(&prog->insns[1]) == INK_OP_MATCH && prog->num_captures == 0 &&
                  prog->absences_data == NULL && pf->min_distance == 0 && pf->max_distance == 0 &&
                  needle_is_ascii_set(prog, &prog->sets[ink_insn_slot(&prog->insns[0], INK_ARG_SET_SET)]);
  prog->literal_run = false;
  if (
    prog->num_insns == 4 && ink_insn_op(&prog->insns[0]) == INK_OP_SET &&
    ink_insn_op(&prog->insns[1]) == INK_OP_LOOP_SET && ink_insn_op(&prog->insns[3]) == INK_OP_MATCH &&
    prog->num_captures == 0 && prog->absences_data == NULL && pf->min_distance == 0 && pf->max_distance == 0
  ) {
    const ink_code_set_t* first = &prog->sets[ink_insn_slot(&prog->insns[0], INK_ARG_SET_SET)];
    const ink_code_set_t* loop = &prog->sets[ink_insn_slot(&prog->insns[1], INK_ARG_LOOP_SET_SET)];
    prog->literal_run = ascii_only(loop) && memcmp(first->ascii, loop->ascii, sizeof(first->ascii)) == 0 &&
                        needle_is_ascii_set(prog, first);
    set_char = set_char || prog->literal_run;
  }
  bool grapheme = prog->num_insns == 2 && ink_insn_op(&prog->insns[0]) == INK_OP_GRAPHEME_CLUSTER &&
                  ink_insn_op(&prog->insns[1]) == INK_OP_MATCH && prog->num_captures == 0 &&
                  prog->absences_data == NULL && pf->kind == INK_PREFILTER_NONE && pf->flags == 0 &&
                  pf->max_to_end == INK_PREFILTER_NO_BOUND && prog->search_next == INK_SEARCH_NEXT_TABLE;
  bool reads_back = dfa && backward && prog->search_next != INK_SEARCH_NEXT_SKIP;
  bool from_end = reads_back && pf->kind != INK_PREFILTER_BEGIN_STRING &&
                  pf->kind != INK_PREFILTER_END_PREVIOUS_MATCH && pf->max_to_end == INK_PREFILTER_NO_BOUND &&
                  ends_at_end(&prog->reverse_nfa);
  bool before_needle =
    reads_back &&
    (pf->kind == INK_PREFILTER_LITERAL || pf->kind == INK_PREFILTER_SETS || pf->kind == INK_PREFILTER_LITERALS) &&
    pf->max_distance == INK_PREFILTER_NO_BOUND;
  prog->search_method = literal || set_char                                ? INK_SEARCH_LITERAL
                        : grapheme                                         ? INK_SEARCH_GRAPHEME
                        : from_end                                         ? INK_SEARCH_FROM_END
                        : dfa && (dot_star & INK_PREFILTER_NEXT_LINE) != 0 ? INK_SEARCH_LINE_TRIES
                        : before_needle                                    ? INK_SEARCH_BEFORE_NEEDLE
                                                                           : INK_SEARCH_BY_ENGINES;
  prog->fast_compile = prog->fast_compile && !needs_no_full_compile(prog);
  if (prog->fast_compile) {
    prog->memo_countdown_keys = num_places;
  }
  return NK_SUCCESS;
}

static nk_error_t body_new(const nk_encoding_t* enc, const ink_program_desc_t* desc, ink_program_body_t** out) {
  *out = NULL;
  ink_program_body_counts_t counts = {
    .num_insns = desc->num_insns,
    .num_strs = desc->num_strs,
    .num_fold_strs = desc->num_fold_strs,
    .num_folds = desc->num_folds,
    .num_sets = desc->num_sets,
    .num_group_lists = desc->num_group_lists,
    .num_repeats = desc->num_repeats,
    .num_memo_locations = desc->num_memo_locations,
    .num_memo_deps = desc->num_memo_deps,
    .num_shortest_matches = desc->num_shortest_matches,
    .prefilter_kind = desc->prefilter.kind,
    .num_nfa_states = desc->nfa.num_states,
    .num_reverse_nfa_states = desc->reverse_nfa.num_states,
    .num_alphabet_ranges = desc->alphabet.num_ranges,
    .num_alphabet_classes = desc->alphabet.num_classes,
  };
  for (size_t i = 0; i < desc->num_strs; i++) {
    if (desc->strs[i].len > SIZE_MAX - counts.num_bytes) {
      return NK_ERR_INVALID_PROGRAM;
    }
    if (i == desc->prefilter.head) {
      counts.head_offset = counts.num_bytes;
    }
    counts.num_bytes += desc->strs[i].len;
  }
  // The strings are by their 32-bit offsets.
  if (counts.num_bytes > UINT32_MAX) {
    return NK_ERR_INVALID_PROGRAM;
  }
  for (size_t i = 0; i < desc->num_fold_strs; i++) {
    if (desc->fold_strs[i].len > SIZE_MAX - counts.num_codes) {
      return NK_ERR_INVALID_PROGRAM;
    }
    counts.num_codes += desc->fold_strs[i].len;
  }
  for (size_t i = 0; i < desc->num_group_lists; i++) {
    if (desc->group_lists[i].len > SIZE_MAX - counts.num_nums) {
      return NK_ERR_INVALID_PROGRAM;
    }
    counts.num_nums += desc->group_lists[i].len;
  }
  for (size_t i = 0; i < desc->num_sets; i++) {
    if (desc->sets[i].num_ranges > SIZE_MAX / 2 - counts.num_ranges) {
      return NK_ERR_INVALID_PROGRAM;
    }
    counts.num_ranges += all_codes_set(&desc->sets[i]) ? 0 : desc->sets[i].num_ranges;
  }
  ink_program_kept_folds_t kept_folds;
  for (size_t i = 0; i < desc->num_folds; i++) {
    if (!ink_program_count_fold(enc, &desc->folds[i], i, &kept_folds, &counts)) {
      return NK_ERR_INVALID_PROGRAM;
    }
  }
  counts.has_head = (desc->prefilter.flags & INK_PREFILTER_HEAD) != 0;
  // The table of the prefilter takes the place of a head that nothing else reads.
  counts.entries_in_head = counts.has_head && desc->prefilter.head < desc->num_strs &&
                           desc->strs[desc->prefilter.head].len == INK_PEEK_SIZE &&
                           !ink_program_str_read_apart_from_head(
                             desc->insns,
                             desc->num_insns,
                             &desc->nfa,
                             &desc->reverse_nfa,
                             &desc->prefilter,
                             desc->prefilter.head
                           );
  ink_program_body_layout_t layout;
  if (!ink_program_body_layout(enc, &counts, &layout)) {
    return NK_ERR_INVALID_PROGRAM;
  }

  uint8_t* block = NARAKU_XMALLOC(layout.size);
  if (block == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  ink_program_body_t* prog = ink_program_body_init(block, enc, &layout);
  prog->num_atomics = desc->num_atomics;
  prog->num_looks = desc->num_looks;
  prog->num_captures = desc->num_captures;
  prog->memo_linear = desc->memo_linear;
  prog->no_backtrack = desc->no_backtrack;
  prog->memo_backward = desc->memo_backward;
  prog->prefilter = desc->prefilter;
  prog->fast_compile = desc->fast_compile;

  if (desc->num_insns > 0) {
    memcpy(prog->insns, desc->insns, desc->num_insns * sizeof(ink_insn_t));
  }
  uint8_t* bytes = block + layout.bytes_at;
  size_t offset = 0;
  for (size_t i = 0; i < desc->num_strs; i++) {
    size_t len = desc->strs[i].len;
    if (len > 0) {
      memcpy(bytes + offset, desc->strs[i].bytes, len);
    }
    prog->strs[i].offset = (uint32_t)offset;
    prog->strs[i].len = (uint32_t)len;
    offset += len;
  }
  uint32_t* codes = (uint32_t*)(void*)(block + layout.codes_at);
  for (size_t i = 0; i < desc->num_fold_strs; i++) {
    size_t len = desc->fold_strs[i].len;
    if (len > 0) {
      memcpy(codes, desc->fold_strs[i].codes, len * sizeof(uint32_t));
    }
    prog->fold_strs[i].codes = codes;
    prog->fold_strs[i].len = len;
    codes += len;
  }
  uint32_t* nums = (uint32_t*)(void*)(block + layout.nums_at);
  for (size_t i = 0; i < desc->num_group_lists; i++) {
    size_t len = desc->group_lists[i].len;
    if (len > 0) {
      memcpy(nums, desc->group_lists[i].nums, len * sizeof(uint32_t));
    }
    prog->group_lists[i].nums = nums;
    prog->group_lists[i].len = len;
    nums += len;
  }
  for (size_t i = 0; i < desc->num_folds; i++) {
    prog->folds[i].mode = desc->folds[i].mode;
    prog->folds[i].case_fold = desc->folds[i].case_fold;
  }
  ink_program_body_put_folds(prog, &layout, &kept_folds);
  uint32_t* ranges = (uint32_t*)(void*)(block + layout.ranges_at);
  for (size_t i = 0; i < desc->num_sets; i++) {
    size_t n = desc->sets[i].num_ranges;
    bool shared = all_codes_set(&desc->sets[i]);
    if (!shared && n > 0) {
      memcpy(ranges, desc->sets[i].ranges, 2 * n * sizeof(uint32_t));
    }
    ink_program_body_put_set(prog, i, n, shared, &ranges);
  }
  if (desc->num_repeats > 0) {
    memcpy(prog->repeats, desc->repeats, desc->num_repeats * sizeof(ink_repeat_t));
  }
  if (desc->num_memo_locations > 0) {
    memcpy(prog->memo_locations, desc->memo_locations, desc->num_memo_locations * sizeof(ink_memo_location_t));
  }
  if (desc->num_memo_deps > 0) {
    memcpy(prog->memo_deps, desc->memo_deps, desc->num_memo_deps * sizeof(ink_memo_dep_t));
  }
  for (size_t i = 0; i < desc->num_shortest_matches; i++) {
    prog->absences[i] = desc->absences != NULL ? desc->absences[i] : (ink_absence_t){.flags = 0};
  }
  copy_nfa(&prog->nfa, &desc->nfa);
  prog->nfa.start = desc->nfa.start;
  prog->nfa.search_start = desc->nfa.search_start;
  copy_nfa(&prog->reverse_nfa, &desc->reverse_nfa);
  prog->reverse_nfa.start = desc->reverse_nfa.start;
  prog->reverse_nfa.search_start = desc->reverse_nfa.search_start;
  uint32_t* alphabet_ranges = (uint32_t*)(void*)(block + layout.alphabet_at);
  if (desc->alphabet.num_ranges > 0) {
    memcpy(alphabet_ranges, desc->alphabet.ranges, 2 * desc->alphabet.num_ranges * sizeof(uint32_t));
  }
  prog->alphabet = desc->alphabet;
  prog->alphabet.ranges = alphabet_ranges;

  nk_error_t err = ink_program_body_absences(
    prog,
    &desc->absences_nfa,
    &desc->absences_reverse_nfa,
    &desc->absences_alphabet,
    desc->compiled
  );
  if (err != NK_SUCCESS) {
    NARAKU_XFREE_SIZED(prog, layout.size);
    return err;
  }
  err = ink_program_body_finish(prog, &layout, desc->compiled, desc->num_places);
  if (err == NK_SUCCESS) {
    *out = prog;
  }
  return err;
}

// ============================================================================
//
// The upgrade of a fast compile
//
// ============================================================================

nk_error_t ink_program_new(const nk_encoding_t* enc, const ink_program_desc_t* desc, nk_program_t** out) {
  return ink_program_new_with_tail(enc, desc, 0, out);
}

nk_error_t ink_program_new_with_tail(
  const nk_encoding_t* enc,
  const ink_program_desc_t* desc,
  size_t tail_size,
  nk_program_t** out
) {
  *out = NULL;
  ink_program_body_t* body;
  nk_error_t err = body_new(enc, desc, &body);
  if (err != NK_SUCCESS) {
    return err;
  }
  return ink_program_of_body(
    body,
    desc->pattern_limits,
    desc->match_limits,
    desc->match_options,
    desc->compiled,
    tail_size,
    out
  );
}

nk_error_t ink_program_of_body(
  ink_program_body_t* body,
  const nk_pattern_limits_t* pattern_limits,
  const nk_match_limits_t* match_limits,
  const nk_match_options_t* match_options,
  bool compiled,
  size_t tail_size,
  nk_program_t** out
) {
  *out = NULL;
  nk_match_options_t options = match_options != NULL ? *match_options : nk_match_options_default();
  if ((!compiled || VERIFY_COMPILED) && !options_valid(&options)) {
    INK_ASSERT(!compiled);
    body_free(body);
    return NK_ERR_INVALID_PROGRAM;
  }
  if (!body->fast_compile || tail_size > SIZE_MAX - sizeof(nk_program_t)) {
    tail_size = 0;
  }
  nk_program_t* program = NARAKU_XMALLOC(sizeof(nk_program_t) + tail_size);
  if (program == NULL) {
    body_free(body);
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  *program = (nk_program_t){
    .enc = body->enc,
    .num_captures = body->num_captures,
    .max_dfa_cache_size = pattern_limits != NULL ? pattern_limits->max_dfa_cache_size : NK_DEFAULT_MAX_DFA_CACHE_SIZE,
    .max_pike_cache_size =
      pattern_limits != NULL ? pattern_limits->max_pike_cache_size : NK_DEFAULT_MAX_PIKE_CACHE_SIZE,
    .match_limits = match_limits != NULL ? *match_limits : nk_match_limits_default(),
    .match_options = options,
    .body = body,
    .tail_size = tail_size,
    .stateless_status = body->fast_compile || ink_program_body_uses_cache(body) ? INK_STATELESS_STATUS_NOT_TRIED
                                                                                : INK_STATELESS_STATUS_NO_CACHE_NEEDED,
  };
  *out = program;
  return NK_SUCCESS;
}

void* ink_program_tail(nk_program_t* prog) {
  return prog->tail_size > 0 ? (void*)(prog + 1) : NULL;
}

ink_program_body_t* ink_program_release_body(nk_program_t* prog) {
  ink_program_body_t* body = prog->body;
  ink_program_cache_free(prog->cache);
  NARAKU_XFREE_SIZED(prog, sizeof(nk_program_t) + prog->tail_size);
  return body;
}

void ink_program_set_full_compile_ops(nk_program_t* prog, const ink_full_compile_ops_t* compiler) {
  prog->full_compile_ops = compiler;
}

static void set_fast_compile_body_held(nk_program_t* prog, bool held) {
#if defined(__GNUC__) || defined(__clang__)
  __atomic_store_n(&prog->head.fast_compile_body_held, held, __ATOMIC_RELAXED);
#else
  *(volatile bool*)&prog->head.fast_compile_body_held = held;
#endif
}

nk_error_t ink_program_upgrade(const nk_program_t* prog, nk_encoding_cache_t* cache, const ink_program_body_t** out) {
  ink_program_body_t* body = prog->body;
  *out = body;
  if (!body->fast_compile || prog->full_compile_ops == NULL) {
    return NK_SUCCESS;
  }
  ink_program_body_t* made;
  nk_encoding_cache_t* own = cache == NULL ? nk_encoding_cache_new() : NULL;
  nk_error_t err = cache == NULL && own == NULL
                     ? NK_ERR_MEMORY_ALLOCATION_FAILED
                     : prog->full_compile_ops->compile(prog + 1, prog->enc, cache != NULL ? cache : own, &made);
  nk_encoding_cache_free(own);
  if (err != NK_SUCCESS) {
    return err;
  }
  // The program does not change but in its body.
  nk_program_t* program = (nk_program_t*)(uintptr_t)prog;
  program->body = made;
  program->fast_compile_body = body;
  set_fast_compile_body_held(program, true);
  if (!ink_program_body_uses_cache(made)) {
    program->stateless_status = INK_STATELESS_STATUS_NO_CACHE_NEEDED;
  }
  *out = made;
  return NK_SUCCESS;
}

void nk_program_free(nk_program_t* program) {
  if (program != NULL) {
    body_free(program->body);
    body_free(program->fast_compile_body);
    ink_program_cache_free(program->cache);
    NARAKU_XFREE_SIZED(program, sizeof(nk_program_t) + program->tail_size);
  }
}

void nk_program_release_fast_compile_body(nk_program_t* program) {
  body_free(program->fast_compile_body);
  program->fast_compile_body = NULL;
  set_fast_compile_body_held(program, false);
}

size_t nk_program_num_captures(const nk_program_t* program) {
  return program->num_captures;
}

// False if a fast compile cannot upgrade.
bool nk_program_linear_time(const nk_program_t* program) {
  const ink_program_body_t* full;
  if (ink_program_upgrade(program, NULL, &full) != NK_SUCCESS) {
    return false;
  }
  return full->memo_linear || full->no_backtrack || needs_no_full_compile(full);
}

size_t nk_program_size(const nk_program_t* program) {
  size_t size = sizeof(nk_program_t) + program->tail_size + body_size(program->body);
  if (program->fast_compile_body != NULL) {
    size += body_size(program->fast_compile_body);
  }
  const ink_program_cache_t* cache = program->cache;
  if (cache != NULL) {
    size += sizeof(ink_program_cache_t) + cache->classes.bytes;
    for (size_t r = 0; r < INK_DFA_ROLES; r++) {
      size += cache->dfas[r].bytes;
    }
  }
  return size;
}

const nk_match_limits_t* nk_program_match_limits(const nk_program_t* program) {
  return &program->match_limits;
}

const nk_match_options_t* nk_program_match_options(const nk_program_t* program) {
  return &program->match_options;
}

bool ink_program_has_nfa(const ink_program_body_t* prog) {
  return prog->nfa.num_states > 0;
}

bool ink_program_has_dfa(const ink_program_body_t* prog) {
  return prog->alphabet.num_classes > 0;
}
