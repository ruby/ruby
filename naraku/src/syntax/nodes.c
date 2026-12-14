#include <naraku/syntax.h>
#include <naraku/internal/allocator.h>
#include <naraku/internal/syntax.h>

#include <stdint.h>
#include <string.h>

// The block of a tree begins with its size, and then the root.
#define BLOCK_HEADER_SIZE ((size_t)16)

static inline size_t align_size(size_t size) {
  return (size + 15) & ~(size_t)15;
}

// The switch has no `default`, so that the compiler warns of a type missing
// here.
static size_t node_size(nk_node_type_t type) {
  switch (type) {
    case NK_NODE_TYPE_UNKNOWN:
      break;
    case NK_NODE_TYPE_LITERAL:
      return sizeof(nk_literal_node_t);
    case NK_NODE_TYPE_CHAR_CLASS:
      return sizeof(nk_char_class_node_t);
    case NK_NODE_TYPE_CHAR_TYPE:
      return sizeof(nk_char_type_node_t);
    case NK_NODE_TYPE_CHAR_PROP:
      return sizeof(nk_char_prop_node_t);
    case NK_NODE_TYPE_CHAR_NAME:
      return sizeof(nk_char_name_node_t);
    case NK_NODE_TYPE_DOT:
      return sizeof(nk_dot_node_t);
    case NK_NODE_TYPE_NEWLINE:
      return sizeof(nk_newline_node_t);
    case NK_NODE_TYPE_GRAPHEME_CLUSTER:
      return sizeof(nk_grapheme_cluster_node_t);
    case NK_NODE_TYPE_KEEP:
      return sizeof(nk_keep_node_t);
    case NK_NODE_TYPE_BACK_REF:
      return sizeof(nk_back_ref_node_t);
    case NK_NODE_TYPE_CALL:
      return sizeof(nk_call_node_t);
    case NK_NODE_TYPE_ASSERTION:
      return sizeof(nk_assertion_node_t);
    case NK_NODE_TYPE_QUANTIFIER:
      return sizeof(nk_quantifier_node_t);
    case NK_NODE_TYPE_CAPTURE:
      return sizeof(nk_capture_node_t);
    case NK_NODE_TYPE_GROUP:
      return sizeof(nk_group_node_t);
    case NK_NODE_TYPE_ATOMIC:
      return sizeof(nk_atomic_node_t);
    case NK_NODE_TYPE_ABSENCE:
      return sizeof(nk_absence_node_t);
    case NK_NODE_TYPE_CONDITIONAL:
      return sizeof(nk_conditional_node_t);
    case NK_NODE_TYPE_CONCAT:
      return sizeof(nk_concat_node_t);
    case NK_NODE_TYPE_ALT:
      return sizeof(nk_alt_node_t);
  }
  return sizeof(nk_node_t);
}

static inline bool is_nary_class_expr(nk_class_expr_type_t type) {
  return type == NK_CLASS_EXPR_STRING || type == NK_CLASS_EXPR_UNION || type == NK_CLASS_EXPR_INTERSECTION ||
         type == NK_CLASS_EXPR_DIFFERENCE || type == NK_CLASS_EXPR_SYMMETRIC_DIFFERENCE;
}

static size_t count_node_children(const ink_flat_node_t* nodes, size_t index) {
  size_t count = 0;
  for (size_t child = index + 1; child < nodes[index].subtree_end; child = nodes[child].subtree_end) {
    count++;
  }
  return count;
}

static size_t count_expr_children(const ink_flat_class_expr_t* exprs, size_t index) {
  size_t count = 0;
  for (size_t child = index + 1; child < exprs[index].subtree_end; child = exprs[child].subtree_end) {
    count++;
  }
  return count;
}

typedef struct {
  const ink_flat_node_t* nodes;
  const ink_flat_node_ast_t* asts;
  const ink_flat_class_expr_t* exprs;
  // Of the nodes and then of the expressions, in the block; `SIZE_MAX` for an end of a range.
  size_t* offsets;
  size_t exprs_offset;
  uint8_t* block;
} builder_t;

static inline nk_node_t* node_of(const builder_t* builder, size_t index) {
  return (nk_node_t*)(builder->block + builder->offsets[index]);
}

static inline nk_class_expr_t* expr_of(const builder_t* builder, size_t index) {
  return (nk_class_expr_t*)(builder->block + builder->offsets[builder->exprs_offset + index]);
}

