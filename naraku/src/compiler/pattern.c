#include <naraku/engine.h>
#include <naraku/internal/allocator.h>
#include <naraku/internal/char_name.h>
#include <naraku/internal/compiler/compile.h>
#include <naraku/internal/compiler/generated.h>
#include <naraku/internal/syntax.h>

#include <stdlib.h>
#include <string.h>

struct nk_pattern {
  size_t source_len;
  // The encoding that the source is parsed in.
  const nk_encoding_t* source_enc;
  const nk_encoding_t* enc;
  bool fixed_encoding;
  nk_pattern_options_t options;
  nk_parser_warning_t* warnings;
  size_t num_warnings;
  nk_execution_settings_t execution_settings;
  bool class_set_complements;
  // The single-walk compile does not take the pattern in any encoding.
  bool single_walk_untaken;
  size_t num_captures;
  nk_group_name_t* names;
  size_t num_names;
  // The names sorted by their bytes, for the lookup.
  const nk_group_name_t** sorted_names;
  uint8_t* name_bytes;
  size_t name_bytes_len;
  uint32_t* group_nums;
  size_t num_group_nums;
  // Parsed from `source`; NULL after `nk_pattern_release_parse_result`.
  nk_parse_result_t* result;
  uint8_t source[];
};

static nk_error_t set_error(nk_parser_error_t* out_error, nk_error_t err, size_t offset, size_t length) {
  if (out_error != NULL) {
    *out_error = (nk_parser_error_t){.error = err, .offset = offset, .length = length};
  }
  return err;
}

