#include <naraku/internal/allocator.h>
#include <naraku/internal/compiler/compile.h>
#include <naraku/internal/syntax.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define CHECK_MEMO_DEP(NAME) \
  typedef char memo_dep_##NAME##_check_t[INK_MEMO_LOCATIONS_##NAME == (uint32_t)INK_MEMO_DEP_##NAME ? 1 : -1];
CHECK_MEMO_DEP(COUNT)
CHECK_MEMO_DEP(EMPTY)
CHECK_MEMO_DEP(EMPTY_SKIP)
CHECK_MEMO_DEP(ATOMIC)
CHECK_MEMO_DEP(GROUP)
CHECK_MEMO_DEP(REMAINING)
CHECK_MEMO_DEP(GROUP_EMPTY)
CHECK_MEMO_DEP(GROUP_SET)
CHECK_MEMO_DEP(GROUP_ENTERED)
CHECK_MEMO_DEP(NEAREST_END)
#undef CHECK_MEMO_DEP

typedef char memo_max_groups_check_t[INK_MEMO_LOCATIONS_MAX_GROUPS_OF_LOCATION == INK_MEMO_MAX_GROUPS ? 1 : -1];
typedef char teddy_max_literals_check_t[INK_PREFILTER_LITERALS_MAX_LITERALS == INK_TEDDY_MAX_LITERALS ? 1 : -1];
typedef char max_classes_check_t[INK_ALPHABET_MAX_CLASSES == INK_MAX_CLASSES ? 1 : -1];
typedef char max_parts_check_t[INK_IR_MAX_PARTS == (size_t)INK_SLOT_A_MAX + 1 ? 1 : -1];
typedef char no_memo_check_t[INK_LOWERING_NO_MEMO == INK_NO_MEMO ? 1 : -1];

static nk_match_options_t match_options_of(const nk_parse_result_t* result, const ink_compile_options_t* options) {
  const nk_execution_settings_t* settings = nk_parse_result_execution_settings(result);
  nk_match_options_t match_options =
    options->match_options != NULL ? *options->match_options : nk_match_options_default();
  if ((settings->specified & NK_EXECUTION_SETTING_MEMO_TABLE) != 0) {
    match_options.memo_table = settings->match_options.memo_table;
  }
  if ((settings->specified & NK_EXECUTION_SETTING_UPGRADE_LEN) != 0) {
    match_options.upgrade_len = settings->match_options.upgrade_len;
  }
  if ((settings->specified & NK_EXECUTION_SETTING_UPGRADE_TICKS) != 0) {
    match_options.upgrade_ticks = settings->match_options.upgrade_ticks;
  }
  return match_options;
}

// No fast compile if the matchings upgrade it from the start.
static ink_pipeline_settings_t
settings_of(const nk_parse_result_t* result, const ink_compile_options_t* options, bool checks) {
  nk_execution_setting_t specified = nk_parse_result_execution_settings(result)->specified;
  nk_match_options_t match_options = match_options_of(result, options);
  return (ink_pipeline_settings_t){
    .optimize = options->optimize,
    .fast_compile = options->fast_compile && match_options.upgrade_len != 0 && match_options.upgrade_ticks != 0,
    .max_nfa_size = nk_parse_result_limits(result)->max_nfa_size,
    .max_linear_memo_keys_per_char = options->max_linear_memo_keys_per_char,
    .no_backtrack = checks && (options->no_backtrack || (specified & NK_EXECUTION_SETTING_NO_BACKTRACK) != 0),
    .must_be_memoizable =
      checks && (options->must_be_memoizable || (specified & NK_EXECUTION_SETTING_MUST_BE_MEMOIZABLE) != 0),
    .pattern_length = ink_parse_result_pattern_length(result),
  };
}

static void lower_size(size_t* limit, size_t value) {
  if (value < *limit) {
    *limit = value;
  }
}

static nk_match_limits_t match_limits_of(const nk_parse_result_t* result, const ink_compile_options_t* options) {
  const nk_execution_settings_t* settings = nk_parse_result_execution_settings(result);
  nk_match_limits_t limits = options->match_limits != NULL ? *options->match_limits : nk_match_limits_default();
  if ((settings->specified & NK_EXECUTION_SETTING_MAX_MATCH_STACK_SIZE) != 0) {
    lower_size(&limits.max_match_stack_size, settings->match_limits.max_match_stack_size);
  }
  if ((settings->specified & NK_EXECUTION_SETTING_MAX_MEMO_TABLE_SIZE) != 0) {
    lower_size(&limits.max_memo_table_size, settings->match_limits.max_memo_table_size);
  }
  // A timeout of 0 is none, the longest.
  uint64_t timeout_ns = settings->match_limits.match_timeout_ns;
  if (
    (settings->specified & NK_EXECUTION_SETTING_MATCH_TIMEOUT_NS) != 0 &&
    (limits.match_timeout_ns == 0 || timeout_ns < limits.match_timeout_ns)
  ) {
    limits.match_timeout_ns = timeout_ns;
  }
  return limits;
}

