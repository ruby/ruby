/**
 * @file naraku/internal/engine/engine.h
 *
 * For any program that the verifier of `ink_program_new` accepts, the virtual
 * machine reads and writes only in its own memory and in the string. A string
 * invalid in the encoding gives an undefined result but is not read out of.
 */

#ifndef NARAKU_INTERNAL_ENGINE_ENGINE_H
#define NARAKU_INTERNAL_ENGINE_ENGINE_H

#include <naraku/common.h>
#include <naraku/encoding.h>
#include <naraku/engine.h>
#include <naraku/error.h>
#include <naraku/internal/engine/bytes.h>
#include <naraku/internal/engine/insns.h>
#include <naraku/limits.h>
#include <naraku/match_options.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ink_program_body ink_program_body_t;
typedef struct ink_match_state ink_match_state_t;

typedef struct {
  uint32_t words[2];
} ink_insn_t;

typedef enum {
  INK_SLOT_A,
  INK_SLOT_B,
  INK_SLOT_C,
} ink_insn_slot_t;

#define INK_SLOT_A_MAX ((UINT32_C(1) << 24) - 1)

static inline uint32_t ink_insn_op(const ink_insn_t* insn) {
  return insn->words[0] & 0xFF;
}

static inline uint32_t ink_insn_slot(const ink_insn_t* insn, ink_insn_slot_t slot) {
  switch (slot) {
    case INK_SLOT_A:
      return insn->words[0] >> 8;
    case INK_SLOT_B:
      return insn->words[1];
    case INK_SLOT_C:
      return insn[1].words[0];
  }
  return 0;
}

/** Wider than every bound, at most `UINT32_MAX`, so that a count is compared with it as it is. */
#define INK_REPEAT_INFINITE UINT64_MAX

/** An entry for each byte, and one for the end of the string. */
#define INK_PEEK_SIZE 257

typedef struct {
  uint64_t max;
  uint32_t min;
  uint32_t exit;
  bool checks_empty;
} ink_repeat_t;

typedef struct {
  const uint8_t* bytes;
  size_t len;
} ink_bytes_t;

typedef struct {
  uint32_t offset;
  uint32_t len;
} ink_str_t;

typedef struct {
  const uint32_t* codes;
  size_t len;
} ink_codes_t;

#define INK_FOLD_MULTI UINT32_MAX

typedef struct {
  nk_charset_mode_t mode;
  nk_case_fold_t case_fold;
  const uint32_t* ascii;
} ink_fold_t;

/** At least one group. */
typedef struct {
  const uint32_t* nums;
  size_t len;
} ink_groups_t;

/** Sorted ranges `[first, last]` that neither overlap nor touch. */
typedef struct {
  uint32_t ascii[4];
  size_t num_ranges;
  const uint32_t* ranges;
} ink_code_set_t;

typedef enum {
  /** The iterations of the repetition `index`, a larger number than `radix - 1` taken as `radix - 1`. */
  INK_MEMO_DEP_COUNT,
  /**
   * Whether the current iteration of the repetition `index` began at the
   * position; the key counts these, as the inner ones began there if an outer
   * one did.
   */
  INK_MEMO_DEP_EMPTY,
  /** The same, but the location is not memoized while the iteration began at the position. */
  INK_MEMO_DEP_EMPTY_SKIP,
  /** A dependency of the records only: the atomic group `index` around the location, from the outermost. */
  INK_MEMO_DEP_ATOMIC,
  /** The values of the group `index`, whose keys are in a table apart from the bits of the memo table. */
  INK_MEMO_DEP_GROUP,
  /**
   * The iterations left of the repetition `index`; the numbers from the lower
   * bound are one key recording the most left with which the matching failed,
   * as it fails with fewer too.
   */
  INK_MEMO_DEP_REMAINING,
  /**
   * Whether the group `index` is empty at the position, all that the check of
   * an empty iteration needs of a group set only where the matching moves
   * forward.
   */
  INK_MEMO_DEP_GROUP_EMPTY,
  INK_MEMO_DEP_GROUP_SET,
  /** Where the group `index` was entered at its depth of the calls, as a call in it may set it deeper. */
  INK_MEMO_DEP_GROUP_ENTERED,
  /** The nearest end that the shortest match `index` of an absence operator found in the current frame. */
  INK_MEMO_DEP_NEAREST_END,
} ink_memo_dep_kind_t;

#define INK_MEMO_MAX_GROUPS 16

