/**
 * @file naraku/internal/compiler/compile.h
 */

#ifndef NARAKU_INTERNAL_COMPILER_COMPILE_H
#define NARAKU_INTERNAL_COMPILER_COMPILE_H

#include <naraku/error.h>
#include <naraku/internal/compiler/generated.h>
#include <naraku/internal/engine/engine.h>
#include <naraku/limits.h>
#include <naraku/match_options.h>
#include <naraku/syntax.h>

/** The flat nodes of a parse result without an error, in arrays of `arena` that share their items. */
void ink_flat_nodes_of(
  ink_compiler_t* compiler,
  ink_arena_t* arena,
  const nk_parse_result_t* result,
  ink_flat_node_array_t** out_nodes,
  ink_flat_class_expr_array_t** out_exprs
);

/** The options of `Naraku::Compiler.new`. */
typedef struct {
  bool optimize;
  bool fast_compile;
  uint64_t max_linear_memo_keys_per_char;
  /** Those of the host, which the settings at the head of the pattern tighten; NULL for the defaults. */
  const nk_match_limits_t* match_limits;
  const nk_match_options_t* match_options;
  bool no_backtrack;
  bool must_be_memoizable;
  /** The bytes after the program of a fast compile, for the source of its full compile. */
  size_t program_tail_size;
} ink_compile_options_t;

/**
 * Whether the single-walk compile may take a pattern of `settings` in
 * `enc`.
 */
bool ink_single_walk_allowed(const ink_pipeline_settings_t* settings, const nk_encoding_t* enc);

/**
 * The program of the single-walk compile of `result`, as `ink_program_of`,
 * and the warnings of its checks if `out_warnings` is not NULL;
 * `*out_program` is NULL if the single-walk compile does not take the
 * pattern, and then `*out_untaken` (if `out_untaken` is not NULL) is whether
 * it takes it in no encoding.
 */
nk_error_t ink_single_walk_program(
  const nk_parse_result_t* result,
  const nk_encoding_t* enc,
  const ink_compile_options_t* options,
  nk_parser_warning_t** out_warnings,
  size_t* out_num_warnings,
  bool* out_untaken,
  nk_program_t** out_program
);

/**
 * The program of `walked`, of the walk in `parts`, whose arrays of the program
 * are in `block`, of `block_size` bytes, where `bound` places them; takes `block`.
 */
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
);

/** The program of `lowering`, whose arrays are copied into its block. */
nk_error_t ink_program_of_lowering(
  const nk_parse_result_t* result,
  const nk_encoding_t* enc,
  const ink_compile_options_t* options,
  bool no_backtrack,
  const ink_lowering_t* lowering,
  nk_program_t** out
);

/** As `ink_program_of_lowering`, of a fast compile without the IR. */
nk_error_t ink_program_of_tree_lowering(
  const nk_parse_result_t* result,
  const nk_encoding_t* enc,
  const ink_compile_options_t* options,
  const ink_tree_lowering_t* lowering,
  nk_program_t** out
);

/** The settings of the compile of `result` with `options`. */
ink_pipeline_settings_t ink_compile_settings_of(const nk_parse_result_t* result, const ink_compile_options_t* options);

/**
 * The program of the flat nodes of `result`, in the first of the arenas of
 * `compiler`, after `Pipeline.check`; the arenas are freed. The caller frees
 * the program with `nk_program_free`.
 */
nk_program_t* ink_program_of_flat_nodes(
  ink_compiler_t* compiler,
  const nk_parse_result_t* result,
  ink_flat_node_array_t* nodes,
  ink_flat_class_expr_array_t* exprs,
  const nk_encoding_t* enc,
  nk_encoding_cache_t* encoding_cache,
  const ink_compile_options_t* options
);

/**
 * `Pipeline.check` in `enc` and the program of the parse result, in
 * `ink_compiler_run`.
 */
nk_error_t ink_program_of(
  ink_compiler_t* compiler,
  const nk_parse_result_t* result,
  const nk_encoding_t* enc,
  nk_encoding_cache_t* encoding_cache,
  const ink_compile_options_t* options,
  nk_program_t** out_prog
);

/**
 * As `nk_pattern_new`; on an error, `*out_result` (if `out_result` is not NULL)
 * is the parse of `source`, which may be NULL, and the caller frees it.
 */
nk_error_t ink_pattern_new(
  const uint8_t* source,
  size_t source_len,
  const nk_encoding_t* enc,
  nk_pattern_options_t options,
  nk_encoding_cache_t* encoding_cache,
  nk_parser_error_t* out_error,
  nk_pattern_t** out_pattern,
  nk_program_t** out_single_walk_program,
  nk_parse_result_t** out_result
);

/**
 * As `nk_program_new`, the full compile that a fast compile of
 * `nk_program_new` upgrades to, without the fast compile.
 */
nk_error_t ink_program_full_compile(
  const nk_pattern_t* pattern,
  const nk_encoding_t* enc,
  nk_encoding_cache_t* encoding_cache,
  nk_parser_error_t* out_error,
  nk_program_t** out_program
);

/** The pattern made again from its source, as `nk_pattern_new`. */
nk_error_t ink_pattern_copy(
  const nk_pattern_t* pattern,
  nk_encoding_cache_t* encoding_cache,
  nk_pattern_t** out_pattern,
  nk_program_t** out_single_walk_program
);

#endif  // NARAKU_INTERNAL_COMPILER_COMPILE_H