void ink_flat_nodes_of(
  ink_compiler_t* compiler,
  ink_arena_t* arena,
  const nk_parse_result_t* result,
  ink_flat_node_array_t** out_nodes,
  ink_flat_class_expr_array_t** out_exprs
) {
  const ink_flat_node_t* nodes;
  size_t nodes_len;
  const ink_flat_class_expr_t* exprs;
  size_t exprs_len;
  nk_error_t err = ink_parse_result_flat_nodes(result, &nodes, &nodes_len);
  if (err == NK_SUCCESS) {
    err = ink_parse_result_flat_class_exprs(result, &exprs, &exprs_len);
  }
  if (err != NK_SUCCESS) {
    ink_compiler_throw(compiler, err);
  }
  *out_nodes = ink_compiler_alloc(compiler, arena, sizeof(ink_flat_node_array_t));
  **out_nodes = (ink_flat_node_array_t){.items = (ink_flat_node_t*)nodes, .len = nodes_len, .cap = nodes_len};
  *out_exprs = ink_compiler_alloc(compiler, arena, sizeof(ink_flat_class_expr_array_t));
  **out_exprs =
    (ink_flat_class_expr_array_t){.items = (ink_flat_class_expr_t*)exprs, .len = exprs_len, .cap = exprs_len};
}

bool ink_single_walk_allowed(const ink_pipeline_settings_t* settings, const nk_encoding_t* enc) {
  nk_scheme_t scheme = enc->scheme;
  return settings->fast_compile && settings->optimize && !settings->no_backtrack && !settings->must_be_memoizable &&
         (scheme == NK_SCHEME_UTF_8 || scheme == NK_SCHEME_US_ASCII || scheme == NK_SCHEME_SINGLE_BYTE);
}

static ink_nfa_t nfa_view(const ink_nfa_state_array_t* states, uint32_t start, uint32_t search_start) {
  return (ink_nfa_t){
    .states = states->items,
    .num_states = states->len,
    .start = start,
    .search_start = search_start,
  };
}

static ink_alphabet_t alphabet_of(ink_alphabet_classes_optional_t classes) {
  if (!classes.present) {
    return (ink_alphabet_t){.num_classes = 0};
  }
  return (ink_alphabet_t){
    .num_classes = classes.value.num_classes,
    .invalid = classes.value.invalid,
    .end = classes.value.end,
    .final_newline = classes.value.final_newline,
    .ranges = classes.value.ranges->items,
    .num_ranges = classes.value.ranges->len / 2,
  };
}

static ink_prefilter_t prefilter_of(const ink_prefilter_fields_t* fields) {
  return (ink_prefilter_t){
    .kind = (ink_prefilter_kind_t)fields->kind,
    .str = fields->str,
    .offset = fields->offset,
    .offset2 = fields->offset2,
    .min_distance = fields->min_distance,
    .max_distance = fields->max_distance,
    .flags = fields->flags,
    .head = fields->head,
    .min_len = fields->min_len,
    .max_to_end = fields->max_to_end,
    .max_reach = fields->max_reach,
  };
}

static ink_fold_t fold_of(const ink_ir_fold_t* fold) {
  return (ink_fold_t){.mode = fold->charset_mode, .case_fold = {.kind = fold->kind, .locale = fold->locale}};
}

static bool set_shared(const ink_code_range_array_t* ranges) {
  return ranges->len == 1 && ranges->items[0].first == 0 && ranges->items[0].last == UINT32_MAX;
}

static void copy_items(void* to, const void* from, size_t n, size_t size) {
  if (n > 0) {
    memcpy(to, from, n * size);
  }
}

static void put_nfa(ink_nfa_t* to, const ink_nfa_t* from) {
  copy_items((ink_nfa_state_t*)(uintptr_t)to->states, from->states, from->num_states, sizeof(ink_nfa_state_t));
  *to = (ink_nfa_t){
    .states = to->states,
    .num_states = from->num_states,
    .start = from->start,
    .search_start = from->search_start,
  };
}

// The parts of a lowering besides its IR; `memo`, `nfa` and `absences` are
// NULL for a fast compile without the IR, whose strings and sets are in
// `parts` and not in the IR.
typedef struct {
  const ink_insn_array_t* insns;
  const ink_tree_lowering_parts_t* parts;
  size_t num_units;
  const ink_usize_array_t* repeat_exits;
  size_t num_places;
  const ink_prefilter_fields_t* prefilter;
  const ink_lowering_memoization_t* memo;
  bool memo_backward;
  const ink_automaton_nfa_optional_t* nfa;
  const ink_automaton_absences_optional_t* absences;
} lowered_t;

static size_t str_len(const ink_ir_t* ir, const lowered_t* l, size_t i) {
  return l->parts != NULL ? l->parts->strs->items[i].len : ir->strs.items[i]->len;
}