typedef struct {
  uint32_t kind;
  uint32_t index;
  /** The number of the values, or, for `INK_MEMO_DEP_REMAINING`, of its keys plus 1. */
  uint32_t radix;
} ink_memo_dep_t;

/**
 * The memo table records how the matching from a key went: it failed, failed
 * below the `i`-th atomic group around the location, or went to the end of the
 * innermost lookaround around it. Out of them, the matching that reaches a key
 * again fails, as it would have ended otherwise.
 */
typedef struct {
  uint32_t dep_begin;
  uint32_t num_deps;
  /** `INK_NO_MEMO` out of a lookaround. */
  uint32_t look_end;
  /** Whether the record of a key that went to the end of its positive lookaround has the groups set. */
  uint32_t look_captures;
} ink_memo_location_t;

typedef enum {
  INK_PREFILTER_NONE,
  INK_PREFILTER_BEGIN_STRING,
  INK_PREFILTER_END_PREVIOUS_MATCH,
  INK_PREFILTER_LITERAL,
  /** The bytes in a row are in the sets of `str` in turn, each a bitmap of 32 bytes. */
  INK_PREFILTER_SETS,
  /** One of the literals of `str`, each a byte of its length (at least 1) and its bytes. */
  INK_PREFILTER_LITERALS,
} ink_prefilter_kind_t;

#define INK_PREFILTER_MAX_SETS 255

#define INK_PREFILTER_WEAK_BYTES 32

#define INK_PREFILTER_NO_BOUND UINT32_MAX

typedef enum {
  INK_PREFILTER_HEAD = 1U << 0,
  INK_PREFILTER_LINE_HEAD = 1U << 1,
  /** If the matching fails from a position, it fails from each one after it up to the next newline. */
  INK_PREFILTER_NEXT_LINE = 1U << 2,
  /** If the matching fails from a position, it fails from each one after it. */
  INK_PREFILTER_ONCE = 1U << 3,
  /**
   * The bytes before the needle in a match are let through by `head`, so a
   * search moves on to the beginning of their run before the next needle.
   */
  INK_PREFILTER_LOOP_BEFORE_NEEDLE = 1U << 4,
  /**
   * In a scheme of 16 or 32-bit units, `head` has an entry for each unit below
   * 0xFF by its code, one at 0xFF for any other unit, and one for the end of
   * the string. A search reads it from where it begins.
   */
  INK_PREFILTER_HEAD_BY_UNITS = 1U << 5,
  /** Each literal of `INK_PREFILTER_LITERALS` is a byte of its length and as many sets, each a bitmap of 32 bytes. */
  INK_PREFILTER_SET_LITERALS = 1U << 6,
} ink_prefilter_flag_t;

typedef enum {
  INK_SEARCH_NEXT_TABLE,
  INK_SEARCH_NEXT_NEEDLE,
  INK_SEARCH_NEXT_PREFILTER,
  INK_SEARCH_NEXT_SKIP,
} ink_search_next_t;

/**
 * How a search from a position finds the leftmost match, decided with the
 * program. Those after `INK_SEARCH_BEFORE_NEEDLE` do not begin with the
 * engines.
 */
typedef enum {
  INK_SEARCH_BY_ENGINES,
  /**
   * A search by the DFA reads back from the needle with the reverse DFA from
   * all its states, for where a match may begin before the needle.
   */
  INK_SEARCH_BEFORE_NEEDLE,
  /** The program is tried once a line, and a search by the DFA tries it from each line forward. */
  INK_SEARCH_LINE_TRIES,
  /**
   * The program is a string alone, the needle of the prefilter, or a set of ASCII characters whose bytes the needle
   * or the table finds, so that a search finds it with no engine.
   */
  INK_SEARCH_LITERAL,
  /** The program is `\X` alone, which a search matches where it begins. */
  INK_SEARCH_GRAPHEME,
  /** Every match ends at the end of the string, so that a search by the DFA reads back from there first. */
  INK_SEARCH_FROM_END,
} ink_search_method_t;

/** Conditions at the positions where a match may begin; one that a match does not meet makes a search miss it. */
typedef struct {
  ink_prefilter_kind_t kind;
  uint32_t str;
  /**
   * For `INK_PREFILTER_LITERAL`, the offsets of the two rarest bytes (the same
   * for a literal of one byte); for `INK_PREFILTER_SETS`, those of the two
   * rarest sets of one byte or of two that differ in a bit, which a search
   * finds first, or the number of the sets for none.
   */
  uint32_t offset;
  uint32_t offset2;
  uint32_t min_distance;
  uint32_t max_distance;
  ink_prefilter_flag_t flags;
  uint32_t head;
  uint32_t min_len;
  /**
   * If every match ends at the end of the string, or before a newline at it,
   * the most bytes from the position to the end; otherwise
   * `INK_PREFILTER_NO_BOUND`.
   */
  uint32_t max_to_end;
  /** The most bytes a matching reads after where it began, with lookarounds; `INK_PREFILTER_NO_BOUND` if unbounded. */
  uint32_t max_reach;
} ink_prefilter_t;

