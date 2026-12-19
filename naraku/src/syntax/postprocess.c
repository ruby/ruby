#include <naraku/syntax.h>
#include <naraku/internal/allocator.h>
#include <naraku/internal/arena.h>
#include <naraku/internal/syntax.h>

#include <stdint.h>
#include <string.h>

struct nk_parse_result {
  const nk_encoding_t* enc;
  const uint8_t* pattern_bytes;
  const uint8_t* pattern_bytes_end;
  nk_pattern_limits_t limits;
  nk_execution_settings_t execution_settings;
  uint32_t num_capture_groups;
  bool has_named_captures;
  const nk_parser_warning_t* warnings;
  size_t warnings_len;
  const nk_capture_entry_t* capture_entries;
  size_t capture_entries_len;
  // NULL after an error in parsing.
  const ink_flat_node_t* flat_nodes;
  const ink_flat_node_ast_t* flat_node_asts;
  size_t flat_nodes_len;
  const ink_flat_class_expr_t* flat_class_exprs;
  size_t flat_class_exprs_len;
  // What the fields above point to, but the pattern; the result is at the head of `flat_block` if it is not NULL.
  void* flat_block;
  size_t flat_block_size;
  void* data;
  size_t data_size;
};

static inline ink_pbuf_t view_of(const uint8_t* bytes, size_t len) {
  return (ink_pbuf_t){.type = INK_PBUF_VIEW, .cap = 0, .bytes = bytes, .bytes_len = len};
}

static inline void set_error_span_from_node(ink_parser_t* parser, const ink_flat_node_t* node) {
  parser->error_bytes = parser->pattern_bytes_begin + node->span_offset;
  parser->error_bytes_end = parser->error_bytes + node->span_length;
}

// ==========================================================================
//
// Pre-order
//
// ==========================================================================

static inline size_t parse_node_start(const ink_parser_t* parser, size_t index) {
  return index + 1 - parser->nodes[index].flat.subtree_end;
}

static inline size_t parse_class_expr_start(const ink_parser_t* parser, size_t index) {
  return index + 1 - parser->class_exprs[index].flat.subtree_end;
}

static void
place_nodes(const ink_parser_t* parser, size_t* depths, ink_flat_node_t* out, ink_flat_node_ast_t* out_asts) {
  for (size_t i = parser->nodes_len; i-- > 0;) {
    size_t start = parse_node_start(parser, i);
    for (size_t child = i; child > start;) {
      child--;
      depths[child] = depths[i] + 1;
      child = parse_node_start(parser, child);
    }
    size_t at = start + depths[i];
    out[at] = parser->nodes[i].flat;
    out[at].subtree_end = at + parser->nodes[i].flat.subtree_end;
    out_asts[at] = parser->nodes[i].ast;
  }
}

static void place_class_exprs(const ink_parser_t* parser, size_t* depths, ink_flat_class_expr_t* out) {
  for (size_t i = parser->class_exprs_len; i-- > 0;) {
    size_t start = parse_class_expr_start(parser, i);
    for (size_t child = i; child > start;) {
      child--;
      depths[child] = depths[i] + 1;
      child = parse_class_expr_start(parser, child);
    }
    size_t at = start + depths[i];
    out[at] = parser->class_exprs[i].flat;
    out[at].subtree_end = at + parser->class_exprs[i].flat.subtree_end;
  }
}

// ==========================================================================
//
// Captures and references
//
// ==========================================================================

static nk_error_t set_capture_num(ink_parser_t* parser, ink_flat_node_t* nodes, ink_flat_node_ast_t* asts, size_t len) {
  if (!parser->has_named_captures) {
    return NK_SUCCESS;
  }

  uint32_t next_capture_num = 1;
  for (size_t i = 0; i < len; i++) {
    ink_flat_node_t* node = &nodes[i];
    if (node->type != NK_NODE_TYPE_CAPTURE) {
      continue;
    }
    if (!asts[i].has_name) {
      // An unnamed group does not capture in a pattern with named groups.
      node->type = NK_NODE_TYPE_GROUP;
      asts[i].has_flags = false;
      node->capture_num = 0;
      continue;
    }
    node->capture_num = next_capture_num;
    if (next_capture_num == UINT32_MAX) {
      return NK_ERR_TOO_MANY_CAPTURE_GROUPS;
    }
    next_capture_num++;
  }

  parser->num_capture_groups = next_capture_num - 1;
  return NK_SUCCESS;
}