static bool ascii_compatible(const nk_encoding_t* enc) {
  return (nk_scheme_info(enc->scheme)->flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
}

static bool group_names_in_ascii(const nk_parse_result_t* result) {
  size_t len;
  const nk_capture_entry_t* entries = nk_parse_result_capture_entries(result, &len);
  for (size_t i = 0; i < len; i++) {
    for (size_t k = 0; k < entries[i].name_bytes_len; k++) {
      if (entries[i].name_bytes[k] >= 0x80) {
        return false;
      }
    }
  }
  return true;
}

// Whether the characters that the pattern writes and the names of its groups
// are in ASCII, and US-ASCII has the properties that it names.
static bool ascii_only(
  const nk_parse_result_t* result,
  const ink_flat_node_array_t* nodes,
  const ink_flat_class_expr_array_t* exprs
) {
  if (!group_names_in_ascii(result)) {
    return false;
  }
  for (size_t i = 0; i < nodes->len; i++) {
    const ink_flat_node_t* node = &nodes->items[i];
    switch (node->type) {
      case NK_NODE_TYPE_LITERAL:
        for (size_t k = 0; k < node->buf_len; k++) {
          if (node->buf[k] >= 0x80) {
            return false;
          }
        }
        break;
      case NK_NODE_TYPE_CHAR_CLASS:
      case NK_NODE_TYPE_CHAR_NAME:
      case NK_NODE_TYPE_CHAR_PROP:
        for (size_t e = node->expr; e < exprs->items[node->expr].subtree_end; e++) {
          const ink_flat_class_expr_t* expr = &exprs->items[e];
          bool ascii = true;
          if (expr->type == NK_CLASS_EXPR_CODE) {
            ascii = expr->code < 0x80;
          } else if (expr->type == NK_CLASS_EXPR_CHAR_NAME) {
            ascii = node->charset_mode == NK_CHARSET_CONSISTENT && ink_char_name_in_ascii(expr->name, expr->name_len);
          } else if (expr->type == NK_CLASS_EXPR_CHAR_PROP) {
            nk_prop_name_t prop;
            ascii = nk_encoding_prop_name_lookup(
                      &nk_encoding_us_ascii,
                      node->charset_mode,
                      expr->name,
                      expr->name_len,
                      &prop
                    ) == NK_SUCCESS &&
                    (prop.kind == NK_PROP_NAME_CHAR || (ink_flat_node_has(node, INK_FLAT_NODE_FLAG_STRING_ESCAPES) &&
                                                        ink_flat_node_has(node, INK_FLAT_NODE_FLAG_CLASS_SETS)));
          }
          if (!ascii) {
            return false;
          }
        }
        break;
      default:
        break;
    }
  }
  return true;
}

// Whether a class or a property under `(*class_sets)` takes a complement, of
// which the class set of its program may find the strings.
static bool class_set_complements(const ink_flat_node_array_t* nodes, const ink_flat_class_expr_array_t* exprs) {
  for (size_t i = 0; i < nodes->len; i++) {
    const ink_flat_node_t* node = &nodes->items[i];
    if (
      !ink_flat_node_has(node, INK_FLAT_NODE_FLAG_CLASS_SETS) ||
      (node->type != NK_NODE_TYPE_CHAR_CLASS && node->type != NK_NODE_TYPE_CHAR_PROP)
    ) {
      continue;
    }
    for (size_t e = node->expr; e < exprs->items[node->expr].subtree_end; e++) {
      const ink_flat_class_expr_t* expr = &exprs->items[e];
      bool named = expr->type == NK_CLASS_EXPR_CHAR_TYPE || expr->type == NK_CLASS_EXPR_POSIX_BRACKET ||
                   expr->type == NK_CLASS_EXPR_CHAR_PROP;
      if (
        expr->type == NK_CLASS_EXPR_COMPLEMENT ||
        (named && !ink_flat_class_expr_has(expr, INK_FLAT_CLASS_EXPR_FLAG_IS_POSITIVE))
      ) {
        return true;
      }
    }
  }
  return false;
}

static nk_error_t
warnings_of(const ink_pattern_checks_warning_array_t* places, nk_parser_warning_t** out_warnings, size_t* out_len) {
  if (places->len == 0) {
    return NK_SUCCESS;
  }
  nk_parser_warning_t* warnings = NARAKU_XMALLOC(places->len * sizeof(nk_parser_warning_t));
  if (warnings == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  for (size_t i = 0; i < places->len; i++) {
    warnings[i] = (nk_parser_warning_t){
      .warning = places->items[i].warning,
      .offset = places->items[i].offset,
      .length = places->items[i].length,
    };
  }
  *out_warnings = warnings;
  *out_len = places->len;
  return NK_SUCCESS;
}

// What the full compile of a fast compile is made from.
typedef struct {
  const nk_encoding_t* source_enc;
  nk_pattern_options_t options;
  size_t source_len;
  uint8_t source[];
} full_compile_source_t;

static nk_error_t
full_compile(const void* source, const nk_encoding_t* enc, nk_encoding_cache_t* cache, ink_program_body_t** out);

static const ink_full_compile_ops_t full_compile_ops = {
  .compile = full_compile,
};

// In the tail of the program, which `compile_options_of` asks for.
static void with_full_compile_source(
  nk_program_t* prog,
  const uint8_t* source,
  size_t source_len,
  const nk_encoding_t* source_enc,
  const nk_pattern_options_t* options
) {
  if (prog == NULL || !prog->body->fast_compile) {
    return;
  }
  full_compile_source_t* full = ink_program_tail(prog);
  INK_ASSERT(full != NULL && prog->tail_size == sizeof(full_compile_source_t) + source_len);
  full->source_enc = source_enc;
  full->options = *options;
  full->options.parser_options.stack_base = 0;
  full->source_len = source_len;
  if (source_len > 0) {
    memcpy(full->source, source, source_len);
  }
  ink_program_set_full_compile_ops(prog, &full_compile_ops);
}

static ink_compile_options_t
compile_options_of(const nk_pattern_options_t* options, bool fast_compile, size_t source_len) {
  return (ink_compile_options_t){
    .optimize = true,
    .fast_compile = fast_compile,
    .max_linear_memo_keys_per_char = INK_LOWERING_DEFAULT_MAX_LINEAR_MEMO_KEYS_PER_CHAR,
    .match_limits = &options->match_limits,
    .match_options = &options->match_options,
    .no_backtrack = options->no_backtrack,
    .must_be_memoizable = options->must_be_memoizable,
    .program_tail_size = sizeof(full_compile_source_t) + source_len,
  };
}

static void set_compiler_error(const ink_compiler_t* compiler, nk_error_t err, nk_parser_error_t* out_error) {
  if (nk_error_category(err) == NK_ERROR_CATEGORY_PATTERN || err == compiler->error_code) {
    set_error(out_error, err, compiler->error_offset, compiler->error_length);
  }
}

static int compare_names(const void* a, const void* b) {
  const nk_group_name_t* x = *(const nk_group_name_t* const*)a;
  const nk_group_name_t* y = *(const nk_group_name_t* const*)b;
  size_t n = x->name_len < y->name_len ? x->name_len : y->name_len;
  int c = n == 0 ? 0 : memcmp(x->name, y->name, n);
  if (c != 0) {
    return c;
  }
  return x->name_len < y->name_len ? -1 : x->name_len > y->name_len ? 1 : 0;
}

static int compare_nums(const void* a, const void* b) {
  uint32_t x = *(const uint32_t*)a;
  uint32_t y = *(const uint32_t*)b;
  return x < y ? -1 : x > y ? 1 : 0;
}

static void free_names(nk_pattern_t* pattern) {
  NARAKU_XFREE_SIZED(pattern->names, pattern->num_names * sizeof(nk_group_name_t));
  NARAKU_XFREE_SIZED(pattern->sorted_names, pattern->num_names * sizeof(nk_group_name_t*));
  NARAKU_XFREE_SIZED(pattern->name_bytes, pattern->name_bytes_len);
  NARAKU_XFREE_SIZED(pattern->group_nums, pattern->num_group_nums * sizeof(uint32_t));
}

static nk_error_t names_of(const nk_parse_result_t* result, nk_pattern_t* pattern) {
  size_t n;
  const nk_capture_entry_t* entries = nk_parse_result_capture_entries(result, &n);
  if (!nk_parse_result_has_named_captures(result) || n == 0) {
    return NK_SUCCESS;
  }
  for (size_t i = 0; i < n; i++) {
    const nk_capture_entry_t* entry = &entries[i];
    pattern->name_bytes_len += entry->name_bytes_len;
    pattern->num_group_nums += entry->capture_nums_len;
  }
  pattern->num_names = n;
  pattern->names = NARAKU_XMALLOC(n * sizeof(nk_group_name_t));
  pattern->sorted_names = NARAKU_XMALLOC(n * sizeof(nk_group_name_t*));
  pattern->name_bytes = pattern->name_bytes_len > 0 ? NARAKU_XMALLOC(pattern->name_bytes_len) : NULL;
  pattern->group_nums = pattern->num_group_nums > 0 ? NARAKU_XMALLOC(pattern->num_group_nums * sizeof(uint32_t)) : NULL;
  if (
    pattern->names == NULL || pattern->sorted_names == NULL ||
    (pattern->name_bytes_len > 0 && pattern->name_bytes == NULL) ||
    (pattern->num_group_nums > 0 && pattern->group_nums == NULL)
  ) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  uint8_t* bytes = pattern->name_bytes;
  uint32_t* nums = pattern->group_nums;
  for (size_t i = 0; i < n; i++) {
    const nk_capture_entry_t* entry = &entries[i];
    size_t len = entry->name_bytes_len;
    if (len > 0) {
      memcpy(bytes, entry->name_bytes, len);
    }
    if (entry->capture_nums_len > 0) {
      memcpy(nums, entry->capture_nums, entry->capture_nums_len * sizeof(uint32_t));
      qsort(nums, entry->capture_nums_len, sizeof(uint32_t), compare_nums);
    }
    pattern->names[i] =
      (nk_group_name_t){.name = bytes, .name_len = len, .group_nums = nums, .num_groups = entry->capture_nums_len};
    pattern->sorted_names[i] = &pattern->names[i];
    bytes += len;
    nums += entry->capture_nums_len;
  }
  qsort(pattern->sorted_names, n, sizeof(nk_group_name_t*), compare_names);
  return NK_SUCCESS;
}

// A pattern of the source alone, whose other fields are zero.
static nk_pattern_t* pattern_alloc(const uint8_t* source, size_t source_len) {
  if (source_len > SIZE_MAX - sizeof(nk_pattern_t)) {
    return NULL;
  }
  nk_pattern_t* pattern = NARAKU_XMALLOC(sizeof(nk_pattern_t) + source_len);
  if (pattern == NULL) {
    return NULL;
  }
  memset(pattern, 0, sizeof(*pattern));
  pattern->source_len = source_len;
  if (source_len > 0) {
    memcpy(pattern->source, source, source_len);
  }
  return pattern;
}

// The warnings of the parser, and then `more`.
static nk_error_t pattern_fill(
  nk_pattern_t* pattern,
  const nk_parse_result_t* result,
  nk_pattern_options_t options,
  const nk_parser_warning_t* more,
  size_t num_more
) {
  size_t num_parser_warnings;
  const nk_parser_warning_t* warnings = nk_parse_result_warnings(result, &num_parser_warnings);
  size_t num_warnings = num_parser_warnings + num_more;
  if (num_warnings > 0) {
    pattern->warnings = NARAKU_XMALLOC(num_warnings * sizeof(nk_parser_warning_t));
    if (pattern->warnings == NULL) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    pattern->num_warnings = num_warnings;
    if (num_parser_warnings > 0) {
      memcpy(pattern->warnings, warnings, num_parser_warnings * sizeof(nk_parser_warning_t));
    }
    if (num_more > 0) {
      memcpy(pattern->warnings + num_parser_warnings, more, num_more * sizeof(nk_parser_warning_t));
    }
  }
  nk_error_t err = names_of(result, pattern);
  if (err != NK_SUCCESS) {
    return err;
  }
  pattern->source_enc = ink_parse_result_encoding(result);
  pattern->options = options;
  // The stack base of the caller is not where the source is parsed again.
  pattern->options.parser_options.stack_base = 0;
  pattern->execution_settings = *nk_parse_result_execution_settings(result);
  pattern->num_captures = nk_parse_result_num_capture_groups(result);
  return NK_SUCCESS;
}

typedef struct {
  const nk_parse_result_t* result;
  const nk_encoding_t* enc;
  nk_encoding_cache_t* encoding_cache;
  bool fixed;
  ink_flat_node_array_t* nodes;
  ink_flat_class_expr_array_t* exprs;
  ink_pattern_checks_warning_array_t* warnings;
} checked_t;

static void check_flat_nodes(ink_compiler_t* compiler, void* context) {
  checked_t* checked = context;
  ink_flat_nodes_of(compiler, &compiler->arenas[0], checked->result, &checked->nodes, &checked->exprs);
  if (!checked->fixed) {
    checked->fixed = !ascii_only(checked->result, checked->nodes, checked->exprs);
  }
  const nk_encoding_t* enc = checked->fixed ? checked->enc : &nk_encoding_us_ascii;
  checked->warnings = ink_pipeline_check(
    compiler,
    &compiler->arenas[0],
    checked->nodes,
    checked->exprs,
    enc,
    checked->encoding_cache,
    true
  );
}

typedef struct {
  const nk_parse_result_t* result;
  const nk_encoding_t* enc;
  nk_encoding_cache_t* encoding_cache;
  const ink_compile_options_t* options;
  nk_program_t* program;
} compiled_t;

static void compile_flat_nodes(ink_compiler_t* compiler, void* context) {
  compiled_t* compiled = context;
  ink_flat_node_array_t* nodes;
  ink_flat_class_expr_array_t* exprs;
  ink_flat_nodes_of(compiler, &compiler->arenas[0], compiled->result, &nodes, &exprs);
  compiled->program = ink_program_of_flat_nodes(
    compiler,
    compiled->result,
    nodes,
    exprs,
    compiled->enc,
    compiled->encoding_cache,
    compiled->options
  );
}

// The pattern of `program`, of the single-walk compile, which takes the
// warnings.
static nk_error_t single_walk_pattern(
  nk_pattern_t* pattern,
  const nk_parse_result_t* result,
  const nk_encoding_t* enc,
  bool fixed,
  nk_pattern_options_t options,
  nk_parser_warning_t* warnings,
  size_t num_warnings,
  nk_program_t* program
) {
  const ink_flat_node_t* node_items;
  size_t num_nodes;
  const ink_flat_class_expr_t* expr_items;
  size_t num_exprs;
  nk_error_t err = ink_parse_result_flat_nodes(result, &node_items, &num_nodes);
  if (err == NK_SUCCESS) {
    err = ink_parse_result_flat_class_exprs(result, &expr_items, &num_exprs);
  }
  if (err == NK_SUCCESS) {
    err = pattern_fill(pattern, result, options, warnings, num_warnings);
  }
  NARAKU_XFREE_SIZED(warnings, num_warnings * sizeof(nk_parser_warning_t));
  if (err != NK_SUCCESS) {
    return err;
  }
  ink_flat_node_array_t nodes = {.items = (ink_flat_node_t*)node_items, .len = num_nodes, .cap = num_nodes};
  ink_flat_class_expr_array_t exprs = {.items = (ink_flat_class_expr_t*)expr_items, .len = num_exprs, .cap = num_exprs};
  fixed = fixed || !ascii_only(result, &nodes, &exprs);
  pattern->enc = fixed ? enc : &nk_encoding_us_ascii;
  pattern->fixed_encoding = fixed;
  pattern->class_set_complements = class_set_complements(&nodes, &exprs);
  with_full_compile_source(program, pattern->source, pattern->source_len, pattern->source_enc, &options);
  return NK_SUCCESS;
}

// Parses and checks the source of `pattern` into it, in `*inout_enc`, which
// becomes the encoding that an escape promoted the pattern to.
static nk_error_t parse_and_check(
  nk_pattern_t* pattern,
  const nk_encoding_t** inout_enc,
  nk_pattern_options_t options,
  nk_encoding_cache_t* encoding_cache,
  nk_parser_error_t* out_error,
  nk_program_t** out_single_walk_program
) {
  const uint8_t* source = pattern->source;
  const uint8_t* source_end = source + pattern->source_len;
  const nk_encoding_t* enc = *inout_enc;
  nk_parser_error_t error = {.error = NK_SUCCESS};
  bool fixed = options.fixed_encoding || !ascii_compatible(enc);
  nk_error_t err = nk_parse(source, pattern->source_len, enc, options.parser_options, &error, &pattern->result);
  if (!options.fixed_encoding && !options.no_encoding && err != NK_SUCCESS) {
    nk_parse_light_encoding_t promoted;
    nk_error_t promote_err =
      ink_promoted_encoding(source, source_end, enc->scheme, err, options.parser_options, NULL, &promoted);
    if (promote_err != NK_SUCCESS) {
      return promote_err;
    }
    if (promoted != NK_PARSE_LIGHT_ENCODING_GIVEN) {
      nk_parse_result_free(pattern->result);
      pattern->result = NULL;
      enc = promoted == NK_PARSE_LIGHT_ENCODING_UTF_8 ? &nk_encoding_utf_8 : &nk_encoding_ascii_8bit;
      *inout_enc = enc;
      fixed = true;
      error = (nk_parser_error_t){.error = NK_SUCCESS};
      err = nk_parse(source, pattern->source_len, enc, options.parser_options, &error, &pattern->result);
    }
  }
  if (err != NK_SUCCESS) {
    if (out_error != NULL) {
      *out_error = error;
    }
    return err;
  }
  const nk_parse_result_t* result = pattern->result;
  if (out_single_walk_program != NULL) {
    ink_compile_options_t compile_options = compile_options_of(&options, true, pattern->source_len);
    ink_pipeline_settings_t settings = ink_compile_settings_of(result, &compile_options);
    if (ink_single_walk_allowed(&settings, enc)) {
      nk_parser_warning_t* warnings;
      size_t num_warnings;
      err = ink_single_walk_program(
        result,
        enc,
        &compile_options,
        &warnings,
        &num_warnings,
        &pattern->single_walk_untaken,
        out_single_walk_program
      );
      if (err != NK_SUCCESS) {
        return err;
      }
      if (*out_single_walk_program != NULL) {
        err =
          single_walk_pattern(pattern, result, enc, fixed, options, warnings, num_warnings, *out_single_walk_program);
        if (err != NK_SUCCESS) {
          nk_program_free(*out_single_walk_program);
          *out_single_walk_program = NULL;
        }
        return err;
      }
    }
  }
  ink_compiler_t compiler;
  ink_compiler_init(&compiler, nk_parse_result_limits(result)->max_parse_arena_size);
  checked_t checked = {
    .result = result,
    .enc = enc,
    .encoding_cache = encoding_cache,
    .fixed = fixed,
  };
  err = ink_compiler_run(&compiler, check_flat_nodes, &checked);
  nk_parser_warning_t* warnings = NULL;
  size_t num_warnings = 0;
  if (err == NK_SUCCESS) {
    err = warnings_of(checked.warnings, &warnings, &num_warnings);
  }
  if (err == NK_SUCCESS) {
    err = pattern_fill(pattern, result, options, warnings, num_warnings);
  }
  NARAKU_XFREE_SIZED(warnings, num_warnings * sizeof(nk_parser_warning_t));
  if (err == NK_SUCCESS) {
    pattern->enc = checked.fixed ? enc : &nk_encoding_us_ascii;
    pattern->fixed_encoding = checked.fixed;
    pattern->class_set_complements = class_set_complements(checked.nodes, checked.exprs);
  } else {
    set_compiler_error(&compiler, err, out_error);
  }
  ink_compiler_free(&compiler);
  return err;
}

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
) {
  *out_pattern = NULL;
  if (out_single_walk_program != NULL) {
    *out_single_walk_program = NULL;
  }
  if (out_result != NULL) {
    *out_result = NULL;
  }
  set_error(out_error, NK_SUCCESS, 0, 0);
  nk_pattern_t* pattern = pattern_alloc(source, source_len);
  nk_error_t err = pattern == NULL
                     ? NK_ERR_MEMORY_ALLOCATION_FAILED
                     : parse_and_check(pattern, &enc, options, encoding_cache, out_error, out_single_walk_program);
  if (err == NK_SUCCESS) {
    *out_pattern = pattern;
    return NK_SUCCESS;
  }
  nk_pattern_free(pattern);
  if (out_result != NULL) {
    // The result of the pattern points into its copy of the source, which is freed with it.
    nk_parse(source, source_len, enc, options.parser_options, NULL, out_result);
  }
  return err;
}

nk_error_t nk_pattern_new(
  const uint8_t* source,
  size_t source_len,
  const nk_encoding_t* enc,
  nk_pattern_options_t options,
  nk_encoding_cache_t* encoding_cache,
  nk_parser_error_t* out_error,
  nk_pattern_t** out_pattern,
  nk_program_t** out_single_walk_program
) {
  nk_encoding_cache_t* own = encoding_cache == NULL ? nk_encoding_cache_new() : NULL;
  if (encoding_cache == NULL && own == NULL) {
    *out_pattern = NULL;
    if (out_single_walk_program != NULL) {
      *out_single_walk_program = NULL;
    }
    set_error(out_error, NK_SUCCESS, 0, 0);
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  nk_error_t err = ink_pattern_new(
    source,
    source_len,
    enc,
    options,
    encoding_cache != NULL ? encoding_cache : own,
    out_error,
    out_pattern,
    out_single_walk_program,
    NULL
  );
  nk_encoding_cache_free(own);
  return err;
}

nk_error_t ink_pattern_copy(
  const nk_pattern_t* pattern,
  nk_encoding_cache_t* encoding_cache,
  nk_pattern_t** out_pattern,
  nk_program_t** out_single_walk_program
) {
  nk_error_t err = nk_pattern_new(
    pattern->source,
    pattern->source_len,
    pattern->source_enc,
    pattern->options,
    encoding_cache,
    NULL,
    out_pattern,
    out_single_walk_program
  );
  if (err == NK_SUCCESS) {
    (*out_pattern)->enc = pattern->enc;
    (*out_pattern)->fixed_encoding = pattern->fixed_encoding;
  }
  return err;
}

void nk_pattern_free(nk_pattern_t* pattern) {
  if (pattern == NULL) {
    return;
  }
  free_names(pattern);
  NARAKU_XFREE_SIZED(pattern->warnings, pattern->num_warnings * sizeof(nk_parser_warning_t));
  nk_parse_result_free(pattern->result);
  NARAKU_XFREE_SIZED(pattern, sizeof(nk_pattern_t) + pattern->source_len);
}

void nk_pattern_release_parse_result(nk_pattern_t* pattern) {
  nk_parse_result_free(pattern->result);
  pattern->result = NULL;
}

const nk_parser_warning_t* nk_pattern_warnings(const nk_pattern_t* pattern, size_t* out_len) {
  *out_len = pattern->num_warnings;
  return pattern->warnings;
}

const nk_execution_settings_t* nk_pattern_execution_settings(const nk_pattern_t* pattern) {
  return &pattern->execution_settings;
}

const nk_encoding_t* nk_pattern_encoding(const nk_pattern_t* pattern) {
  return pattern->enc;
}

bool nk_pattern_fixed_encoding(const nk_pattern_t* pattern) {
  return pattern->fixed_encoding;
}

bool nk_pattern_may_have_program_errors(const nk_pattern_t* pattern) {
  nk_execution_setting_t switches = NK_EXECUTION_SETTING_NO_BACKTRACK | NK_EXECUTION_SETTING_MUST_BE_MEMOIZABLE;
  return pattern->options.no_backtrack || pattern->options.must_be_memoizable ||
         (pattern->execution_settings.specified & switches) != 0 || pattern->class_set_complements;
}

nk_error_t nk_pattern_matching_encoding(
  const nk_pattern_t* pattern,
  const nk_encoding_t* str_enc,
  bool ascii_only,
  const nk_encoding_t** out_enc
) {
  if (str_enc == pattern->enc || (!pattern->fixed_encoding && ascii_compatible(str_enc))) {
    *out_enc = str_enc;
    return NK_SUCCESS;
  }
  if (ascii_compatible(pattern->enc) && ascii_compatible(str_enc) && ascii_only) {
    *out_enc = pattern->enc;
    return NK_SUCCESS;
  }
  *out_enc = NULL;
  return NK_ERR_INCOMPATIBLE_ENCODING;
}

size_t nk_pattern_num_captures(const nk_pattern_t* pattern) {
  return pattern->num_captures;
}

const nk_group_name_t* nk_pattern_group_names(const nk_pattern_t* pattern, size_t* out_len) {
  *out_len = pattern->num_names;
  return pattern->names;
}

uint32_t
nk_pattern_group_number(const nk_pattern_t* pattern, const uint8_t* name, size_t name_len, const nk_match_t* match) {
  nk_group_name_t key = {.name = name, .name_len = name_len};
  const nk_group_name_t* key_ptr = &key;
  const nk_group_name_t* const* found =
    pattern->num_names == 0
      ? NULL
      : bsearch(&key_ptr, pattern->sorted_names, pattern->num_names, sizeof(nk_group_name_t*), compare_names);
  if (found == NULL) {
    return 0;
  }
  const nk_group_name_t* entry = *found;
  if (entry->num_groups == 0) {
    return 0;
  }
  if (match != NULL) {
    for (size_t i = entry->num_groups; i-- > 0;) {
      if (match->captures[entry->group_nums[i]].begin != NK_UNSET) {
        return entry->group_nums[i];
      }
    }
  }
  return entry->group_nums[entry->num_groups - 1];
}

// A fast compile keeps what makes its full compile, of which `result` is the parse.
static nk_error_t program_of_result(
  const nk_parse_result_t* result,
  const uint8_t* source,
  size_t source_len,
  const nk_encoding_t* source_enc,
  const nk_pattern_options_t* pattern_options,
  const nk_encoding_t* enc,
  nk_encoding_cache_t* encoding_cache,
  bool fast_compile,
  bool single_walk_untaken,
  nk_parser_error_t* out_error,
  nk_program_t** out_program
) {
  *out_program = NULL;
  ink_compile_options_t options = compile_options_of(pattern_options, fast_compile, source_len);
  ink_pipeline_settings_t settings = ink_compile_settings_of(result, &options);
  compiled_t compiled = {
    .result = result,
    .enc = enc,
    .encoding_cache = encoding_cache,
    .options = &options,
  };
  nk_error_t err = NK_SUCCESS;
  if (!single_walk_untaken && ink_single_walk_allowed(&settings, enc)) {
    err = ink_single_walk_program(result, enc, &options, NULL, NULL, NULL, &compiled.program);
  }
  if (err == NK_SUCCESS && compiled.program == NULL) {
    ink_compiler_t compiler;
    ink_compiler_init(&compiler, nk_parse_result_limits(result)->max_parse_arena_size);
    err = ink_compiler_run(&compiler, compile_flat_nodes, &compiled);
    set_compiler_error(&compiler, err, out_error);
    ink_compiler_free(&compiler);
  }
  if (err == NK_SUCCESS) {
    with_full_compile_source(compiled.program, source, source_len, source_enc, pattern_options);
    *out_program = compiled.program;
  }
  return err;
}

static nk_error_t program_of_source(
  const uint8_t* source,
  size_t source_len,
  const nk_encoding_t* source_enc,
  const nk_pattern_options_t* pattern_options,
  const nk_encoding_t* enc,
  nk_encoding_cache_t* encoding_cache,
  bool fast_compile,
  bool single_walk_untaken,
  nk_parser_error_t* out_error,
  nk_program_t** out_program
) {
  *out_program = NULL;
  nk_parse_result_t* result = NULL;
  nk_error_t err = nk_parse(source, source_len, source_enc, pattern_options->parser_options, out_error, &result);
  if (err == NK_SUCCESS) {
    err = program_of_result(
      result,
      source,
      source_len,
      source_enc,
      pattern_options,
      enc,
      encoding_cache,
      fast_compile,
      single_walk_untaken,
      out_error,
      out_program
    );
  }
  nk_parse_result_free(result);
  return err;
}

static nk_error_t
full_compile(const void* source, const nk_encoding_t* enc, nk_encoding_cache_t* cache, ink_program_body_t** out) {
  const full_compile_source_t* full = source;
  nk_program_t* prog;
  nk_error_t err = program_of_source(
    full->source,
    full->source_len,
    full->source_enc,
    &full->options,
    enc,
    cache,
    false,
    false,
    NULL,
    &prog
  );
  *out = err == NK_SUCCESS ? ink_program_release_body(prog) : NULL;
  return err;
}

static nk_error_t program_new(
  const nk_pattern_t* pattern,
  const nk_encoding_t* enc,
  nk_encoding_cache_t* encoding_cache,
  bool fast_compile,
  nk_parser_error_t* out_error,
  nk_program_t** out_program
) {
  set_error(out_error, NK_SUCCESS, 0, 0);
  nk_encoding_cache_t* own = encoding_cache == NULL ? nk_encoding_cache_new() : NULL;
  if (encoding_cache == NULL && own == NULL) {
    *out_program = NULL;
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  nk_encoding_cache_t* cache = encoding_cache != NULL ? encoding_cache : own;
  nk_error_t err = pattern->result != NULL ? program_of_result(
                                               pattern->result,
                                               pattern->source,
                                               pattern->source_len,
                                               pattern->source_enc,
                                               &pattern->options,
                                               enc,
                                               cache,
                                               fast_compile,
                                               pattern->single_walk_untaken,
                                               out_error,
                                               out_program
                                             )
                                           : program_of_source(
                                               pattern->source,
                                               pattern->source_len,
                                               pattern->source_enc,
                                               &pattern->options,
                                               enc,
                                               cache,
                                               fast_compile,
                                               pattern->single_walk_untaken,
                                               out_error,
                                               out_program
                                             );
  nk_encoding_cache_free(own);
  return err;
}

nk_error_t nk_program_new(
  const nk_pattern_t* pattern,
  const nk_encoding_t* enc,
  nk_encoding_cache_t* encoding_cache,
  nk_parser_error_t* out_error,
  nk_program_t** out_program
) {
  return program_new(pattern, enc, encoding_cache, true, out_error, out_program);
}

nk_error_t ink_program_full_compile(
  const nk_pattern_t* pattern,
  const nk_encoding_t* enc,
  nk_encoding_cache_t* encoding_cache,
  nk_parser_error_t* out_error,
  nk_program_t** out_program
) {
  return program_new(pattern, enc, encoding_cache, false, out_error, out_program);
}