/** SPLIT goes on to `next` and then, at a lower priority, to the state `arg`. */
typedef enum {
  INK_NFA_CODE,
  /** An invalid character is read as the code 0. */
  INK_NFA_SET,
  INK_NFA_SPLIT,
  INK_NFA_BEGIN_LINE,
  INK_NFA_END_LINE,
  INK_NFA_BEGIN_STRING,
  INK_NFA_END_STRING,
  INK_NFA_END_STRING_LOOSE,
  INK_NFA_END_PREVIOUS_MATCH,
  /** `arg` is the set of the word characters. */
  INK_NFA_WORD_BOUNDARY,
  INK_NFA_NOT_WORD_BOUNDARY,
  /** `arg` is the string of the table. */
  INK_NFA_PEEK,
  /** The slot `arg`: the beginning of the group `arg / 2`, or its end if `arg` is odd. */
  INK_NFA_SAVE,
  INK_NFA_MATCH,
  INK_NFA_FAIL,
  INK_NFA_OP_COUNT,
} ink_nfa_op_t;

/** In the forward NFA, the next match from the state may be unboundedly far. */
#define INK_NFA_UNBOUNDED_BEFORE_MATCH (UINT32_C(1) << 31)
#define INK_NFA_OP_MASK (INK_NFA_UNBOUNDED_BEFORE_MATCH - 1)

typedef struct {
  /** An `ink_nfa_op_t` in `INK_NFA_OP_MASK`, with `INK_NFA_UNBOUNDED_BEFORE_MATCH`. */
  uint32_t op;
  uint32_t arg;
  uint32_t next;
} ink_nfa_state_t;

#define INK_NFA_STATE_SIZE 12
typedef char ink_nfa_state_size_check_t[sizeof(ink_nfa_state_t) == INK_NFA_STATE_SIZE ? 1 : -1];

/**
 * It takes the paths in the order of the priority, as the virtual machine
 * does. The reverse NFA reads the matches backward from their ends, without
 * the groups.
 */
typedef struct {
  const ink_nfa_state_t* states;
  /** 0 for none. */
  size_t num_states;
  uint32_t start;
  uint32_t search_start;
} ink_nfa_t;

typedef enum {
  INK_ABSENCE_BACKWARD = 1U << 0,
  INK_ABSENCE_DFA = 1U << 1,
  /** The nearest end from a position depends on nothing else. */
  INK_ABSENCE_REUSABLE = 1U << 2,
} ink_absence_flag_t;

/**
 * How the nearest end of the shortest match of `(?~X)` from a position is
 * found while the memo table is used. The DFAs give each position from p to
 * the last beginning of a match of X ending at the nearest end from p the same
 * nearest end, so they read each position a number of times bounded by the
 * states of the NFA of X.
 */
typedef struct {
  ink_absence_flag_t flags;
  /** In the NFA of the direction of X; `start`, from which the search back reads X, is in the other one. */
  uint32_t search;
  uint32_t start;
} ink_absence_t;

#define INK_MAX_CLASSES 1024

typedef struct {
  /** 0 when the program has no DFA. */
  uint32_t num_classes;
  uint32_t invalid;
  uint32_t end;
  uint32_t final_newline;
  /** The first code and the class of each range, from 0 to `UINT32_MAX` in turn. */
  const uint32_t* ranges;
  size_t num_ranges;
} ink_alphabet_t;