// The ends of a range are in it, and not expressions of their own.
static size_t place_class_exprs(const builder_t* builder, size_t root, size_t size) {
  const ink_flat_class_expr_t* exprs = builder->exprs;
  size_t* offsets = builder->offsets + builder->exprs_offset;
  for (size_t e = root; e < exprs[root].subtree_end;) {
    offsets[e] = size;
    size += align_size(sizeof(nk_class_expr_t));
    if (is_nary_class_expr(exprs[e].type)) {
      size += align_size(count_expr_children(exprs, e) * sizeof(nk_class_expr_t*));
    }
    if (exprs[e].type != NK_CLASS_EXPR_RANGE) {
      e++;
      continue;
    }
    for (size_t end = e + 1; end < e + 3; end++) {
      offsets[end] = SIZE_MAX;
      if (exprs[end].type == NK_CLASS_EXPR_CHAR_NAME) {
        size += align_size(sizeof(nk_char_name_ref_t));
      }
    }
    e += 3;
  }
  return size;
}

static size_t place(const builder_t* builder, size_t nodes_len) {
  size_t size = BLOCK_HEADER_SIZE;
  for (size_t i = 0; i < nodes_len; i++) {
    const ink_flat_node_t* node = &builder->nodes[i];
    builder->offsets[i] = size;
    size += align_size(node_size(node->type));
    if (node->type == NK_NODE_TYPE_CONCAT || node->type == NK_NODE_TYPE_ALT) {
      size += align_size(count_node_children(builder->nodes, i) * sizeof(nk_node_t*));
    } else if (node->type == NK_NODE_TYPE_CHAR_CLASS) {
      size = place_class_exprs(builder, node->expr, size);
    }
  }
  return size;
}

static inline nk_char_settings_t char_settings_of(const ink_flat_node_t* node) {
  return (nk_char_settings_t){
    .ignore_case = ink_flat_node_has(node, INK_FLAT_NODE_FLAG_IGNORE_CASE),
    .case_fold = node->case_fold,
    .charset_mode = node->charset_mode,
  };
}

static inline nk_char_name_ref_t char_name_ref_of(const ink_flat_class_expr_t* expr) {
  return (nk_char_name_ref_t){
    .name_bytes = expr->name,
    .name_bytes_len = expr->name_len,
    .name_offset = expr->name_offset,
    .name_length = expr->name_length,
  };
}