static nk_error_t build_capture_entries(ink_parser_t* parser, const ink_flat_node_t* nodes, size_t len) {
  if (!parser->has_named_captures) {
    for (uint32_t capture_num = 1; capture_num <= parser->num_capture_groups; capture_num++) {
      size_t entry_index = SIZE_MAX;
      nk_error_t err = ink_append_capture_entry(parser, &entry_index);
      if (err != NK_SUCCESS) {
        return err;
      }
      err = ink_append_capture_num(&parser->arena, &parser->capture_entries[entry_index], capture_num);
      if (err != NK_SUCCESS) {
        return err;
      }
    }
    return NK_SUCCESS;
  }

  for (size_t i = 0; i < len; i++) {
    const ink_flat_node_t* node = &nodes[i];
    if (node->type != NK_NODE_TYPE_CAPTURE) {
      continue;
    }
    ink_pbuf_t name_buf = view_of(node->name, node->name_len);
    size_t entry_index = SIZE_MAX;
    nk_error_t err = ink_capture_entry_for_name(parser, &name_buf, &entry_index);
    if (err != NK_SUCCESS) {
      return err;
    }
    ink_capture_entry_t* entry = &parser->capture_entries[entry_index];
    if (entry->capture_nums_len == 0) {
      entry->name_offset = node->name_offset;
      entry->name_length = node->name_length;
    }
    err = ink_append_capture_num(&parser->arena, entry, node->capture_num);
    if (err != NK_SUCCESS) {
      return err;
    }
  }
  return NK_SUCCESS;
}

static inline bool is_valid_numeric_capture_ref(const ink_parser_t* parser, uint32_t capture_num) {
  return capture_num > 0 && capture_num <= parser->num_capture_groups;
}

// In a pattern with named groups, the references are resolved only by names;
// without them, only by numbers.

// A back reference or a condition.
static nk_error_t resolve_ref(ink_parser_t* parser, ink_flat_node_t* node, ink_flat_node_ast_t* ast) {
  if (parser->has_named_captures) {
    if (ast->ref_target_kind != NK_REF_TARGET_KIND_NAME) {
      set_error_span_from_node(parser, node);
      return NK_ERR_NUMBERED_REF_WITH_NAMED_GROUPS;
    }
    ink_pbuf_t name_buf = view_of(node->name, node->name_len);
    size_t entry_index = SIZE_MAX;
    if (ink_find_capture_entry(parser, &name_buf, &entry_index) != NK_SUCCESS) {
      set_error_span_from_node(parser, node);
      return NK_ERR_UNDEFINED_GROUP;
    }
    // All the groups of the name are the candidates, also the ones defined
    // after the reference, as `MatchData` resolves the name.
    ast->capture_entry_index = entry_index;
    node->capture_nums_len = parser->capture_entries[entry_index].capture_nums_len;
    return NK_SUCCESS;
  }

  if (
    ast->ref_target_kind != NK_REF_TARGET_KIND_CAPTURE_NUM ||
    !is_valid_numeric_capture_ref(parser, ast->target_capture_num)
  ) {
    set_error_span_from_node(parser, node);
    return NK_ERR_UNDEFINED_GROUP;
  }
  ast->capture_entry_index = (size_t)ast->target_capture_num - 1;
  node->capture_nums_len = 1;
  return NK_SUCCESS;
}

static nk_error_t resolve_call(ink_parser_t* parser, ink_flat_node_t* node, const ink_flat_node_ast_t* ast) {
  if (ast->call_target_kind == NK_CALL_TARGET_KIND_ROOT) {
    node->capture_num = 0;
    return NK_SUCCESS;
  }

  if (parser->has_named_captures) {
    if (ast->call_target_kind != NK_CALL_TARGET_KIND_NAME) {
      set_error_span_from_node(parser, node);
      return NK_ERR_NUMBERED_REF_WITH_NAMED_GROUPS;
    }
    ink_pbuf_t name_buf = view_of(node->name, node->name_len);
    size_t entry_index = SIZE_MAX;
    if (ink_find_capture_entry(parser, &name_buf, &entry_index) != NK_SUCCESS) {
      set_error_span_from_node(parser, node);
      return NK_ERR_UNDEFINED_GROUP;
    }
    ink_capture_entry_t* entry = &parser->capture_entries[entry_index];
    if (entry->capture_nums_len != 1) {
      set_error_span_from_node(parser, node);
      return NK_ERR_AMBIGUOUS_SUBEXP_CALL;
    }
    node->capture_num = entry->capture_nums[0];
    return NK_SUCCESS;
  }

  if (
    ast->call_target_kind != NK_CALL_TARGET_KIND_CAPTURE_NUM ||
    !is_valid_numeric_capture_ref(parser, ast->target_capture_num)
  ) {
    set_error_span_from_node(parser, node);
    return NK_ERR_UNDEFINED_GROUP;
  }
  node->capture_num = ast->target_capture_num;
  return NK_SUCCESS;
}