/** The parts of a program, in the arrays of the caller; `ascii` of the case foldings is not read. */
typedef struct {
  const ink_insn_t* insns;
  size_t num_insns;
  const ink_bytes_t* strs;
  size_t num_strs;
  const ink_codes_t* fold_strs;
  size_t num_fold_strs;
  const ink_fold_t* folds;
  size_t num_folds;
  const ink_code_set_t* sets;
  size_t num_sets;
  const ink_groups_t* group_lists;
  size_t num_group_lists;
  const ink_repeat_t* repeats;
  size_t num_repeats;
  size_t num_atomics;
  size_t num_looks;
  size_t num_shortest_matches;
  /** The group 0 not counted. */
  size_t num_captures;
  const ink_memo_location_t* memo_locations;
  size_t num_memo_locations;
  const ink_memo_dep_t* memo_deps;
  size_t num_memo_deps;
  /** Whether the memoization makes `Regexp.linear_time?` true. */
  bool memo_linear;
  /** Whether a memo location is in a lookbehind; otherwise the records before a try are not read again. */
  bool memo_backward;
  /** Such a program has an NFA. */
  bool no_backtrack;
  ink_prefilter_t prefilter;
  ink_nfa_t nfa;
  ink_nfa_t reverse_nfa;
  ink_alphabet_t alphabet;
  /** The NFA has the absence operators read forward, and the reverse NFA those read backward. */
  const ink_absence_t* absences;
  ink_nfa_t absences_nfa;
  ink_nfa_t absences_reverse_nfa;
  ink_alphabet_t absences_alphabet;
  /** Copied; NULL for the default. */
  const nk_pattern_limits_t* pattern_limits;
  /** Copied; NULL for the default. */
  const nk_match_limits_t* match_limits;
  /** Copied; NULL for the default. */
  const nk_match_options_t* match_options;
  /** Made by the compiler: the verifier checks it only in the builds with the assertions. */
  bool compiled;
  /** Without the prefilter, the automata and the memo locations of its full compile. */
  bool fast_compile;
  /** Of a fast compile: the memo places, whose visits count down to its full compile as to the memo table. */
  size_t num_places;
} ink_program_desc_t;

/** What makes the full compile of a fast compile from `source`, which the compiler gives the fast compile. */
typedef struct {
  nk_error_t (*compile)(
    const void* source,
    const nk_encoding_t* enc,
    nk_encoding_cache_t* cache,
    ink_program_body_t** out
  );
} ink_full_compile_ops_t;

/**
 * What the virtual machine returns when a fast compile has reached its
 * memo places as many times as its full compile would start the memo table:
 * the matching upgrades and starts again.
 */
#define INK_ERR_UPGRADE_NEEDED ((nk_error_t)199)

#define INK_NO_MEMO INK_SLOT_A_MAX

#define INK_MEMO_MAX_KEYS UINT32_MAX

#define INK_MEMO_COUNTDOWN_FOLD_ABOVE 16

/** The registers of the virtual machine for a program. */
typedef struct {
  size_t caps;
  size_t marks;
  size_t virt;
  size_t run;
  size_t frames;
  // In a frame:
  size_t ret;
  size_t starts;
  size_t counts;
  size_t loop_pos;
  size_t loop_trail;
  size_t atomics;
  size_t looks;
  size_t shortest_matches;
  // The ranges of the groups set at the depth, kept after its calls return.
  size_t levels;
  size_t frame_size;
  size_t total;
} ink_reg_layout_t;

/** The sources of the engine read it; the others take the functions below. */
/**
 * The body of a program, what its matchings read, which an upgrade replaces:
 * the encoding and the number of the groups are those of the program.
 */