static void fill_class_expr(const builder_t* builder, size_t index) {
  const ink_flat_class_expr_t* flat = &builder->exprs[index];
  nk_class_expr_t* expr = expr_of(builder, index);
  expr->type = flat->type;
  expr->span_offset = flat->span_offset;
  expr->span_length = flat->span_length;
  uint8_t* rest = (uint8_t*)expr + align_size(sizeof(nk_class_expr_t));
  switch (flat->type) {
    case NK_CLASS_EXPR_CODE:
      expr->data.code.code = flat->code;
      break;
    case NK_CLASS_EXPR_RANGE:
    {
      const ink_flat_class_expr_t* begin = &builder->exprs[index + 1];
      const ink_flat_class_expr_t* end = &builder->exprs[index + 2];
      expr->data.range.begin_code = begin->type == NK_CLASS_EXPR_CODE ? begin->code : 0;
      expr->data.range.end_code = end->type == NK_CLASS_EXPR_CODE ? end->code : 0;
      expr->data.range.begin_name = NULL;
      expr->data.range.end_name = NULL;
      if (begin->type == NK_CLASS_EXPR_CHAR_NAME) {
        nk_char_name_ref_t* name = (nk_char_name_ref_t*)rest;
        *name = char_name_ref_of(begin);
        expr->data.range.begin_name = name;
        rest += align_size(sizeof(nk_char_name_ref_t));
      }
      if (end->type == NK_CLASS_EXPR_CHAR_NAME) {
        nk_char_name_ref_t* name = (nk_char_name_ref_t*)rest;
        *name = char_name_ref_of(end);
        expr->data.range.end_name = name;
      }
      break;
    }
    case NK_CLASS_EXPR_CHAR_TYPE:
      expr->data.char_type.is_positive = ink_flat_class_expr_has(flat, INK_FLAT_CLASS_EXPR_FLAG_IS_POSITIVE);
      expr->data.char_type.is_ascii_only = ink_flat_class_expr_has(flat, INK_FLAT_CLASS_EXPR_FLAG_IS_ASCII_ONLY);
      expr->data.char_type.char_type = flat->char_type;
      break;
    case NK_CLASS_EXPR_POSIX_BRACKET:
      expr->data.posix_bracket.is_positive = ink_flat_class_expr_has(flat, INK_FLAT_CLASS_EXPR_FLAG_IS_POSITIVE);
      expr->data.posix_bracket.is_ascii_only = ink_flat_class_expr_has(flat, INK_FLAT_CLASS_EXPR_FLAG_IS_ASCII_ONLY);
      expr->data.posix_bracket.posix_bracket = flat->posix_bracket;
      break;
    case NK_CLASS_EXPR_CHAR_PROP:
      expr->data.char_prop.is_positive = ink_flat_class_expr_has(flat, INK_FLAT_CLASS_EXPR_FLAG_IS_POSITIVE);
      expr->data.char_prop.name_bytes = flat->name;
      expr->data.char_prop.name_bytes_len = flat->name_len;
      expr->data.char_prop.name_offset = flat->name_offset;
      expr->data.char_prop.name_length = flat->name_length;
      break;
    case NK_CLASS_EXPR_CHAR_NAME:
      expr->data.char_name = char_name_ref_of(flat);
      break;
    case NK_CLASS_EXPR_STRING:
    case NK_CLASS_EXPR_UNION:
    case NK_CLASS_EXPR_INTERSECTION:
    case NK_CLASS_EXPR_DIFFERENCE:
    case NK_CLASS_EXPR_SYMMETRIC_DIFFERENCE:
    {
      nk_class_expr_t** children = (nk_class_expr_t**)rest;
      size_t len = 0;
      for (size_t child = index + 1; child < flat->subtree_end; child = builder->exprs[child].subtree_end) {
        children[len++] = expr_of(builder, child);
      }
      expr->data.nary.children_len = len;
      expr->data.nary.children = len == 0 ? NULL : children;
      break;
    }
    case NK_CLASS_EXPR_COMPLEMENT:
      expr->data.complement.child = expr_of(builder, index + 1);
      break;
  }
}

static void fill_char_class(const builder_t* builder, size_t root) {
  const size_t* offsets = builder->offsets + builder->exprs_offset;
  for (size_t e = root; e < builder->exprs[root].subtree_end; e++) {
    if (offsets[e] != SIZE_MAX) {
      fill_class_expr(builder, e);
    }
  }
}

// The child of a node of one child, or NULL.
static inline nk_node_t* only_child(const builder_t* builder, size_t index) {
  return index + 1 < builder->nodes[index].subtree_end ? node_of(builder, index + 1) : NULL;
}