static nk_error_t resolve_refs(ink_parser_t* parser, ink_flat_node_t* nodes, ink_flat_node_ast_t* asts, size_t len) {
  for (size_t i = 0; i < len; i++) {
    nk_error_t err = NK_SUCCESS;
    switch (nodes[i].type) {
      case NK_NODE_TYPE_BACK_REF:
      case NK_NODE_TYPE_CONDITIONAL:
        err = resolve_ref(parser, &nodes[i], &asts[i]);
        break;
      case NK_NODE_TYPE_CALL:
        err = resolve_call(parser, &nodes[i], &asts[i]);
        break;
      default:
        break;
    }
    if (err != NK_SUCCESS) {
      return err;
    }
  }
  return NK_SUCCESS;
}

static nk_error_t postprocess(ink_parser_t* parser, ink_flat_node_t* nodes, ink_flat_node_ast_t* asts, size_t len) {
  parser->error_bytes = NULL;
  parser->error_bytes_end = NULL;
  ink_clear_capture_data(parser);

  nk_error_t err = set_capture_num(parser, nodes, asts, len);
  if (err == NK_SUCCESS) {
    err = build_capture_entries(parser, nodes, len);
  }
  if (err == NK_SUCCESS) {
    err = resolve_refs(parser, nodes, asts, len);
  }
  return err;
}

// ==========================================================================
//
// The result
//
// ==========================================================================

static inline size_t align_size(size_t size) {
  return (size + 15) & ~(size_t)15;
}

// The bytes out of the pattern are copied into the result.
static inline bool in_pattern(const ink_parser_t* parser, const uint8_t* bytes) {
  uintptr_t p = (uintptr_t)bytes;
  return p >= (uintptr_t)parser->pattern_bytes_begin && p < (uintptr_t)parser->pattern_bytes_end;
}

static inline size_t bytes_to_copy(const ink_parser_t* parser, const uint8_t* bytes, size_t len) {
  return len == 0 || in_pattern(parser, bytes) ? 0 : len;
}

typedef struct {
  const ink_parser_t* parser;
  uint8_t* next;
} byte_copier_t;

static const uint8_t* copy_bytes(byte_copier_t* copier, const uint8_t* bytes, size_t len) {
  if (bytes_to_copy(copier->parser, bytes, len) == 0) {
    return bytes;
  }
  uint8_t* copy = copier->next;
  memcpy(copy, bytes, len);
  copier->next += len;
  return copy;
}