struct ink_program_body {
  const nk_encoding_t* enc;
  nk_scheme_flag_t scheme_flags;
  /** Those of the program, then SEARCH_NEXT and NO_MATCH, the bottom choices of the tries, and RUN_BACK. */
  ink_insn_t* insns;
  size_t num_insns;
  /** At most `UINT32_MAX` bytes in all. */
  ink_str_t* strs;
  size_t num_strs;
  const uint8_t* str_bytes;
  ink_codes_t* fold_strs;
  size_t num_fold_strs;
  ink_fold_t* folds;
  size_t num_folds;
  ink_code_set_t* sets;
  size_t num_sets;
  ink_groups_t* group_lists;
  size_t num_group_lists;
  ink_repeat_t* repeats;
  size_t num_repeats;
  size_t num_atomics;
  size_t num_looks;
  size_t num_shortest_matches;
  size_t num_captures;
  ink_memo_location_t* memo_locations;
  size_t num_memo_locations;
  ink_memo_dep_t* memo_deps;
  size_t num_memo_deps;
  bool memo_linear;
  bool no_backtrack;
  size_t* memo_bases;
  uint32_t* memo_value_bits;
  /** The number of the groups whose values each memo location depends on. */
  uint32_t* memo_location_groups;
  /** `SIZE_MAX` for a memo location with dependencies, or in an atomic group or a lookaround. */
  size_t* memo_plain_keys;
  size_t* memo_strides;
  /** The keys in the bits of the memo table for each position; those of the locations with groups are after them. */
  size_t memo_keys;
  size_t memo_all_keys;
  /**
   * `memo_all_keys`, with a dependency on the iterations left of an upper bound
   * up to `INK_MEMO_COUNTDOWN_FOLD_ABOVE` counted as one on the number of the
   * iterations; the memo places of a fast compile.
   */
  size_t memo_countdown_keys;
  /** Whether an instruction reads the groups set at a depth of the calls. */
  bool has_levels;
  bool reads_begin;
  bool nfa_saves;
  /** Whether the NFA sets the beginning of the match, by `\K`. */
  bool nfa_keeps;
  bool nfa_unbounded_before_match;
  bool auto_dfa_search;
  bool auto_dfa_match;
  /** An `ink_search_method_t`. */
  uint8_t search_method;
  /** With `INK_SEARCH_LITERAL`, a match goes on over the ASCII characters of the set of the loop after its first. */
  bool literal_run;
  /**
   * No try backtracks: the peeks decide each way, and a loop of a set that may
   * give characters back is followed only by groups and the match.
   */
  bool one_pass;
  /** `one_pass`, and each loop of a set is followed only by groups and the match. */
  bool one_pass_exists;
  bool memo_backward;
  ink_prefilter_t prefilter;
  /**
   * An entry for each byte and for the end of the string: 0 rules the position
   * out, 1 if the byte begins a character wherever it is, 2 if it may be one
   * after the first of a character.
   */
  const uint8_t* prefilter_table;
  /** A search finds the next of at most 3 bytes without the table. */
  uint16_t prefilter_num_bytes;
  uint8_t prefilter_bytes[3];
  uint8_t prefilter_pair[2];
  /** The bits that `prefilter_pair` has set for a set of two bytes that differ in it, or 0. */
  uint8_t prefilter_pair_mask[2];
  /** The number of the literals of `INK_PREFILTER_LITERALS` if they are at most 3 of a byte each, or 0. */
  uint8_t prefilter_num_literal_bytes;
  union {
    /**
     * For `INK_PREFILTER_SETS`, the shift of Sunday's quick search by each
     * byte after the sets, then that of the search backward by each byte
     * before them.
     */
    uint16_t* shift;
    /** For `INK_PREFILTER_LITERALS`. */
    ink_teddy_t* teddy;
  } prefilter_needle;
  /** Whether each byte begins a character wherever it is. */
  const bool* heads;
  /** Whether the newline is its byte, which is no other byte of a character. */
  bool newline_byte;
  uint8_t search_next;
  /** Whether more than `INK_PREFILTER_WEAK_BYTES` bytes each let a search try where they are. */
  bool prefilter_weak;
  ink_nfa_t nfa;
  ink_nfa_t reverse_nfa;
  ink_alphabet_t alphabet;
  uint32_t* class_codes;
  /** `num_shortest_matches` of them. */
  ink_absence_t* absences;
  /** NULL if no absence operator has automata; freed with this one. */
  struct ink_program_body* absences_data;
  /** A fast compile that its full compile replaces, but not one whose search needs no full compile. */
  bool fast_compile;
  ink_reg_layout_t layout;
  size_t size;
  /** Only in a body with a DFA. */
  uint16_t ascii_classes[];
};

typedef struct ink_program_cache ink_program_cache_t;

typedef enum {
  INK_STATELESS_STATUS_NOT_TRIED,
  INK_STATELESS_STATUS_TOO_LARGE,
  INK_STATELESS_STATUS_COMPLETED,
  INK_STATELESS_STATUS_CACHE_PER_MATCH,
  INK_STATELESS_STATUS_NO_CACHE_NEEDED,
} ink_stateless_status_t;

struct nk_program {
  /** Written atomically, as `nk_program_release_fast_compile` reads it in any thread. */
  nk_program_head_t head;
  const nk_encoding_t* enc;
  size_t num_captures;
  size_t max_dfa_cache_size;
  size_t max_pike_cache_size;
  nk_match_limits_t match_limits;
  nk_match_options_t match_options;
  ink_program_body_t* body;
  /**
   * The body of the fast compile after an upgrade, which the matchings begun
   * before it may read; freed by `nk_program_release_fast_compile` or with this one.
   */
  ink_program_body_t* fast_compile_body;
  /** NULL if a fast compile cannot make its full compile. */
  const ink_full_compile_ops_t* full_compile_ops;
  /** The bytes after this one in its block, which `ink_program_tail` gives: the source of the full compile. */
  size_t tail_size;
  /** The ticks that the matchings by a fast compile have taken. */
  size_t accumulated_ticks;
  ink_program_cache_t* cache;
  ink_stateless_status_t stateless_status;
};