static void fill_node(const builder_t* builder, size_t index) {
  const ink_flat_node_t* flat = &builder->nodes[index];
  const ink_flat_node_ast_t* ast = &builder->asts[index];
  nk_node_t* node = node_of(builder, index);
  node->type = flat->type;
  node->span_offset = flat->span_offset;
  node->span_length = flat->span_length;
  bool has_item = flat->type == NK_NODE_TYPE_CHAR_TYPE || flat->type == NK_NODE_TYPE_CHAR_PROP ||
                  flat->type == NK_NODE_TYPE_CHAR_NAME;
  const ink_flat_class_expr_t* item = has_item ? &builder->exprs[flat->expr] : NULL;
  switch (flat->type) {
    case NK_NODE_TYPE_UNKNOWN:
    case NK_NODE_TYPE_NEWLINE:
    case NK_NODE_TYPE_KEEP:
      break;
    case NK_NODE_TYPE_LITERAL:
    {
      nk_literal_node_t* literal = (nk_literal_node_t*)node;
      literal->bytes = flat->buf;
      literal->bytes_len = flat->buf_len;
      literal->char_settings = char_settings_of(flat);
      break;
    }
    case NK_NODE_TYPE_CHAR_CLASS:
    {
      nk_char_class_node_t* char_class = (nk_char_class_node_t*)node;
      char_class->char_settings = char_settings_of(flat);
      char_class->class_sets = ink_flat_node_has(flat, INK_FLAT_NODE_FLAG_CLASS_SETS);
      char_class->string_escapes = ink_flat_node_has(flat, INK_FLAT_NODE_FLAG_STRING_ESCAPES);
      fill_char_class(builder, flat->expr);
      char_class->expr = expr_of(builder, flat->expr);
      break;
    }
    case NK_NODE_TYPE_CHAR_TYPE:
    {
      nk_char_type_node_t* char_type = (nk_char_type_node_t*)node;
      char_type->char_settings = char_settings_of(flat);
      char_type->is_positive = ink_flat_class_expr_has(item, INK_FLAT_CLASS_EXPR_FLAG_IS_POSITIVE);
      char_type->is_ascii_only = ink_flat_node_has(flat, INK_FLAT_NODE_FLAG_IS_ASCII_ONLY);
      char_type->char_type = item->char_type;
      break;
    }
    case NK_NODE_TYPE_CHAR_PROP:
    {
      nk_char_prop_node_t* char_prop = (nk_char_prop_node_t*)node;
      char_prop->char_settings = char_settings_of(flat);
      char_prop->class_sets = ink_flat_node_has(flat, INK_FLAT_NODE_FLAG_CLASS_SETS);
      char_prop->string_escapes = ink_flat_node_has(flat, INK_FLAT_NODE_FLAG_STRING_ESCAPES);
      char_prop->is_positive = ink_flat_class_expr_has(item, INK_FLAT_CLASS_EXPR_FLAG_IS_POSITIVE);
      char_prop->name_bytes = item->name;
      char_prop->name_bytes_len = item->name_len;
      char_prop->name_offset = item->name_offset;
      char_prop->name_length = item->name_length;
      break;
    }
    case NK_NODE_TYPE_CHAR_NAME:
    {
      nk_char_name_node_t* char_name = (nk_char_name_node_t*)node;
      char_name->char_settings = char_settings_of(flat);
      char_name->string_escapes = ink_flat_node_has(flat, INK_FLAT_NODE_FLAG_STRING_ESCAPES);
      char_name->name = char_name_ref_of(item);
      break;
    }
    case NK_NODE_TYPE_DOT:
      ((nk_dot_node_t*)node)->allows_newline = ink_flat_node_has(flat, INK_FLAT_NODE_FLAG_ALLOWS_NEWLINE);
      break;
    case NK_NODE_TYPE_GRAPHEME_CLUSTER:
      ((nk_grapheme_cluster_node_t*)node)->charset_mode = flat->charset_mode;
      break;
    case NK_NODE_TYPE_BACK_REF:
    {
      nk_back_ref_node_t* back_ref = (nk_back_ref_node_t*)node;
      back_ref->char_settings = char_settings_of(flat);
      back_ref->target_kind = ast->ref_target_kind;
      back_ref->name_bytes = flat->name;
      back_ref->name_bytes_len = flat->name_len;
      back_ref->capture_num = ast->target_capture_num;
      back_ref->resolved_capture_name_map_entry_index = ast->capture_entry_index;
      back_ref->resolved_capture_num_count = flat->capture_nums_len;
      back_ref->has_depth = ink_flat_node_has(flat, INK_FLAT_NODE_FLAG_HAS_DEPTH);
      back_ref->depth = flat->depth;
      break;
    }
    case NK_NODE_TYPE_CALL:
    {
      nk_call_node_t* call = (nk_call_node_t*)node;
      call->target_kind = ast->call_target_kind;
      call->name_bytes = flat->name;
      call->name_bytes_len = flat->name_len;
      call->capture_num = ast->target_capture_num;
      call->resolved_capture_num = flat->capture_num;
      break;
    }
    case NK_NODE_TYPE_ASSERTION:
    {
      nk_assertion_node_t* assertion = (nk_assertion_node_t*)node;
      assertion->type = flat->assertion_type;
      assertion->charset_mode = flat->charset_mode;
      assertion->is_ascii_only = ink_flat_node_has(flat, INK_FLAT_NODE_FLAG_IS_ASCII_ONLY);
      assertion->child = only_child(builder, index);
      break;
    }
    case NK_NODE_TYPE_QUANTIFIER:
    {
      nk_quantifier_node_t* quantifier = (nk_quantifier_node_t*)node;
      quantifier->child = only_child(builder, index);
      quantifier->min = flat->lower_bound;
      quantifier->has_max = ink_flat_node_has(flat, INK_FLAT_NODE_FLAG_HAS_UPPER_BOUND);
      quantifier->max = flat->upper_bound;
      quantifier->type = flat->quantifier_type;
      break;
    }
    case NK_NODE_TYPE_CAPTURE:
    {
      nk_capture_node_t* capture = (nk_capture_node_t*)node;
      capture->has_name = ast->has_name;
      capture->name_bytes = flat->name;
      capture->name_bytes_len = flat->name_len;
      capture->name_offset = flat->name_offset;
      capture->name_length = flat->name_length;
      capture->capture_num = flat->capture_num;
      capture->child = only_child(builder, index);
      break;
    }
    case NK_NODE_TYPE_GROUP:
    {
      nk_group_node_t* group = (nk_group_node_t*)node;
      group->has_flags = ast->has_flags;
      group->child = only_child(builder, index);
      break;
    }
    case NK_NODE_TYPE_ATOMIC:
      ((nk_atomic_node_t*)node)->child = only_child(builder, index);
      break;
    case NK_NODE_TYPE_ABSENCE:
      ((nk_absence_node_t*)node)->child = only_child(builder, index);
      break;
    case NK_NODE_TYPE_CONDITIONAL:
    {
      nk_conditional_node_t* conditional = (nk_conditional_node_t*)node;
      conditional->target_kind = ast->ref_target_kind;
      conditional->name_bytes = flat->name;
      conditional->name_bytes_len = flat->name_len;
      conditional->capture_num = ast->target_capture_num;
      conditional->resolved_capture_name_map_entry_index = ast->capture_entry_index;
      conditional->resolved_capture_num_count = flat->capture_nums_len;
      conditional->has_depth = ink_flat_node_has(flat, INK_FLAT_NODE_FLAG_HAS_DEPTH);
      conditional->depth = flat->depth;
      size_t no = builder->nodes[index + 1].subtree_end;
      conditional->yes_child = node_of(builder, index + 1);
      conditional->no_child = no < flat->subtree_end ? node_of(builder, no) : NULL;
      break;
    }
    case NK_NODE_TYPE_CONCAT:
    case NK_NODE_TYPE_ALT:
    {
      nk_node_t** children = (nk_node_t**)((uint8_t*)node + align_size(node_size(flat->type)));
      size_t len = 0;
      for (size_t child = index + 1; child < flat->subtree_end; child = builder->nodes[child].subtree_end) {
        children[len++] = node_of(builder, child);
      }
      if (flat->type == NK_NODE_TYPE_CONCAT) {
        ((nk_concat_node_t*)node)->children_len = len;
        ((nk_concat_node_t*)node)->children = len == 0 ? NULL : children;
      } else {
        ((nk_alt_node_t*)node)->children_len = len;
        ((nk_alt_node_t*)node)->children = children;
      }
      break;
    }
  }
}