static nk_error_t flatten(ink_parser_t* parser, nk_parse_result_t* result) {
  size_t nodes_len = parser->nodes_len;
  size_t exprs_len = parser->class_exprs_len;
  size_t nodes_size = align_size(nodes_len * sizeof(ink_flat_node_t));
  size_t asts_size = align_size(nodes_len * sizeof(ink_flat_node_ast_t));
  size_t result_size = align_size(sizeof(nk_parse_result_t));
  size_t size = result_size + nodes_size + asts_size + exprs_len * sizeof(ink_flat_class_expr_t);
  size_t depths_len = nodes_len + exprs_len;
  size_t depths_size = depths_len * sizeof(size_t);
  // As many as the nodes and the expressions in the parser, for a pattern without their arrays of the heap.
  size_t stack_depths[2 * INK_PARSER_INLINE_ITEMS];
  bool on_stack = depths_len <= 2 * INK_PARSER_INLINE_ITEMS;
  // More depths take the room of the chunk of the arena, whose limit has counted it, or else the heap.
  ink_arena_t* arena = &parser->arena;
  ink_arena_mark_t mark = ink_arena_mark(arena);
  size_t aligned_size = ink_arena_align_up(depths_size);
  bool in_arena = !on_stack && ink_arena_fits(arena, depths_size) && ink_arena_no_free_object(arena, aligned_size);
  bool in_heap = !on_stack && !in_arena;
  size_t* depths = on_stack   ? stack_depths
                   : in_arena ? ink_arena_bump(arena, aligned_size)
                              : NARAKU_XMALLOC(depths_size);
  uint8_t* block = NARAKU_XMALLOC(size);
  if (depths == NULL || block == NULL) {
    if (in_heap) {
      NARAKU_XFREE_SIZED(depths, depths_size);
    }
    ink_arena_release(arena, mark);
    NARAKU_XFREE_SIZED(block, size);
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  memset(depths, 0, depths_size);
  ink_flat_node_t* nodes = (ink_flat_node_t*)(void*)(block + result_size);
  ink_flat_node_ast_t* asts = (ink_flat_node_ast_t*)(void*)(block + result_size + nodes_size);
  ink_flat_class_expr_t* exprs = (ink_flat_class_expr_t*)(void*)(block + result_size + nodes_size + asts_size);
  place_nodes(parser, depths, nodes, asts);
  place_class_exprs(parser, depths + nodes_len, exprs);
  if (in_heap) {
    NARAKU_XFREE_SIZED(depths, depths_size);
  }
  ink_arena_release(arena, mark);
  result->flat_nodes = nodes;
  result->flat_node_asts = asts;
  result->flat_nodes_len = nodes_len;
  result->flat_class_exprs = exprs;
  result->flat_class_exprs_len = exprs_len;
  result->flat_block = block;
  result->flat_block_size = size;
  return NK_SUCCESS;
}

// The warnings, and after parsing the captures, with the bytes and the numbers
// that the result points to.
static nk_error_t fill_data(const ink_parser_t* parser, nk_parse_result_t* result, bool parsed) {
  size_t entries_len = parsed ? parser->capture_entries_len : 0;
  size_t nums_len = 0;
  size_t bytes_len = 0;
  for (size_t i = 0; i < entries_len; i++) {
    const ink_capture_entry_t* entry = &parser->capture_entries[i];
    nums_len += entry->capture_nums_len;
    if (parser->has_named_captures) {
      bytes_len += bytes_to_copy(parser, entry->name_buf.bytes, entry->name_buf.bytes_len);
    }
  }
  ink_flat_node_t* nodes = (ink_flat_node_t*)result->flat_nodes;
  ink_flat_class_expr_t* exprs = (ink_flat_class_expr_t*)result->flat_class_exprs;
  for (size_t i = 0; i < result->flat_nodes_len; i++) {
    bytes_len += bytes_to_copy(parser, nodes[i].buf, nodes[i].buf_len);
    bytes_len += bytes_to_copy(parser, nodes[i].name, nodes[i].name_len);
  }
  for (size_t i = 0; i < result->flat_class_exprs_len; i++) {
    bytes_len += bytes_to_copy(parser, exprs[i].name, exprs[i].name_len);
  }

  size_t entries_size = entries_len * sizeof(nk_capture_entry_t);
  size_t warnings_size = parser->warnings_len * sizeof(nk_parser_warning_t);
  size_t size = entries_size + warnings_size + nums_len * sizeof(uint32_t) + bytes_len;
  if (size == 0) {
    return NK_SUCCESS;
  }
  uint8_t* data = NARAKU_XMALLOC(size);
  if (data == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  result->data = data;
  result->data_size = size;

  nk_capture_entry_t* entries = (nk_capture_entry_t*)data;
  nk_parser_warning_t* warnings = (nk_parser_warning_t*)(data + entries_size);
  uint32_t* nums = (uint32_t*)(data + entries_size + warnings_size);
  byte_copier_t copier = {.parser = parser, .next = (uint8_t*)(nums + nums_len)};

  if (parser->warnings_len > 0) {
    memcpy(warnings, parser->warnings, warnings_size);
  }
  result->warnings = warnings;
  result->warnings_len = parser->warnings_len;

  for (size_t i = 0; i < entries_len; i++) {
    const ink_capture_entry_t* entry = &parser->capture_entries[i];
    bool named = parser->has_named_captures;
    size_t name_len = named ? entry->name_buf.bytes_len : 0;
    const uint8_t* name = named ? copy_bytes(&copier, entry->name_buf.bytes, name_len) : NULL;
    memcpy(nums, entry->capture_nums, entry->capture_nums_len * sizeof(uint32_t));
    entries[i] = (nk_capture_entry_t){
      .name_bytes = name,
      .name_bytes_len = name_len,
      .name_offset = named ? entry->name_offset : 0,
      .name_length = named ? entry->name_length : 0,
      .capture_nums = nums,
      .capture_nums_len = entry->capture_nums_len,
    };
    nums += entry->capture_nums_len;
  }
  result->capture_entries = entries_len > 0 ? entries : NULL;
  result->capture_entries_len = entries_len;

  for (size_t i = 0; i < result->flat_nodes_len; i++) {
    ink_flat_node_t* node = &nodes[i];
    node->buf = copy_bytes(&copier, node->buf, node->buf_len);
    node->name = copy_bytes(&copier, node->name, node->name_len);
    if (node->capture_nums_len > 0) {
      node->capture_nums = entries[result->flat_node_asts[i].capture_entry_index].capture_nums;
    }
  }
  for (size_t i = 0; i < result->flat_class_exprs_len; i++) {
    exprs[i].name = copy_bytes(&copier, exprs[i].name, exprs[i].name_len);
  }
  return NK_SUCCESS;
}

static nk_error_t set_error(nk_parser_error_t* out_error, nk_error_t err, size_t offset, size_t length) {
  if (out_error != NULL) {
    *out_error = (nk_parser_error_t){.error = err, .offset = offset, .length = length};
  }
  return err;
}

static void set_parser_error(const ink_parser_t* parser, nk_error_t err, nk_parser_error_t* out_error) {
  if (parser->error_bytes == NULL) {
    set_error(out_error, err, 0, 0);
    return;
  }
  size_t length = parser->error_bytes_end != NULL && parser->error_bytes_end >= parser->error_bytes
                    ? (size_t)(parser->error_bytes_end - parser->error_bytes)
                    : 0;
  set_error(out_error, err, (size_t)(parser->error_bytes - parser->pattern_bytes_begin), length);
}

void nk_parse_result_free(nk_parse_result_t* result) {
  if (result == NULL) {
    return;
  }
  NARAKU_XFREE_SIZED(result->data, result->data_size);
  if (result->flat_block != NULL) {
    NARAKU_XFREE_SIZED(result->flat_block, result->flat_block_size);
  } else {
    NARAKU_XFREE_SIZED(result, sizeof(nk_parse_result_t));
  }
}

nk_error_t nk_parse(
  const uint8_t* pattern_bytes,
  size_t pattern_bytes_len,
  const nk_encoding_t* enc,
  nk_parser_options_t options,
  nk_parser_error_t* out_error,
  nk_parse_result_t** out_result
) {
  *out_result = NULL;
  set_error(out_error, NK_SUCCESS, 0, 0);
  ink_parser_t parser;
  nk_error_t err =
    ink_parser_init(pattern_bytes, ink_bytes_end(pattern_bytes, pattern_bytes_len), enc, enc->scheme, options, &parser);
  if (err != NK_SUCCESS) {
    return err;
  }
  nk_parse_result_t made;
  memset(&made, 0, sizeof(made));
  nk_parse_result_t* result = &made;

  err = ink_parser_parse(&parser);
  nk_error_t finish_err = NK_SUCCESS;
  if (err == NK_SUCCESS) {
    finish_err = flatten(&parser, result);
    ink_parser_free_nodes(&parser);
    if (finish_err == NK_SUCCESS) {
      err = postprocess(
        &parser,
        (ink_flat_node_t*)result->flat_nodes,
        (ink_flat_node_ast_t*)result->flat_node_asts,
        result->flat_nodes_len
      );
    }
  }
  if (err != NK_SUCCESS) {
    set_parser_error(&parser, err, out_error);
    NARAKU_XFREE_SIZED(result->flat_block, result->flat_block_size);
    result->flat_block = NULL;
    result->flat_block_size = 0;
    result->flat_nodes = NULL;
    result->flat_node_asts = NULL;
    result->flat_nodes_len = 0;
    result->flat_class_exprs = NULL;
    result->flat_class_exprs_len = 0;
  }
  if (finish_err == NK_SUCCESS) {
    finish_err = fill_data(&parser, result, err == NK_SUCCESS);
  }
  nk_parse_result_t* kept = made.flat_block != NULL ? made.flat_block : NARAKU_XMALLOC(sizeof(nk_parse_result_t));
  if (finish_err == NK_SUCCESS && kept == NULL) {
    finish_err = NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  if (finish_err != NK_SUCCESS) {
    ink_parser_free(&parser);
    if (made.flat_block == NULL) {
      NARAKU_XFREE_SIZED(kept, sizeof(nk_parse_result_t));
    }
    NARAKU_XFREE_SIZED(made.data, made.data_size);
    NARAKU_XFREE_SIZED(made.flat_block, made.flat_block_size);
    return finish_err;
  }

  result->enc = parser.enc;
  result->pattern_bytes = parser.pattern_bytes_begin;
  result->pattern_bytes_end = parser.pattern_bytes_end;
  result->limits = parser.limits;
  result->execution_settings = parser.execution_settings;
  result->num_capture_groups = parser.num_capture_groups;
  result->has_named_captures = parser.has_named_captures;
  ink_parser_free(&parser);
  *kept = made;
  *out_result = kept;
  return err;
}

const nk_parser_warning_t* nk_parse_result_warnings(const nk_parse_result_t* result, size_t* out_len) {
  *out_len = result->warnings_len;
  return result->warnings;
}

const nk_execution_settings_t* nk_parse_result_execution_settings(const nk_parse_result_t* result) {
  return &result->execution_settings;
}

const nk_pattern_limits_t* nk_parse_result_limits(const nk_parse_result_t* result) {
  return &result->limits;
}

uint32_t nk_parse_result_num_capture_groups(const nk_parse_result_t* result) {
  return result->num_capture_groups;
}

bool nk_parse_result_has_named_captures(const nk_parse_result_t* result) {
  return result->has_named_captures;
}

const nk_capture_entry_t* nk_parse_result_capture_entries(const nk_parse_result_t* result, size_t* out_len) {
  *out_len = result->capture_entries_len;
  return result->capture_entries;
}

nk_error_t ink_parse_result_flat_nodes(
  const nk_parse_result_t* result,
  const ink_flat_node_t** out_flat_nodes,
  size_t* out_flat_nodes_len
) {
  *out_flat_nodes = result->flat_nodes;
  *out_flat_nodes_len = result->flat_nodes_len;
  return result->flat_nodes == NULL ? NK_ERR_INVALID_PARSE_RESULT : NK_SUCCESS;
}

const ink_flat_node_ast_t* ink_parse_result_flat_node_asts(const nk_parse_result_t* result) {
  return result->flat_node_asts;
}

nk_error_t ink_parse_result_flat_class_exprs(
  const nk_parse_result_t* result,
  const ink_flat_class_expr_t** out_flat_class_exprs,
  size_t* out_flat_class_exprs_len
) {
  *out_flat_class_exprs = result->flat_class_exprs;
  *out_flat_class_exprs_len = result->flat_class_exprs_len;
  return result->flat_nodes == NULL ? NK_ERR_INVALID_PARSE_RESULT : NK_SUCCESS;
}

const nk_encoding_t* ink_parse_result_encoding(const nk_parse_result_t* result) {
  return result->enc;
}

size_t ink_parse_result_pattern_length(const nk_parse_result_t* result) {
  return (size_t)(result->pattern_bytes_end - result->pattern_bytes);
}

size_t ink_parse_result_memory_size(const nk_parse_result_t* result) {
  return (result->flat_block != NULL ? 0 : sizeof(nk_parse_result_t)) + result->flat_block_size + result->data_size;
}

nk_error_t
nk_node_get_resolved_capture_nums(const nk_parse_result_t* result, const nk_node_t* node, uint32_t* out_capture_nums) {
  if (result == NULL || node == NULL || out_capture_nums == NULL) {
    return NK_ERR_INTERNAL_ERROR;
  }

  size_t entry_index = INK_CAPTURE_NAME_MAP_ENTRY_INDEX_UNRESOLVED;
  size_t count = 0;
  switch (node->type) {
    case NK_NODE_TYPE_BACK_REF:
    {
      const nk_back_ref_node_t* back_ref = (const nk_back_ref_node_t*)node;
      entry_index = back_ref->resolved_capture_name_map_entry_index;
      count = back_ref->resolved_capture_num_count;
      break;
    }
    case NK_NODE_TYPE_CONDITIONAL:
    {
      const nk_conditional_node_t* conditional = (const nk_conditional_node_t*)node;
      entry_index = conditional->resolved_capture_name_map_entry_index;
      count = conditional->resolved_capture_num_count;
      break;
    }
    default:
      return NK_ERR_INTERNAL_ERROR;
  }

  if (count == 0) {
    return NK_SUCCESS;
  }
  if (entry_index == INK_CAPTURE_NAME_MAP_ENTRY_INDEX_UNRESOLVED || entry_index >= result->capture_entries_len) {
    return NK_ERR_INTERNAL_ERROR;
  }

  const nk_capture_entry_t* entry = &result->capture_entries[entry_index];
  if (count > entry->capture_nums_len) {
    return NK_ERR_INTERNAL_ERROR;
  }
  memcpy(out_capture_nums, entry->capture_nums, sizeof(uint32_t) * count);
  return NK_SUCCESS;
}