static inline const uint8_t* ink_str_bytes(const ink_program_body_t* prog, size_t i) {
  return prog->str_bytes + prog->strs[i].offset;
}

bool ink_reg_layout(const ink_program_body_t* prog, ink_reg_layout_t* layout);

/** The numbers of the items of the arrays of a program, which place them in its block. */
typedef struct {
  /** Without the instructions at the bottom. */
  size_t num_insns;
  size_t num_strs;
  size_t num_bytes;
  size_t num_fold_strs;
  size_t num_codes;
  size_t num_folds;
  /** The case foldings whose ASCII is not shared. */
  size_t num_own_folds;
  size_t num_sets;
  /** The ranges of the sets but those of all the codes, which are shared. */
  size_t num_ranges;
  size_t num_group_lists;
  size_t num_nums;
  size_t num_repeats;
  size_t num_memo_locations;
  size_t num_memo_deps;
  size_t num_shortest_matches;
  ink_prefilter_kind_t prefilter_kind;
  bool has_head;
  /** The table of the prefilter is the string of the head, at `head_offset` of the bytes. */
  bool entries_in_head;
  size_t head_offset;
  size_t num_nfa_states;
  size_t num_reverse_nfa_states;
  size_t num_alphabet_ranges;
  size_t num_alphabet_classes;
} ink_program_body_counts_t;

typedef struct ink_scheme_bytes ink_scheme_bytes_t;

/** Where the arrays of a program are in its block, by their offsets. */
typedef struct {
  ink_program_body_counts_t counts;
  /** NULL if the block has the heads of the scheme, `heads`. */
  const ink_scheme_bytes_t* scheme;
  bool heads[256];
  bool own_entries;
  size_t size;
  size_t insns_at, strs_at, fold_strs_at, folds_at, sets_at, group_lists_at, repeats_at, bytes_at, codes_at, nums_at,
    ranges_at, memo_locations_at, memo_deps_at, memo_bases_at, memo_value_bits_at, memo_location_groups_at,
    memo_plain_keys_at, memo_strides_at, nfa_at, reverse_nfa_at, alphabet_at, class_codes_at, absences_at,
    prefilter_shift_at, prefilter_teddy_at, heads_at, prefilter_table_at, ascii_folds_at;
} ink_program_body_layout_t;

/** Returns false if the block would be larger than `SIZE_MAX`. */
bool ink_program_body_layout(
  const nk_encoding_t* enc,
  const ink_program_body_counts_t* counts,
  ink_program_body_layout_t* out
);

/** Makes `block`, of `layout->size` bytes, a program whose arrays are where `layout` places them, empty. */
ink_program_body_t*
ink_program_body_init(uint8_t* block, const nk_encoding_t* enc, const ink_program_body_layout_t* layout);

/** Verifies `prog`, whose arrays and fields the caller has written, and frees it if it fails. */
nk_error_t ink_program_body_finish(
  ink_program_body_t* prog,
  const ink_program_body_layout_t* layout,
  bool compiled,
  size_t num_places
);

/** Whether the ranges, `first, last, ...`, are those of all the codes, which the programs share. */
bool ink_program_all_codes(const uint32_t* ranges, size_t num_ranges);

/**
 * The set `i` of `prog` has the `num_ranges` ranges at `*ranges`, which the
 * caller has written there, and `*ranges` goes past them; or those of all the
 * codes if `shared`.
 */
void ink_program_body_put_set(ink_program_body_t* prog, size_t i, size_t num_ranges, bool shared, uint32_t** ranges);

/** Whether an instruction, an NFA or the needle of the prefilter reads the string `str`, apart from the head. */
bool ink_program_str_read_apart_from_head(
  const ink_insn_t* insns,
  size_t num_insns,
  const ink_nfa_t* nfa,
  const ink_nfa_t* reverse_nfa,
  const ink_prefilter_t* prefilter,
  uint32_t str
);

#define INK_PROGRAM_KEPT_FOLDS 8

typedef struct {
  /** Each points at a shared table or at its `own`. */
  const uint32_t* ascii[INK_PROGRAM_KEPT_FOLDS];
  uint32_t own[INK_PROGRAM_KEPT_FOLDS][0x80];
} ink_program_kept_folds_t;

/**
 * Counts the case folding `i` in `num_own_folds`, keeping its ASCII in `kept`
 * if `i` is below `INK_PROGRAM_KEPT_FOLDS`; false if it is not valid.
 */