static nk_error_t lowered_counts(const ink_ir_t* ir, const lowered_t* l, ink_program_body_counts_t* c) {
  *c = (ink_program_body_counts_t){
    .num_insns = l->num_units,
    .num_strs = l->parts != NULL ? l->parts->strs->len : ir->strs.len,
    .num_fold_strs = ir->fold_strs.len,
    .num_folds = ir->folds.len,
    .num_sets = l->parts != NULL ? l->parts->set_ends->len : ir->sets.len,
    .num_group_lists = ir->group_lists.len,
    .num_repeats = ir->repeats.len,
    .num_shortest_matches = ir->num_shortest_matches,
    .prefilter_kind = (ink_prefilter_kind_t)l->prefilter->kind,
  };
  if (l->memo != NULL) {
    c->num_memo_locations = l->memo->locations->len;
    c->num_memo_deps = l->memo->deps->len;
  }
  if (l->nfa != NULL && l->nfa->present) {
    c->num_nfa_states = l->nfa->value.states->len;
    c->num_reverse_nfa_states = l->nfa->value.reverse_states->len;
    ink_alphabet_t alphabet = alphabet_of(l->nfa->value.alphabet);
    c->num_alphabet_ranges = alphabet.num_ranges;
    c->num_alphabet_classes = alphabet.num_classes;
  }
  for (size_t i = 0; i < c->num_strs; i++) {
    if (i == l->prefilter->head) {
      c->head_offset = c->num_bytes;
    }
    c->num_bytes += str_len(ir, l, i);
  }
  // The strings are by their 32-bit offsets.
  if (c->num_bytes > UINT32_MAX) {
    return NK_ERR_INVALID_PROGRAM;
  }
  if (l->parts != NULL) {
    c->num_ranges = l->parts->ranges->len / 2;
  }
  for (size_t i = 0; i < ir->fold_strs.len; i++) {
    c->num_codes += ir->fold_strs.items[i]->len;
  }
  for (size_t i = 0; i < ir->group_lists.len; i++) {
    c->num_nums += ir->group_lists.items[i]->len;
  }
  for (size_t i = 0; l->parts == NULL && i < ir->sets.len; i++) {
    c->num_ranges += set_shared(ir->sets.items[i]) ? 0 : ir->sets.items[i]->len;
  }
  return NK_SUCCESS;
}

static nk_error_t lowered_memo(const lowered_t* l, ink_program_body_t* prog) {
  if (l->memo == NULL) {
    return NK_SUCCESS;
  }
  const ink_lowering_memo_location_array_t* locations = l->memo->locations;
  for (size_t i = 0; i < locations->len; i++) {
    const ink_lowering_memo_location_t* location = &locations->items[i];
    uint64_t look_end = location->look_end == UINT64_MAX ? INK_NO_MEMO : location->look_end;
    if (location->dep_begin > UINT32_MAX || location->num_deps > UINT32_MAX || look_end > UINT32_MAX) {
      return NK_ERR_INTERNAL_ERROR;
    }
    prog->memo_locations[i] = (ink_memo_location_t){
      .dep_begin = (uint32_t)location->dep_begin,
      .num_deps = (uint32_t)location->num_deps,
      .look_end = (uint32_t)look_end,
      .look_captures = location->captures,
    };
  }
  const ink_memo_locations_dep_array_t* deps = l->memo->deps;
  for (size_t i = 0; i < deps->len; i++) {
    const ink_memo_locations_dep_t* dep = &deps->items[i];
    if (dep->index > UINT32_MAX || dep->radix > UINT32_MAX) {
      return NK_ERR_INTERNAL_ERROR;
    }
    prog->memo_deps[i] =
      (ink_memo_dep_t){.kind = dep->kind, .index = (uint32_t)dep->index, .radix = (uint32_t)dep->radix};
  }
  prog->memo_linear = l->memo->linear;
  prog->memo_backward = l->memo_backward;
  return NK_SUCCESS;
}

static void lowered_absences(const lowered_t* l, ink_program_body_t* prog) {
  if (l->absences == NULL || !l->absences->present) {
    for (size_t i = 0; i < prog->num_shortest_matches; i++) {
      prog->absences[i] = (ink_absence_t){.flags = 0};
    }
    return;
  }
  const ink_automaton_absence_array_t* absences = l->absences->value.absences;
  for (size_t i = 0; i < absences->len; i++) {
    const ink_automaton_absence_t* absence = &absences->items[i];
    prog->absences[i] = (ink_absence_t){.flags = absence->flags, .search = absence->search, .start = absence->reverse};
  }
}