nk_error_t nk_parse_result_root(const nk_parse_result_t* result, nk_node_t** out_root) {
  *out_root = NULL;
  const ink_flat_node_t* nodes;
  size_t nodes_len;
  const ink_flat_class_expr_t* exprs;
  size_t exprs_len;
  nk_error_t err = ink_parse_result_flat_nodes(result, &nodes, &nodes_len);
  if (err != NK_SUCCESS) {
    return err;
  }
  ink_parse_result_flat_class_exprs(result, &exprs, &exprs_len);

  size_t offsets_size = (nodes_len + exprs_len) * sizeof(size_t);
  size_t* offsets = NARAKU_XMALLOC(offsets_size);
  if (offsets == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  builder_t builder = {
    .nodes = nodes,
    .asts = ink_parse_result_flat_node_asts(result),
    .exprs = exprs,
    .offsets = offsets,
    .exprs_offset = nodes_len,
    .block = NULL,
  };
  size_t size = place(&builder, nodes_len);
  builder.block = NARAKU_XMALLOC(size);
  if (builder.block == NULL) {
    NARAKU_XFREE_SIZED(offsets, offsets_size);
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  memset(builder.block, 0, size);
  memcpy(builder.block, &size, sizeof(size));
  for (size_t i = 0; i < nodes_len; i++) {
    fill_node(&builder, i);
  }
  *out_root = node_of(&builder, 0);
  NARAKU_XFREE_SIZED(offsets, offsets_size);
  return NK_SUCCESS;
}

void nk_node_free(nk_node_t* root) {
  if (root == NULL) {
    return;
  }
  uint8_t* block = (uint8_t*)root - BLOCK_HEADER_SIZE;
  size_t size;
  memcpy(&size, block, sizeof(size));
  NARAKU_XFREE_SIZED(block, size);
}