bool ink_program_count_fold(
  const nk_encoding_t* enc,
  const ink_fold_t* fold,
  size_t i,
  ink_program_kept_folds_t* kept,
  ink_program_body_counts_t* counts
);

/** Sets the ASCII of the case foldings of `prog`, whose modes the caller has written, with `kept` of their counts. */
void ink_program_body_put_folds(
  ink_program_body_t* prog,
  const ink_program_body_layout_t* layout,
  const ink_program_kept_folds_t* kept
);

/**
 * Makes the program of the automata of the absence operators of `prog`, whose
 * absences, strings and sets the caller has written, before its finish.
 */
nk_error_t ink_program_body_absences(
  ink_program_body_t* prog,
  const ink_nfa_t* nfa,
  const ink_nfa_t* reverse_nfa,
  const ink_alphabet_t* alphabet,
  bool compiled
);

/** As `ink_program_new_with_tail` of a desc of these settings, of `body`, which it takes over; frees `body` if it
 * fails. */
nk_error_t ink_program_of_body(
  ink_program_body_t* body,
  const nk_pattern_limits_t* pattern_limits,
  const nk_match_limits_t* match_limits,
  const nk_match_options_t* match_options,
  bool compiled,
  size_t tail_size,
  nk_program_t** out
);

/** Copies `desc`, and returns `NK_ERR_INVALID_PROGRAM` if the verifier rejects it. */
nk_error_t ink_program_new(const nk_encoding_t* enc, const ink_program_desc_t* desc, nk_program_t** out);

/**
 * `ink_program_new` with `tail_size` bytes after the program in its block if
 * it is a fast compile, for the source of its full compile.
 */
nk_error_t ink_program_new_with_tail(
  const nk_encoding_t* enc,
  const ink_program_desc_t* desc,
  size_t tail_size,
  nk_program_t** out
);

/** The bytes after `prog` in its block; NULL if there are none. */
void* ink_program_tail(nk_program_t* prog);

/** The body of `prog`, which the caller takes over; frees the rest of `prog`, which has not upgraded. */
ink_program_body_t* ink_program_release_body(nk_program_t* prog);

/** Gives a fast compile what makes its full compile from the tail of the program. */
void ink_program_set_full_compile_ops(nk_program_t* prog, const ink_full_compile_ops_t* compiler);

/**
 * Upgrades `prog` to the body of its full compile, made with `cache` (or a
 * cache of its own if it is NULL) at the first upgrade; the body of `prog` if
 * it is not a fast compile or has no compiler.
 *
 * @kikyo discard: out
 */
nk_error_t ink_program_upgrade(const nk_program_t* prog, nk_encoding_cache_t* cache, const ink_program_body_t** out);

static inline void ink_program_add_ticks(const nk_program_t* prog, size_t ticks) {
  // The program does not change but in its ticks.
  ((nk_program_t*)(uintptr_t)prog)->accumulated_ticks += ticks;
}

static inline size_t ink_program_accumulated_ticks(const nk_program_t* prog) {
  return prog->accumulated_ticks;
}

/** The body that a matching of `prog` begins by. */
static inline const ink_program_body_t* ink_program_body(const nk_program_t* prog) {
  return prog->body;
}

nk_error_t ink_program_make_cache(const nk_program_t* prog, ink_program_cache_t** out);

void ink_program_cache_free(ink_program_cache_t* cache);

static inline nk_error_t ink_program_cache_of(const nk_program_t* prog, ink_program_cache_t** out) {
  ink_program_cache_t** cache = &((nk_program_t*)(uintptr_t)prog)->cache;
  nk_error_t err = *cache != NULL ? NK_SUCCESS : ink_program_make_cache(prog, cache);
  *out = *cache;
  return err;
}

static inline bool ink_program_body_uses_cache(const ink_program_body_t* body) {
  return body->alphabet.num_classes > 0 || body->nfa.num_states > 0 || body->absences_data != NULL;
}

void ink_program_set_cache_per_match(nk_program_t* prog);

size_t ink_insn_count(void);

const char* ink_insn_name(size_t op);

#define INK_INSN_NUM_OPERANDS_OF(NAME, name, n, units, k0, k1, k2, s0, s1, s2) n,
#define INK_INSN_UNITS_OF(NAME, name, n, units, k0, k1, k2, s0, s1, s2) units,
#define INK_INSN_SLOTS_OF(NAME, name, n, units, k0, k1, k2, s0, s1, s2) {s0, s1, s2},