static nk_error_t lowered_parts(
  const ink_ir_t* ir,
  const lowered_t* l,
  const ink_program_body_layout_t* layout,
  const ink_program_kept_folds_t* kept_folds,
  ink_program_body_t* prog
) {
  uint8_t* block = (uint8_t*)prog;
  uint8_t* bytes = block + layout->bytes_at;
  size_t offset = 0;
  if (l->parts != NULL) {
    copy_items(bytes, l->parts->bytes->items, l->parts->bytes->len, 1);
    copy_items(prog->strs, l->parts->strs->items, l->parts->strs->len, sizeof(ink_str_t));
  }
  for (size_t i = 0; l->parts == NULL && i < ir->strs.len; i++) {
    const ink_u8_array_t* str = ir->strs.items[i];
    copy_items(bytes + offset, str->items, str->len, 1);
    prog->strs[i] = (ink_str_t){.offset = (uint32_t)offset, .len = (uint32_t)str->len};
    offset += str->len;
  }
  uint32_t* codes = (uint32_t*)(void*)(block + layout->codes_at);
  for (size_t i = 0; i < ir->fold_strs.len; i++) {
    const ink_u32_array_t* fold_str = ir->fold_strs.items[i];
    copy_items(codes, fold_str->items, fold_str->len, sizeof(uint32_t));
    prog->fold_strs[i] = (ink_codes_t){.codes = codes, .len = fold_str->len};
    codes += fold_str->len;
  }
  for (size_t i = 0; i < ir->folds.len; i++) {
    prog->folds[i] = fold_of(&ir->folds.items[i]);
  }
  ink_program_body_put_folds(prog, layout, kept_folds);
  uint32_t* ranges = (uint32_t*)(void*)(block + layout->ranges_at);
  for (size_t i = 0; l->parts == NULL && i < ir->sets.len; i++) {
    const ink_code_range_array_t* set = ir->sets.items[i];
    bool shared = set_shared(set);
    for (size_t k = 0; !shared && k < set->len; k++) {
      ranges[2 * k] = set->items[k].first;
      ranges[2 * k + 1] = set->items[k].last;
    }
    ink_program_body_put_set(prog, i, set->len, shared, &ranges);
  }
  if (l->parts != NULL) {
    copy_items(ranges, l->parts->ranges->items, l->parts->ranges->len, sizeof(uint32_t));
  }
  size_t start = 0;
  for (size_t i = 0; l->parts != NULL && i < l->parts->set_ends->len; i++) {
    size_t end = l->parts->set_ends->items[i];
    bool shared = l->parts->set_shared->items[i];
    ink_program_body_put_set(prog, i, shared ? 1 : (end - start) / 2, shared, &ranges);
    start = end;
  }
  uint32_t* nums = (uint32_t*)(void*)(block + layout->nums_at);
  for (size_t i = 0; i < ir->group_lists.len; i++) {
    const ink_u32_array_t* list = ir->group_lists.items[i];
    copy_items(nums, list->items, list->len, sizeof(uint32_t));
    prog->group_lists[i] = (ink_groups_t){.nums = nums, .len = list->len};
    nums += list->len;
  }
  // No upper bound is `UINT64_MAX` in both, as `INK_REPEAT_INFINITE`.
  for (size_t i = 0; i < ir->repeats.len; i++) {
    const ink_ir_repetition_t* repeat = &ir->repeats.items[i];
    if (l->repeat_exits->items[i] > UINT32_MAX) {
      return NK_ERR_INTERNAL_ERROR;
    }
    prog->repeats[i] = (ink_repeat_t){
      .max = repeat->max,
      .min = repeat->min,
      .exit = (uint32_t)l->repeat_exits->items[i],
      .checks_empty = repeat->checks_empty,
    };
  }
  prog->num_atomics = ir->num_atomics;
  prog->num_looks = ir->num_looks;
  prog->num_captures = ir->num_captures;
  prog->prefilter = prefilter_of(l->prefilter);
  if (l->nfa != NULL && l->nfa->present) {
    const ink_automaton_nfa_t* nfa = &l->nfa->value;
    ink_nfa_t forward = nfa_view(nfa->states, nfa->start, nfa->search_start);
    ink_nfa_t reverse = nfa_view(nfa->reverse_states, nfa->reverse_start, nfa->reverse_search_start);
    put_nfa(&prog->nfa, &forward);
    put_nfa(&prog->reverse_nfa, &reverse);
    ink_alphabet_t alphabet = alphabet_of(nfa->alphabet);
    copy_items((uint32_t*)(uintptr_t)prog->alphabet.ranges, alphabet.ranges, 2 * alphabet.num_ranges, sizeof(uint32_t));
    alphabet.ranges = prog->alphabet.ranges;
    prog->alphabet = alphabet;
  }
  if (l->absences != NULL && l->absences->present && l->absences->value.absences->len != prog->num_shortest_matches) {
    return NK_ERR_INTERNAL_ERROR;
  }
  lowered_absences(l, prog);
  return lowered_memo(l, prog);
}

// The program of `ir` and `l`.
static nk_error_t program_of_lowered(
  const nk_parse_result_t* result,
  const nk_encoding_t* enc,
  const ink_compile_options_t* options,
  bool no_backtrack,
  bool fast_compile,
  const ink_ir_t* ir,
  const lowered_t* l,
  nk_program_t** out
) {
  *out = NULL;
  ink_program_body_counts_t counts;
  nk_error_t err = lowered_counts(ir, l, &counts);
  ink_program_kept_folds_t kept_folds;
  for (size_t i = 0; err == NK_SUCCESS && i < ir->folds.len; i++) {
    ink_fold_t fold = fold_of(&ir->folds.items[i]);
    if (!ink_program_count_fold(enc, &fold, i, &kept_folds, &counts)) {
      err = NK_ERR_INVALID_PROGRAM;
    }
  }
  if (err != NK_SUCCESS) {
    return err;
  }
  const ink_insn_t* insns = l->insns->items;
  ink_prefilter_t prefilter = prefilter_of(l->prefilter);
  counts.has_head = (prefilter.flags & INK_PREFILTER_HEAD) != 0;
  if (counts.has_head && prefilter.head < counts.num_strs && str_len(ir, l, prefilter.head) == INK_PEEK_SIZE) {
    ink_nfa_t forward = {.num_states = 0};
    ink_nfa_t reverse = {.num_states = 0};
    if (l->nfa != NULL && l->nfa->present) {
      forward = nfa_view(l->nfa->value.states, 0, 0);
      reverse = nfa_view(l->nfa->value.reverse_states, 0, 0);
    }
    // The table of the prefilter takes the place of a head that nothing else reads.
    counts.entries_in_head =
      !ink_program_str_read_apart_from_head(insns, l->num_units, &forward, &reverse, &prefilter, prefilter.head);
  }
  ink_program_body_layout_t layout;
  if (!ink_program_body_layout(enc, &counts, &layout)) {
    return NK_ERR_INVALID_PROGRAM;
  }
  uint8_t* block = NARAKU_XMALLOC(layout.size);
  if (block == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  copy_items(block + layout.insns_at, insns, l->num_units, sizeof(ink_insn_t));
  ink_program_body_t* prog = ink_program_body_init(block, enc, &layout);
  prog->no_backtrack = no_backtrack;
  prog->fast_compile = fast_compile;
  err = lowered_parts(ir, l, &layout, &kept_folds, prog);
  if (err == NK_SUCCESS && l->absences != NULL && l->absences->present) {
    const ink_automaton_absences_t* absences = &l->absences->value;
    ink_nfa_t forward = nfa_view(absences->forward_states, 0, 0);
    ink_nfa_t backward = nfa_view(absences->backward_states, 0, 0);
    ink_alphabet_t alphabet = alphabet_of(absences->alphabet);
    err = ink_program_body_absences(prog, &forward, &backward, &alphabet, true);
  }
  if (err != NK_SUCCESS) {
    NARAKU_XFREE_SIZED(block, layout.size);
    return err;
  }
  err = ink_program_body_finish(prog, &layout, true, l->num_places);
  if (err != NK_SUCCESS) {
    return err;
  }
  nk_match_limits_t match_limits = match_limits_of(result, options);
  nk_match_options_t match_options = match_options_of(result, options);
  return ink_program_of_body(
    prog,
    nk_parse_result_limits(result),
    &match_limits,
    &match_options,
    true,
    options->program_tail_size,
    out
  );
}

nk_error_t ink_program_of_lowering(
  const nk_parse_result_t* result,
  const nk_encoding_t* enc,
  const ink_compile_options_t* options,
  bool no_backtrack,
  const ink_lowering_t* lowering,
  nk_program_t** out
) {
  lowered_t l = {
    .insns = &lowering->insns,
    .num_units = lowering->num_units,
    .repeat_exits = &lowering->repeat_exits,
    .num_places = lowering->num_places,
    .prefilter = &lowering->prefilter,
    .memo = &lowering->memo,
    .memo_backward = lowering->memo_backward,
    .nfa = &lowering->nfa,
    .absences = &lowering->absences,
  };
  return program_of_lowered(result, enc, options, no_backtrack, false, lowering->ir, &l, out);
}

nk_error_t ink_program_of_tree_lowering(
  const nk_parse_result_t* result,
  const nk_encoding_t* enc,
  const ink_compile_options_t* options,
  const ink_tree_lowering_t* lowering,
  nk_program_t** out
) {
  lowered_t l = {
    .insns = lowering->parts.insns,
    .parts = &lowering->parts,
    .num_units = lowering->num_units,
    .repeat_exits = &lowering->repeat_exits,
    .num_places = lowering->num_places,
    .prefilter = &lowering->prefilter,
  };
  return program_of_lowered(result, enc, options, false, true, lowering->ir, &l, out);
}

static void checked_flat_nodes_of(
  ink_compiler_t* compiler,
  const nk_parse_result_t* result,
  const nk_encoding_t* enc,
  nk_encoding_cache_t* encoding_cache,
  ink_flat_node_array_t** out_nodes,
  ink_flat_class_expr_array_t** out_exprs
) {
  ink_flat_nodes_of(compiler, &compiler->arenas[0], result, out_nodes, out_exprs);
  ink_pipeline_check(compiler, &compiler->arenas[0], *out_nodes, *out_exprs, enc, encoding_cache, false);
}

nk_program_t* ink_program_of_flat_nodes(
  ink_compiler_t* compiler,
  const nk_parse_result_t* result,
  ink_flat_node_array_t* nodes,
  ink_flat_class_expr_array_t* exprs,
  const nk_encoding_t* enc,
  nk_encoding_cache_t* encoding_cache,
  const ink_compile_options_t* options
) {
  ink_pipeline_settings_t settings = settings_of(result, options, true);
  ink_arena_t* arena = &compiler->arenas[0];
  uint32_t num_captures = nk_parse_result_num_capture_groups(result);
  nk_program_t* prog;
  nk_error_t err;
  if (ink_pipeline_tree_lowering(compiler, arena, nodes, &settings)) {
    ink_tree_lowering_t* lowering =
      ink_pipeline_lower_tree(compiler, arena, nodes, exprs, enc, encoding_cache, num_captures, &settings);
    err = ink_program_of_tree_lowering(result, enc, options, lowering, &prog);
  } else {
    ink_ir_t* ir = ink_pipeline_compile(compiler, arena, nodes, exprs, enc, encoding_cache, num_captures, &settings);
    // The lowering runs in arenas of its own, which are freed with
    // those of the IR once the program is made.
    ink_compiler_begin_arena_boundary(compiler);
    ink_lowering_t* lowering = ink_pipeline_lower(compiler, arena, ir, enc, encoding_cache, &settings);
    err = ink_program_of_lowering(result, enc, options, settings.no_backtrack, lowering, &prog);
    ink_compiler_prepare_arena_boundary_copy(compiler);
    ink_compiler_end_arena_boundary(compiler);
  }
  if (err != NK_SUCCESS) {
    ink_compiler_throw(compiler, err);
  }
  return prog;
}

ink_pipeline_settings_t ink_compile_settings_of(const nk_parse_result_t* result, const ink_compile_options_t* options) {
  return settings_of(result, options, true);
}

typedef struct {
  const nk_parse_result_t* result;
  const nk_encoding_t* enc;
  nk_encoding_cache_t* encoding_cache;
  const ink_compile_options_t* options;
  nk_program_t* prog;
} program_of_t;

static void program_of(ink_compiler_t* compiler, void* context) {
  program_of_t* args = context;
  ink_flat_node_array_t* nodes;
  ink_flat_class_expr_array_t* exprs;
  checked_flat_nodes_of(compiler, args->result, args->enc, args->encoding_cache, &nodes, &exprs);
  args->prog =
    ink_program_of_flat_nodes(compiler, args->result, nodes, exprs, args->enc, args->encoding_cache, args->options);
}

nk_error_t ink_program_of(
  ink_compiler_t* compiler,
  const nk_parse_result_t* result,
  const nk_encoding_t* enc,
  nk_encoding_cache_t* encoding_cache,
  const ink_compile_options_t* options,
  nk_program_t** out_prog
) {
  ink_pipeline_settings_t settings = settings_of(result, options, true);
  if (ink_single_walk_allowed(&settings, enc)) {
    nk_error_t err = ink_single_walk_program(result, enc, options, NULL, NULL, NULL, out_prog);
    if (err != NK_SUCCESS || *out_prog != NULL) {
      return err;
    }
  }
  program_of_t args = {
    .result = result,
    .enc = enc,
    .encoding_cache = encoding_cache,
    .options = options,
  };
  nk_error_t err = ink_compiler_run(compiler, program_of, &args);
  *out_prog = args.prog;
  return err;
}

static ink_prefilter_t no_prefilter(void) {
  return (ink_prefilter_t){
    .kind = INK_PREFILTER_NONE,
    .max_to_end = INK_PREFILTER_NO_BOUND,
    .max_reach = INK_PREFILTER_NO_BOUND,
  };
}

// As `Prefilter.of_first_bytes`, which may add a string after the `*num_strs`
// strings; a literal of one byte is a string of the byte alone.
static ink_prefilter_t single_walk_prefilter(
  ink_single_walk_facts_t facts,
  ink_str_t* strs,
  uint8_t* bytes,
  size_t* num_strs,
  size_t* num_bytes
) {
  ink_prefilter_t pf = no_prefilter();
  if (facts.nullable) {
    return pf;
  }
  ink_first_bytes_byte_set_t first = facts.first;
  ink_first_bytes_byte_set_t first_bytes = ink_first_bytes_byte_set_and(first, INK_FIRST_BYTES_ALL_BYTES);
  size_t count = ink_first_bytes_byte_set_count(first_bytes);
  if ((first.words[4] & 1) == 0 && count == 1) {
    size_t byte = ink_first_bytes_byte_set_bit_length(first_bytes) - 1;
    size_t str = 0;
    while (str < *num_strs && !(strs[str].len == 1 && bytes[strs[str].offset] == byte)) {
      str++;
    }
    if (str == *num_strs) {
      strs[str] = (ink_str_t){.offset = (uint32_t)*num_bytes, .len = 1};
      bytes[*num_bytes] = (uint8_t)byte;
      *num_strs += 1;
      *num_bytes += 1;
    }
    pf.kind = INK_PREFILTER_LITERAL;
    pf.str = (uint32_t)str;
    return pf;
  }
  if (count == 256) {
    return pf;
  }
  strs[*num_strs] = (ink_str_t){.offset = (uint32_t)*num_bytes, .len = INK_PEEK_TABLE_LEN};
  ink_peek_table(first.words, 5, NULL, 0, bytes + *num_bytes);
  pf.flags = INK_PREFILTER_HEAD;
  pf.head = (uint32_t)*num_strs;
  *num_strs += 1;
  *num_bytes += INK_PEEK_TABLE_LEN;
  return pf;
}

// With room for the string of the prefilter.
static ink_program_body_counts_t
single_walk_counts(size_t units, size_t strs, size_t bytes, size_t sets, size_t ranges) {
  return (ink_program_body_counts_t){
    .num_insns = units,
    .num_strs = strs + 1,
    .num_bytes = bytes + INK_PEEK_TABLE_LEN,
    .num_sets = sets,
    .num_ranges = ranges / 2,
    .has_head = true,
    .entries_in_head = true,
  };
}

static void move_array(uint8_t* block, size_t to, size_t from, size_t size) {
  if (size > 0 && to != from) {
    memmove(block + to, block + from, size);
  }
}

nk_error_t ink_single_walk_program_of_walk(
  const nk_parse_result_t* result,
  const nk_encoding_t* enc,
  const ink_compile_options_t* options,
  uint8_t* block,
  size_t block_size,
  const ink_program_body_layout_t* bound,
  const ink_single_walk_parts_t* parts,
  ink_single_walk_walked_t walked,
  nk_program_t** out_program
) {
  *out_program = NULL;
  ink_single_walk_counts_t counts = walked.counts;
  ink_str_t* strs = (ink_str_t*)(void*)(block + bound->strs_at);
  uint8_t* bytes = block + bound->bytes_at;
  for (size_t k = 0; k < counts.peeks; k++) {
    const ink_single_walk_peek_t* peek = &parts->peeks->items[k];
    ink_peek_table(peek->way_bytes.words, 5, peek->exit_bytes.words, 5, bytes + strs[peek->str].offset);
  }
  size_t num_places = ink_single_walk_places(parts->insns, counts.units);
  size_t num_strs = counts.strs;
  size_t num_bytes = counts.bytes;
  const ink_insn_t* insns = (const ink_insn_t*)(const void*)(block + bound->insns_at);
  ink_prefilter_fields_optional_t literal = {.present = false};
  if (counts.units == 2 && ink_insn_op(&insns[0]) == INK_OP_STR && nk_parse_result_num_capture_groups(result) == 0) {
    uint32_t str = ink_insn_slot(&insns[0], INK_ARG_STR_STR);
    ink_u8_array_t view = {.items = bytes, .len = num_bytes, .cap = num_bytes};
    literal = ink_prefilter_of_string(&view, strs[str].offset, strs[str].len, str, enc);
  }
  ink_prefilter_t pf = literal.present ? prefilter_of(&literal.value)
                                       : single_walk_prefilter(walked.facts, strs, bytes, &num_strs, &num_bytes);

  ink_program_body_counts_t fitted = {
    .num_insns = counts.units,
    .num_strs = num_strs,
    .num_bytes = num_bytes,
    .num_sets = counts.sets,
    .num_ranges = counts.ranges / 2,
    .prefilter_kind = pf.kind,
    .has_head = (pf.flags & INK_PREFILTER_HEAD) != 0,
    .entries_in_head = (pf.flags & INK_PREFILTER_HEAD) != 0,
    .head_offset = (pf.flags & INK_PREFILTER_HEAD) != 0 ? strs[pf.head].offset : 0,
  };
  ink_program_body_layout_t layout;
  bool laid_out = ink_program_body_layout(enc, &fitted, &layout);
  INK_ASSERT(laid_out && layout.size <= bound->size);
  (void)laid_out;
  // The arrays are in the same order in both, each no further than in `bound`.
  move_array(block, layout.insns_at, bound->insns_at, counts.units * sizeof(ink_insn_t));
  move_array(block, layout.strs_at, bound->strs_at, num_strs * sizeof(ink_str_t));
  move_array(block, layout.ranges_at, bound->ranges_at, counts.ranges * sizeof(uint32_t));
  move_array(block, layout.bytes_at, bound->bytes_at, num_bytes);
  // The sets are at the same place in both layouts, and `parts` may be in the block after `layout.size`.
  ink_code_set_t* sets = (ink_code_set_t*)(void*)(block + layout.sets_at);
  size_t start = 0;
  for (size_t i = 0; i < counts.sets; i++) {
    size_t end = parts->set_ends->items[i];
    sets[i].num_ranges = (end - start) / 2;
    start = end;
  }
  if (layout.size < block_size) {
    uint8_t* fitted_block = NARAKU_XREALLOC_SIZED(block, layout.size, block_size);
    if (fitted_block == NULL) {
      NARAKU_XFREE_SIZED(block, block_size);
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    block = fitted_block;
  }
  ink_program_body_t* body = ink_program_body_init(block, enc, &layout);
  body->num_captures = nk_parse_result_num_capture_groups(result);
  body->prefilter = pf;
  body->fast_compile = true;
  const uint32_t* ranges = (const uint32_t*)(const void*)(block + layout.ranges_at);
  for (size_t i = 0; i < counts.sets; i++) {
    body->sets[i].ranges = ranges;
    ranges += 2 * body->sets[i].num_ranges;
  }
  nk_error_t err = ink_program_body_finish(body, &layout, true, num_places);
  if (err != NK_SUCCESS) {
    return err;
  }
  nk_match_limits_t match_limits = match_limits_of(result, options);
  nk_match_options_t match_options = match_options_of(result, options);
  return ink_program_of_body(
    body,
    nk_parse_result_limits(result),
    &match_limits,
    &match_options,
    true,
    options->program_tail_size,
    out_program
  );
}

#define WORK_ALIGN 8

static size_t work_size(size_t n, size_t size) {
  return (n * size + WORK_ALIGN - 1) / WORK_ALIGN * WORK_ALIGN;
}

static nk_error_t single_walk_warnings(
  const ink_single_walk_warning_array_t* warnings,
  size_t num_warnings,
  nk_parser_warning_t** out_warnings,
  size_t* out_num_warnings
) {
  *out_warnings = NULL;
  *out_num_warnings = 0;
  if (num_warnings == 0) {
    return NK_SUCCESS;
  }
  nk_parser_warning_t* made = NARAKU_XMALLOC(num_warnings * sizeof(nk_parser_warning_t));
  if (made == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  for (size_t k = 0; k < num_warnings; k++) {
    made[k] = (nk_parser_warning_t){
      .warning = NK_WARN_DUPLICATE_RANGE_IN_CHAR_CLASS,
      .offset = warnings->items[k].span_offset,
      .length = warnings->items[k].span_length,
    };
  }
  *out_warnings = made;
  *out_num_warnings = num_warnings;
  return NK_SUCCESS;
}

nk_error_t ink_single_walk_program(
  const nk_parse_result_t* result,
  const nk_encoding_t* enc,
  const ink_compile_options_t* options,
  nk_parser_warning_t** out_warnings,
  size_t* out_num_warnings,
  bool* out_untaken,
  nk_program_t** out_program
) {
  *out_program = NULL;
  if (out_untaken != NULL) {
    *out_untaken = false;
  }
  const ink_flat_node_t* node_items;
  size_t num_nodes;
  const ink_flat_class_expr_t* expr_items;
  size_t num_exprs;
  nk_error_t err = ink_parse_result_flat_nodes(result, &node_items, &num_nodes);
  if (err == NK_SUCCESS) {
    err = ink_parse_result_flat_class_exprs(result, &expr_items, &num_exprs);
  }
  if (err != NK_SUCCESS) {
    return err;
  }
  ink_flat_node_array_t nodes = {.items = (ink_flat_node_t*)node_items, .len = num_nodes, .cap = num_nodes};
  ink_flat_class_expr_array_t exprs = {.items = (ink_flat_class_expr_t*)expr_items, .len = num_exprs, .cap = num_exprs};
  ink_single_walk_bounds_t b = ink_single_walk_bounds(&nodes, &exprs);
  ink_program_body_layout_t bound;
  // Larger parts are an error of the other compile, which says where.
  if (
    !b.kinds || b.units > INK_IR_MAX_PARTS || b.strs + 1 > INK_IR_MAX_PARTS || b.sets > INK_IR_MAX_PARTS ||
    b.bytes > UINT32_MAX - INK_PEEK_TABLE_LEN
  ) {
    if (out_untaken != NULL) {
      *out_untaken = true;
    }
    return NK_SUCCESS;
  }
  ink_program_body_counts_t bound_counts = single_walk_counts(b.units, b.strs, b.bytes, b.sets, b.ranges);
  if (!ink_program_body_layout(enc, &bound_counts, &bound)) {
    return NK_SUCCESS;
  }
  size_t frames_size = work_size(b.frames, sizeof(ink_single_walk_frame_t));
  size_t class_frames_size = work_size(b.class_frames, sizeof(ink_single_walk_class_frame_t));
  size_t peeks_size = work_size(b.peeks, sizeof(ink_single_walk_peek_t));
  size_t warnings_size = work_size(b.warnings, sizeof(ink_single_walk_warning_t));
  size_t set_ends_size = work_size(b.sets, sizeof(size_t));
  size_t groups_size = work_size(b.groups, sizeof(ink_single_walk_group_t));
  size_t waiting_size = work_size(b.peeks, sizeof(ink_single_walk_waiting_t));
  size_t work_at = work_size(bound.size, 1);
  size_t size =
    work_at + frames_size + class_frames_size + peeks_size + warnings_size + set_ends_size + groups_size + waiting_size;
  uint8_t* block = NARAKU_XMALLOC(size);
  if (block == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  uint8_t* work = block + work_at;
  ink_single_walk_frame_array_t frames = {
    .items = (ink_single_walk_frame_t*)(void*)work,
    .len = b.frames,
    .cap = b.frames
  };
  uint8_t* at = work + frames_size;
  ink_single_walk_class_frame_array_t class_frames = {
    .items = (ink_single_walk_class_frame_t*)(void*)at,
    .len = b.class_frames,
    .cap = b.class_frames
  };
  at += class_frames_size;
  ink_single_walk_peek_array_t peeks = {.items = (ink_single_walk_peek_t*)(void*)at, .len = b.peeks, .cap = b.peeks};
  at += peeks_size;
  ink_single_walk_warning_array_t warnings = {
    .items = (ink_single_walk_warning_t*)(void*)at,
    .len = b.warnings,
    .cap = b.warnings
  };
  at += warnings_size;
  ink_usize_array_t set_ends = {.items = (size_t*)(void*)at, .len = b.sets, .cap = b.sets};
  at += set_ends_size;
  ink_single_walk_group_array_t groups = {
    .items = (ink_single_walk_group_t*)(void*)at,
    .len = b.groups,
    .cap = b.groups
  };
  at += groups_size;
  ink_single_walk_waiting_array_t waiting = {
    .items = (ink_single_walk_waiting_t*)(void*)at,
    .len = b.peeks,
    .cap = b.peeks
  };
  ink_insn_array_t insns = {.items = (ink_insn_t*)(void*)(block + bound.insns_at), .len = b.units, .cap = b.units};
  ink_str_array_t strs = {.items = (ink_str_t*)(void*)(block + bound.strs_at), .len = b.strs, .cap = b.strs};
  ink_u8_array_t bytes = {.items = block + bound.bytes_at, .len = b.bytes, .cap = b.bytes};
  ink_u32_array_t ranges = {.items = (uint32_t*)(void*)(block + bound.ranges_at), .len = b.ranges, .cap = b.ranges};
  ink_single_walk_parts_t parts = {
    .insns = &insns,
    .strs = &strs,
    .bytes = &bytes,
    .ranges = &ranges,
    .set_ends = &set_ends,
    .peeks = &peeks,
    .warnings = &warnings,
    .frames = &frames,
    .class_frames = &class_frames,
    .groups = &groups,
    .waiting = &waiting,
  };
  ink_single_walk_walked_optional_t walked = ink_single_walk_walk(&nodes, &exprs, &parts);
  if (!walked.present) {
    NARAKU_XFREE_SIZED(block, size);
    if (out_untaken != NULL) {
      *out_untaken = true;
    }
    return NK_SUCCESS;
  }
  err = out_warnings != NULL
          ? single_walk_warnings(&warnings, walked.value.counts.warnings, out_warnings, out_num_warnings)
          : NK_SUCCESS;
  if (err == NK_SUCCESS) {
    err = ink_single_walk_program_of_walk(result, enc, options, block, size, &bound, &parts, walked.value, out_program);
  } else {
    NARAKU_XFREE_SIZED(block, size);
  }
  if (err != NK_SUCCESS && out_warnings != NULL) {
    NARAKU_XFREE_SIZED(*out_warnings, *out_num_warnings * sizeof(nk_parser_warning_t));
    *out_warnings = NULL;
    *out_num_warnings = 0;
  }
  return err;
}