static inline size_t ink_insn_num_operands(size_t op) {
  static const uint8_t nums[INK_OP_ALL_COUNT] = {INK_INSNS(INK_INSN_NUM_OPERANDS_OF)};
  return op < INK_OP_COUNT ? nums[op] : 0;
}

/** The slot of the operand `i` of an instruction of `op`, also the index of its word: `INK_SLOT_A` is above the opcode.
 */
static inline size_t ink_insn_operand_slot(size_t op, size_t i) {
  static const uint8_t slots[INK_OP_ALL_COUNT][3] = {INK_INSNS(INK_INSN_SLOTS_OF)};
  return op < INK_OP_COUNT && i < ink_insn_num_operands(op) ? slots[op][i] : INK_SLOT_A;
}

static inline size_t ink_insn_units(size_t op) {
  static const uint8_t units[INK_OP_ALL_COUNT] = {INK_INSNS(INK_INSN_UNITS_OF)};
  return op < INK_OP_COUNT ? units[op] : 0;
}

#undef INK_INSN_NUM_OPERANDS_OF
#undef INK_INSN_UNITS_OF
#undef INK_INSN_SLOTS_OF

const char* ink_insn_operand_kind(size_t op, size_t i);

/** Returns false if `op` is not an opcode of a program or an operand in the slot `a` is above `INK_SLOT_A_MAX`. */
bool ink_insn_encode(size_t op, const uint32_t* operands, ink_insn_t* out);

uint32_t ink_insn_operand(const ink_insn_t* insn, size_t i);

typedef enum {
  /** After the searches reached the memo locations more than `memo_countdown_keys` times for each position. */
  INK_MEMO_AUTO,
  INK_MEMO_ALWAYS,
  INK_MEMO_NEVER,
} ink_memo_mode_t;

/**
 * Initializes the place where the matchings by `program` work, as `nk_match`
 * makes one; `program` and `settings` live until `ink_match_state_destroy`.
 */
void ink_match_state_init(ink_match_state_t* state, const nk_program_t* program, const nk_match_settings_t* settings);

void ink_match_state_destroy(ink_match_state_t* state);

/** Never used with `NK_MEMO_TABLE_STRATEGY_NONE`. */
void ink_match_state_set_memo_mode(ink_match_state_t* state, ink_memo_mode_t mode);

/** By the last search and the searches again after it, while it used the memo table. */
size_t ink_match_state_memo_visits(const ink_match_state_t* state);

/** Since the last search that did not keep the nearest ends. */
size_t ink_match_state_absence_reads(const ink_match_state_t* state);

/** The Pike VM runs a `no_backtrack` program where the virtual machine would with `INK_ENGINE_AUTO` or the DFA. */
typedef enum {
  INK_ENGINE_AUTO,
  INK_ENGINE_BACKTRACK,
  /** A program without an NFA is run by the virtual machine. */
  INK_ENGINE_PIKE,
  /** A program without a DFA, or a search that the DFA gives up, is run by the virtual machine. */
  INK_ENGINE_DFA,
} ink_engine_t;

void ink_match_state_set_engine(ink_match_state_t* state, ink_engine_t engine);

/** The bit `1 << engine` for each engine that ran a part of the last matching. */
uint32_t ink_match_state_engines_used(const ink_match_state_t* state);

bool ink_program_has_nfa(const ink_program_body_t* prog);

bool ink_program_has_dfa(const ink_program_body_t* prog);

const char* ink_nfa_op_name(size_t op);

nk_error_t ink_match_by_state(
  ink_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  bool whole_match_only,
  nk_match_t* match,
  bool* out_matched
);

nk_error_t ink_match_backward_by_state(
  ink_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  bool whole_match_only,
  nk_match_t* match,
  bool* out_matched
);

ink_match_state_t* ink_match_iter_state(nk_match_iter_t* iter);

/**
 * `nk_match` from `start` to the end of the string with `\G` at
 * `end_of_previous_match`, on the unchanged string of the last search by
 * `state`, which may keep the memo table.
 */
nk_error_t ink_search_again(
  ink_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t end_of_previous_match,
  nk_match_t* match,
  bool* out_matched
);

/** `nk_match` only from `pos` with `\G` at `end_of_previous_match`. */
nk_error_t ink_match_at(
  ink_match_state_t* state,
  nk_encoding_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t end_of_previous_match,
  nk_match_t* match,
  bool* matched
);

#endif  // NARAKU_INTERNAL_ENGINE_ENGINE_H
