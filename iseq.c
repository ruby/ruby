/**********************************************************************

  iseq.c -

  $Author$
  created at: 2006-07-11(Tue) 09:00:03 +0900

  Copyright (C) 2006 Koichi Sasada

**********************************************************************/

#define RUBY_VM_INSNS_INFO 1
/* #define RUBY_MARK_FREE_DEBUG 1 */

#include "ruby/internal/config.h"

#ifdef HAVE_DLADDR
# include <dlfcn.h>
#endif

#include "eval_intern.h"
#include "id.h"
#include "id_table.h"
#include "internal.h"
#include "internal/bits.h"
#include "internal/class.h"
#include "internal/compile.h"
#include "const_path.h"
#include "internal/coverage.h"
#include "internal/error.h"
#include "internal/file.h"
#include "internal/gc.h"
#include "internal/hash.h"
#include "internal/io.h"
#include "internal/ruby_parser.h"
#include "internal/sanitizers.h"
#include "internal/set_table.h"
#include "internal/symbol.h"
#include "internal/thread.h"
#include "internal/variable.h"
#include "iseq.h"
#include "prism_compile.h"
#include "ruby/util.h"
#include "vm_core.h"
#include "vm_sync.h"
#include "ractor_core.h"
#include "vm_callinfo.h"
#include "yjit.h"
#include "ruby/ractor.h"
#include "builtin.h"
#include "insns.inc"
#include "insns_info.inc"
#include "zjit.h"

VALUE rb_cISeq;
static VALUE iseqw_new(const rb_iseq_t *iseq);
static const rb_iseq_t *iseqw_check(VALUE iseqw);

struct succ_index_table;
static size_t succ_index_table_bytes(int max_pos);
static void succ_index_table_fill(struct succ_index_table *sd, int max_pos, const int *data, int size);
static int succ_index_lookup(const struct succ_index_table *sd, int x);
static void iseq_insn_info_free(const struct rb_iseq_constant_body *body);
static size_t iseq_insn_info_memsize(const struct rb_iseq_constant_body *body);

#define hidden_obj_p(obj) (!SPECIAL_CONST_P(obj) && !RBASIC(obj)->klass)

static inline VALUE
obj_resurrect(VALUE obj)
{
    if (hidden_obj_p(obj)) {
        switch (BUILTIN_TYPE(obj)) {
          case T_STRING:
            obj = rb_str_resurrect(obj);
            break;
          case T_ARRAY:
            obj = rb_ary_resurrect(obj);
            break;
          case T_HASH:
            obj = rb_hash_resurrect(obj);
            break;
          default:
            break;
        }
    }
    return obj;
}

static void
free_arena(struct iseq_compile_data_storage *cur)
{
    struct iseq_compile_data_storage *next;

    while (cur) {
        next = cur->next;
        ruby_xfree_sized(cur, offsetof(struct iseq_compile_data_storage, buff) + cur->size * sizeof(char));
        cur = next;
    }
}

static void
compile_data_free(struct iseq_compile_data *compile_data)
{
    if (compile_data) {
        free_arena(compile_data->node.storage_head);
        free_arena(compile_data->insn.storage_head);
        if (compile_data->catch_table) {
            ruby_xfree_sized(compile_data->catch_table, iseq_catch_table_bytes(compile_data->catch_table->size));
        }
        if (compile_data->ivar_cache_table) {
            rb_id_table_free(compile_data->ivar_cache_table);
        }
        SIZED_FREE(compile_data);
    }
}

static void
remove_from_constant_cache(ID id, IC ic)
{
    rb_vm_t *vm = GET_VM();
    VALUE lookup_result;
    st_data_t ic_data = (st_data_t)ic;

    if (rb_id_table_lookup(&vm->constant_cache, id, &lookup_result)) {
        if (CONSTANT_CACHE_SINGLE_P(lookup_result)) {
            if (CONSTANT_CACHE_SINGLE_IC(lookup_result) == ic) {
                rb_id_table_delete(&vm->constant_cache, id);
            }
            return;
        }

        set_table *ics = (set_table *)lookup_result;
        set_table_delete(ics, &ic_data);

        if (ics->num_entries == 0 &&
                // See comment in vm_track_constant_cache on why we need this check
                id != vm->inserting_constant_cache_id) {
            rb_id_table_delete(&vm->constant_cache, id);
            set_free_table(ics);
        }
    }
}

// When an ISEQ is being freed, all of its associated ICs are going to go away
// as well. Because of this, we need to iterate over the ICs, and clear them
// from the VM's constant cache.
static void
iseq_clear_ic_references(const rb_iseq_t *iseq)
{
    // In some cases (when there is a compilation error), we end up with
    // ic_size greater than 0, but no allocated iseq_encoded buffer.
    // If there's no iseq_encoded buffer to loop through, return early.
    // [Bug #19173]
    if (!ISEQ_BODY(iseq)->iseq_encoded) {
        return;
    }

    const unsigned int ic_size = iseq_body_ic_size(ISEQ_BODY(iseq));
    IC ics = ISEQ_IS_IC_ENTRIES(ISEQ_BODY(iseq));
    for (unsigned int ic_idx = 0; ic_idx < ic_size; ic_idx++) {
        IC ic = &ics[ic_idx];

        // Iterate over the IC's constant path's segments and clean any references to
        // the ICs out of the VM's constant cache table.
        const rb_const_path_t const_path = ic->const_path;

        // It's possible that segments is NULL if we overallocated an IC but
        // optimizations removed the instruction using it
        if (!const_path)
            continue;

        size_t i = 0;
        ID segment;
        while ((segment = const_path_aref(const_path, i))) {
            remove_from_constant_cache(segment, ic);
            i++;
        }
    }
}

rb_hook_list_t *
rb_iseq_local_hooks(const rb_iseq_t *iseq, rb_ractor_t *r, bool create)
{
    rb_hook_list_t *hook_list = NULL;
    st_data_t val;
    if (st_lookup(rb_ractor_targeted_hooks(r), (st_data_t)iseq, &val)) {
        hook_list = (rb_hook_list_t*)val;
        RUBY_ASSERT(hook_list->type == hook_list_type_targeted_iseq);
    }
    else if (create) {
        hook_list = RB_ZALLOC(rb_hook_list_t);
        hook_list->type = hook_list_type_targeted_iseq;
        st_insert(rb_ractor_targeted_hooks(r), (st_data_t)iseq, (st_data_t)hook_list);
    }
    return hook_list;
}

static inline unsigned int
iseq_insn_info_index_size(const struct rb_iseq_constant_body *body)
{
    return body->insns_info_packed ? 0 : iseq_body_iseq_size(body);
}

static size_t
iseq_param_ext_size(bool keyword)
{
    return keyword ? sizeof(struct rb_iseq_parameters_and_keyword) : sizeof(struct rb_iseq_parameters);
}

STATIC_ASSERT(iseq_bits_fit_in_value, sizeof(iseq_bits_t) == sizeof(VALUE));
STATIC_ASSERT(iseq_call_data_words, sizeof(struct rb_call_data) == ISEQ_CALL_DATA_WORDS * sizeof(VALUE));

static size_t
iseq_encoded_prefix_size(const struct rb_iseq_constant_body *body)
{
    return ISEQ_IS_BYTESIZE(body) + iseq_body_ci_size(body) * sizeof(struct rb_call_data) +
        iseq_opt_table_size(body) * sizeof(VALUE);
}

static size_t
iseq_encoded_alloc_size(const struct rb_iseq_constant_body *body, bool mark_bits)
{
    size_t iseq_size = iseq_body_iseq_size(body);
    return iseq_encoded_prefix_size(body) +
        (iseq_size + (mark_bits ? ISEQ_MBITS_BUFLEN(iseq_size) : 0)) * sizeof(VALUE);
}

/* The instructions are not zeroed: the GC reads an instruction slot only once
 * its bit is set, and nothing else reads them before the iseq is executable. */
VALUE *
rb_iseq_encoded_alloc(struct rb_iseq_constant_body *body, bool mark_bits)
{
    size_t prefix_size = iseq_encoded_prefix_size(body);
    unsigned int iseq_size = iseq_body_iseq_size(body);
    char *buf = ruby_xmalloc(iseq_encoded_alloc_size(body, mark_bits));
    VALUE *iseq_encoded = (VALUE *)(buf + prefix_size);
    memset(buf, 0, prefix_size);
    if (mark_bits) MEMZERO(iseq_encoded + iseq_size, iseq_bits_t, ISEQ_MBITS_BUFLEN(iseq_size));
    body->has_mark_bits = mark_bits;
    body->iseq_encoded = iseq_encoded;
    return iseq_encoded;
}

static void
iseq_encoded_free(const struct rb_iseq_constant_body *body)
{
    if (!body->iseq_encoded) return;

    ruby_xfree_sized((char *)body->iseq_encoded - iseq_encoded_prefix_size(body),
                     iseq_encoded_alloc_size(body, body->has_mark_bits));
}

/* For a loaded iseq dumped without mark bits: a symbol that was static when
 * dumped may already exist as a dynamic symbol in the loading process. */
VALUE *
rb_iseq_encoded_add_mark_bits(struct rb_iseq_constant_body *body, unsigned int code_index)
{
    RUBY_ASSERT(!body->has_mark_bits);

    size_t prefix_size = iseq_encoded_prefix_size(body);
    unsigned int iseq_size = iseq_body_iseq_size(body);
    uintptr_t old_code = (uintptr_t)body->iseq_encoded;
    char *buf = ruby_xrealloc_sized((char *)body->iseq_encoded - prefix_size,
                                    iseq_encoded_alloc_size(body, true), iseq_encoded_alloc_size(body, false));
    VALUE *code = (VALUE *)(buf + prefix_size);
    MEMZERO(code + iseq_size, iseq_bits_t, ISEQ_MBITS_BUFLEN(iseq_size));
    body->iseq_encoded = code;
    body->has_mark_bits = true;

    for (unsigned int pos = 0; pos < code_index; pos += insn_len(code[pos])) {
        const char *types = insn_op_types(code[pos]);
        for (unsigned int j = 0; types[j] && pos + 1 + j < code_index; j++) {
            switch (types[j]) {
              case TS_IC:
              case TS_IVC:
              case TS_ICVARC:
              case TS_CALLDATA:
                code[pos + 1 + j] += (uintptr_t)code - old_code;
                break;
              default:
                break;
            }
        }
    }
    return code;
}

ID *
rb_iseq_local_table_alloc(unsigned int size, unsigned int kw_default_values_size)
{
    VALUE *buf = ALLOC_N(VALUE, size + kw_default_values_size);
    /* Zeroed, as they are marked as soon as the keyword parameters are set. */
    MEMZERO(buf + size, VALUE, kw_default_values_size);
    return (ID *)buf;
}

/* Must be called before the keyword parameters are set, if the local
 * table was allocated without room for their default values. */
void
rb_iseq_local_table_reserve_kw_default_values(struct rb_iseq_constant_body *body, unsigned int kw_default_values_size)
{
    RUBY_ASSERT(iseq_kw_default_values_size(body) == 0);
    if (kw_default_values_size == 0) return;

    unsigned int size = body->local_table_size;
    VALUE *buf = (VALUE *)body->local_table;
    SIZED_REALLOC_N(buf, VALUE, size + kw_default_values_size, size);
    MEMZERO(buf + size, VALUE, kw_default_values_size);
    body->local_table = (ID *)buf;
}

static void
iseq_local_table_free(const struct rb_iseq_constant_body *body)
{
    if (LIKELY(body->local_table != rb_iseq_shared_exc_local_tbl)) {
        SIZED_FREE_N(body->local_table, body->local_table_size + iseq_kw_default_values_size(body));
    }
}

static rb_code_location_t *
iseq_code_location_ext(const struct rb_iseq_constant_body *body)
{
    uint64_t v = body->location.packed_code_location;
    return v & (ISEQ_LOC_PACKED | ISEQ_LOC_NONE) ? NULL : (rb_code_location_t *)(uintptr_t)v;
}

void
rb_iseq_code_location_set(struct rb_iseq_constant_body *body, const rb_code_location_t *loc)
{
    RUBY_ASSERT(!iseq_code_location_ext(body));

    if (loc->beg_pos.lineno == 0 && loc->beg_pos.column == 0 && loc->end_pos.lineno == -1 && loc->end_pos.column == -1) {
        body->location.packed_code_location = ISEQ_LOC_NONE;
        return;
    }

    int64_t lineno = (int64_t)loc->beg_pos.lineno - body->location.first_lineno + (1 << (ISEQ_LOC_LINENO_BITS - 1));
    int64_t lines = (int64_t)loc->end_pos.lineno - loc->beg_pos.lineno;
    int64_t beg_column = loc->beg_pos.column, end_column = loc->end_pos.column;
    if ((uint64_t)lineno >> ISEQ_LOC_LINENO_BITS || (uint64_t)lines >> ISEQ_LOC_LINES_BITS ||
        (uint64_t)beg_column >> ISEQ_LOC_COLUMN_BITS || (uint64_t)end_column >> ISEQ_LOC_COLUMN_BITS) {
        rb_code_location_t *ext = ALLOC(rb_code_location_t);
        *ext = *loc;
        body->location.packed_code_location = (uintptr_t)ext;
        return;
    }

    uint64_t v = (uint64_t)end_column;
    v = v << ISEQ_LOC_COLUMN_BITS | (uint64_t)beg_column;
    v = v << ISEQ_LOC_LINES_BITS | (uint64_t)lines;
    v = v << ISEQ_LOC_LINENO_BITS | (uint64_t)lineno;
    body->location.packed_code_location = v << 2 | ISEQ_LOC_PACKED;
}

static void
iseq_param_free(struct rb_iseq_constant_body *body)
{
    if (!iseq_param_ext_p(body)) return;

    struct rb_iseq_parameters *param = iseq_param_ext(body);
    ruby_xfree_sized(param, iseq_param_ext_size(iseq_param_ext_keyword(body) != NULL));
}

void
rb_iseq_free(const rb_iseq_t *iseq)
{
    RUBY_FREE_ENTER("iseq");

    if (iseq && ISEQ_BODY(iseq)) {
        iseq_clear_ic_references(iseq);
        struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
#if USE_YJIT
        if (rb_yjit_enabled_p) rb_yjit_iseq_free(iseq);
        if (FL_TEST_RAW((VALUE)iseq, ISEQ_TRANSLATED)) {
            RUBY_ASSERT(ATOMIC_U64_LOAD_RELAXED(rb_yjit_live_iseq_count) > 0);
            ATOMIC_U64_FETCH_ADD_RELAXED(rb_yjit_live_iseq_count, -1);
        }
#endif
#if USE_ZJIT
        if (rb_zjit_enabled_p) rb_zjit_iseq_free(iseq);
#endif
#if USE_YJIT || USE_ZJIT
        struct rb_iseq_jit_data *jit_data = rb_iseq_jit_data(iseq);
        if (jit_data) ruby_mimfree(jit_data);
#endif
        iseq_encoded_free(body);
        iseq_insn_info_free(body);
        rb_iseq_catch_table_set(iseq, NULL);
        SIZED_FREE(iseq_code_location_ext(body));

        ISEQ_ORIGINAL_ISEQ_CLEAR(iseq);
        if (body->sizes_overflowed) {
            ruby_xfree_sized(body->variable, sizeof(struct rb_iseq_variable_with_sizes));
        }
        else if (body->variable) {
            SIZED_FREE(body->variable);
        }

        iseq_local_table_free(body);
        iseq_param_free(body);
        if (!ISEQ_LVAR_STATES_EMBED_P(body->local_table_size)) {
            SIZED_FREE_N(body->lvar_states.list, ISEQ_LVAR_STATES_BUFLEN(body->local_table_size));
        }

        compile_data_free(ISEQ_COMPILE_DATA(iseq));
        ruby_xfree_sized(body, rb_iseq_constant_body_size(body->has_parent));
    }

    RUBY_FREE_LEAVE("iseq");
}

static void
iseq_variable_init(struct rb_iseq_variable *v)
{
    *v = (struct rb_iseq_variable){ .script_lines = Qnil };
}

/* CAS-publish the out-of-lined variable struct: concurrent callers (e.g. two
 * dumpers hitting rb_iseq_original_iseq on a shared iseq) can each build a
 * copy, mirroring the original_iseq CAS in compile.c. */
struct rb_iseq_variable *
rb_iseq_variable_ensure(rb_iseq_t *iseq)
{
    struct rb_iseq_variable *v = RUBY_ATOMIC_PTR_LOAD(ISEQ_BODY(iseq)->variable);
    if (v) return v;
    v = ALLOC(struct rb_iseq_variable);
    iseq_variable_init(v);
    struct rb_iseq_variable *prev = ATOMIC_PTR_CAS(ISEQ_BODY(iseq)->variable, NULL, v);
    if (prev) {
        SIZED_FREE(v);
        v = prev;
    }
    return v;
}

/* Sizes are only set while building, before the iseq is shared, so the variable can move. */
static struct rb_iseq_sizes *
iseq_overflowed_sizes_ensure(rb_iseq_t *iseq)
{
    struct rb_iseq_constant_body *body = ISEQ_BODY(iseq);
    struct rb_iseq_variable_with_sizes *vc = (struct rb_iseq_variable_with_sizes *)body->variable;
    if (!body->sizes_overflowed) {
        if (body->variable) {
            vc = ruby_xrealloc_sized(body->variable, sizeof(struct rb_iseq_variable_with_sizes),
                                     sizeof(struct rb_iseq_variable));
        }
        else {
            vc = ALLOC(struct rb_iseq_variable_with_sizes);
            iseq_variable_init(&vc->variable);
        }
        body->variable = &vc->variable;
        body->sizes_overflowed = true;
    }
    return &vc->sizes;
}

#define ISEQ_SIZE_FITS(n, bits) ((n) < (1U << (bits)))

static void
iseq_set_sizes(rb_iseq_t *iseq, const struct rb_iseq_sizes *c)
{
    struct rb_iseq_constant_body *body = ISEQ_BODY(iseq);

    if (!body->sizes_overflowed &&
        ISEQ_SIZE_FITS(c->iseq_size, ISEQ_SIZE_BITS) &&
        ISEQ_SIZE_FITS(c->ic_size, ISEQ_IC_SIZE_BITS) &&
        ISEQ_SIZE_FITS(c->ivc_size, ISEQ_IVC_SIZE_BITS) &&
        ISEQ_SIZE_FITS(c->icvarc_size, ISEQ_ICVARC_SIZE_BITS) &&
        ISEQ_SIZE_FITS(c->ci_size, ISEQ_CI_SIZE_BITS)) {
        body->iseq_size_packed = c->iseq_size;
        body->ic_size_packed = c->ic_size;
        body->ivc_size_packed = c->ivc_size;
        body->icvarc_size_packed = c->icvarc_size;
        body->ci_size_packed = c->ci_size;
    }
    else {
        *iseq_overflowed_sizes_ensure(iseq) = *c;
    }
}

static struct rb_iseq_sizes
iseq_sizes(const struct rb_iseq_constant_body *body)
{
    struct rb_iseq_sizes c = {
        .iseq_size = iseq_body_iseq_size(body),
        .ic_size = iseq_body_ic_size(body),
        .ivc_size = iseq_body_ivc_size(body),
        .icvarc_size = iseq_body_icvarc_size(body),
        .ci_size = iseq_body_ci_size(body),
    };
    return c;
}

void
rb_iseq_set_iseq_size(rb_iseq_t *iseq, unsigned int iseq_size)
{
    struct rb_iseq_sizes c = iseq_sizes(ISEQ_BODY(iseq));
    c.iseq_size = iseq_size;
    iseq_set_sizes(iseq, &c);
}

void
rb_iseq_set_cache_sizes(rb_iseq_t *iseq, unsigned int ic_size, unsigned int ivc_size,
                        unsigned int icvarc_size, unsigned int ci_size)
{
    struct rb_iseq_sizes c = iseq_sizes(ISEQ_BODY(iseq));
    c.ic_size = ic_size;
    c.ivc_size = ivc_size;
    c.icvarc_size = icvarc_size;
    c.ci_size = ci_size;
    iseq_set_sizes(iseq, &c);
}

void
rb_iseq_coverage_set(rb_iseq_t *iseq, VALUE cov)
{
    if (!RTEST(cov) && !ISEQ_VARIABLE(iseq)) return;
    struct rb_iseq_variable *v = rb_iseq_variable_ensure(iseq);
    RB_OBJ_WRITE(iseq, &v->coverage, cov);
}

void
rb_iseq_catch_table_set(const rb_iseq_t *iseq, struct iseq_catch_table *table)
{
    struct iseq_catch_table *old = iseq_catch_table(ISEQ_BODY(iseq));
    if (old) ruby_xfree_sized(old, iseq_catch_table_bytes(old->size));
    if (!table && !ISEQ_VARIABLE(iseq)) return;
    rb_iseq_variable_ensure((rb_iseq_t *)iseq)->catch_table = table;
}

void
rb_iseq_pc2branchindex_set(rb_iseq_t *iseq, VALUE h)
{
    if (!RTEST(h) && !ISEQ_VARIABLE(iseq)) return;
    struct rb_iseq_variable *v = rb_iseq_variable_ensure(iseq);
    RB_OBJ_WRITE(iseq, &v->pc2branchindex, h);
}

void
rb_iseq_mandatory_only_iseq_set(rb_iseq_t *iseq, const rb_iseq_t *mandatory_only_iseq)
{
    if (!mandatory_only_iseq && !ISEQ_VARIABLE(iseq)) return;
    struct rb_iseq_variable *v = rb_iseq_variable_ensure(iseq);
    RB_OBJ_WRITE(iseq, &v->mandatory_only_iseq, mandatory_only_iseq);
}

rb_snum_t
rb_iseq_flip_cnt_increment(const rb_iseq_t *iseq)
{
    struct rb_iseq_variable *v = rb_iseq_variable_ensure((rb_iseq_t *)iseq);
    rb_snum_t cnt = v->flip_count;
    v->flip_count += 1;
    return cnt;
}

typedef VALUE iseq_value_itr_t(void *ctx, VALUE obj);

static inline void
iseq_scan_bits(const struct rb_gc_mark_ctx *ctx, unsigned int page, iseq_bits_t bits, VALUE *code, VALUE *original_iseq)
{
    unsigned int offset;
    unsigned int page_offset = (page * ISEQ_MBITS_BITLENGTH);

    while (bits) {
        offset = ntz_intptr(bits);
        if (original_iseq) {
            VALUE op = original_iseq[page_offset + offset];
            rb_gc_mark_and_move_ctx(ctx, &code[page_offset + offset]);
            VALUE newop = code[page_offset + offset];
            if (op != newop) {
                original_iseq[page_offset + offset] = newop;
            }
        }
        else {
            rb_gc_mark_and_move_ctx(ctx, &code[page_offset + offset]);
        }
        bits &= bits - 1; // Reset Lowest Set Bit (BLSR)
    }
}

static void
rb_iseq_mark_and_move_each_body_value(const struct rb_gc_mark_ctx *ctx, const rb_iseq_t *iseq, VALUE *original_iseq)
{
    unsigned int size;
    VALUE *code;
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);

    size = iseq_body_iseq_size(body);
    code = body->iseq_encoded;

    if (body->iseq_encoded) {
        // IVC entries hold no references
        IC ics = ISEQ_IS_IC_ENTRIES(body);
        const unsigned int ic_size = iseq_body_ic_size(body);
        for (unsigned int i = 0; i < ic_size; i++) {
            if (ics[i].entry) {
                rb_gc_mark_and_move_ptr_ctx(ctx, &ics[i].entry);
            }
        }

        ICVARC icvarcs = ISEQ_IS_ICVARC_ENTRIES(body);
        const unsigned int icvarc_size = iseq_body_icvarc_size(body);
        for (unsigned int i = 0; i < icvarc_size; i++) {
            if (icvarcs[i].entry) {
                rb_gc_mark_and_move_ctx(ctx, (VALUE *)&icvarcs[i].entry);
            }
        }
    }

    // Embedded VALUEs
    const iseq_bits_t *mark_bits = ISEQ_MARK_BITS(body);
    if (mark_bits) {
        for (unsigned int i = 0; i < ISEQ_MBITS_BUFLEN(size); i++) {
            iseq_scan_bits(ctx, i, mark_bits[i], code, original_iseq);
        }
    }
}

static void
iseq_catch_table_mark_and_move(const struct rb_gc_mark_ctx *ctx, struct iseq_catch_table *table)
{
    if (!table) return;

    for (unsigned int i = 0; i < table->size; i++) {
        struct iseq_catch_table_entry *entry;
        entry = UNALIGNED_MEMBER_PTR(table, entries[i]);
        if (entry->iseq) {
            rb_gc_mark_and_move_ptr_ctx(ctx, &entry->iseq);
        }
    }
}

static bool
cc_is_active(const struct rb_callcache *cc)
{
    RUBY_ASSERT(cc);
    RUBY_ASSERT(vm_cc_markable(cc));

    return vm_cc_valid(cc) && !METHOD_ENTRY_INVALIDATED(vm_cc_cme(cc));
}

rb_iseq_t *rb_iseq_freed_root;

/* A TOP or class body without locals is referenced weakly by the iseqs and envs
 * under it: once it has run, nothing needs more than its type and empty local
 * table, which rb_iseq_freed_root stands in for after it is freed. */
void
rb_iseq_mark_and_move_ancestor(const struct rb_gc_mark_ctx *ctx, VALUE holder, rb_iseq_t **ptr, bool reference_updating)
{
    // rb_iseq_freed_root is a pinned root of the main Ractor
    if (!*ptr || *ptr == rb_iseq_freed_root) return;
    if (!reference_updating && FL_TEST_RAW(holder, RUBY_FL_WEAK_REFERENCE)) {
        RUBY_ASSERT(FL_TEST_RAW((VALUE)*ptr, ISEQ_WEAKLY_REFERENCED));
        return;
    }
    rb_gc_mark_and_move_ptr_ctx(ctx, ptr);
}

// Set before any child is created, so that every holder can be declared at birth.
void
rb_iseq_check_weakly_referenced(rb_iseq_t *iseq)
{
    const struct rb_iseq_constant_body *body = ISEQ_BODY(iseq);
    if ((body->type == ISEQ_TYPE_TOP || body->type == ISEQ_TYPE_CLASS) &&
            body->local_table_size == 0 && NIL_P(ISEQ_SCRIPT_LINES(iseq))) {
        FL_SET_RAW((VALUE)iseq, ISEQ_WEAKLY_REFERENCED);
    }
    else {
        FL_UNSET_RAW((VALUE)iseq, ISEQ_WEAKLY_REFERENCED);
    }
}

void
rb_iseq_declare_weak_holder(VALUE holder, const rb_iseq_t *ancestor)
{
    if (ancestor && (VALUE)ancestor != holder && FL_TEST_RAW((VALUE)ancestor, ISEQ_WEAKLY_REFERENCED)) {
        rb_gc_declare_weak_references(holder);
    }
}

// A class body is its own local iseq: its weak ancestor is the enclosing body.
void
rb_iseq_declare_weak_iseq_holder(rb_iseq_t *iseq)
{
    const struct rb_iseq_parent_link *link = ISEQ_PARENT_LINK(ISEQ_BODY(iseq));
    rb_iseq_declare_weak_holder((VALUE)iseq, link->local_iseq != iseq ? link->local_iseq : link->parent_iseq);
}

static bool
handle_weak_ancestor(void *objspace, rb_iseq_t **ptr)
{
    if (!*ptr) return false;
    if (!rb_gc_handle_weak_references_alive_p(objspace, (VALUE)*ptr)) {
        *ptr = rb_iseq_freed_root;
        return false;
    }
    return FL_TEST_RAW((VALUE)*ptr, ISEQ_WEAKLY_REFERENCED);
}

// Once every ancestor is freed, the holder only points at the immortal
// rb_iseq_freed_root and no longer needs to be processed on each GC.
void
rb_iseq_handle_env_weak_references(rb_env_t *env, void *objspace)
{
    if (!handle_weak_ancestor(objspace, &env->iseq)) {
        FL_UNSET_RAW((VALUE)env, RUBY_FL_WEAK_REFERENCE);
    }
}

void
rb_iseq_handle_weak_references(rb_iseq_t *iseq, void *objspace)
{
    struct rb_iseq_constant_body *body = ISEQ_BODY(iseq);
    bool weak = false;

    if (body && body->has_parent) {
        struct rb_iseq_parent_link *link = ISEQ_PARENT_LINK(body);
        if (link->local_iseq != iseq) weak |= handle_weak_ancestor(objspace, &link->local_iseq);
        weak |= handle_weak_ancestor(objspace, (rb_iseq_t **)&link->parent_iseq);
    }
    if (!weak) FL_UNSET_RAW((VALUE)iseq, RUBY_FL_WEAK_REFERENCE);
}

// Process.warmup assumes the remaining ancestors stay alive.
void
rb_iseq_stop_weak_references(VALUE obj)
{
    if (rb_obj_is_iseq(obj)) {
        FL_UNSET_RAW(obj, ISEQ_WEAKLY_REFERENCED);
        if (FL_TEST_RAW(obj, RUBY_FL_WEAK_REFERENCE)) {
            struct rb_iseq_parent_link *link = ISEQ_PARENT_LINK(ISEQ_BODY((rb_iseq_t *)obj));
            FL_UNSET_RAW(obj, RUBY_FL_WEAK_REFERENCE);
            // While weak, the ancestor was never marked through this holder,
            // so the GC never checked this old-to-young relation.
            RB_OBJ_WRITTEN(obj, Qundef, (VALUE)link->local_iseq);
            RB_OBJ_WRITTEN(obj, Qundef, (VALUE)link->parent_iseq);
        }
    }
    else if (imemo_type_p(obj, imemo_env) && FL_TEST_RAW(obj, RUBY_FL_WEAK_REFERENCE)) {
        FL_UNSET_RAW(obj, RUBY_FL_WEAK_REFERENCE);
        RB_OBJ_WRITTEN(obj, Qundef, (VALUE)((rb_env_t *)obj)->iseq);
    }
}

void
rb_iseq_mark_and_move(const struct rb_gc_mark_ctx *ctx, rb_iseq_t *iseq, bool reference_updating)
{
    RUBY_MARK_ENTER("iseq");

    if (ISEQ_BODY(iseq)) {
        struct rb_iseq_constant_body *body = ISEQ_BODY(iseq);

        rb_iseq_mark_and_move_each_body_value(ctx, iseq, reference_updating ? ISEQ_ORIGINAL_ISEQ(iseq) : NULL);

        struct rb_iseq_variable *v = ISEQ_VARIABLE(iseq);
        if (v) {
            rb_gc_mark_and_move_ctx(ctx, &v->script_lines);
            if (v->mandatory_only_iseq) rb_gc_mark_and_move_ptr_ctx(ctx, &v->mandatory_only_iseq);
        }
        rb_gc_mark_and_move_ctx(ctx, &body->location.label);
        rb_gc_mark_and_move_ctx(ctx, &body->location.pathobj);
        if (body->has_parent) {
            struct rb_iseq_parent_link *link = ISEQ_PARENT_LINK(body);
            rb_iseq_t **parent = (rb_iseq_t **)&link->parent_iseq;
            if (link->local_iseq == iseq) {
                rb_gc_mark_and_move_ptr_ctx(ctx, &link->local_iseq);
                rb_iseq_mark_and_move_ancestor(ctx, (VALUE)iseq, parent, reference_updating);
            }
            else {
                // A parent other than the local iseq is a block, never a weak ancestor.
                if (*parent == link->local_iseq) {
                    rb_iseq_mark_and_move_ancestor(ctx, (VALUE)iseq, parent, reference_updating);
                }
                else if (*parent) {
                    rb_gc_mark_and_move_ptr_ctx(ctx, parent);
                }
                rb_iseq_mark_and_move_ancestor(ctx, (VALUE)iseq, &link->local_iseq, reference_updating);
            }
        }

        if (body->iseq_encoded) {
            struct rb_call_data *cds = iseq_call_data(body);
            const unsigned int ci_size = iseq_body_ci_size(body);
            for (unsigned int i = 0; i < ci_size; i++) {

                if (cds[i].ci) rb_gc_mark_and_move_ptr_ctx(ctx, &cds[i].ci);

                const struct rb_callcache *cc = cds[i].cc;
                if (!cc || cc == &rb_vm_empty_cc || cc == &rb_vm_empty_cc_for_super ||
                    cc == &rb_vm_uncached_cc) {
                    // No need for marking, reference updating, or clearing
                    // We also want to avoid reassigning to improve CoW
                    continue;
                }

                if (reference_updating) {
                    rb_gc_update_moved_ptr_ctx(ctx, &cds[i].cc);
                }
                else {
                    if (cc_is_active(cc)) {
                        rb_gc_mark_movable_ctx(ctx, (VALUE)cc);
                    }
                    else {
                        // Either the CC or CME has been invalidated. Replace
                        // it with the empty CC so that it can be GC'd.
                        cds[i].cc = &rb_vm_empty_cc;
                    }
                }
            }
        }

        /* Prism sets the keyword parameters before allocating the local table. */
        if (body->local_table) {
            VALUE *default_values = iseq_param_kw_default_values(body);
            unsigned int size = iseq_kw_default_values_size(body);
            for (unsigned int i = 0; i < size; i++) {
                rb_gc_mark_and_move_ctx(ctx, &default_values[i]);
            }
        }

        iseq_catch_table_mark_and_move(ctx, iseq_catch_table(body));

#if USE_YJIT || USE_ZJIT
        /* The JIT payload's critical section is the VM lock (racing other Ractors'
         * compile/invalidate). Iseqs are born shareable, so a multi-Ractor local GC
         * never traverses them. */
        const bool jit_payload_lock_p = rb_gc_multi_objspace_p();
        struct rb_iseq_jit_data *jit_data = rb_iseq_jit_data(iseq);
        void *jit_payload = jit_data ? jit_data->payload : NULL;
        bool jit_payload_p = jit_payload != NULL;
#endif
        if (reference_updating) {
#if USE_YJIT || USE_ZJIT
            if (jit_payload_p) {
                if (jit_payload_lock_p) {
                    RB_VM_LOCKING_NO_BARRIER() {
# if USE_YJIT
                        if (rb_yjit_enabled_p) rb_yjit_iseq_update_references(iseq);
# endif
# if USE_ZJIT
                        if (rb_zjit_enabled_p) rb_zjit_iseq_update_references(jit_payload);
# endif
                    }
                }
                else {
# if USE_YJIT
                    if (rb_yjit_enabled_p) rb_yjit_iseq_update_references(iseq);
# endif
# if USE_ZJIT
                    if (rb_zjit_enabled_p) rb_zjit_iseq_update_references(jit_payload);
# endif
                }
            }
#endif
        }
        else {
            // TODO: check jit payload
            if (!rb_gc_checking_shareable_ctx(ctx)) {
#if USE_YJIT || USE_ZJIT
                if (jit_payload_p) {
                    if (jit_payload_lock_p) {
                        RB_VM_LOCKING_NO_BARRIER() {
# if USE_YJIT
                            if (rb_yjit_enabled_p) rb_yjit_iseq_mark(jit_payload);
# endif
# if USE_ZJIT
                            if (rb_zjit_enabled_p) rb_zjit_iseq_mark(jit_payload);
# endif
                        }
                    }
                    else {
# if USE_YJIT
                        if (rb_yjit_enabled_p) rb_yjit_iseq_mark(jit_payload);
# endif
# if USE_ZJIT
                        if (rb_zjit_enabled_p) rb_zjit_iseq_mark(jit_payload);
# endif
                    }
                }
#endif
            }
        }

        // TODO: ractor aware coverage
        if (!rb_gc_checking_shareable_ctx(ctx)) {
            if (v) {
                rb_gc_mark_and_move_ctx(ctx, &v->coverage);
                rb_gc_mark_and_move_ctx(ctx, &v->pc2branchindex);
            }
        }
    }

    if (FL_TEST_RAW((VALUE)iseq, ISEQ_NOT_LOADED_YET)) {
        if (!rb_gc_checking_shareable_ctx(ctx)) {
            rb_gc_mark_and_move_ctx(ctx, &iseq->aux.loader.obj);
        }
    }
    else if (FL_TEST_RAW((VALUE)iseq, ISEQ_USE_COMPILE_DATA)) {
        if (!rb_gc_checking_shareable_ctx(ctx)) {
            const struct iseq_compile_data *const compile_data = ISEQ_COMPILE_DATA(iseq);

            rb_iseq_mark_and_move_insn_storage(compile_data->insn.storage_head);

            rb_gc_mark_and_move_ctx(ctx, (VALUE *)&compile_data->err_info);
            rb_gc_mark_and_move_ctx(ctx, (VALUE *)&compile_data->catch_table_ary);
            iseq_catch_table_mark_and_move(ctx, compile_data->catch_table);
        }
    }
    else {
        /* executable */
        VM_ASSERT(ISEQ_EXECUTABLE_P(iseq));
    }

    RUBY_MARK_LEAVE("iseq");
}

static size_t
iseq_param_memsize(const struct rb_iseq_constant_body *body)
{
    if (!iseq_param_ext_p(body)) return 0;

    return iseq_param_ext_size(iseq_param_ext_keyword(body) != NULL);
}

size_t
rb_iseq_memsize(const rb_iseq_t *iseq)
{
    size_t size = 0; /* struct already counted as RVALUE size */
    const struct rb_iseq_constant_body *body = ISEQ_BODY(iseq);
    const struct iseq_compile_data *compile_data;

    /* TODO: should we count original_iseq? */

    if (ISEQ_EXECUTABLE_P(iseq) && body) {
        size += rb_iseq_constant_body_size(body->has_parent);
        if (body->sizes_overflowed) size += sizeof(struct rb_iseq_variable_with_sizes);
        else if (body->variable) size += sizeof(struct rb_iseq_variable);
        size += iseq_encoded_alloc_size(body, body->has_mark_bits);
        size += iseq_insn_info_memsize(body);
        size += body->local_table_size * sizeof(ID); // body->local_table
        size += iseq_kw_default_values_size(body) * sizeof(VALUE);
        if (!ISEQ_LVAR_STATES_EMBED_P(body->local_table_size) && body->lvar_states.list) {
            size += ISEQ_LVAR_STATES_BUFLEN(body->local_table_size) * sizeof(uint8_t);
        }
        if (iseq_catch_table(body)) {
            size += iseq_catch_table_bytes(iseq_catch_table(body)->size);
        }

        size += iseq_param_memsize(body);
        if (iseq_code_location_ext(body)) size += sizeof(rb_code_location_t);

        // TODO: should we count imemo_callinfo?

#if USE_YJIT || USE_ZJIT
        if (rb_iseq_jit_data(iseq)) size += sizeof(struct rb_iseq_jit_data);
#endif
    }

    compile_data = ISEQ_COMPILE_DATA(iseq);
    if (compile_data) {
        struct iseq_compile_data_storage *cur;

        size += sizeof(struct iseq_compile_data);

        cur = compile_data->node.storage_head;
        while (cur) {
            size += cur->size + offsetof(struct iseq_compile_data_storage, buff);
            cur = cur->next;
        }
    }

    return size;
}

#define ISEQ_PARAM_PACKED_KW_REQUIRED_MAX (UINT8_MAX >> 1)

static bool
iseq_param_packable_p(const struct rb_iseq_parameters *param, const struct rb_iseq_param_keyword *keyword)
{
    const struct rb_iseq_param_flags *flags = &param->flags;

    if (param->opt_num < 0 || param->opt_num > UINT8_MAX) return false;
    if (param->lead_num < 0 || param->lead_num > UINT8_MAX) return false;
    if (param->post_num < 0 || param->post_num > UINT8_MAX) return false;
    if (param->size > UINT8_MAX) return false;
    if (flags->has_block && param->block_start != (int)param->size - 1) return false;

    if (flags->has_kw || flags->has_kwrest) {
        int kw_start = param->lead_num + param->opt_num + flags->has_rest + param->post_num;

        if (keyword->num < 0 || keyword->num > UINT8_MAX) return false;
        if (keyword->required_num < 0 || keyword->required_num > ISEQ_PARAM_PACKED_KW_REQUIRED_MAX) return false;
        if (flags->has_kw && keyword->bits_start != kw_start + keyword->num) return false;
        if (flags->has_kwrest && keyword->rest_start != kw_start + (flags->has_kw ? keyword->num + 1 : 0)) return false;
    }
    return true;
}

void
rb_iseq_param_get(const struct rb_iseq_constant_body *body, struct rb_iseq_parameters *param)
{
    if (iseq_param_ext_p(body)) {
        *param = *iseq_param_ext(body);
        return;
    }

    *param = (struct rb_iseq_parameters) {
        .flags = body->param.packed.flags,
        .size = body->param.packed.size,
        .lead_num = body->param.packed.lead_num,
        .opt_num = body->param.packed.opt_num,
        .post_num = body->param.packed.post_num,
        .block_start = iseq_param_block_start(body),
    };
}

void
rb_iseq_param_get_keyword(const struct rb_iseq_constant_body *body, struct rb_iseq_param_keyword *keyword)
{
    struct rb_iseq_param_flags flags = iseq_param_flags(body);
    *keyword = (struct rb_iseq_param_keyword) {
        .num = iseq_param_kw_num(body),
        .required_num = iseq_param_kw_required_num(body),
        .bits_start = flags.has_kw ? iseq_param_kw_bits_start(body) : 0,
        .rest_start = flags.has_kwrest ? iseq_param_kw_rest_start(body) : 0,
    };
}

static void
iseq_param_set_ext(struct rb_iseq_constant_body *body, struct rb_iseq_parameters *ext)
{
    body->param.bits = (uintptr_t)ext;
    RUBY_ASSERT(iseq_param_ext_p(body));
}

/* keyword is only read when param has has_kw or has_kwrest. */
void
rb_iseq_param_set(struct rb_iseq_constant_body *body, const struct rb_iseq_parameters *param,
                  const struct rb_iseq_param_keyword *keyword)
{
    RUBY_ASSERT(!iseq_param_ext_p(body));

    bool has_keyword = param->flags.has_kw || param->flags.has_kwrest;

    if (iseq_param_packable_p(param, keyword)) {
        int kw_num = has_keyword ? keyword->num : 0;
        int kw_required_num = has_keyword ? keyword->required_num : 0;

        body->param = (union rb_iseq_param_word){ .packed = {
            .tag = 1 | (kw_required_num << 1),
            .flags = param->flags,
            .lead_num = param->lead_num,
            .post_num = param->post_num,
            .size = param->size,
            .kw_num = kw_num,
            .opt_num = param->opt_num,
        } };
    }
    else if (has_keyword) {
        struct rb_iseq_parameters_and_keyword *ext = ALLOC(struct rb_iseq_parameters_and_keyword);
        ext->param = *param;
        ext->keyword = *keyword;
        iseq_param_set_ext(body, &ext->param);
    }
    else {
        struct rb_iseq_parameters *ext = ALLOC(struct rb_iseq_parameters);
        *ext = *param;
        iseq_param_set_ext(body, ext);
    }
}

struct rb_iseq_parameters *
rb_iseq_param_unpack(struct rb_iseq_constant_body *body)
{
    if (!iseq_param_ext_p(body)) {
        struct rb_iseq_param_flags flags = iseq_param_flags(body);
        if (flags.has_kw || flags.has_kwrest) {
            struct rb_iseq_parameters_and_keyword *ext = ALLOC(struct rb_iseq_parameters_and_keyword);
            rb_iseq_param_get(body, &ext->param);
            rb_iseq_param_get_keyword(body, &ext->keyword);
            iseq_param_set_ext(body, &ext->param);
        }
        else {
            struct rb_iseq_parameters *ext = ALLOC(struct rb_iseq_parameters);
            rb_iseq_param_get(body, ext);
            iseq_param_set_ext(body, ext);
        }
    }
    return iseq_param_ext(body);
}

/* Must come before any rb_iseq_param_unpack() on body, so that the keyword
 * parameters are allocated along with the others. */
struct rb_iseq_param_keyword *
rb_iseq_param_add_keyword(struct rb_iseq_constant_body *body, bool rest)
{
    RUBY_ASSERT_ALWAYS(!iseq_param_ext_p(body));

    struct rb_iseq_parameters_and_keyword *ext = ALLOC(struct rb_iseq_parameters_and_keyword);
    rb_iseq_param_get(body, &ext->param);
    if (rest) {
        ext->param.flags.has_kwrest = true;
    }
    else {
        ext->param.flags.has_kw = true;
    }
    ext->keyword = (struct rb_iseq_param_keyword){0};
    iseq_param_set_ext(body, &ext->param);
    return &ext->keyword;
}

void
rb_iseq_param_pack(struct rb_iseq_constant_body *body)
{
    if (!iseq_param_ext_p(body)) return;

    struct rb_iseq_parameters *ext = iseq_param_ext(body);
    const struct rb_iseq_param_keyword *keyword = iseq_param_ext_keyword(body);
    if (!iseq_param_packable_p(ext, keyword)) return;

    body->param = (union rb_iseq_param_word){ .packed.tag = 1 };
    rb_iseq_param_set(body, ext, keyword);
    ruby_xfree_sized(ext, iseq_param_ext_size(keyword != NULL));
}

struct rb_iseq_constant_body *
rb_iseq_constant_body_alloc(bool has_parent)
{
    struct rb_iseq_constant_body *iseq_body = ruby_xcalloc(1, rb_iseq_constant_body_size(has_parent));
    iseq_body->has_parent = has_parent;
    iseq_body->param = (union rb_iseq_param_word){ .packed.tag = 1 };
    return iseq_body;
}

static rb_iseq_t *
iseq_alloc(const rb_iseq_t *parent)
{
    rb_iseq_t *iseq = iseq_imemo_alloc();
    ISEQ_BODY(iseq) = rb_iseq_constant_body_alloc(parent != NULL);
    return iseq;
}

VALUE
rb_iseq_pathobj_new(VALUE path, VALUE realpath, bool *no_realpath)
{
    VALUE pathobj;

    if (RB_TYPE_P(path, T_ARRAY)) {
        *no_realpath = false;
        return path;
    }

    VM_ASSERT(RB_TYPE_P(path, T_STRING));
    VM_ASSERT(NIL_P(realpath) || RB_TYPE_P(realpath, T_STRING));

    *no_realpath = NIL_P(realpath);

    if (*no_realpath || path == realpath || rb_str_cmp(path, realpath) == 0) {
        pathobj = rb_fstring(path);
    }
    else {
        realpath = rb_fstring(realpath);
        VALUE fpath = rb_fstring(path);

        pathobj = rb_ary_new_from_args(2, fpath, realpath);
        rb_ary_freeze(pathobj);
        RB_OBJ_SET_SHAREABLE(pathobj);
    }
    return pathobj;
}

void
rb_iseq_pathobj_set(const rb_iseq_t *iseq, VALUE path, VALUE realpath)
{
    bool no_realpath;
    VALUE pathobj = rb_iseq_pathobj_new(path, realpath, &no_realpath);
    RB_OBJ_WRITE(iseq, &ISEQ_BODY(iseq)->location.pathobj, pathobj);
    ISEQ_BODY(iseq)->no_realpath = no_realpath;
}

// Make a dummy iseq for a dummy frame that exposes a path for profilers to inspect
rb_iseq_t *
rb_iseq_alloc_with_dummy_path(VALUE fname)
{
    rb_iseq_t *dummy_iseq = iseq_alloc(NULL);

    ISEQ_BODY(dummy_iseq)->type = ISEQ_TYPE_TOP;

    if (!RB_OBJ_SHAREABLE_P(fname)) {
        RB_OBJ_SET_FROZEN_SHAREABLE(fname);
    }

    RB_OBJ_WRITE(dummy_iseq, &ISEQ_BODY(dummy_iseq)->location.pathobj, fname);
    RB_OBJ_WRITE(dummy_iseq, &ISEQ_BODY(dummy_iseq)->location.label, fname);

    return dummy_iseq;
}

static rb_iseq_location_t *
iseq_location_setup(rb_iseq_t *iseq, VALUE name, VALUE path, VALUE realpath, int first_lineno, const rb_code_location_t *code_location, const int node_id)
{
    rb_iseq_location_t *loc = &ISEQ_BODY(iseq)->location;

    rb_iseq_pathobj_set(iseq, path, realpath);
    RB_OBJ_WRITE(iseq, &loc->label, name);
    loc->first_lineno = first_lineno;

    if (ISEQ_LOCAL(iseq) == iseq && rb_streql_lit(name, "initialize")) {
        iseq_param_flags_ptr(ISEQ_BODY(iseq))->use_block = true;
    }

    if (code_location) {
        loc->node_id = node_id;
        rb_iseq_code_location_set(ISEQ_BODY(iseq), code_location);
    }
    else {
        rb_iseq_code_location_set(ISEQ_BODY(iseq), &(rb_code_location_t){{0, 0}, {-1, -1}});
    }

    return loc;
}

static void
set_relation(rb_iseq_t *iseq, const rb_iseq_t *piseq)
{
    struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    const VALUE type = body->type;

    RUBY_ASSERT(body->has_parent == (piseq != NULL));
    if (!piseq) return;

    struct rb_iseq_parent_link *link = ISEQ_PARENT_LINK(body);
    RB_OBJ_WRITE(iseq, &link->parent_iseq, piseq);

    if (type == ISEQ_TYPE_TOP || type == ISEQ_TYPE_METHOD ||
        type == ISEQ_TYPE_CLASS || type == ISEQ_TYPE_MAIN) {
        link->local_iseq = iseq;
    }
    else {
        RB_OBJ_WRITE(iseq, &link->local_iseq, ISEQ_LOCAL(piseq));
    }
    rb_iseq_declare_weak_iseq_holder(iseq);
}

static struct iseq_compile_data_storage *
new_arena(void)
{
    struct iseq_compile_data_storage * new_arena =
        (struct iseq_compile_data_storage *)
        ALLOC_N(char, INITIAL_ISEQ_COMPILE_DATA_STORAGE_BUFF_SIZE +
                offsetof(struct iseq_compile_data_storage, buff));

    new_arena->pos = 0;
    new_arena->next = 0;
    new_arena->size = INITIAL_ISEQ_COMPILE_DATA_STORAGE_BUFF_SIZE;

    return new_arena;
}

static int
prepare_node_id(const NODE *node)
{
    if (!node) return -1;

    if (nd_type(node) == NODE_SCOPE && RNODE_SCOPE(node)->nd_parent) {
        return nd_node_id(RNODE_SCOPE(node)->nd_parent);
    }

    return nd_node_id(node);
}

static VALUE
prepare_iseq_build(rb_iseq_t *iseq,
                   VALUE name, VALUE path, VALUE realpath, int first_lineno, const rb_code_location_t *code_location, const int node_id,
                   const rb_iseq_t *parent, int isolated_depth, enum rb_iseq_type type,
                   VALUE script_lines, const rb_compile_option_t *option)
{
    VALUE coverage = Qfalse;
    VALUE err_info = Qnil;
    struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);

    if (parent && (type == ISEQ_TYPE_MAIN || type == ISEQ_TYPE_TOP))
        err_info = Qfalse;

    body->type = type;
    set_relation(iseq, parent);

    name = rb_fstring(name);
    iseq_location_setup(iseq, name, path, realpath, first_lineno, code_location, node_id);
    ISEQ_ORIGINAL_ISEQ_CLEAR(iseq);
    if (body->variable) {
        body->variable->flip_count = 0;
        RB_OBJ_WRITE(iseq, &body->variable->script_lines, Qnil);
        RB_OBJ_WRITE(iseq, &body->variable->coverage, Qnil);
    }

    if (!NIL_P(script_lines)) {
        struct rb_iseq_variable *v = rb_iseq_variable_ensure(iseq);
        RB_OBJ_WRITE(iseq, &v->script_lines, rb_ractor_make_shareable(script_lines));
    }

    ISEQ_COMPILE_DATA_ALLOC(iseq);
    RB_OBJ_WRITE(iseq, &ISEQ_COMPILE_DATA(iseq)->err_info, err_info);
    RB_OBJ_WRITE(iseq, &ISEQ_COMPILE_DATA(iseq)->catch_table_ary, Qnil);

    ISEQ_COMPILE_DATA(iseq)->node.storage_head = ISEQ_COMPILE_DATA(iseq)->node.storage_current = new_arena();
    ISEQ_COMPILE_DATA(iseq)->insn.storage_head = ISEQ_COMPILE_DATA(iseq)->insn.storage_current = new_arena();
    ISEQ_COMPILE_DATA(iseq)->isolated_depth = isolated_depth;
    ISEQ_COMPILE_DATA(iseq)->option = option;
    ISEQ_COMPILE_DATA(iseq)->ivar_cache_table = NULL;
    ISEQ_COMPILE_DATA(iseq)->builtin_function_table = GET_VM()->builtin_function_table;

    if (option->coverage_enabled) {
        VALUE coverages = rb_get_coverages();
        if (RTEST(coverages)) {
            coverage = rb_hash_lookup(coverages, rb_iseq_path(iseq));
            if (NIL_P(coverage)) coverage = Qfalse;
        }
    }
    ISEQ_COVERAGE_SET(iseq, coverage);
    if (coverage && ISEQ_BRANCH_COVERAGE(iseq))
        ISEQ_PC2BRANCHINDEX_SET(iseq, rb_ary_hidden_new(0));

    return Qtrue;
}

static inline size_t
iseq_insn_info_index_offset(unsigned int size, unsigned int node_ids_size)
{
    size_t end = offsetof(struct iseq_insn_info, entries) + size * sizeof(struct iseq_insn_info_entry) + node_ids_size;
    return roomof(end, sizeof(uint64_t)) * sizeof(uint64_t);
}

static inline const struct succ_index_table *
iseq_insn_info_succ_index_table(const struct iseq_insn_info *info)
{
    return (const struct succ_index_table *)((const char *)info + iseq_insn_info_index_offset(info->size, info->node_ids_size));
}

static size_t
iseq_insn_info_bytes(unsigned int size, unsigned int node_ids_size, unsigned int iseq_size)
{
    return rbimpl_size_add_or_raise(iseq_insn_info_index_offset(size, node_ids_size),
                                    succ_index_table_bytes(iseq_size));
}

#if VM_INSN_INLINE_INFO
static void
iseq_insn_info_unpack(VALUE *code, unsigned int end)
{
    for (unsigned int pc = 0; pc < end; ) {
        code[pc] = vm_insn_unpack_insn(code[pc]);
        pc += insn_len((int)code[pc]);
    }
}
#endif

static bool
iseq_insn_info_pack(struct rb_iseq_constant_body *body, const struct iseq_insn_info_entry *entries,
                    const unsigned int *positions, unsigned int size)
{
#if VM_INSN_INLINE_INFO
    VALUE *code = (VALUE *)body->iseq_encoded;
    const unsigned int iseq_size = iseq_body_iseq_size(body);
    const long first_lineno = body->location.first_lineno;

    if (size == 0 || positions[0] != 0) return false;

    int16_t prev_lineno_delta = 0;
    unsigned int e = 0;
    for (unsigned int pc = 0; pc < iseq_size; ) {
        VALUE encoded = vm_insn_unpack_insn(code[pc]);
        while (e + 1 < size && positions[e + 1] <= pc) e++;
        const struct iseq_insn_info_entry *entry = &entries[e];
        long delta = (long)entry->line_no - first_lineno;

        if (delta < INT16_MIN || delta > INT16_MAX || (entry->events & ~ISEQ_TRACE_EVENTS)) {
            iseq_insn_info_unpack(code, pc);
            return false;
        }

        code[pc] = vm_insn_pack(encoded, entry->events, prev_lineno_delta);
        prev_lineno_delta = (int16_t)delta;
        pc += insn_len((int)encoded);
    }

    /* Slot 0 holds the last instruction's line, only known at this point. */
    code[0] = vm_insn_pack(vm_insn_unpack_insn(code[0]), vm_insn_unpack_events(code[0]), prev_lineno_delta);
    return true;
#else
    return false;
#endif
}

static void
iseq_node_ids_store(struct rb_iseq_constant_body *body, const uint8_t *node_ids, unsigned int node_ids_size)
{
    STATIC_ASSERT(node_ids_inline_size_bits, ISEQ_NODE_IDS_INLINE_MAX < 16);
    if (node_ids_size <= ISEQ_NODE_IDS_INLINE_MAX) {
        body->node_ids_inline_size = node_ids_size;
        MEMCPY(body->insns_info.bytes, node_ids, uint8_t, node_ids_size);
        return;
    }

    body->node_ids_inline_size = 0;

    uint8_t prefix[5];
    size_t prefix_len = 0;
    unsigned int len = node_ids_size;
    do {
        uint8_t byte = len & 0x7f;
        len >>= 7;
        prefix[prefix_len++] = len ? (byte | 0x80) : byte;
    } while (len);

    uint8_t *buf = ruby_xmalloc(prefix_len + node_ids_size);
    MEMCPY(buf, prefix, uint8_t, prefix_len);
    MEMCPY(buf + prefix_len, node_ids, uint8_t, node_ids_size);
    body->insns_info.node_ids = buf;
}

void
rb_iseq_insn_info_setup(struct rb_iseq_constant_body *body, const struct iseq_insn_info_entry *entries,
                        const unsigned int *positions, unsigned int size,
                        const uint8_t *node_ids, unsigned int node_ids_size)
{
    RUBY_ASSERT(node_ids_size > 0);
    body->insns_info_packed = iseq_insn_info_pack(body, entries, positions, size);
    if (body->insns_info_packed) {
        iseq_node_ids_store(body, node_ids, node_ids_size);
        return;
    }

    const unsigned int index_size = iseq_insn_info_index_size(body);
    size_t index_offset = iseq_insn_info_index_offset(size, node_ids_size);
    struct iseq_insn_info *info = ruby_xmalloc(iseq_insn_info_bytes(size, node_ids_size, index_size));
    info->size = size;
    info->node_ids_size = node_ids_size;

    MEMCPY(info->entries, entries, struct iseq_insn_info_entry, size);
    MEMCPY((uint8_t *)(info->entries + size), node_ids, uint8_t, node_ids_size);

    struct succ_index_table *sd = (struct succ_index_table *)((char *)info + index_offset);
    succ_index_table_fill(sd, (int)index_size, (const int *)positions, (int)size);
#if VM_CHECK_MODE > 0
    unsigned int rank = 0;
    for (unsigned int pos = 0; pos < index_size; pos++) {
        while (rank < size && positions[rank] <= pos) rank++;
        if ((unsigned int)succ_index_lookup(sd, (int)pos) != rank) {
            rb_bug("rb_iseq_insn_info_setup: succ_index_lookup(%u) != %u", pos, rank);
        }
    }
#endif

    body->insns_info.info = info;
}

static size_t
iseq_node_ids_bytes(const struct rb_iseq_constant_body *body)
{
    unsigned int size;
    const uint8_t *ptr = rb_iseq_node_ids(body, &size);
    return (size_t)(ptr - body->insns_info.node_ids) + size;
}

static void
iseq_insn_info_free(const struct rb_iseq_constant_body *body)
{
    if (body->insns_info_packed) {
        if (!rb_iseq_node_ids_inline_p(body)) {
            ruby_xfree_sized((void *)body->insns_info.node_ids, iseq_node_ids_bytes(body));
        }
    }
    else if (body->insns_info.info) {
        const struct iseq_insn_info *info = body->insns_info.info;
        ruby_xfree_sized((void *)info, iseq_insn_info_bytes(info->size, info->node_ids_size, iseq_insn_info_index_size(body)));
    }
}

static size_t
iseq_insn_info_memsize(const struct rb_iseq_constant_body *body)
{
    if (body->insns_info_packed) {
        return rb_iseq_node_ids_inline_p(body) ? 0 : iseq_node_ids_bytes(body);
    }
    const struct iseq_insn_info *info = body->insns_info.info;
    return info ? iseq_insn_info_bytes(info->size, info->node_ids_size, iseq_insn_info_index_size(body)) : 0;
}

void
rb_iseq_init_trace(rb_iseq_t *iseq)
{
    iseq->aux.exec.global_trace_events = 0;
#if USE_YJIT || USE_ZJIT
    iseq->aux.exec.jit_data = NULL;
#endif

    if (ruby_vm_event_enabled_global_flags & ISEQ_TRACE_EVENTS) {
        rb_iseq_trace_set(iseq, ruby_vm_event_enabled_global_flags & ISEQ_TRACE_EVENTS);
    }
}

#if USE_YJIT || USE_ZJIT
struct rb_iseq_jit_data *
rb_iseq_jit_data_alloc(const rb_iseq_t *iseq)
{
    VALUE iseq_value = (VALUE)iseq;
    /* Must not trigger a GC: ZJIT's function stub calls this with the GC
     * enabled, before its frame is materialized. */
    struct rb_iseq_jit_data *new_data = ruby_mimcalloc(1, sizeof(struct rb_iseq_jit_data));
    if (!new_data) rb_memerror();
    rb_iseq_t *iseq_mut = (rb_iseq_t *)iseq;
    struct rb_iseq_jit_data *data = RUBY_ATOMIC_PTR_CAS(iseq_mut->aux.exec.jit_data, NULL, new_data);
    RB_GC_GUARD(iseq_value);
    if (data) {
        /* another Ractor published one first */
        ruby_mimfree(new_data);
        return data;
    }
    return new_data;
}
#endif

static VALUE
finish_iseq_build(rb_iseq_t *iseq)
{
    struct iseq_compile_data *data = ISEQ_COMPILE_DATA(iseq);
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    VALUE err = data->err_info;
    ISEQ_COMPILE_DATA_CLEAR(iseq);
    compile_data_free(data);

    if (RTEST(err)) {
        VALUE path = pathobj_path(body->location.pathobj);
        if (err == Qtrue) err = rb_exc_new_cstr(rb_eSyntaxError, "compile error");
        rb_funcallv(err, rb_intern("set_backtrace"), 1, &path);
        rb_exc_raise(err);
    }

    rb_iseq_param_pack(ISEQ_BODY(iseq));

    RB_DEBUG_COUNTER_INC(iseq_num);
    RB_DEBUG_COUNTER_ADD(iseq_cd_num, iseq_body_ci_size(ISEQ_BODY(iseq)));

    rb_iseq_init_trace(iseq);
    return Qtrue;
}

static rb_compile_option_t COMPILE_OPTION_DEFAULT = {
    .inline_const_cache = OPT_INLINE_CONST_CACHE,
    .peephole_optimization = OPT_PEEPHOLE_OPTIMIZATION,
    .tailcall_optimization = OPT_TAILCALL_OPTIMIZATION,
    .specialized_instruction = OPT_SPECIALISED_INSTRUCTION,
    .operands_unification = OPT_OPERANDS_UNIFICATION,
    .instructions_unification = OPT_INSTRUCTIONS_UNIFICATION,
    .frozen_string_literal = OPT_FROZEN_STRING_LITERAL,
    .debug_frozen_string_literal = OPT_DEBUG_FROZEN_STRING_LITERAL,
    .coverage_enabled = TRUE,
};

static const rb_compile_option_t COMPILE_OPTION_FALSE = {
    .frozen_string_literal = -1, // unspecified
};

int
rb_iseq_opt_frozen_string_literal(void)
{
    return COMPILE_OPTION_DEFAULT.frozen_string_literal;
}

static void
set_compile_option_from_hash(rb_compile_option_t *option, VALUE opt)
{
#define SET_COMPILE_OPTION(o, h, mem) \
  { VALUE flag = rb_hash_aref((h), ID2SYM(rb_intern(#mem))); \
      if (flag == Qtrue)  { (o)->mem = 1; } \
      else if (flag == Qfalse)  { (o)->mem = 0; } \
  }
#define SET_COMPILE_OPTION_NUM(o, h, mem) \
  { VALUE num = rb_hash_aref((h), ID2SYM(rb_intern(#mem))); \
      if (!NIL_P(num)) (o)->mem = NUM2INT(num); \
  }
    SET_COMPILE_OPTION(option, opt, inline_const_cache);
    SET_COMPILE_OPTION(option, opt, peephole_optimization);
    SET_COMPILE_OPTION(option, opt, tailcall_optimization);
    SET_COMPILE_OPTION(option, opt, specialized_instruction);
    SET_COMPILE_OPTION(option, opt, operands_unification);
    SET_COMPILE_OPTION(option, opt, instructions_unification);
    SET_COMPILE_OPTION(option, opt, frozen_string_literal);
    SET_COMPILE_OPTION(option, opt, debug_frozen_string_literal);
    SET_COMPILE_OPTION(option, opt, coverage_enabled);
    SET_COMPILE_OPTION_NUM(option, opt, debug_level);
#undef SET_COMPILE_OPTION
#undef SET_COMPILE_OPTION_NUM
}

static rb_compile_option_t *
set_compile_option_from_ast(rb_compile_option_t *option, const rb_ast_body_t *ast)
{
    if (ast->frozen_string_literal >= 0) {
        option->frozen_string_literal = ast->frozen_string_literal;
    }
    return option;
}

static void
make_compile_option(rb_compile_option_t *option, VALUE opt)
{
    if (NIL_P(opt)) {
        *option = COMPILE_OPTION_DEFAULT;
    }
    else if (opt == Qfalse) {
        *option = COMPILE_OPTION_FALSE;
    }
    else if (opt == Qtrue) {
        int i;
        for (i = 0; i < (int)(sizeof(rb_compile_option_t) / sizeof(int)); ++i)
            ((int *)option)[i] = 1;
    }
    else if (RB_TYPE_P(opt, T_HASH)) {
        *option = COMPILE_OPTION_DEFAULT;
        set_compile_option_from_hash(option, opt);
    }
    else {
        rb_raise(rb_eTypeError, "Compile option must be Hash/true/false/nil");
    }
}

static VALUE
make_compile_option_value(rb_compile_option_t *option)
{
    VALUE opt = rb_hash_new_capa(11);
#define SET_COMPILE_OPTION(o, h, mem) \
  rb_hash_aset((h), ID2SYM(rb_intern(#mem)), RBOOL((o)->mem))
#define SET_COMPILE_OPTION_NUM(o, h, mem) \
  rb_hash_aset((h), ID2SYM(rb_intern(#mem)), INT2NUM((o)->mem))
    {
        SET_COMPILE_OPTION(option, opt, inline_const_cache);
        SET_COMPILE_OPTION(option, opt, peephole_optimization);
        SET_COMPILE_OPTION(option, opt, tailcall_optimization);
        SET_COMPILE_OPTION(option, opt, specialized_instruction);
        SET_COMPILE_OPTION(option, opt, operands_unification);
        SET_COMPILE_OPTION(option, opt, instructions_unification);
        SET_COMPILE_OPTION(option, opt, debug_frozen_string_literal);
        SET_COMPILE_OPTION(option, opt, coverage_enabled);
        SET_COMPILE_OPTION_NUM(option, opt, debug_level);
    }
#undef SET_COMPILE_OPTION
#undef SET_COMPILE_OPTION_NUM
    VALUE frozen_string_literal = option->frozen_string_literal == -1 ? Qnil : RBOOL(option->frozen_string_literal);
    rb_hash_aset(opt, ID2SYM(rb_intern("frozen_string_literal")), frozen_string_literal);
    return opt;
}

rb_iseq_t *
rb_iseq_new(const VALUE ast_value, VALUE name, VALUE path, VALUE realpath,
            const rb_iseq_t *parent, enum rb_iseq_type type)
{
    return rb_iseq_new_with_opt(ast_value, name, path, realpath, 0, parent,
                                0, type, &COMPILE_OPTION_DEFAULT,
                                Qnil);
}

static int
ast_line_count(const VALUE ast_value)
{
    rb_ast_t *ast = rb_ruby_ast_data_get(ast_value);
    return ast->body.line_count;
}

static VALUE
iseq_setup_coverage(VALUE coverages, VALUE path, int line_count)
{
    if (line_count >= 0) {
        int len = (rb_get_coverage_mode() & COVERAGE_TARGET_ONESHOT_LINES) ? 0 : line_count;

        VALUE coverage = rb_default_coverage(len);
        rb_hash_aset(coverages, path, coverage);

        return coverage;
    }

    return Qnil;
}

static inline void
iseq_new_setup_coverage(VALUE path, int line_count)
{
    VALUE coverages = rb_get_coverages();

    if (RTEST(coverages)) {
        iseq_setup_coverage(coverages, path, line_count);
    }
}

rb_iseq_t *
rb_iseq_new_top(const VALUE ast_value, VALUE name, VALUE path, VALUE realpath, const rb_iseq_t *parent)
{
    iseq_new_setup_coverage(path, ast_line_count(ast_value));

    return rb_iseq_new_with_opt(ast_value, name, path, realpath, 0, parent, 0,
                                ISEQ_TYPE_TOP, &COMPILE_OPTION_DEFAULT,
                                Qnil);
}

/**
 * The main entry-point into the prism compiler when a file is required.
 */
rb_iseq_t *
pm_iseq_new_top(pm_scope_node_t *node, VALUE name, VALUE path, VALUE realpath, const rb_iseq_t *parent, int *error_state)
{
    iseq_new_setup_coverage(path, (int) (pm_parser_line_offsets(node->parser)->size - 1));

    return pm_iseq_new_with_opt(node, name, path, realpath, 0, parent, 0,
                                ISEQ_TYPE_TOP, &COMPILE_OPTION_DEFAULT, error_state);
}

rb_iseq_t *
rb_iseq_new_main(const VALUE ast_value, VALUE path, VALUE realpath, const rb_iseq_t *parent, int opt)
{
    iseq_new_setup_coverage(path, ast_line_count(ast_value));

    return rb_iseq_new_with_opt(ast_value, rb_fstring_lit("<main>"),
                                path, realpath, 0,
                                parent, 0, ISEQ_TYPE_MAIN, opt ? &COMPILE_OPTION_DEFAULT : &COMPILE_OPTION_FALSE,
                                Qnil);
}

/**
 * The main entry-point into the prism compiler when a file is executed as the
 * main file in the program.
 */
rb_iseq_t *
pm_iseq_new_main(pm_scope_node_t *node, VALUE path, VALUE realpath, const rb_iseq_t *parent, int opt, int *error_state)
{
    iseq_new_setup_coverage(path, (int) (pm_parser_line_offsets(node->parser)->size - 1));

    return pm_iseq_new_with_opt(node, rb_fstring_lit("<main>"),
                                path, realpath, 0,
                                parent, 0, ISEQ_TYPE_MAIN, opt ? &COMPILE_OPTION_DEFAULT : &COMPILE_OPTION_FALSE, error_state);
}

rb_iseq_t *
rb_iseq_new_eval(const VALUE ast_value, VALUE name, VALUE path, VALUE realpath, int first_lineno, const rb_iseq_t *parent, int isolated_depth)
{
    if (rb_get_coverage_mode() & COVERAGE_TARGET_EVAL) {
        VALUE coverages = rb_get_coverages();
        if (RTEST(coverages) && RTEST(path) && !RTEST(rb_hash_has_key(coverages, path))) {
            iseq_setup_coverage(coverages, path, ast_line_count(ast_value) + first_lineno - 1);
        }
    }

    rb_compile_option_t option = COMPILE_OPTION_DEFAULT;
    rb_ast_t *ast = rb_ruby_ast_data_get(ast_value);
    if (ast->body.coverage_enabled >= 0) {
        option.coverage_enabled = ast->body.coverage_enabled;
    }
    return rb_iseq_new_with_opt(ast_value, name, path, realpath, first_lineno,
                                parent, isolated_depth, ISEQ_TYPE_EVAL, &option,
                                Qnil);
}

rb_iseq_t *
pm_iseq_new_eval(pm_scope_node_t *node, VALUE name, VALUE path, VALUE realpath,
                     int first_lineno, const rb_iseq_t *parent, int isolated_depth, int *error_state)
{
    if (rb_get_coverage_mode() & COVERAGE_TARGET_EVAL) {
        VALUE coverages = rb_get_coverages();
        if (RTEST(coverages) && RTEST(path) && !RTEST(rb_hash_has_key(coverages, path))) {
            iseq_setup_coverage(coverages, path, ((int) (pm_parser_line_offsets(node->parser)->size - 1)) + first_lineno - 1);
        }
    }

    return pm_iseq_new_with_opt(node, name, path, realpath, first_lineno,
                                parent, isolated_depth, ISEQ_TYPE_EVAL, &COMPILE_OPTION_DEFAULT, error_state);
}

static inline rb_iseq_t *
iseq_translate(rb_iseq_t *iseq)
{
    if (rb_respond_to(rb_cISeq, rb_intern("translate"))) {
        VALUE v1 = iseqw_new(iseq);
        VALUE v2 = rb_funcall(rb_cISeq, rb_intern("translate"), 1, v1);
        if (v1 != v2 && CLASS_OF(v2) == rb_cISeq) {
            iseq = (rb_iseq_t *)iseqw_check(v2);
        }
    }

    return iseq;
}

rb_iseq_t *
rb_iseq_new_with_opt(VALUE ast_value, VALUE name, VALUE path, VALUE realpath,
                     int first_lineno, const rb_iseq_t *parent, int isolated_depth,
                     enum rb_iseq_type type, const rb_compile_option_t *option,
                     VALUE script_lines)
{
    rb_ast_t *ast = rb_ruby_ast_data_get(ast_value);
    rb_ast_body_t *body = ast ? &ast->body : NULL;
    const NODE *node = body ? body->root : 0;
    /* TODO: argument check */
    rb_iseq_t *iseq = iseq_alloc(parent);
    rb_compile_option_t new_opt;

    if (!option) option = &COMPILE_OPTION_DEFAULT;
    if (body) {
        new_opt = *option;
        option = set_compile_option_from_ast(&new_opt, body);
    }

    if (!NIL_P(script_lines)) {
        // noop
    }
    else if (body && body->script_lines) {
        script_lines = rb_parser_build_script_lines_from(body->script_lines);
    }
    else if (parent) {
        script_lines = ISEQ_SCRIPT_LINES(parent);
    }

    prepare_iseq_build(iseq, name, path, realpath, first_lineno, node ? &node->nd_loc : NULL, prepare_node_id(node),
                       parent, isolated_depth, type, script_lines, option);

    if (body && body->has_source_hash) {
        ISEQ_BODY(iseq)->source_hash = body->source_hash;
        RUBY_ASSERT(ISEQ_BODY(iseq)->source_hash != 0);
    }

    rb_iseq_compile_node(iseq, node);
    finish_iseq_build(iseq);
    RB_GC_GUARD(ast_value);

    return iseq_translate(iseq);
}

/**
 * Core implementation for building a prism iseq. This does not use rb_protect,
 * so any exceptions (e.g. from finish_iseq_build) propagate normally up the
 * call stack — matching the parse.y compiler's behavior.
 */
rb_iseq_t *
pm_iseq_build(pm_scope_node_t *node, VALUE name, VALUE path, VALUE realpath,
              int first_lineno, const rb_iseq_t *parent, int isolated_depth,
              enum rb_iseq_type type, const rb_compile_option_t *option)
{
    rb_iseq_t *iseq = iseq_alloc(parent);
    ISEQ_BODY(iseq)->prism = true;

    ISEQ_BODY(iseq)->source_hash = node->source_hash;
    RUBY_ASSERT(ISEQ_BODY(iseq)->source_hash != 0);

    rb_compile_option_t next_option;
    if (!option) option = &COMPILE_OPTION_DEFAULT;

    next_option = *option;
    next_option.coverage_enabled = node->coverage_enabled < 0 ? 0 : node->coverage_enabled > 0;
    option = &next_option;

    pm_location_t *location = &node->base.location;
    int32_t start_line = pm_parser_start_line(node->parser);
    const pm_line_offset_list_t *line_offsets = pm_parser_line_offsets(node->parser);

    pm_line_column_t start = pm_line_offset_list_line_column(line_offsets, location->start, start_line);
    pm_line_column_t end = pm_line_offset_list_line_column(line_offsets, location->start + location->length, start_line);

    rb_code_location_t code_location = (rb_code_location_t) {
        .beg_pos = { .lineno = (int) start.line, .column = (int) start.column },
        .end_pos = { .lineno = (int) end.line, .column = (int) end.column }
    };

    prepare_iseq_build(iseq, name, path, realpath, first_lineno, &code_location, node->ast_node->node_id,
                       parent, isolated_depth, type, node->script_lines == NULL ? Qnil : *node->script_lines, option);

    pm_iseq_compile_node(iseq, node);
    finish_iseq_build(iseq);

    return iseq_translate(iseq);
}

struct pm_iseq_new_with_opt_data {
    rb_iseq_t *iseq;
    pm_scope_node_t *node;
    VALUE name, path, realpath;
    int first_lineno, isolated_depth;
    const rb_iseq_t *parent;
    enum rb_iseq_type type;
    const rb_compile_option_t *option;
};

static VALUE
pm_iseq_new_with_opt_try(VALUE d)
{
    struct pm_iseq_new_with_opt_data *data = (struct pm_iseq_new_with_opt_data *)d;
    data->iseq = pm_iseq_build(data->node, data->name, data->path, data->realpath,
                               data->first_lineno, data->parent, data->isolated_depth,
                               data->type, data->option);
    return Qundef;
}

/**
 * This is a step in the prism compiler that is called once all of the various
 * options have been established. It is called from one of the pm_iseq_new_*
 * functions or from the RubyVM::InstructionSequence APIs.
 *
 * This function uses rb_protect to catch exceptions, storing the error state
 * in the provided out parameter. This is only needed at top-level entry points
 * where the caller wants to handle errors gracefully. Child iseqs compiled
 * during the compilation process do NOT go through this function — they use
 * pm_iseq_build directly, letting exceptions propagate naturally (matching
 * the parse.y compiler's behavior).
 */
rb_iseq_t *
pm_iseq_new_with_opt(pm_scope_node_t *node, VALUE name, VALUE path, VALUE realpath,
                     int first_lineno, const rb_iseq_t *parent, int isolated_depth,
                     enum rb_iseq_type type, const rb_compile_option_t *option, int *error_state)
{
    struct pm_iseq_new_with_opt_data data = {
        .node = node, .name = name, .path = path, .realpath = realpath,
        .first_lineno = first_lineno, .parent = parent,
        .isolated_depth = isolated_depth, .type = type, .option = option
    };
    rb_protect(pm_iseq_new_with_opt_try, (VALUE)&data, error_state);

    if (*error_state) return NULL;

    return data.iseq;
}

rb_iseq_t *
rb_iseq_new_with_callback(
    const struct rb_iseq_new_with_callback_callback_func * ifunc,
    VALUE name, VALUE path, VALUE realpath,
    int first_lineno, const rb_iseq_t *parent,
    enum rb_iseq_type type, const rb_compile_option_t *option)
{
    /* TODO: argument check */
    rb_iseq_t *iseq = iseq_alloc(parent);

    if (!option) option = &COMPILE_OPTION_DEFAULT;
    prepare_iseq_build(iseq, name, path, realpath, first_lineno, NULL, -1, parent, 0, type, Qnil, option);
    if (parent) ISEQ_BODY(iseq)->source_hash = ISEQ_BODY(parent)->source_hash;

    rb_iseq_compile_callback(iseq, ifunc);
    finish_iseq_build(iseq);

    return iseq;
}

const rb_iseq_t *
rb_iseq_load_iseq(VALUE fname)
{
    VALUE iseqv = rb_check_funcall(rb_cISeq, rb_intern("load_iseq"), 1, &fname);

    if (!SPECIAL_CONST_P(iseqv) && RBASIC_CLASS(iseqv) == rb_cISeq) {
        return iseqw_check(iseqv);
    }

    return NULL;
}

const rb_iseq_t *
rb_iseq_compile_iseq(VALUE str, VALUE fname)
{
    VALUE args[] = {
        str, fname
    };
    VALUE iseqv = rb_check_funcall(rb_cISeq, rb_intern("compile"), 2, args);

    if (!SPECIAL_CONST_P(iseqv) && RBASIC_CLASS(iseqv) == rb_cISeq) {
        return iseqw_check(iseqv);
    }

    return NULL;
}

#define CHECK_ARRAY(v)   rb_to_array_type(v)
#define CHECK_HASH(v)    rb_to_hash_type(v)
#define CHECK_STRING(v)  rb_str_to_str(v)
#define CHECK_SYMBOL(v)  rb_to_symbol_type(v)
static inline VALUE CHECK_INTEGER(VALUE v) {(void)NUM2LONG(v); return v;}

static enum rb_iseq_type
iseq_type_from_sym(VALUE type)
{
    const ID id_top = rb_intern("top");
    const ID id_method = rb_intern("method");
    const ID id_block = rb_intern("block");
    const ID id_class = rb_intern("class");
    const ID id_rescue = rb_intern("rescue");
    const ID id_ensure = rb_intern("ensure");
    const ID id_eval = rb_intern("eval");
    const ID id_main = rb_intern("main");
    const ID id_plain = rb_intern("plain");
    /* ensure all symbols are static or pinned down before
     * conversion */
    const ID typeid = rb_check_id(&type);
    if (typeid == id_top) return ISEQ_TYPE_TOP;
    if (typeid == id_method) return ISEQ_TYPE_METHOD;
    if (typeid == id_block) return ISEQ_TYPE_BLOCK;
    if (typeid == id_class) return ISEQ_TYPE_CLASS;
    if (typeid == id_rescue) return ISEQ_TYPE_RESCUE;
    if (typeid == id_ensure) return ISEQ_TYPE_ENSURE;
    if (typeid == id_eval) return ISEQ_TYPE_EVAL;
    if (typeid == id_main) return ISEQ_TYPE_MAIN;
    if (typeid == id_plain) return ISEQ_TYPE_PLAIN;
    return (enum rb_iseq_type)-1;
}

static VALUE
iseq_load(VALUE data, const rb_iseq_t *parent, VALUE opt)
{
    rb_iseq_t *iseq = iseq_alloc(parent);

    VALUE magic, version1, version2, format_type, misc;
    VALUE name, path, realpath, code_location, node_id;
    VALUE type, body, locals, params, exception;

    st_data_t iseq_type;
    rb_compile_option_t option;
    int i = 0;
    rb_code_location_t tmp_loc = { {0, 0}, {-1, -1} };

    /* [magic, major_version, minor_version, format_type, misc,
     *  label, path, first_lineno,
     *  type, locals, args, exception_table, body]
     */

    data        = CHECK_ARRAY(data);

    magic       = CHECK_STRING(rb_ary_entry(data, i++));
    version1    = CHECK_INTEGER(rb_ary_entry(data, i++));
    version2    = CHECK_INTEGER(rb_ary_entry(data, i++));
    format_type = CHECK_INTEGER(rb_ary_entry(data, i++));
    misc        = CHECK_HASH(rb_ary_entry(data, i++));
    ((void)magic, (void)version1, (void)version2, (void)format_type);

    name        = CHECK_STRING(rb_ary_entry(data, i++));
    path        = CHECK_STRING(rb_ary_entry(data, i++));
    realpath    = rb_ary_entry(data, i++);
    realpath    = NIL_P(realpath) ? Qnil : CHECK_STRING(realpath);
    int first_lineno = RB_NUM2INT(rb_ary_entry(data, i++));

    type        = CHECK_SYMBOL(rb_ary_entry(data, i++));
    locals      = CHECK_ARRAY(rb_ary_entry(data, i++));
    params      = CHECK_HASH(rb_ary_entry(data, i++));
    exception   = CHECK_ARRAY(rb_ary_entry(data, i++));
    body        = CHECK_ARRAY(rb_ary_entry(data, i++));

    iseq_type = iseq_type_from_sym(type);
    if (iseq_type == (enum rb_iseq_type)-1) {
        rb_raise(rb_eTypeError, "unsupported type: :%"PRIsVALUE, rb_sym2str(type));
    }

    node_id = rb_hash_aref(misc, ID2SYM(rb_intern("node_id")));

    code_location = rb_hash_aref(misc, ID2SYM(rb_intern("code_location")));
    if (RB_TYPE_P(code_location, T_ARRAY) && RARRAY_LEN(code_location) == 4) {
        tmp_loc.beg_pos.lineno = NUM2INT(rb_ary_entry(code_location, 0));
        tmp_loc.beg_pos.column = NUM2INT(rb_ary_entry(code_location, 1));
        tmp_loc.end_pos.lineno = NUM2INT(rb_ary_entry(code_location, 2));
        tmp_loc.end_pos.column = NUM2INT(rb_ary_entry(code_location, 3));
    }

    if (SYM2ID(rb_hash_aref(misc, ID2SYM(rb_intern("parser")))) == rb_intern("prism")) {
        ISEQ_BODY(iseq)->prism = true;
    }

    make_compile_option(&option, opt);
    option.peephole_optimization = FALSE; /* because peephole optimization can modify original iseq */
    prepare_iseq_build(iseq, name, path, realpath, first_lineno, &tmp_loc, NUM2INT(node_id),
                       parent, 0, (enum rb_iseq_type)iseq_type, Qnil, &option);

    rb_iseq_build_from_ary(iseq, misc, locals, params, exception, body);

    finish_iseq_build(iseq);

    return iseqw_new(iseq);
}

/*
 * :nodoc:
 */
static VALUE
iseq_s_load(int argc, VALUE *argv, VALUE self)
{
    VALUE data, opt=Qnil;
    rb_scan_args(argc, argv, "11", &data, &opt);
    return iseq_load(data, NULL, opt);
}

VALUE
rb_iseq_load(VALUE data, VALUE parent, VALUE opt)
{
    return iseq_load(data, RTEST(parent) ? (rb_iseq_t *)parent : NULL, opt);
}

static rb_iseq_t *
rb_iseq_compile_with_option(VALUE src, VALUE file, VALUE realpath, VALUE line, VALUE opt)
{
    rb_iseq_t *iseq = NULL;
    rb_compile_option_t option;
#if !defined(__GNUC__)
# define INITIALIZED volatile /* suppress warnings */
#else
# define INITIALIZED /* volatile */
#endif
    VALUE (*parse)(VALUE vparser, VALUE fname, VALUE file, int start);
    int ln;
    VALUE INITIALIZED ast_value;
    rb_ast_t *ast;
    VALUE name = rb_fstring_lit("<compiled>");

    /* safe results first */
    make_compile_option(&option, opt);
    ln = NUM2INT(line);
    StringValueCStr(file);
    if (RB_TYPE_P(src, T_FILE)) {
        parse = rb_parser_compile_file_path;
    }
    else {
        parse = rb_parser_compile_string_path;
        StringValue(src);
    }
    {
        const VALUE parser = rb_parser_new();
        const rb_iseq_t *outer_scope = rb_iseq_new(Qnil, name, name, Qnil, 0, ISEQ_TYPE_TOP);
        VALUE outer_scope_v = (VALUE)outer_scope;
        rb_parser_set_context(parser, outer_scope, FALSE);
        if (ruby_vm_keep_script_lines) rb_parser_set_script_lines(parser);
        RB_GC_GUARD(outer_scope_v);
        ast_value = (*parse)(parser, file, src, ln);
    }

    ast = rb_ruby_ast_data_get(ast_value);

    if (!ast || !ast->body.root) {
        rb_ast_dispose(ast);
        rb_exc_raise(GET_EC()->errinfo);
    }
    else {
        if (option.coverage_enabled) iseq_new_setup_coverage(file, ast_line_count(ast_value));
        iseq = rb_iseq_new_with_opt(ast_value, name, file, realpath, ln,
                                    NULL, 0, ISEQ_TYPE_TOP, &option,
                                    Qnil);
        rb_ast_dispose(ast);
    }

    return iseq;
}

static rb_iseq_t *
pm_iseq_compile_with_option(VALUE src, VALUE file, VALUE realpath, VALUE line, VALUE opt)
{
    rb_iseq_t *iseq = NULL;
    rb_compile_option_t option;
    int ln;
    VALUE name = rb_fstring_lit("<compiled>");

    /* safe results first */
    make_compile_option(&option, opt);
    ln = NUM2INT(line);
    StringValueCStr(file);

    bool parse_io = false;
    if (RB_TYPE_P(src, T_FILE)) {
        parse_io = true;
    }
    else {
        src = StringValue(src);
    }

    pm_parse_result_t result;
    pm_parse_result_init(&result);
    pm_options_line_set(result.options, NUM2INT(line));
    pm_options_scopes_init(result.options, 1);
    result.node.coverage_enabled = option.coverage_enabled;

    switch (option.frozen_string_literal) {
      case ISEQ_FROZEN_STRING_LITERAL_UNSET:
        break;
      case ISEQ_FROZEN_STRING_LITERAL_DISABLED:
        pm_options_frozen_string_literal_set(result.options, false);
        break;
      case ISEQ_FROZEN_STRING_LITERAL_ENABLED:
        pm_options_frozen_string_literal_set(result.options, true);
        break;
      default:
        rb_bug("pm_iseq_compile_with_option: invalid frozen_string_literal=%d", option.frozen_string_literal);
        break;
    }

    VALUE script_lines;
    VALUE error;

    if (parse_io) {
        error = pm_parse_io(&result, src, file, ruby_vm_keep_script_lines ? &script_lines : NULL);
    }
    else {
        error = pm_parse_string(&result, src, file, ruby_vm_keep_script_lines ? &script_lines : NULL);
    }

    RB_GC_GUARD(src);

    if (error == Qnil) {
        int error_state;
        if (option.coverage_enabled) iseq_new_setup_coverage(file, (int) (pm_parser_line_offsets(result.node.parser)->size - 1));
        iseq = pm_iseq_new_with_opt(&result.node, name, file, realpath, ln, NULL, 0, ISEQ_TYPE_TOP, &option, &error_state);

        pm_parse_result_free(&result);

        if (error_state) {
            RUBY_ASSERT(iseq == NULL);
            rb_jump_tag(error_state);
        }
    }
    else {
        pm_parse_result_free(&result);
        rb_exc_raise(error);
    }

    return iseq;
}

VALUE
rb_iseq_path(const rb_iseq_t *iseq)
{
    return pathobj_path(ISEQ_BODY(iseq)->location.pathobj);
}

VALUE
rb_iseq_realpath(const rb_iseq_t *iseq)
{
    return pathobj_realpath(ISEQ_BODY(iseq)->location.pathobj, ISEQ_BODY(iseq)->no_realpath);
}

VALUE
rb_iseq_absolute_path(const rb_iseq_t *iseq)
{
    return rb_iseq_realpath(iseq);
}

int
rb_iseq_from_eval_p(const rb_iseq_t *iseq)
{
    return NIL_P(rb_iseq_realpath(iseq));
}

VALUE
rb_iseq_label(const rb_iseq_t *iseq)
{
    return ISEQ_BODY(iseq)->location.label;
}

/* The label of a freed local root, recovered from the "block in <class:Foo>" style
 * label the compiler gave the nearest block, rescue or ensure under it. */
VALUE
rb_iseq_freed_local_label(const rb_iseq_t *iseq)
{
    for (; iseq && iseq != rb_iseq_freed_root; iseq = ISEQ_PARENT(iseq)) {
        VALUE label = ISEQ_BODY(iseq)->location.label;
        if (!RB_TYPE_P(label, T_STRING)) continue;
        const char *ptr = RSTRING_PTR(label);
        const char *in = strstr(ptr, " in ");
        if (in) {
            in += 4;
            VALUE base_label = rb_fstring_new(in, RSTRING_LEN(label) - (in - ptr));
            RB_GC_GUARD(label);
            return base_label;
        }
    }
    return ISEQ_BODY(rb_iseq_freed_root)->location.label;
}

VALUE
rb_iseq_base_label(const rb_iseq_t *iseq)
{
    const struct rb_iseq_constant_body *body = ISEQ_BODY(iseq);
    const rb_iseq_t *local_iseq = ISEQ_LOCAL(iseq);

    if (local_iseq == NULL || local_iseq == iseq) {
        return body->location.label;
    }
    else if (local_iseq == rb_iseq_freed_root) {
        return rb_iseq_freed_local_label(iseq);
    }
    else {
        return ISEQ_BODY(rb_iseq_check(local_iseq))->location.label;
    }
}

VALUE
rb_iseq_first_lineno(const rb_iseq_t *iseq)
{
    return RB_INT2NUM(ISEQ_BODY(iseq)->location.first_lineno);
}

VALUE
rb_iseq_method_name(const rb_iseq_t *iseq)
{
    struct rb_iseq_constant_body *const body = ISEQ_BODY(ISEQ_LOCAL(iseq));

    if (body->type == ISEQ_TYPE_METHOD) {
        return body->location.label;
    }
    else {
        return Qnil;
    }
}

void
rb_iseq_code_location(const rb_iseq_t *iseq, int *beg_pos_lineno, int *beg_pos_column, int *end_pos_lineno, int *end_pos_column)
{
    const rb_code_location_t loc = iseq_code_location(ISEQ_BODY(iseq));
    if (beg_pos_lineno) *beg_pos_lineno = loc.beg_pos.lineno;
    if (beg_pos_column) *beg_pos_column = loc.beg_pos.column;
    if (end_pos_lineno) *end_pos_lineno = loc.end_pos.lineno;
    if (end_pos_column) *end_pos_column = loc.end_pos.column;
}

static ID iseq_type_id(enum rb_iseq_type type);

VALUE
rb_iseq_type(const rb_iseq_t *iseq)
{
    return ID2SYM(iseq_type_id(ISEQ_BODY(iseq)->type));
}

VALUE
rb_iseq_coverage(const rb_iseq_t *iseq)
{
    return ISEQ_COVERAGE(iseq);
}

static int
remove_coverage_i(void *vstart, void *vend, size_t stride, void *data)
{
    VALUE v = (VALUE)vstart;
    for (; v != (VALUE)vend; v += stride) {
        void *ptr = rb_asan_poisoned_object_p(v);
        rb_asan_unpoison_object(v, false);

        // A failed ibf load can leave an iseq without a body.
        if (rb_obj_is_iseq(v) && !FL_TEST_RAW(v, ISEQ_NOT_LOADED_YET)) {
            rb_iseq_t *iseq = (rb_iseq_t *)v;
            if (ISEQ_VARIABLE(iseq)) {
                ISEQ_COVERAGE_SET(iseq, Qnil);
            }
        }

        asan_poison_object_if(ptr, v);
    }
    return 0;
}

void
rb_iseq_remove_coverage_all(void)
{
    rb_objspace_each_objects(remove_coverage_i, NULL);
}

/* define wrapper class methods (RubyVM::InstructionSequence) */

static void
iseqw_mark_and_move(void *ptr)
{
    rb_gc_mark_and_move((VALUE *)ptr);
}

static size_t
iseqw_memsize(const void *ptr)
{
    return rb_iseq_memsize(*(const rb_iseq_t **)ptr);
}

static const rb_data_type_t iseqw_data_type = {
    "T_IMEMO/iseq",
    {
        iseqw_mark_and_move,
        RUBY_TYPED_DEFAULT_FREE,
        iseqw_memsize,
        iseqw_mark_and_move,
    },
    0, 0, RUBY_TYPED_THREAD_SAFE_FREE|RUBY_TYPED_WB_PROTECTED
};

static VALUE
iseqw_new(const rb_iseq_t *iseq)
{
    rb_iseq_t **ptr;
    VALUE obj = TypedData_Make_Struct(rb_cISeq, rb_iseq_t *, &iseqw_data_type, ptr);
    RB_OBJ_WRITE(obj, ptr, iseq);
    RB_OBJ_SET_FROZEN_SHAREABLE((VALUE)obj);
    return obj;
}

VALUE
rb_iseqw_new(const rb_iseq_t *iseq)
{
    return iseqw_new(iseq);
}

/**
 * Accept the options given to InstructionSequence.compile and
 * InstructionSequence.compile_prism and share the logic for creating the
 * instruction sequence.
 */
static VALUE
iseqw_s_compile_parser(int argc, VALUE *argv, VALUE self, bool prism)
{
    VALUE src, file = Qnil, path = Qnil, line = Qnil, opt = Qnil;
    int i;

    i = rb_scan_args(argc, argv, "1*:", &src, NULL, &opt);
    if (i > 4+NIL_P(opt)) rb_error_arity(argc, 1, 5);
    switch (i) {
      case 5: opt = argv[--i];
      case 4: line = argv[--i];
      case 3: path = argv[--i];
      case 2: file = argv[--i];
    }

    if (NIL_P(file)) file = rb_fstring_lit("<compiled>");
    if (NIL_P(path)) path = file;
    if (NIL_P(line)) line = INT2FIX(1);

    Check_Type(path, T_STRING);
    Check_Type(file, T_STRING);

    rb_iseq_t *iseq;
    if (prism) {
        iseq = pm_iseq_compile_with_option(src, file, path, line, opt);
    }
    else {
        iseq = rb_iseq_compile_with_option(src, file, path, line, opt);
    }

    return iseqw_new(iseq);
}

/*
 *  call-seq:
 *     InstructionSequence.compile(source[, file[, path[, line[, options]]]]) -> iseq
 *     InstructionSequence.new(source[, file[, path[, line[, options]]]]) -> iseq
 *
 *  Takes +source+, which can be a string of Ruby code, or an open +File+ object.
 *  that contains Ruby source code.
 *
 *  Optionally takes +file+, +path+, and +line+ which describe the file path,
 *  real path and first line number of the ruby code in +source+ which are
 *  metadata attached to the returned +iseq+.
 *
 *  +file+ is used for +__FILE__+ and exception backtrace. +path+ is used for
 *  +require_relative+ base. It is recommended these should be the same full
 *  path.
 *
 *  +options+, which can be +true+, +false+ or a +Hash+, is used to
 *  modify the default behavior of the Ruby iseq compiler.
 *
 *  For details regarding valid compile options see ::compile_option=.
 *
 *     RubyVM::InstructionSequence.compile("a = 1 + 2")
 *     #=> <RubyVM::InstructionSequence:<compiled>@<compiled>>
 *
 *     path = "test.rb"
 *     RubyVM::InstructionSequence.compile(File.read(path), path, File.expand_path(path))
 *     #=> <RubyVM::InstructionSequence:<compiled>@test.rb:1>
 *
 *     file = File.open("test.rb")
 *     RubyVM::InstructionSequence.compile(file)
 *     #=> <RubyVM::InstructionSequence:<compiled>@<compiled>:1>
 *
 *     path = File.expand_path("test.rb")
 *     RubyVM::InstructionSequence.compile(File.read(path), path, path)
 *     #=> <RubyVM::InstructionSequence:<compiled>@/absolute/path/to/test.rb:1>
 *
 */
static VALUE
iseqw_s_compile(int argc, VALUE *argv, VALUE self)
{
    return iseqw_s_compile_parser(argc, argv, self, rb_ruby_prism_p());
}

/*
 *  call-seq:
 *     InstructionSequence.compile_parsey(source[, file[, path[, line[, options]]]]) -> iseq
 *
 *  Takes +source+, which can be a string of Ruby code, or an open +File+ object.
 *  that contains Ruby source code. It parses and compiles using parse.y.
 *
 *  Optionally takes +file+, +path+, and +line+ which describe the file path,
 *  real path and first line number of the ruby code in +source+ which are
 *  metadata attached to the returned +iseq+.
 *
 *  +file+ is used for +__FILE__+ and exception backtrace. +path+ is used for
 *  +require_relative+ base. It is recommended these should be the same full
 *  path.
 *
 *  +options+, which can be +true+, +false+ or a +Hash+, is used to
 *  modify the default behavior of the Ruby iseq compiler.
 *
 *  For details regarding valid compile options see ::compile_option=.
 *
 *     RubyVM::InstructionSequence.compile_parsey("a = 1 + 2")
 *     #=> <RubyVM::InstructionSequence:<compiled>@<compiled>>
 *
 *     path = "test.rb"
 *     RubyVM::InstructionSequence.compile_parsey(File.read(path), path, File.expand_path(path))
 *     #=> <RubyVM::InstructionSequence:<compiled>@test.rb:1>
 *
 *     file = File.open("test.rb")
 *     RubyVM::InstructionSequence.compile_parsey(file)
 *     #=> <RubyVM::InstructionSequence:<compiled>@<compiled>:1>
 *
 *     path = File.expand_path("test.rb")
 *     RubyVM::InstructionSequence.compile_parsey(File.read(path), path, path)
 *     #=> <RubyVM::InstructionSequence:<compiled>@/absolute/path/to/test.rb:1>
 *
 */
static VALUE
iseqw_s_compile_parsey(int argc, VALUE *argv, VALUE self)
{
    return iseqw_s_compile_parser(argc, argv, self, false);
}

/*
 *  call-seq:
 *     InstructionSequence.compile_prism(source[, file[, path[, line[, options]]]]) -> iseq
 *
 *  Takes +source+, which can be a string of Ruby code, or an open +File+ object.
 *  that contains Ruby source code. It parses and compiles using prism.
 *
 *  Optionally takes +file+, +path+, and +line+ which describe the file path,
 *  real path and first line number of the ruby code in +source+ which are
 *  metadata attached to the returned +iseq+.
 *
 *  +file+ is used for +__FILE__+ and exception backtrace. +path+ is used for
 *  +require_relative+ base. It is recommended these should be the same full
 *  path.
 *
 *  +options+, which can be +true+, +false+ or a +Hash+, is used to
 *  modify the default behavior of the Ruby iseq compiler.
 *
 *  For details regarding valid compile options see ::compile_option=.
 *
 *     RubyVM::InstructionSequence.compile_prism("a = 1 + 2")
 *     #=> <RubyVM::InstructionSequence:<compiled>@<compiled>>
 *
 *     path = "test.rb"
 *     RubyVM::InstructionSequence.compile_prism(File.read(path), path, File.expand_path(path))
 *     #=> <RubyVM::InstructionSequence:<compiled>@test.rb:1>
 *
 *     file = File.open("test.rb")
 *     RubyVM::InstructionSequence.compile_prism(file)
 *     #=> <RubyVM::InstructionSequence:<compiled>@<compiled>:1>
 *
 *     path = File.expand_path("test.rb")
 *     RubyVM::InstructionSequence.compile_prism(File.read(path), path, path)
 *     #=> <RubyVM::InstructionSequence:<compiled>@/absolute/path/to/test.rb:1>
 *
 */
static VALUE
iseqw_s_compile_prism(int argc, VALUE *argv, VALUE self)
{
    return iseqw_s_compile_parser(argc, argv, self, true);
}

static VALUE iseqw_s_compile_file_prism(int argc, VALUE *argv, VALUE self);

/*
 *  call-seq:
 *      InstructionSequence.compile_file(file[, options]) -> iseq
 *
 *  Takes +file+, a String with the location of a Ruby source file, reads,
 *  parses and compiles the file, and returns +iseq+, the compiled
 *  InstructionSequence with source location metadata set.
 *
 *  Optionally takes +options+, which can be +true+, +false+ or a +Hash+, to
 *  modify the default behavior of the Ruby iseq compiler.
 *
 *  For details regarding valid compile options see ::compile_option=.
 *
 *      # /tmp/hello.rb
 *      puts "Hello, world!"
 *
 *      # elsewhere
 *      RubyVM::InstructionSequence.compile_file("/tmp/hello.rb")
 *      #=> <RubyVM::InstructionSequence:<main>@/tmp/hello.rb>
 */
static VALUE
iseqw_s_compile_file(int argc, VALUE *argv, VALUE self)
{
    if (rb_ruby_prism_p()) {
        return iseqw_s_compile_file_prism(argc, argv, self);
    }

    VALUE file, opt = Qnil;
    VALUE parser, f, exc = Qnil, ret;
    rb_ast_t *ast;
    VALUE ast_value;
    rb_compile_option_t option;
    int i;

    i = rb_scan_args(argc, argv, "1*:", &file, NULL, &opt);
    if (i > 1+NIL_P(opt)) rb_error_arity(argc, 1, 2);
    switch (i) {
      case 2: opt = argv[--i];
    }
    FilePathValue(file);
    file = rb_fstring(file); /* rb_io_t->pathv gets frozen anyways */

    make_compile_option(&option, opt);

    f = rb_file_open_str(file, "r");

    rb_execution_context_t *ec = GET_EC();
    VALUE v = rb_vm_push_frame_fname(ec, file);

    parser = rb_parser_new();
    rb_parser_set_context(parser, NULL, FALSE);
    ast_value = rb_parser_load_file(parser, file);
    if (option.coverage_enabled) iseq_new_setup_coverage(file, ast_line_count(ast_value));
    ast = rb_ruby_ast_data_get(ast_value);
    if (!ast->body.root) exc = GET_EC()->errinfo;

    rb_io_close(f);
    if (!ast->body.root) {
        rb_ast_dispose(ast);
        rb_exc_raise(exc);
    }

    ret = iseqw_new(rb_iseq_new_with_opt(ast_value, rb_fstring_lit("<main>"),
                                         file,
                                         rb_realpath_internal(Qnil, file, 1),
                                         1, NULL, 0, ISEQ_TYPE_TOP, &option,
                                         Qnil));
    rb_ast_dispose(ast);
    RB_GC_GUARD(ast_value);

    rb_vm_pop_frame(ec);
    RB_GC_GUARD(v);
    return ret;
}

/*
 *  call-seq:
 *      InstructionSequence.compile_file_prism(file[, options]) -> iseq
 *
 *  Takes +file+, a String with the location of a Ruby source file, reads,
 *  parses and compiles the file, and returns +iseq+, the compiled
 *  InstructionSequence with source location metadata set. It parses and
 *  compiles using prism.
 *
 *  Optionally takes +options+, which can be +true+, +false+ or a +Hash+, to
 *  modify the default behavior of the Ruby iseq compiler.
 *
 *  For details regarding valid compile options see ::compile_option=.
 *
 *      # /tmp/hello.rb
 *      puts "Hello, world!"
 *
 *      # elsewhere
 *      RubyVM::InstructionSequence.compile_file_prism("/tmp/hello.rb")
 *      #=> <RubyVM::InstructionSequence:<main>@/tmp/hello.rb>
 */
static VALUE
iseqw_s_compile_file_prism(int argc, VALUE *argv, VALUE self)
{
    VALUE file, opt = Qnil, ret;
    rb_compile_option_t option;
    int i;

    i = rb_scan_args(argc, argv, "1*:", &file, NULL, &opt);
    if (i > 1+NIL_P(opt)) rb_error_arity(argc, 1, 2);
    switch (i) {
      case 2: opt = argv[--i];
    }
    FilePathValue(file);
    file = rb_fstring(file); /* rb_io_t->pathv gets frozen anyways */

    rb_execution_context_t *ec = GET_EC();
    VALUE v = rb_vm_push_frame_fname(ec, file);

    make_compile_option(&option, opt);

    pm_parse_result_t result;
    pm_parse_result_init(&result);
    result.node.coverage_enabled = option.coverage_enabled;

    switch (option.frozen_string_literal) {
      case ISEQ_FROZEN_STRING_LITERAL_UNSET:
        break;
      case ISEQ_FROZEN_STRING_LITERAL_DISABLED:
        pm_options_frozen_string_literal_set(result.options, false);
        break;
      case ISEQ_FROZEN_STRING_LITERAL_ENABLED:
        pm_options_frozen_string_literal_set(result.options, true);
        break;
      default:
        rb_bug("iseqw_s_compile_file_prism: invalid frozen_string_literal=%d", option.frozen_string_literal);
        break;
    }

    VALUE script_lines;
    VALUE error = pm_load_parse_file(&result, file, ruby_vm_keep_script_lines ? &script_lines : NULL);

    if (error == Qnil) {
        int error_state;
        if (option.coverage_enabled) iseq_new_setup_coverage(file, (int) (pm_parser_line_offsets(result.node.parser)->size - 1));
        rb_iseq_t *iseq = pm_iseq_new_with_opt(&result.node, rb_fstring_lit("<main>"),
                                               file,
                                               rb_realpath_internal(Qnil, file, 1),
                                               1, NULL, 0, ISEQ_TYPE_TOP, &option, &error_state);

        pm_parse_result_free(&result);

        if (error_state) {
            RUBY_ASSERT(iseq == NULL);
            rb_jump_tag(error_state);
        }

        ret = iseqw_new(iseq);
        rb_vm_pop_frame(ec);
        RB_GC_GUARD(v);
        return ret;
    }
    else {
        pm_parse_result_free(&result);
        rb_vm_pop_frame(ec);
        RB_GC_GUARD(v);
        rb_exc_raise(error);
    }
}

/*
 *  call-seq:
 *     InstructionSequence.compile_option = options
 *
 *  Sets the default values for various optimizations in the Ruby iseq
 *  compiler.
 *
 *  Possible values for +options+ include +true+, which enables all options,
 *  +false+ which disables all options, and +nil+ which leaves all options
 *  unchanged.
 *
 *  You can also pass a +Hash+ of +options+ that you want to change, any
 *  options not present in the hash will be left unchanged.
 *
 *  Possible option names (which are keys in +options+) which can be set to
 *  +true+ or +false+ include:
 *
 *  * +:inline_const_cache+
 *  * +:instructions_unification+
 *  * +:operands_unification+
 *  * +:peephole_optimization+
 *  * +:specialized_instruction+
 *  * +:tailcall_optimization+
 *
 *  Additionally, +:debug_level+ can be set to an integer.
 *
 *  These default options can be overwritten for a single run of the iseq
 *  compiler by passing any of the above values as the +options+ parameter to
 *  ::new, ::compile and ::compile_file.
 */
static VALUE
iseqw_s_compile_option_set(VALUE self, VALUE opt)
{
    rb_compile_option_t option;
    make_compile_option(&option, opt);
    COMPILE_OPTION_DEFAULT = option;
    return opt;
}

/*
 *  call-seq:
 *     InstructionSequence.compile_option -> options
 *
 *  Returns a hash of default options used by the Ruby iseq compiler.
 *
 *  For details, see InstructionSequence.compile_option=.
 */
static VALUE
iseqw_s_compile_option_get(VALUE self)
{
    return make_compile_option_value(&COMPILE_OPTION_DEFAULT);
}

static const rb_iseq_t *
iseqw_check(VALUE iseqw)
{
    rb_iseq_t **iseq_ptr;
    TypedData_Get_Struct(iseqw, rb_iseq_t *, &iseqw_data_type, iseq_ptr);
    rb_iseq_t *iseq = *iseq_ptr;

    if (!ISEQ_BODY(iseq)) {
        rb_ibf_load_iseq_complete(iseq);
    }

    if (!ISEQ_BODY(iseq)->location.label) {
        rb_raise(rb_eTypeError, "uninitialized InstructionSequence");
    }
    return iseq;
}

const rb_iseq_t *
rb_iseqw_to_iseq(VALUE iseqw)
{
    return iseqw_check(iseqw);
}

/*
 *  call-seq:
 *     iseq.eval -> obj
 *
 *  Evaluates the instruction sequence and returns the result.
 *
 *      RubyVM::InstructionSequence.compile("1 + 2").eval #=> 3
 */
static VALUE
iseqw_eval(VALUE self)
{
    const rb_iseq_t *iseq = iseqw_check(self);
    if (0 == iseq_body_iseq_size(ISEQ_BODY(iseq))) {
        rb_raise(rb_eTypeError, "attempt to evaluate dummy InstructionSequence");
    }
    return rb_iseq_eval(iseq, rb_current_box());
}

/*
 *  Returns a human-readable string representation of this instruction
 *  sequence, including the #label and #path.
 */
static VALUE
iseqw_inspect(VALUE self)
{
    const rb_iseq_t *iseq = iseqw_check(self);
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    VALUE klass = rb_class_name(rb_obj_class(self));

    if (!body->location.label) {
        return rb_sprintf("#<%"PRIsVALUE": uninitialized>", klass);
    }
    else {
        return rb_sprintf("<%"PRIsVALUE":%"PRIsVALUE"@%"PRIsVALUE":%d>",
                          klass,
                          body->location.label, rb_iseq_path(iseq),
                          FIX2INT(rb_iseq_first_lineno(iseq)));
    }
}

/*
 *  Returns the path of this instruction sequence.
 *
 *  <code><compiled></code> if the iseq was evaluated from a string.
 *
 *  For example, using irb:
 *
 *	iseq = RubyVM::InstructionSequence.compile('num = 1 + 2')
 *	#=> <RubyVM::InstructionSequence:<compiled>@<compiled>>
 *	iseq.path
 *	#=> "<compiled>"
 *
 *  Using ::compile_file:
 *
 *	# /tmp/method.rb
 *	def hello
 *	  puts "hello, world"
 *	end
 *
 *	# in irb
 *	> iseq = RubyVM::InstructionSequence.compile_file('/tmp/method.rb')
 *	> iseq.path #=> /tmp/method.rb
 */
static VALUE
iseqw_path(VALUE self)
{
    return rb_iseq_path(iseqw_check(self));
}

/*
 *  Returns the absolute path of this instruction sequence.
 *
 *  +nil+ if the iseq was evaluated from a string.
 *
 *  For example, using ::compile_file:
 *
 *	# /tmp/method.rb
 *	def hello
 *	  puts "hello, world"
 *	end
 *
 *	# in irb
 *	> iseq = RubyVM::InstructionSequence.compile_file('/tmp/method.rb')
 *	> iseq.absolute_path #=> /tmp/method.rb
 */
static VALUE
iseqw_absolute_path(VALUE self)
{
    return rb_iseq_realpath(iseqw_check(self));
}

/*  Returns the label of this instruction sequence.
 *
 *  <code><main></code> if it's at the top level, <code><compiled></code> if it
 *  was evaluated from a string.
 *
 *  For example, using irb:
 *
 *	iseq = RubyVM::InstructionSequence.compile('num = 1 + 2')
 *	#=> <RubyVM::InstructionSequence:<compiled>@<compiled>>
 *	iseq.label
 *	#=> "<compiled>"
 *
 *  Using ::compile_file:
 *
 *	# /tmp/method.rb
 *	def hello
 *	  puts "hello, world"
 *	end
 *
 *	# in irb
 *	> iseq = RubyVM::InstructionSequence.compile_file('/tmp/method.rb')
 *	> iseq.label #=> <main>
 */
static VALUE
iseqw_label(VALUE self)
{
    return rb_iseq_label(iseqw_check(self));
}

/*  Returns the base label of this instruction sequence.
 *
 *  For example, using irb:
 *
 *	iseq = RubyVM::InstructionSequence.compile('num = 1 + 2')
 *	#=> <RubyVM::InstructionSequence:<compiled>@<compiled>>
 *	iseq.base_label
 *	#=> "<compiled>"
 *
 *  Using ::compile_file:
 *
 *	# /tmp/method.rb
 *	def hello
 *	  puts "hello, world"
 *	end
 *
 *	# in irb
 *	> iseq = RubyVM::InstructionSequence.compile_file('/tmp/method.rb')
 *	> iseq.base_label #=> <main>
 */
static VALUE
iseqw_base_label(VALUE self)
{
    return rb_iseq_base_label(iseqw_check(self));
}

/*  Returns the number of the first source line where the instruction sequence
 *  was loaded from.
 *
 *  For example, using irb:
 *
 *	iseq = RubyVM::InstructionSequence.compile('num = 1 + 2')
 *	#=> <RubyVM::InstructionSequence:<compiled>@<compiled>>
 *	iseq.first_lineno
 *	#=> 1
 */
static VALUE
iseqw_first_lineno(VALUE self)
{
    return rb_iseq_first_lineno(iseqw_check(self));
}

static VALUE iseq_data_to_ary(const rb_iseq_t *iseq);

/*
 *  call-seq:
 *     iseq.to_a -> ary
 *
 *  Returns an Array with 14 elements representing the instruction sequence
 *  with the following data:
 *
 *  [magic]
 *    A string identifying the data format. <b>Always
 *    +YARVInstructionSequence/SimpleDataFormat+.</b>
 *
 *  [major_version]
 *    The major version of the instruction sequence.
 *
 *  [minor_version]
 *    The minor version of the instruction sequence.
 *
 *  [format_type]
 *    A number identifying the data format. <b>Always 1</b>.
 *
 *  [misc]
 *    A hash containing:
 *
 *    [+:arg_size+]
 *	the total number of arguments taken by the method or the block (0 if
 *	_iseq_ doesn't represent a method or block)
 *    [+:local_size+]
 *	the number of local variables + 1
 *    [+:stack_max+]
 *	used in calculating the stack depth at which a SystemStackError is
 *	thrown.
 *
 *  [#label]
 *    The name of the context (block, method, class, module, etc.) that this
 *    instruction sequence belongs to.
 *
 *    <code><main></code> if it's at the top level, <code><compiled></code> if
 *    it was evaluated from a string.
 *
 *  [#path]
 *    The relative path to the Ruby file where the instruction sequence was
 *    loaded from.
 *
 *    <code><compiled></code> if the iseq was evaluated from a string.
 *
 *  [#absolute_path]
 *    The absolute path to the Ruby file where the instruction sequence was
 *    loaded from.
 *
 *    +nil+ if the iseq was evaluated from a string.
 *
 *  [#first_lineno]
 *    The number of the first source line where the instruction sequence was
 *    loaded from.
 *
 *  [type]
 *    The type of the instruction sequence.
 *
 *    Valid values are +:top+, +:method+, +:block+, +:class+, +:rescue+,
 *    +:ensure+, +:eval+, +:main+, and +plain+.
 *
 *  [locals]
 *    An array containing the names of all arguments and local variables as
 *    symbols.
 *
 *  [params]
 *    An Hash object containing parameter information.
 *
 *    More info about these values can be found in +vm_core.h+.
 *
 *  [catch_table]
 *    A list of exceptions and control flow operators (rescue, next, redo,
 *    break, etc.).
 *
 *  [bytecode]
 *    An array of arrays containing the instruction names and operands that
 *    make up the body of the instruction sequence.
 *
 *  Note that this format is MRI specific and version dependent.
 *
 */
static VALUE
iseqw_to_a(VALUE self)
{
    const rb_iseq_t *iseq = iseqw_check(self);
    return iseq_data_to_ary(iseq);
}

static const struct iseq_insn_info_entry *
get_insn_info_succinct_bitvector(const rb_iseq_t *iseq, size_t pos)
{
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    const struct iseq_insn_info *info = body->insns_info.info;
    size_t size = info->size;
    const struct iseq_insn_info_entry *insns_info = info->entries;
    const int debug = 0;

    if (debug) {
        printf("size: %"PRIuSIZE"\n", size);
        printf("insns_info[%"PRIuSIZE"]: line: %d, pos: %"PRIuSIZE"\n",
               (size_t)0, insns_info[0].line_no, pos);
    }

    if (size == 0) {
        return NULL;
    }
    else if (size == 1) {
        return &insns_info[0];
    }
    else {
        int index;
        index = succ_index_lookup(iseq_insn_info_succ_index_table(info), (int)pos);
        return &insns_info[index-1];
    }
}

static const struct iseq_insn_info_entry *
get_insn_info(const rb_iseq_t *iseq, size_t pos)
{
    RUBY_ASSERT(!ISEQ_BODY(iseq)->insns_info_packed);
    return get_insn_info_succinct_bitvector(iseq, pos);
}

static inline size_t
iseq_insn_len_at(const rb_iseq_t *iseq, size_t pos)
{
    VALUE slot = ISEQ_BODY(iseq)->iseq_encoded[pos];
    int insn = FL_TEST_RAW((VALUE)iseq, ISEQ_TRANSLATED) ? rb_vm_insn_decode(slot) : (int)vm_insn_unpack_insn(slot);
    return (size_t)insn_len(insn);
}

static size_t
iseq_insn_start(const rb_iseq_t *iseq, size_t pos)
{
    const size_t iseq_size = iseq_body_iseq_size(ISEQ_BODY(iseq));
    size_t start = 0, next;
    while ((next = start + iseq_insn_len_at(iseq, start)) <= pos && next < iseq_size) start = next;
    return start;
}

static struct iseq_insn_info_entry
iseq_insn_info_at(const rb_iseq_t *iseq, size_t pos)
{
#if VM_INSN_INLINE_INFO
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    if (body->insns_info_packed) {
        size_t next = pos + iseq_insn_len_at(iseq, pos);
        if (next == iseq_body_iseq_size(body)) next = 0;
        return (struct iseq_insn_info_entry){
            .line_no = body->location.first_lineno + vm_insn_unpack_prev_lineno_delta(body->iseq_encoded[next]),
            .events = vm_insn_unpack_events(body->iseq_encoded[pos]),
        };
    }
#endif
    const struct iseq_insn_info_entry *entry = get_insn_info(iseq, pos);
    return entry ? *entry : (struct iseq_insn_info_entry){0};
}

static rb_iseq_events_t
iseq_insn_events_at(const rb_iseq_t *iseq, size_t pos)
{
#if VM_INSN_INLINE_INFO
    if (ISEQ_BODY(iseq)->insns_info_packed) {
        return vm_insn_unpack_events(ISEQ_BODY(iseq)->iseq_encoded[pos]);
    }
#endif
    const struct iseq_insn_info_entry *entry = get_insn_info(iseq, pos);
    return entry ? entry->events : 0;
}

int
rb_iseq_line_no(const rb_iseq_t *iseq, size_t pos)
{
    if (ISEQ_BODY(iseq)->insns_info_packed) pos = iseq_insn_start(iseq, pos);
    return iseq_insn_info_at(iseq, pos).line_no;
}

int
rb_iseq_previous_lineno(const rb_iseq_t *iseq, size_t pos)
{
    RUBY_ASSERT(pos > 0 && pos <= iseq_body_iseq_size(ISEQ_BODY(iseq)));

#if VM_INSN_INLINE_INFO
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    if (body->insns_info_packed) {
        VALUE slot = body->iseq_encoded[pos == iseq_body_iseq_size(body) ? 0 : pos];
        return body->location.first_lineno + vm_insn_unpack_prev_lineno_delta(slot);
    }
#endif
    return rb_iseq_line_no(iseq, pos - 1);
}

struct iseq_insn_info_entry
rb_iseq_insn_info_at(const rb_iseq_t *iseq, size_t pos)
{
    return iseq_insn_info_at(iseq, pos);
}

static int
node_id_stream_read(const uint8_t **ptr, const uint8_t *end)
{
    uint32_t zz = 0;
    unsigned int shift = 0;
    while (*ptr < end) {
        uint8_t byte = **ptr;
        (*ptr)++;
        zz |= (uint32_t)(byte & 0x7f) << shift;
        if (!(byte & 0x80)) break;
        shift += 7;
    }
    return (int)(zz >> 1) ^ -(int)(zz & 1);
}

int
rb_iseq_node_id(const rb_iseq_t *iseq, size_t pos)
{
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    const VALUE *code = rb_iseq_original_iseq(iseq);
    unsigned int node_ids_size;
    const uint8_t *ptr = rb_iseq_node_ids(body, &node_ids_size);
    const uint8_t *end = ptr + node_ids_size;
    size_t code_pos = 0;
    int node_id = 0;

    while (ptr < end && code_pos < iseq_body_iseq_size(body)) {
        size_t len = (size_t)insn_len(code[code_pos]);
        node_id += node_id_stream_read(&ptr, end);
        if (pos < code_pos + len) {
            return node_id;
        }
        code_pos += len;
    }

    rb_bug("node_id out of sync with iseq");
}

rb_iseq_events_t
rb_iseq_events(const rb_iseq_t *iseq, size_t pos)
{
    return iseq_insn_events_at(iseq, pos);
}

static void rb_iseq_trace_flag_cleared(const rb_iseq_t *iseq, size_t pos);

// Clear tracing event flags and turn off tracing for a given instruction as needed.
// This is currently used after updating a one-shot line coverage for the current instruction.
void
rb_iseq_clear_event_flags(const rb_iseq_t *iseq, size_t start, rb_iseq_events_t reset)
{
    RB_VM_LOCKING() {
        rb_vm_barrier();

        bool found = true;
        rb_iseq_events_t events = 0;
#if VM_INSN_INLINE_INFO
        if (ISEQ_BODY(iseq)->insns_info_packed) {
            VALUE *slot = (VALUE *)&ISEQ_BODY(iseq)->iseq_encoded[start];
            events = vm_insn_unpack_events(*slot) & ~reset;
            *slot = vm_insn_pack(vm_insn_unpack_insn(*slot), events, vm_insn_unpack_prev_lineno_delta(*slot));
        }
        else
#endif
        {
            struct iseq_insn_info_entry *entry = (struct iseq_insn_info_entry *)get_insn_info(iseq, start);
            found = entry != NULL;
            if (found) {
                entry->events &= ~reset;
                events = entry->events;
            }
        }
        if (found && !(events & iseq->aux.exec.global_trace_events)) {
            rb_iseq_trace_flag_cleared(iseq, start);
        }
    }
}

static VALUE
local_var_name(const rb_iseq_t *diseq, VALUE level, VALUE op)
{
    VALUE i;
    VALUE name;
    ID lid;
    int idx;

    for (i = 0; i < level; i++) {
        diseq = ISEQ_PARENT(diseq);
    }
    idx = ISEQ_BODY(diseq)->local_table_size - (int)op - 1;
    lid = ISEQ_BODY(diseq)->local_table[idx];
    name = rb_id2str(lid);
    if (!name) {
        name = rb_str_new_cstr("?");
    }
    else if (!rb_is_local_id(lid)) {
        name = rb_str_inspect(name);
    }
    else {
        name = rb_str_dup(name);
    }
    rb_str_catf(name, "@%d", idx);
    return name;
}

int rb_insn_unified_local_var_level(VALUE);
int rb_insn_unified_local_var_index(VALUE);
VALUE rb_dump_literal(VALUE lit);

VALUE
rb_insn_operand_intern(const rb_iseq_t *iseq,
                       VALUE insn, int op_no, VALUE op,
                       int len, size_t pos, const VALUE *pnop, VALUE child)
{
    const char *types = insn_op_types(insn);
    char type = types[op_no];
    VALUE ret = Qundef;

    switch (type) {
      case TS_OFFSET:		/* LONG */
        ret = rb_sprintf("%"PRIdVALUE, (VALUE)(pos + len + op));
        break;

      case TS_NUM:		/* ULONG */
        if (insn == BIN(defined) && op_no == 0) {
            enum defined_type deftype = (enum defined_type)op;
            switch (deftype) {
              case DEFINED_FUNC:
                ret = rb_fstring_lit("func");
                break;
              case DEFINED_REF:
                ret = rb_fstring_lit("ref");
                break;
              case DEFINED_CONST_FROM:
                ret = rb_fstring_lit("constant-from");
                break;
              default:
                ret = rb_iseq_defined_string(deftype);
                break;
            }
            if (ret) break;
        }
        else if (insn == BIN(checktype) && op_no == 0) {
            const char *type_str = rb_type_str((enum ruby_value_type)op);
            if (type_str) {
                ret = rb_str_new_cstr(type_str); break;
            }
        }
        ret = rb_sprintf("%"PRIuVALUE, op);
        break;

      case TS_LINDEX:{
        int level;
        if (types[op_no+1] == TS_NUM && pnop) {
            ret = local_var_name(iseq, *pnop, op - VM_ENV_DATA_SIZE);
        }
        else if ((level = rb_insn_unified_local_var_level(insn)) >= 0) {
            ret = local_var_name(iseq, (VALUE)level, op - VM_ENV_DATA_SIZE);
        }
        else {
            ret = rb_inspect(INT2FIX(op));
        }
        break;
      }
      case TS_ID:		/* ID (symbol) */
        ret = rb_inspect(ID2SYM(op));
        break;

      case TS_VALUE:		/* VALUE */
        if (RB_TYPE_P(op, T_IMEMO)) {
            ret = rb_sprintf("<imemo_%s>", rb_imemo_name(imemo_type(op)));
            break;
        }
        op = obj_resurrect(op);
        if (insn == BIN(defined) && op_no == 1 && FIXNUM_P(op)) {
            /* should be DEFINED_REF */
            int type = NUM2INT(op);
            if (type) {
                if (type & 1) {
                    ret = rb_sprintf(":$%c", (type >> 1));
                }
                else {
                    ret = rb_sprintf(":$%d", (type >> 1));
                }
                break;
            }
        }
        ret = rb_dump_literal(op);
        if (CLASS_OF(op) == rb_cISeq) {
            if (child) {
                rb_ary_push(child, op);
            }
        }
        break;

      case TS_ISEQ:		/* iseq */
        {
            if (op) {
                const rb_iseq_t *iseq = rb_iseq_check((rb_iseq_t *)op);
                ret = ISEQ_BODY(iseq)->location.label;
                if (child) {
                    rb_ary_push(child, (VALUE)iseq);
                }
            }
            else {
                ret = rb_str_new2("nil");
            }
            break;
        }

      case TS_IC:
        {
            ret = rb_sprintf("<ic:%u ", iseq_body_ivc_size(ISEQ_BODY(iseq)) + iseq_body_icvarc_size(ISEQ_BODY(iseq)) +
                                          ISEQ_IS_ENTRY_INDEX(ISEQ_BODY(iseq), TS_IC, (const void *)op));
            const rb_const_path_t const_path = ((IC)op)->const_path;

            size_t i = 0;
            if (!const_path_absolute_p(const_path)) {
                rb_str_cat2(ret, rb_id2name(const_path_aref(const_path, 0)));
                i++;
            }

            ID segment;
            while ((segment = const_path_aref(const_path, i))) {
                rb_str_catf(ret, "::%s", rb_id2name(segment));
                i++;
            }
            rb_str_cat2(ret, ">");
        }
        break;
      case TS_IVC:
        ret = rb_sprintf("<is:%u>", ISEQ_IS_ENTRY_INDEX(ISEQ_BODY(iseq), TS_IVC, (const void *)op));
        break;
      case TS_ICVARC:
        ret = rb_sprintf("<is:%u>", iseq_body_ivc_size(ISEQ_BODY(iseq)) +
                                    ISEQ_IS_ENTRY_INDEX(ISEQ_BODY(iseq), TS_ICVARC, (const void *)op));
        break;

      case TS_CALLDATA:
        {
            struct rb_call_data *cd = (struct rb_call_data *)op;
            const struct rb_callinfo *ci = cd->ci;
            VALUE ary = rb_ary_new();
            ID mid = vm_ci_mid(ci);

            if (mid) {
                rb_ary_push(ary, rb_sprintf("mid:%"PRIsVALUE, rb_id2str(mid)));
            }

            rb_ary_push(ary, rb_sprintf("argc:%d", vm_ci_argc(ci)));

            if (vm_ci_flag(ci) & VM_CALL_KWARG) {
                const struct rb_callinfo_kwarg *kw_args = vm_ci_kwarg(ci);
                VALUE kw_ary = rb_ary_new_from_values(kw_args->keyword_len, kw_args->keywords);
                rb_ary_push(ary, rb_sprintf("kw:[%"PRIsVALUE"]", rb_ary_join(kw_ary, rb_str_new2(","))));
            }

            if (vm_ci_flag(ci)) {
                VALUE flags = rb_ary_new();
# define CALL_FLAG(n) if (vm_ci_flag(ci) & VM_CALL_##n) rb_ary_push(flags, rb_str_new2(#n))
                CALL_FLAG(ARGS_SPLAT);
                CALL_FLAG(ARGS_SPLAT_MUT);
                CALL_FLAG(ARGS_BLOCKARG);
                CALL_FLAG(FCALL);
                CALL_FLAG(VCALL);
                CALL_FLAG(ARGS_SIMPLE);
                CALL_FLAG(TAILCALL);
                CALL_FLAG(SUPER);
                CALL_FLAG(ZSUPER);
                CALL_FLAG(KWARG);
                CALL_FLAG(KW_SPLAT);
                CALL_FLAG(KW_SPLAT_MUT);
                CALL_FLAG(FORWARDING);
                CALL_FLAG(IGNORE_REFINEMENTS);
                CALL_FLAG(OPT_SEND); /* maybe not reachable */
                rb_ary_push(ary, rb_ary_join(flags, rb_str_new2("|")));
            }

            ret = rb_sprintf("<calldata!%"PRIsVALUE">", rb_ary_join(ary, rb_str_new2(", ")));
        }
        break;

      case TS_CDHASH:
        ret = rb_str_new2("<cdhash>");
        break;

      case TS_FUNCPTR:
        {
#ifdef HAVE_DLADDR
            Dl_info info;
            if (dladdr((void *)op, &info) && info.dli_sname) {
                ret = rb_str_new_cstr(info.dli_sname);
                break;
            }
#endif
            ret = rb_str_new2("<funcptr>");
        }
        break;

      case TS_BUILTIN:
        {
            const struct rb_builtin_function *bf = (const struct rb_builtin_function *)op;
            ret = rb_sprintf("<builtin!%s/%d>",
                             bf->name, bf->argc);
        }
        break;

      default:
        rb_bug("unknown operand type: %c", type);
    }
    return ret;
}

static VALUE
right_strip(VALUE str)
{
    const char *beg = RSTRING_PTR(str), *end = RSTRING_END(str);
    while (end-- > beg && *end == ' ');
    rb_str_set_len(str, end - beg + 1);
    return str;
}

/**
 * Disassemble a instruction
 * Iseq -> Iseq inspect object
 */
int
rb_iseq_disasm_insn(VALUE ret, const VALUE *code, size_t pos,
                    const rb_iseq_t *iseq, VALUE child)
{
    VALUE insn = code[pos];
    int len = insn_len(insn);
    int j;
    const char *types = insn_op_types(insn);
    VALUE str = rb_str_new(0, 0);
    const char *insn_name_buff;

    insn_name_buff = insn_name(insn);
    if (1) {
        extern const int rb_vm_max_insn_name_size;
        rb_str_catf(str, "%04"PRIuSIZE" %-*s ", pos, rb_vm_max_insn_name_size, insn_name_buff);
    }
    else {
        rb_str_catf(str, "%04"PRIuSIZE" %-28.*s ", pos,
                    (int)strcspn(insn_name_buff, "_"), insn_name_buff);
    }

    for (j = 0; types[j]; j++) {
        VALUE opstr = rb_insn_operand_intern(iseq, insn, j, code[pos + j + 1],
                                             len, pos, &code[pos + j + 2],
                                             child);
        rb_str_concat(str, opstr);

        if (types[j + 1]) {
            rb_str_cat2(str, ", ");
        }
    }

    if (iseq) {
        int idx = rb_insn_unified_local_var_index(insn);
        if (idx >= 0) {
            VALUE level = (VALUE)rb_insn_unified_local_var_level(insn);
            rb_str_concat(str, local_var_name(iseq, level, idx - VM_ENV_DATA_SIZE));
        }
    }

    {
        int line_no = iseq_insn_info_at(iseq, pos).line_no;
        int prev = pos == 0 ? 0 : rb_iseq_previous_lineno(iseq, pos);
        if (line_no && line_no != prev) {
            rb_len_t slen = RSTRING_LEN(str);
            slen = (slen > 70) ? 0 : (70 - slen);
            str = rb_str_catf(str, "%*s(%4d)", (int)slen, "", line_no);
        }
    }

    {
        rb_iseq_events_t events = rb_iseq_events(iseq, pos);
        if (events) {
            str = rb_str_catf(str, "[%s%s%s%s%s%s%s%s%s%s%s%s]",
                              events & RUBY_EVENT_LINE     ? "Li" : "",
                              events & RUBY_EVENT_CLASS    ? "Cl" : "",
                              events & RUBY_EVENT_END      ? "En" : "",
                              events & RUBY_EVENT_CALL     ? "Ca" : "",
                              events & RUBY_EVENT_RETURN   ? "Re" : "",
                              events & RUBY_EVENT_C_CALL   ? "Cc" : "",
                              events & RUBY_EVENT_C_RETURN ? "Cr" : "",
                              events & RUBY_EVENT_B_CALL   ? "Bc" : "",
                              events & RUBY_EVENT_B_RETURN ? "Br" : "",
                              events & RUBY_EVENT_RESCUE   ? "Rs" : "",
                              events & RUBY_EVENT_COVERAGE_LINE   ? "Cli" : "",
                              events & RUBY_EVENT_COVERAGE_BRANCH ? "Cbr" : "");
        }
    }

    right_strip(str);
    if (ret) {
        rb_str_cat2(str, "\n");
        rb_str_concat(ret, str);
    }
    else {
        printf("%.*s\n", (int)RSTRING_LEN(str), RSTRING_PTR(str));
    }
    return len;
}

static const char *
catch_type(int type)
{
    switch (type) {
      case CATCH_TYPE_RESCUE:
        return "rescue";
      case CATCH_TYPE_ENSURE:
        return "ensure";
      case CATCH_TYPE_RETRY:
        return "retry";
      case CATCH_TYPE_BREAK:
        return "break";
      case CATCH_TYPE_REDO:
        return "redo";
      case CATCH_TYPE_NEXT:
        return "next";
      default:
        rb_bug("unknown catch type: %d", type);
        return 0;
    }
}

static VALUE
iseq_inspect(const rb_iseq_t *iseq)
{
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    if (!body->location.label) {
        return rb_sprintf("#<ISeq: uninitialized>");
    }
    else {
        const rb_code_location_t location = iseq_code_location(body), *loc = &location;
        return rb_sprintf("#<ISeq:%"PRIsVALUE"@%"PRIsVALUE":%d (%d,%d)-(%d,%d)>",
                          body->location.label, rb_iseq_path(iseq),
                          loc->beg_pos.lineno,
                          loc->beg_pos.lineno,
                          loc->beg_pos.column,
                          loc->end_pos.lineno,
                          loc->end_pos.column);
    }
}

static const rb_data_type_t tmp_set = {
    "tmpset",
    {(void (*)(void *))rb_mark_set, (void (*)(void *))st_free_table, 0, 0,},
    0, 0, RUBY_TYPED_THREAD_SAFE_FREE
};

static VALUE
rb_iseq_disasm_recursive(const rb_iseq_t *iseq, VALUE indent)
{
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    VALUE *code;
    VALUE str = rb_str_new(0, 0);
    VALUE child = rb_ary_hidden_new(3);
    unsigned int size;
    unsigned int i;
    rb_len_t l;
    size_t n;
    enum {header_minlen = 72};
    st_table *done_iseq = 0;
    VALUE done_iseq_wrapper = Qnil;
    const char *indent_str;
    rb_len_t indent_len;

    size = iseq_body_iseq_size(body);

    indent_len = RSTRING_LEN(indent);
    indent_str = RSTRING_PTR(indent);

    rb_str_cat(str, indent_str, indent_len);
    rb_str_cat2(str, "== disasm: ");

    rb_str_append(str, iseq_inspect(iseq));
    if ((l = RSTRING_LEN(str) - indent_len) < header_minlen) {
        rb_str_modify_expand(str, header_minlen - l);
        memset(RSTRING_END(str), '=', header_minlen - l);
    }
    if (ISEQ_BODY(iseq)->builtin_attrs) {
#define disasm_builtin_attr(str, iseq, attr) \
        if (ISEQ_BODY(iseq)->builtin_attrs & BUILTIN_ATTR_ ## attr) { \
            rb_str_cat2(str, " " #attr); \
        }
        disasm_builtin_attr(str, iseq, LEAF);
        disasm_builtin_attr(str, iseq, SINGLE_NOARG_LEAF);
        disasm_builtin_attr(str, iseq, INLINE_BLOCK);
        disasm_builtin_attr(str, iseq, C_TRACE);
        disasm_builtin_attr(str, iseq, WITHOUT_INTERRUPTS);
        disasm_builtin_attr(str, iseq, CALLER_USER_BOX);
        disasm_builtin_attr(str, iseq, ALWAYS_INLINE);
    }
    rb_str_cat2(str, "\n");

    /* show catch table information */
    if (iseq_catch_table(body)) {
        rb_str_cat(str, indent_str, indent_len);
        rb_str_cat2(str, "== catch table\n");
    }
    if (iseq_catch_table(body)) {
        rb_str_cat_cstr(indent, "| ");
        indent_str = RSTRING_PTR(indent);
        for (i = 0; i < iseq_catch_table(body)->size; i++) {
            const struct iseq_catch_table_entry *entry =
                UNALIGNED_MEMBER_PTR(iseq_catch_table(body), entries[i]);
            rb_str_cat(str, indent_str, indent_len);
            rb_str_catf(str,
                        "| catch type: %-6s st: %04d ed: %04d sp: %04d cont: %04d\n",
                        catch_type((int)entry->type), (int)entry->start,
                        (int)entry->end, (int)entry->sp, (int)entry->cont);
            if (entry->iseq && !(done_iseq && st_is_member(done_iseq, (st_data_t)entry->iseq))) {
                rb_str_concat(str, rb_iseq_disasm_recursive(rb_iseq_check(entry->iseq), indent));
                if (!done_iseq) {
                    done_iseq = st_init_numtable();
                    done_iseq_wrapper = TypedData_Wrap_Struct(0, &tmp_set, done_iseq);
                }
                st_insert(done_iseq, (st_data_t)entry->iseq, (st_data_t)0);
                indent_str = RSTRING_PTR(indent);
            }
        }
        rb_str_resize(indent, indent_len);
        indent_str = RSTRING_PTR(indent);
    }
    if (iseq_catch_table(body)) {
        rb_str_cat(str, indent_str, indent_len);
        rb_str_cat2(str, "|-------------------------------------"
                    "-----------------------------------\n");
    }

    /* show local table information */
    if (body->local_table) {
        const struct rb_iseq_param_flags flags = iseq_param_flags(body);
        rb_str_cat(str, indent_str, indent_len);
        rb_str_catf(str,
                    "local table (size: %d, argc: %d "
                    "[opts: %d, rest: %d, post: %d, block: %d, kw: %d@%d, kwrest: %d])\n",
                    body->local_table_size,
                    iseq_param_lead_num(body),
                    iseq_param_opt_num(body),
                    flags.has_rest ? iseq_param_rest_start(body) : -1,
                    iseq_param_post_num(body),
                    flags.has_block ? iseq_param_block_start(body) : -1,
                    flags.has_kw ? iseq_param_kw_num(body) : -1,
                    flags.has_kw ? iseq_param_kw_required_num(body) : -1,
                    flags.has_kwrest ? iseq_param_kw_rest_start(body) : -1);

        for (i = body->local_table_size; i > 0;) {
            int li = body->local_table_size - --i - 1;
            rb_len_t width;
            VALUE name = local_var_name(iseq, 0, i);
            char argi[0x100];
            char opti[0x100];

            opti[0] = '\0';
            if (flags.has_opt) {
                int argc = iseq_param_lead_num(body);
                int opts = iseq_param_opt_num(body);
                if (li >= argc && li < argc + opts) {
                    snprintf(opti, sizeof(opti), "Opt=%"PRIdVALUE,
                             iseq_param_opt_table(body)[li - argc]);
                }
            }

            snprintf(argi, sizeof(argi), "%s%s%s%s%s%s",	/* arg, opts, rest, post, kwrest, block */
                     (iseq_param_lead_num(body) > li) ? (flags.ambiguous_param0 ? "AmbiguousArg" : "Arg") : "",
                     opti,
                     (flags.has_rest && iseq_param_rest_start(body) == li) ? (flags.anon_rest ? "AnonRest" : "Rest") : "",
                     (flags.has_post && iseq_param_post_start(body) <= li && li < iseq_param_post_start(body) + iseq_param_post_num(body)) ? "Post" : "",
                     (flags.has_kwrest && iseq_param_kw_rest_start(body) == li) ? (flags.anon_kwrest ? "AnonKwrest" : "Kwrest") : "",
                     (flags.has_block && iseq_param_block_start(body) == li) ? "Block" : "");

            rb_str_cat(str, indent_str, indent_len);
            rb_str_catf(str, "[%2d] ", i + 1);
            width = RSTRING_LEN(str) + 11;
            rb_str_append(str, name);
            if (*argi) rb_str_catf(str, "<%s>", argi);
            if ((width -= RSTRING_LEN(str)) > 0) rb_str_catf(str, "%*s", (int)width, "");
        }
        rb_str_cat_cstr(right_strip(str), "\n");
    }

    /* show each line */
    code = rb_iseq_original_iseq(iseq);
    for (n = 0; n < size;) {
        rb_str_cat(str, indent_str, indent_len);
        n += rb_iseq_disasm_insn(str, code, n, iseq, child);
    }

    if (ISEQ_MANDATORY_ONLY_ISEQ(iseq)) {
        rb_ary_push(child, (VALUE)ISEQ_MANDATORY_ONLY_ISEQ(iseq));
    }

    for (l = 0; l < RARRAY_LEN(child); l++) {
        VALUE isv = rb_ary_entry(child, l);
        if (done_iseq && st_is_member(done_iseq, (st_data_t)isv)) continue;
        rb_str_cat_cstr(str, "\n");
        rb_str_concat(str, rb_iseq_disasm_recursive(rb_iseq_check((rb_iseq_t *)isv), indent));
        indent_str = RSTRING_PTR(indent);
    }
    RB_GC_GUARD(done_iseq_wrapper);

    return str;
}

VALUE
rb_iseq_disasm(const rb_iseq_t *iseq)
{
    VALUE str = rb_iseq_disasm_recursive(iseq, rb_str_new(0, 0));
    rb_str_resize(str, RSTRING_LEN(str));
    return str;
}

/*
 * Estimates the number of instance variables that will be set on
 * a given `class` with the initialize method defined in
 * `initialize_iseq`
 */
attr_index_t
rb_estimate_iv_count(VALUE klass, const rb_iseq_t * initialize_iseq)
{
    set_table iv_names = { 0 };
    set_init_embedded_numtable_with_size(&iv_names, 0);

    const struct rb_iseq_constant_body *body = ISEQ_BODY(initialize_iseq);
    if (iseq_body_ivc_size(body)) {
        bool translated = FL_TEST_RAW((VALUE)initialize_iseq, ISEQ_TRANSLATED);
        for (unsigned int pos = 0; pos < iseq_body_iseq_size(body);) {
            VALUE slot = body->iseq_encoded[pos];
            int insn = translated ? rb_vm_insn_decode(slot) : (int)vm_insn_unpack_insn(slot);
            if (insn == BIN(setinstancevariable)) {
                set_insert(&iv_names, (st_data_t)body->iseq_encoded[pos + 1]);
            }
            pos += insn_len(insn);
        }
    }

    size_t count = iv_names.num_entries;

    VALUE superclass = rb_class_superclass(klass);
    if (!NIL_P(superclass)) { // BasicObject doesn't have a superclass
        count += RCLASS_MAX_IV_COUNT(superclass);
    }

    set_free_embedded_table(&iv_names);

    if (count > (attr_index_t)-1) {
        return (attr_index_t)-1;
    }

    return (attr_index_t)count;
}

static void
outer_variables_add(struct rb_id_table *tbl, ID id, bool write)
{
    VALUE val;

    if (!rb_id_table_lookup(tbl, id, &val) || (write && !val)) {
        rb_id_table_insert(tbl, id, write);
    }
}

static void
collect_outer_variables(const rb_iseq_t *iseq, unsigned int depth, struct rb_id_table *tbl)
{
    const struct rb_iseq_constant_body *body = ISEQ_BODY(iseq);
    const VALUE *code = body->iseq_encoded;
    bool translated = FL_TEST_RAW((VALUE)iseq, ISEQ_TRANSLATED);

    if (iseq_catch_table(body)) {
        for (unsigned int i = 0; i < iseq_catch_table(body)->size; i++) {
            const struct iseq_catch_table_entry *entry =
                UNALIGNED_MEMBER_PTR(iseq_catch_table(body), entries[i]);
            if (entry->iseq) collect_outer_variables(entry->iseq, depth + 1, tbl);
        }
    }

    for (unsigned int pos = 0; pos < iseq_body_iseq_size(body);) {
        int insn = translated ? rb_vm_insn_decode(code[pos]) : (int)vm_insn_unpack_insn(code[pos]);
        unsigned int level = 0;
        bool write = false;

        switch (insn) {
          case BIN(setlocal):
          case BIN(setblockparam):
            write = true;
            /* fall through */
          case BIN(getlocal):
          case BIN(getblockparam):
          case BIN(getblockparamproxy):
            level = (unsigned int)code[pos + 2];
            break;
          case BIN(setlocal_WC_1):
            write = true;
            /* fall through */
          case BIN(getlocal_WC_1):
            level = 1;
            break;
          case BIN(invokeblock):
            for (const rb_iseq_t *p = iseq; p != ISEQ_LOCAL(iseq); p = ISEQ_PARENT(p)) level++;
            if (level > depth) outer_variables_add(tbl, rb_intern("yield"), true);
            level = 0;
            break;
          default: {
            const char *types = insn_op_types(insn);
            for (int j = 0; types[j]; j++) {
                const rb_iseq_t *child = (const rb_iseq_t *)code[pos + j + 1];
                // Locals of a method or class body never reach past it.
                if (types[j] == TS_ISEQ && child &&
                    ISEQ_BODY(child)->type != ISEQ_TYPE_METHOD &&
                    ISEQ_BODY(child)->type != ISEQ_TYPE_CLASS) {
                    collect_outer_variables(child, depth + 1, tbl);
                }
            }
          }
        }

        if (level > depth) {
            const rb_iseq_t *target = iseq;
            for (unsigned int i = 0; i < level; i++) target = ISEQ_PARENT(target);
            const struct rb_iseq_constant_body *tbody = ISEQ_BODY(target);
            unsigned int idx = (unsigned int)code[pos + 1] - (VM_ENV_DATA_SIZE - 1);
            outer_variables_add(tbl, tbody->local_table[tbody->local_table_size - idx], write);
        }

        pos += insn_len(insn);
    }
}

struct rb_id_table
rb_iseq_outer_variables(const rb_iseq_t *iseq)
{
    struct rb_id_table tbl;
    rb_id_table_init(&tbl, 0);
    if (ISEQ_BODY(iseq)->accesses_outer_variables) collect_outer_variables(iseq, 0, &tbl);
    return tbl;
}

/*
 *  call-seq:
 *     iseq.disasm -> str
 *     iseq.disassemble -> str
 *
 *  Returns the instruction sequence as a +String+ in human readable form.
 *
 *    puts RubyVM::InstructionSequence.compile('1 + 2').disasm
 *
 *  Produces:
 *
 *    == disasm: <RubyVM::InstructionSequence:<compiled>@<compiled>>==========
 *    0000 trace            1                                               (   1)
 *    0002 putobject        1
 *    0004 putobject        2
 *    0006 opt_plus         <ic:1>
 *    0008 leave
 */
static VALUE
iseqw_disasm(VALUE self)
{
    return rb_iseq_disasm(iseqw_check(self));
}

static int
iseq_iterate_children(const rb_iseq_t *iseq, void (*iter_func)(const rb_iseq_t *child_iseq, void *data), void *data)
{
    unsigned int i;
    VALUE *code = rb_iseq_original_iseq(iseq);
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    const rb_iseq_t *child;
    VALUE all_children = rb_obj_hide(rb_ident_hash_new());

    if (iseq_catch_table(body)) {
        for (i = 0; i < iseq_catch_table(body)->size; i++) {
            const struct iseq_catch_table_entry *entry =
                UNALIGNED_MEMBER_PTR(iseq_catch_table(body), entries[i]);
            child = entry->iseq;
            if (child) {
                if (NIL_P(rb_hash_aref(all_children, (VALUE)child))) {
                    rb_hash_aset(all_children, (VALUE)child, Qtrue);
                    (*iter_func)(child, data);
                }
            }
        }
    }

    for (i=0; i<iseq_body_iseq_size(body);) {
        VALUE insn = code[i];
        int len = insn_len(insn);
        const char *types = insn_op_types(insn);
        int j;

        for (j=0; types[j]; j++) {
            switch (types[j]) {
              case TS_ISEQ:
                child = (const rb_iseq_t *)code[i+j+1];
                if (child) {
                    if (NIL_P(rb_hash_aref(all_children, (VALUE)child))) {
                        rb_hash_aset(all_children, (VALUE)child, Qtrue);
                        (*iter_func)(child, data);
                    }
                }
                break;
              default:
                break;
            }
        }
        i += len;
    }

    return (int)RHASH_SIZE(all_children);
}

static void
yield_each_children(const rb_iseq_t *child_iseq, void *data)
{
    rb_yield(iseqw_new(child_iseq));
}

/*
 *  call-seq:
 *     iseq.each_child{|child_iseq| ...} -> iseq
 *
 *  Iterate all direct child instruction sequences.
 *  Iteration order is implementation/version defined
 *  so that people should not rely on the order.
 */
static VALUE
iseqw_each_child(VALUE self)
{
    const rb_iseq_t *iseq = iseqw_check(self);
    iseq_iterate_children(iseq, yield_each_children, NULL);
    return self;
}

static void
push_event_info(const rb_iseq_t *iseq, rb_iseq_events_t events, int line, VALUE ary)
{
#define C(ev, cstr, l) if (events & ev) rb_ary_push(ary, rb_ary_new_from_args(2, l, ID2SYM(rb_intern(cstr))));
    C(RUBY_EVENT_CLASS,    "class",    rb_iseq_first_lineno(iseq));
    C(RUBY_EVENT_CALL,     "call",     rb_iseq_first_lineno(iseq));
    C(RUBY_EVENT_B_CALL,   "b_call",   rb_iseq_first_lineno(iseq));
    C(RUBY_EVENT_LINE,     "line",     INT2NUM(line));
    C(RUBY_EVENT_END,      "end",      INT2NUM(line));
    C(RUBY_EVENT_RETURN,   "return",   INT2NUM(line));
    C(RUBY_EVENT_B_RETURN, "b_return", INT2NUM(line));
    C(RUBY_EVENT_RESCUE,    "rescue",  INT2NUM(line));
#undef C
}

/*
 *  call-seq:
 *     iseq.trace_points -> ary
 *
 *  Return trace points in the instruction sequence.
 *  Return an array of [line, event_symbol] pair.
 */
static VALUE
iseqw_trace_points(VALUE self)
{
    const rb_iseq_t *iseq = iseqw_check(self);
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    VALUE ary = rb_ary_new();
    struct iseq_insn_info_entry prev = {0};

    for (size_t pos = 0; pos < iseq_body_iseq_size(body); pos += iseq_insn_len_at(iseq, pos)) {
        struct iseq_insn_info_entry info = iseq_insn_info_at(iseq, pos);
        if (info.events && (pos == 0 || info.line_no != prev.line_no || info.events != prev.events)) {
            push_event_info(iseq, info.events, info.line_no, ary);
        }
        prev = info;
    }
    return ary;
}

/*
 *  Returns the instruction sequence containing the given proc or method.
 *
 *  For example, using irb:
 *
 *	# a proc
 *	> p = proc { num = 1 + 2 }
 *	> RubyVM::InstructionSequence.of(p)
 *	> #=> <RubyVM::InstructionSequence:block in irb_binding@(irb)>
 *
 *	# for a method
 *	> def foo(bar); puts bar; end
 *	> RubyVM::InstructionSequence.of(method(:foo))
 *	> #=> <RubyVM::InstructionSequence:foo@(irb)>
 *
 *	# for a proc created from a method
 *	> RubyVM::InstructionSequence.of(method(:foo).to_proc)
 *	> #=> <RubyVM::InstructionSequence:foo@(irb)>
 *
 *  Using ::compile_file:
 *
 *	# /tmp/iseq_of.rb
 *	def hello
 *	  puts "hello, world"
 *	end
 *
 *	$a_global_proc = proc { str = 'a' + 'b' }
 *
 *	# in irb
 *	> require '/tmp/iseq_of.rb'
 *
 *	# first the method hello
 *	> RubyVM::InstructionSequence.of(method(:hello))
 *	> #=> #<RubyVM::InstructionSequence:0x007fb73d7cb1d0>
 *
 *	# then the global proc
 *	> RubyVM::InstructionSequence.of($a_global_proc)
 *	> #=> #<RubyVM::InstructionSequence:0x007fb73d7caf78>
 */
static VALUE
iseqw_s_of(VALUE klass, VALUE body)
{
    const rb_iseq_t *iseq = NULL;

    if (rb_frame_info_p(body)) {
        iseq = rb_get_iseq_from_frame_info(body);
    }
    else if (rb_obj_is_proc(body)) {
        /* Also handles a proc created by Method#to_proc */
        iseq = rb_proc_get_iseq(body, NULL);

        if (!rb_obj_is_iseq((VALUE)iseq)) {
            iseq = NULL;
        }
    }
    else if (rb_obj_is_method(body)) {
        iseq = rb_method_iseq(body);
    }
    else if (rb_typeddata_is_instance_of(body, &iseqw_data_type)) {
        return body;
    }

    return iseq ? iseqw_new(iseq) : Qnil;
}

/*
 *  call-seq:
 *     InstructionSequence.disasm(body) -> str
 *     InstructionSequence.disassemble(body) -> str
 *
 *  Takes +body+, a +Method+ or +Proc+ object, and returns a +String+
 *  with the human readable instructions for +body+.
 *
 *  For a +Method+ object:
 *
 *    # /tmp/method.rb
 *    def hello
 *      puts "hello, world"
 *    end
 *
 *    puts RubyVM::InstructionSequence.disasm(method(:hello))
 *
 *  Produces:
 *
 *    == disasm: <RubyVM::InstructionSequence:hello@/tmp/method.rb>============
 *    0000 trace            8                                               (   1)
 *    0002 trace            1                                               (   2)
 *    0004 putself
 *    0005 dupstring        "hello, world"
 *    0007 send             :puts, 1, nil, 8, <ic:0>
 *    0013 trace            16                                              (   3)
 *    0015 leave                                                            (   2)
 *
 *  For a +Proc+ object:
 *
 *    # /tmp/proc.rb
 *    p = proc { num = 1 + 2 }
 *    puts RubyVM::InstructionSequence.disasm(p)
 *
 *  Produces:
 *
 *    == disasm: <RubyVM::InstructionSequence:block in <main>@/tmp/proc.rb>===
 *    == catch table
 *    | catch type: redo   st: 0000 ed: 0012 sp: 0000 cont: 0000
 *    | catch type: next   st: 0000 ed: 0012 sp: 0000 cont: 0012
 *    |------------------------------------------------------------------------
 *    local table (size: 2, argc: 0 [opts: 0, rest: -1, post: 0, block: -1] s1)
 *    [ 2] num
 *    0000 trace            1                                               (   1)
 *    0002 putobject        1
 *    0004 putobject        2
 *    0006 opt_plus         <ic:1>
 *    0008 dup
 *    0009 setlocal         num, 0
 *    0012 leave
 *
 */
static VALUE
iseqw_s_disasm(VALUE klass, VALUE body)
{
    VALUE iseqw = iseqw_s_of(klass, body);
    return NIL_P(iseqw) ? Qnil : rb_iseq_disasm(iseqw_check(iseqw));
}

static VALUE
register_label(struct st_table *table, unsigned long idx)
{
    VALUE sym = rb_str_intern(rb_sprintf("label_%lu", idx));
    st_insert(table, idx, sym);
    return sym;
}

static VALUE
exception_type2symbol(VALUE type)
{
    ID id;
    switch (type) {
      case CATCH_TYPE_RESCUE: CONST_ID(id, "rescue"); break;
      case CATCH_TYPE_ENSURE: CONST_ID(id, "ensure"); break;
      case CATCH_TYPE_RETRY:  CONST_ID(id, "retry");  break;
      case CATCH_TYPE_BREAK:  CONST_ID(id, "break");  break;
      case CATCH_TYPE_REDO:   CONST_ID(id, "redo");   break;
      case CATCH_TYPE_NEXT:   CONST_ID(id, "next");   break;
      default:
        rb_bug("unknown exception type: %d", (int)type);
    }
    return ID2SYM(id);
}

static int
cdhash_each(VALUE key, VALUE value, VALUE ary)
{
    rb_ary_push(ary, obj_resurrect(key));
    rb_ary_push(ary, INT2FIX(value));
    return ST_CONTINUE;
}

static const rb_data_type_t label_wrapper = {
    "label_wrapper",
    {(void (*)(void *))rb_mark_tbl, (void (*)(void *))st_free_table, 0, 0,},
    0, 0, RUBY_TYPED_THREAD_SAFE_FREE
};

static ID
iseq_type_id(enum rb_iseq_type type)
{
    switch (type) {
      case ISEQ_TYPE_TOP:    return rb_intern("top");
      case ISEQ_TYPE_METHOD: return rb_intern("method");
      case ISEQ_TYPE_BLOCK:  return rb_intern("block");
      case ISEQ_TYPE_CLASS:  return rb_intern("class");
      case ISEQ_TYPE_RESCUE: return rb_intern("rescue");
      case ISEQ_TYPE_ENSURE: return rb_intern("ensure");
      case ISEQ_TYPE_EVAL:   return rb_intern("eval");
      case ISEQ_TYPE_MAIN:   return rb_intern("main");
      case ISEQ_TYPE_PLAIN:  return rb_intern("plain");
    };

    rb_bug("unsupported iseq type: %d", (int)type);
}

static VALUE
iseq_data_to_ary(const rb_iseq_t *iseq)
{
    VALUE iseq_value = (VALUE)iseq;
    unsigned int i;
    rb_len_t l;
    const struct rb_iseq_constant_body *const iseq_body = ISEQ_BODY(iseq);
    unsigned int pos;
    int last_line = 0;
    VALUE *seq, *iseq_original;

    VALUE val = rb_ary_new();
    ID type; /* Symbol */
    VALUE locals = rb_ary_new();
    VALUE params = rb_hash_new();
    VALUE body = rb_ary_new(); /* [[:insn1, ...], ...] */
    VALUE nbody;
    VALUE exception = rb_ary_new(); /* [[....]] */
    VALUE misc = rb_hash_new();

    static ID insn_syms[VM_BARE_INSTRUCTION_SIZE]; /* w/o-trace only */
    struct st_table *labels_table = st_init_numtable();
    VALUE labels_wrapper = TypedData_Wrap_Struct(0, &label_wrapper, labels_table);

    if (insn_syms[0] == 0) {
        int i;
        for (i=0; i<numberof(insn_syms); i++) {
            insn_syms[i] = rb_intern(insn_name(i));
        }
    }

    /* type */
    type = iseq_type_id(iseq_body->type);

    /* locals */
    for (i=0; i<iseq_body->local_table_size; i++) {
        ID lid = iseq_body->local_table[i];
        if (lid) {
            if (lid != idItImplicit && rb_id2str(lid)) {
                rb_ary_push(locals, ID2SYM(lid));
            }
            else { /* hidden variable from id_internal() */
                rb_ary_push(locals, ULONG2NUM(iseq_body->local_table_size-i+1));
            }
        }
        else {
            rb_ary_push(locals, ID2SYM(rb_intern("#arg_rest")));
        }
    }

    /* params */
    {
        const struct rb_iseq_param_flags flags = iseq_param_flags(iseq_body);
        int j;

        if (flags.has_opt) {
            int len = iseq_param_opt_num(iseq_body) + 1;
            VALUE arg_opt_labels = rb_ary_new2(len);

            for (j = 0; j < len; j++) {
                VALUE l = register_label(labels_table, iseq_param_opt_table(iseq_body)[j]);
                rb_ary_push(arg_opt_labels, l);
            }
            rb_hash_aset(params, ID2SYM(rb_intern("opt")), arg_opt_labels);
        }

        /* commit */
        if (flags.has_lead) rb_hash_aset(params, ID2SYM(rb_intern("lead_num")), INT2FIX(iseq_param_lead_num(iseq_body)));
        if (flags.has_post) rb_hash_aset(params, ID2SYM(rb_intern("post_num")), INT2FIX(iseq_param_post_num(iseq_body)));
        if (flags.has_rest) rb_hash_aset(params, ID2SYM(rb_intern("rest")), Qtrue);
        if (flags.has_block) rb_hash_aset(params, ID2SYM(rb_intern("block_start")), INT2FIX(iseq_param_block_start(iseq_body)));
        if (flags.has_kw) {
            const ID *keyword_table = iseq_param_keyword_table(iseq_body);
            const VALUE *default_values = iseq_param_kw_default_values(iseq_body);
            VALUE keywords = rb_ary_new();
            int i, j;
            for (i=0; i<iseq_param_kw_required_num(iseq_body); i++) {
                rb_ary_push(keywords, ID2SYM(keyword_table[i]));
            }
            for (j=0; i<iseq_param_kw_num(iseq_body); i++, j++) {
                VALUE key = rb_ary_new_from_args(1, ID2SYM(keyword_table[i]));
                if (!UNDEF_P(default_values[j])) {
                    rb_ary_push(key, default_values[j]);
                }
                rb_ary_push(keywords, key);
            }

            rb_hash_aset(params, ID2SYM(rb_intern("kwbits")),
                         INT2FIX(iseq_param_kw_bits_start(iseq_body)));
            rb_hash_aset(params, ID2SYM(rb_intern("keyword")), keywords);
        }
        if (flags.has_kwrest) rb_hash_aset(params, ID2SYM(rb_intern("kwrest")), INT2FIX(iseq_param_kw_rest_start(iseq_body)));
        if (flags.ambiguous_param0) rb_hash_aset(params, ID2SYM(rb_intern("ambiguous_param0")), Qtrue);
        if (flags.use_block) rb_hash_aset(params, ID2SYM(rb_intern("use_block")), Qtrue);
    }

    /* body */
    iseq_original = rb_iseq_original_iseq((rb_iseq_t *)iseq);

    for (seq = iseq_original; seq < iseq_original + iseq_body_iseq_size(iseq_body); ) {
        VALUE insn = *seq++;
        int j, len = insn_len(insn);
        VALUE *nseq = seq + len - 1;
        VALUE ary = rb_ary_new2(len);

        rb_ary_push(ary, ID2SYM(insn_syms[insn%numberof(insn_syms)]));
        for (j=0; j<len-1; j++, seq++) {
            enum ruby_insn_type_chars op_type = insn_op_type(insn, j);

            switch (op_type) {
              case TS_OFFSET: {
                unsigned long idx = nseq - iseq_original + *seq;
                rb_ary_push(ary, register_label(labels_table, idx));
                break;
              }
              case TS_LINDEX:
              case TS_NUM:
                rb_ary_push(ary, INT2FIX(*seq));
                break;
              case TS_VALUE:
                rb_ary_push(ary, RB_TYPE_P(*seq, T_IMEMO) ? Qnil : obj_resurrect(*seq));
                break;
              case TS_ISEQ:
                {
                    const rb_iseq_t *iseq = (rb_iseq_t *)*seq;
                    if (iseq) {
                        VALUE val = iseq_data_to_ary(rb_iseq_check(iseq));
                        rb_ary_push(ary, val);
                    }
                    else {
                        rb_ary_push(ary, Qnil);
                    }
                }
                break;
              case TS_IC:
                {
                    rb_ary_push(ary, rb_const_path_to_array(((IC)*seq)->const_path));
                }
                break;
              case TS_IVC:
              case TS_ICVARC:
                rb_ary_push(ary, INT2FIX(ISEQ_IS_ENTRY_INDEX(ISEQ_BODY(iseq), op_type, (const void *)*seq)));
                break;
              case TS_CALLDATA:
                {
                    struct rb_call_data *cd = (struct rb_call_data *)*seq;
                    const struct rb_callinfo *ci = cd->ci;
                    VALUE e = rb_hash_new();
                    int argc = vm_ci_argc(ci);

                    ID mid = vm_ci_mid(ci);
                    rb_hash_aset(e, ID2SYM(rb_intern("mid")), mid ? ID2SYM(mid) : Qnil);
                    rb_hash_aset(e, ID2SYM(rb_intern("flag")), UINT2NUM(vm_ci_flag(ci)));

                    if (vm_ci_flag(ci) & VM_CALL_KWARG) {
                        const struct rb_callinfo_kwarg *kwarg = vm_ci_kwarg(ci);
                        int i;
                        VALUE kw = rb_ary_new2((rb_len_t)kwarg->keyword_len);

                        argc -= kwarg->keyword_len;
                        for (i = 0; i < kwarg->keyword_len; i++) {
                            rb_ary_push(kw, kwarg->keywords[i]);
                        }
                        rb_hash_aset(e, ID2SYM(rb_intern("kw_arg")), kw);
                    }

                    rb_hash_aset(e, ID2SYM(rb_intern("orig_argc")),
                                INT2FIX(argc));
                    rb_ary_push(ary, e);
                }
                break;
              case TS_ID:
                rb_ary_push(ary, ID2SYM(*seq));
                break;
              case TS_CDHASH:
                {
                    VALUE cdhash = *seq;
                    VALUE val = rb_ary_new();
                    int i;

                    st_foreach(rb_imemo_cdhash_tbl(cdhash), cdhash_each, val);

                    for (i=0; i<RARRAY_LEN(val); i+=2) {
                        VALUE pos = FIX2INT(rb_ary_entry(val, i+1));
                        unsigned long idx = nseq - iseq_original + pos;

                        rb_ary_store(val, i+1,
                                     register_label(labels_table, idx));
                    }
                    rb_ary_push(ary, val);
                }
                break;
              case TS_FUNCPTR:
                {
#if SIZEOF_VALUE <= SIZEOF_LONG
                    VALUE val = LONG2NUM((SIGNED_VALUE)*seq);
#else
                    VALUE val = LL2NUM((SIGNED_VALUE)*seq);
#endif
                    rb_ary_push(ary, val);
                }
                break;
              case TS_BUILTIN:
                {
                    VALUE val = rb_hash_new();
#if SIZEOF_VALUE <= SIZEOF_LONG
                    VALUE func_ptr = LONG2NUM((SIGNED_VALUE)((RB_BUILTIN)*seq)->func_ptr);
#else
                    VALUE func_ptr = LL2NUM((SIGNED_VALUE)((RB_BUILTIN)*seq)->func_ptr);
#endif
                    rb_hash_aset(val, ID2SYM(rb_intern("func_ptr")), func_ptr);
                    rb_hash_aset(val, ID2SYM(rb_intern("argc")), INT2NUM(((RB_BUILTIN)*seq)->argc));
                    rb_hash_aset(val, ID2SYM(rb_intern("index")), INT2NUM(((RB_BUILTIN)*seq)->index));
                    rb_hash_aset(val, ID2SYM(rb_intern("name")), rb_str_new_cstr(((RB_BUILTIN)*seq)->name));
                    rb_ary_push(ary, val);
                }
                break;
              default:
                rb_bug("unknown operand: %c", insn_op_type(insn, j));
            }
        }
        rb_ary_push(body, ary);
    }

    nbody = body;

    /* exception */
    if (iseq_catch_table(iseq_body)) for (i=0; i<iseq_catch_table(iseq_body)->size; i++) {
        VALUE ary = rb_ary_new();
        const struct iseq_catch_table_entry *entry =
            UNALIGNED_MEMBER_PTR(iseq_catch_table(iseq_body), entries[i]);
        rb_ary_push(ary, exception_type2symbol(entry->type));
        if (entry->iseq) {
            rb_ary_push(ary, iseq_data_to_ary(rb_iseq_check(entry->iseq)));
        }
        else {
            rb_ary_push(ary, Qnil);
        }
        rb_ary_push(ary, register_label(labels_table, entry->start));
        rb_ary_push(ary, register_label(labels_table, entry->end));
        rb_ary_push(ary, register_label(labels_table, entry->cont));
        rb_ary_push(ary, UINT2NUM(entry->sp));
        rb_ary_push(exception, ary);
    }

    /* make body with labels and insert line number */
    body = rb_ary_new();
    bool first_insn_info = true;
    struct iseq_insn_info_entry prev_info = {0};
    VALUE node_ids = rb_ary_new();
    unsigned int node_ids_size;
    const uint8_t *nid_ptr = rb_iseq_node_ids(iseq_body, &node_ids_size);
    const uint8_t *nid_end = nid_ptr + node_ids_size;
    int node_id = 0;

    for (l=0, pos=0; l<RARRAY_LEN(nbody); l++) {
        VALUE ary = RARRAY_AREF(nbody, l);
        st_data_t label;

        if (st_lookup(labels_table, pos, &label)) {
            rb_ary_push(body, (VALUE)label);
        }

        struct iseq_insn_info_entry info = iseq_insn_info_at(iseq, pos);
        VM_ASSERT(nid_ptr < nid_end);
        node_id += node_id_stream_read(&nid_ptr, nid_end);
        rb_ary_push(node_ids, INT2FIX(node_id));

        if (first_insn_info || info.line_no != prev_info.line_no || info.events != prev_info.events) {
            int line = info.line_no;
            rb_iseq_events_t events = info.events;

            if (line > 0 && last_line != line) {
                rb_ary_push(body, INT2NUM(line));
                last_line = line;
            }
#define CHECK_EVENT(ev) if (events & ev) rb_ary_push(body, ID2SYM(rb_intern(#ev)));
            CHECK_EVENT(RUBY_EVENT_LINE);
            CHECK_EVENT(RUBY_EVENT_CLASS);
            CHECK_EVENT(RUBY_EVENT_END);
            CHECK_EVENT(RUBY_EVENT_CALL);
            CHECK_EVENT(RUBY_EVENT_RETURN);
            CHECK_EVENT(RUBY_EVENT_B_CALL);
            CHECK_EVENT(RUBY_EVENT_B_RETURN);
            CHECK_EVENT(RUBY_EVENT_RESCUE);
#undef CHECK_EVENT
            first_insn_info = false;
            prev_info = info;
        }

        rb_ary_push(body, ary);
        pos += RARRAY_LENINT(ary); /* reject too huge data */
    }
    RB_GC_GUARD(nbody);
    RB_GC_GUARD(labels_wrapper);

    rb_hash_aset(misc, ID2SYM(rb_intern("arg_size")), INT2FIX(iseq_param_size(iseq_body)));
    rb_hash_aset(misc, ID2SYM(rb_intern("local_size")), INT2FIX(iseq_body->local_table_size));
    rb_hash_aset(misc, ID2SYM(rb_intern("stack_max")), INT2FIX(iseq_body->stack_max));
    rb_hash_aset(misc, ID2SYM(rb_intern("node_id")), INT2FIX(iseq_body->location.node_id));
    rb_hash_aset(misc, ID2SYM(rb_intern("source_hash")), iseq_body->source_hash ? ULL2NUM(iseq_body->source_hash) : Qnil);
    const rb_code_location_t location = iseq_code_location(iseq_body);
    rb_hash_aset(misc, ID2SYM(rb_intern("code_location")),
            rb_ary_new_from_args(4,
                INT2NUM(location.beg_pos.lineno),
                INT2NUM(location.beg_pos.column),
                INT2NUM(location.end_pos.lineno),
                INT2NUM(location.end_pos.column)));
    rb_hash_aset(misc, ID2SYM(rb_intern("node_ids")), node_ids);
    rb_hash_aset(misc, ID2SYM(rb_intern("parser")), iseq_body->prism ? ID2SYM(rb_intern("prism")) : ID2SYM(rb_intern("parse.y")));

    /*
     * [:magic, :major_version, :minor_version, :format_type, :misc,
     *  :name, :path, :absolute_path, :start_lineno, :type, :locals, :args,
     *  :catch_table, :bytecode]
     */
    rb_ary_push(val, rb_str_new2("YARVInstructionSequence/SimpleDataFormat"));
    rb_ary_push(val, INT2FIX(ISEQ_MAJOR_VERSION)); /* major */
    rb_ary_push(val, INT2FIX(ISEQ_MINOR_VERSION)); /* minor */
    rb_ary_push(val, INT2FIX(1));
    rb_ary_push(val, misc);
    rb_ary_push(val, iseq_body->location.label);
    rb_ary_push(val, rb_iseq_path(iseq));
    rb_ary_push(val, rb_iseq_realpath(iseq));
    rb_ary_push(val, RB_INT2NUM(iseq_body->location.first_lineno));
    rb_ary_push(val, ID2SYM(type));
    rb_ary_push(val, locals);
    rb_ary_push(val, params);
    rb_ary_push(val, exception);
    rb_ary_push(val, body);

    RB_GC_GUARD(iseq_value);

    return val;
}

VALUE
rb_iseq_parameters(const rb_iseq_t *iseq, int is_proc)
{
    int i, r;
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    const struct rb_iseq_param_flags flags = iseq_param_flags(body);
    VALUE a, args = rb_ary_new2(iseq_param_size(body));
    ID req, opt, rest, block, key, keyrest;
#define PARAM_TYPE(type) rb_ary_push(a = rb_ary_new2(2), ID2SYM(type))
#define PARAM_ID(i) body->local_table[(i)]
#define PARAM(i, type) (                                        \
        PARAM_TYPE(type),                                       \
        PARAM_ID(i) != idItImplicit && rb_id2str(PARAM_ID(i)) ? \
        rb_ary_push(a, ID2SYM(PARAM_ID(i))) :                   \
        a)

    CONST_ID(req, "req");
    CONST_ID(opt, "opt");

    if (flags.forwardable) {
        // [[:rest, :*], [:keyrest, :**], [:block, :&]]
        CONST_ID(rest, "rest");
        CONST_ID(keyrest, "keyrest");
        CONST_ID(block, "block");
        rb_ary_push(args, rb_ary_new_from_args(2, ID2SYM(rest), ID2SYM(idMULT)));
        rb_ary_push(args, rb_ary_new_from_args(2, ID2SYM(keyrest), ID2SYM(idPow)));
        rb_ary_push(args, rb_ary_new_from_args(2, ID2SYM(block), ID2SYM(idAnd)));
    }

    if (is_proc) {
        for (i = 0; i < iseq_param_lead_num(body); i++) {
            rb_ary_push(args, PARAM(i, opt));
        }
    }
    else {
        for (i = 0; i < iseq_param_lead_num(body); i++) {
            rb_ary_push(args, PARAM(i, req));
        }
    }
    r = iseq_param_lead_num(body) + iseq_param_opt_num(body);
    for (; i < r; i++) {
        rb_ary_push(args, PARAM(i, opt));
    }
    if (flags.has_rest) {
        CONST_ID(rest, "rest");
        rb_ary_push(args, PARAM(iseq_param_rest_start(body), rest));
    }
    r = iseq_param_post_start(body) + iseq_param_post_num(body);
    if (is_proc) {
        for (i = iseq_param_post_start(body); i < r; i++) {
            rb_ary_push(args, PARAM(i, opt));
        }
    }
    else {
        for (i = iseq_param_post_start(body); i < r; i++) {
            rb_ary_push(args, PARAM(i, req));
        }
    }
    if (flags.accepts_no_kwarg) {
        ID nokey;
        CONST_ID(nokey, "nokey");
        PARAM_TYPE(nokey);
        rb_ary_push(args, a);
    }
    if (flags.has_kw) {
        const ID *keyword_table = iseq_param_keyword_table(body);
        i = 0;
        if (iseq_param_kw_required_num(body) > 0) {
            ID keyreq;
            CONST_ID(keyreq, "keyreq");
            for (; i < iseq_param_kw_required_num(body); i++) {
                PARAM_TYPE(keyreq);
                if (rb_id2str(keyword_table[i])) {
                    rb_ary_push(a, ID2SYM(keyword_table[i]));
                }
                rb_ary_push(args, a);
            }
        }
        CONST_ID(key, "key");
        for (; i < iseq_param_kw_num(body); i++) {
            PARAM_TYPE(key);
            if (rb_id2str(keyword_table[i])) {
                rb_ary_push(a, ID2SYM(keyword_table[i]));
            }
            rb_ary_push(args, a);
        }
    }
    if (flags.has_kwrest || flags.ruby2_keywords) {
        ID param;
        CONST_ID(keyrest, "keyrest");
        PARAM_TYPE(keyrest);
        if (flags.has_kwrest &&
            rb_id2str(param = PARAM_ID(iseq_param_kw_rest_start(body)))) {
            rb_ary_push(a, ID2SYM(param));
        }
        else if (flags.ruby2_keywords) {
            rb_ary_push(a, ID2SYM(idPow));
        }
        rb_ary_push(args, a);
    }
    if (flags.accepts_no_block) {
        ID noblock;
        CONST_ID(noblock, "noblock");
        PARAM_TYPE(noblock);
        rb_ary_push(args, a);
    }
    else if (flags.has_block) {
        CONST_ID(block, "block");
        rb_ary_push(args, PARAM(iseq_param_block_start(body), block));
    }
    return args;
}

VALUE
rb_iseq_defined_string(enum defined_type type)
{
    static const char expr_names[][18] = {
        "nil",
        "instance-variable",
        "local-variable",
        "global-variable",
        "class variable",
        "constant",
        "method",
        "yield",
        "super",
        "self",
        "true",
        "false",
        "assignment",
        "expression",
    };
    const char *estr;

    if ((unsigned)(type - 1) >= (unsigned)numberof(expr_names)) rb_bug("unknown defined type %d", type);
    estr = expr_names[type - 1];
    return rb_fstring_cstr(estr);
}

// A map from encoded_insn to insn_data: decoded insn number, its len,
// decoded ZJIT insn number, non-trace version of encoded insn,
// trace version, and zjit version.
static st_table *encoded_insn_data;
typedef struct insn_data_struct {
    int insn;
    int insn_len;
    void *notrace_encoded_insn;
    void *trace_encoded_insn;
#if USE_ZJIT
    int zjit_insn;
    void *zjit_encoded_insn;
#endif
} insn_data_t;
static insn_data_t insn_data[VM_BARE_INSTRUCTION_SIZE];

void
rb_free_encoded_insn_data(void)
{
    st_free_table(encoded_insn_data);
}

// Initialize a table to decode bare, trace, and zjit instructions.
// This function also determines which instructions are used when TracePoint is enabled.
void
rb_vm_encoded_insn_data_table_init(void)
{
#if OPT_DIRECT_THREADED_CODE || OPT_CALL_THREADED_CODE
    const void * const *table = rb_vm_get_insns_address_table();
#define INSN_CODE(insn) ((VALUE)table[insn])
#else
#define INSN_CODE(insn) ((VALUE)(insn))
#endif
    encoded_insn_data = st_init_numtable_with_size(VM_BARE_INSTRUCTION_SIZE);

    for (int insn = 0; insn < VM_BARE_INSTRUCTION_SIZE; insn++) {
        insn_data[insn].insn = insn;
        insn_data[insn].insn_len = insn_len(insn);

        // When tracing :return events, we convert opt_invokebuiltin_delegate_leave + leave into
        // opt_invokebuiltin_delegate + trace_leave, presumably because we don't want to fire
        // :return events before invokebuiltin. https://github.com/ruby/ruby/pull/3256
        int notrace_insn = (insn != BIN(opt_invokebuiltin_delegate_leave)) ? insn : BIN(opt_invokebuiltin_delegate);
        insn_data[insn].notrace_encoded_insn = (void *)INSN_CODE(notrace_insn);
        insn_data[insn].trace_encoded_insn = (void *)INSN_CODE(notrace_insn + VM_BARE_INSTRUCTION_SIZE);

        st_data_t key1 = (st_data_t)INSN_CODE(insn);
        st_data_t key2 = (st_data_t)INSN_CODE(insn + VM_BARE_INSTRUCTION_SIZE);
        st_add_direct(encoded_insn_data, key1, (st_data_t)&insn_data[insn]);
        st_add_direct(encoded_insn_data, key2, (st_data_t)&insn_data[insn]);

#if USE_ZJIT
        int zjit_insn = vm_bare_insn_to_zjit_insn(insn);
        insn_data[insn].zjit_insn = zjit_insn;
        insn_data[insn].zjit_encoded_insn = (insn != zjit_insn) ? (void *)INSN_CODE(zjit_insn) : 0;

        if (insn != zjit_insn) {
            st_data_t key3 = (st_data_t)INSN_CODE(zjit_insn);
            st_add_direct(encoded_insn_data, key3, (st_data_t)&insn_data[insn]);
        }
#endif
    }
}

// Decode an insn address to an insn. This returns bare instructions
// even if they're trace/zjit instructions. Use rb_vm_insn_addr2opcode
// to decode trace/zjit instructions as is.
int
rb_vm_insn_addr2insn(const void *addr)
{
    st_data_t key = (st_data_t)vm_insn_unpack_insn((VALUE)addr);
    st_data_t val;

    if (st_lookup(encoded_insn_data, key, &val)) {
        insn_data_t *e = (insn_data_t *)val;
        return (int)e->insn;
    }

    rb_bug("rb_vm_insn_addr2insn: invalid insn address: %p", addr);
}

// Decode an insn address to an insn. Unlike rb_vm_insn_addr2insn,
// this function can return trace/zjit opcode variants.
int
rb_vm_insn_addr2opcode(const void *addr)
{
    st_data_t key = (st_data_t)vm_insn_unpack_insn((VALUE)addr);
    st_data_t val;

    if (st_lookup(encoded_insn_data, key, &val)) {
        insn_data_t *e = (insn_data_t *)val;
        int opcode = e->insn;
        if (key == (st_data_t)e->trace_encoded_insn) {
            opcode += VM_BARE_INSTRUCTION_SIZE;
        }
#if USE_ZJIT
        else if (key == (st_data_t)e->zjit_encoded_insn) {
            opcode = e->zjit_insn;
        }
#endif
        return opcode;
    }

    rb_bug("rb_vm_insn_addr2opcode: invalid insn address: %p", addr);
}

// Decode `ISEQ_BODY(iseq)->iseq_encoded[i]` to an insn. This returns
// bare instructions even if they're trace/zjit instructions. Use
// rb_vm_insn_addr2opcode to decode trace/zjit instructions as is.
int
rb_vm_insn_decode(const VALUE encoded)
{
    return rb_vm_insn_addr2insn((void *)encoded);
}

// Turn on or off tracing for a given instruction address
static inline int
encoded_iseq_trace_instrument(VALUE *iseq_encoded_insn, rb_iseq_events_t turnon, bool remain_traced)
{
    st_data_t key = (st_data_t)vm_insn_unpack_insn(*iseq_encoded_insn);
    st_data_t val;

    if (st_lookup(encoded_insn_data, key, &val)) {
        insn_data_t *e = (insn_data_t *)val;
        if (remain_traced && key == (st_data_t)e->trace_encoded_insn) {
            turnon = 1;
        }
        *iseq_encoded_insn = vm_insn_repack_insn(*iseq_encoded_insn, (VALUE)(turnon ? e->trace_encoded_insn : e->notrace_encoded_insn));
        return e->insn_len;
    }

    rb_bug("trace_instrument: invalid insn address: %p", (void *)*iseq_encoded_insn);
}

// Turn off tracing for an instruction at pos after tracing event flags are cleared
static void
rb_iseq_trace_flag_cleared(const rb_iseq_t *iseq, size_t pos)
{
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    VALUE *iseq_encoded = (VALUE *)body->iseq_encoded;
    encoded_iseq_trace_instrument(&iseq_encoded[pos], 0, false);
}

// We need to fire call events on instructions with b_call events if the block
// is running as a method. So, if we are listening for call events, then
// instructions that have b_call events need to become trace variants.
// Use this function when making decisions about recompiling to trace variants.
static inline rb_iseq_events_t
add_bmethod_events(rb_iseq_events_t events)
{
    if (events & RUBY_EVENT_CALL) {
        events |= RUBY_EVENT_B_CALL;
    }
    if (events & RUBY_EVENT_RETURN) {
        events |= RUBY_EVENT_B_RETURN;
    }
    return events;
}

// Note, to support call/return events for bmethods, turnon_event can have more events than tpval.
static int
iseq_add_local_tracepoint(const rb_iseq_t *iseq, rb_iseq_events_t turnon_events, VALUE tpval, unsigned int target_line, rb_ractor_t *r)
{
    unsigned int pc;
    int n = 0;
    const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);
    VALUE *iseq_encoded = (VALUE *)body->iseq_encoded;
    rb_iseq_t *iseq_mut = (rb_iseq_t*)iseq;

    VM_ASSERT(ISEQ_EXECUTABLE_P(iseq));
    ASSERT_vm_locking_with_barrier();

    for (pc=0; pc<iseq_body_iseq_size(body);) {
        struct iseq_insn_info_entry info = iseq_insn_info_at(iseq, pc);
        rb_iseq_events_t pc_events = info.events;
        rb_iseq_events_t target_events = turnon_events;
        unsigned int line = (unsigned int)info.line_no;

        if (target_line == 0 || target_line == line) {
            /* ok */
        }
        else {
            target_events &= ~RUBY_EVENT_LINE;
        }

        if (pc_events & target_events) {
            n++;
        }
        pc += encoded_iseq_trace_instrument(&iseq_encoded[pc], pc_events & (target_events | iseq->aux.exec.global_trace_events), true);
    }

    if (n > 0) {
        rb_hook_list_t *hook_list = rb_iseq_local_hooks(iseq, r, true);
        rb_hook_list_connect_local_tracepoint(hook_list, tpval, target_line);
        iseq_mut->aux.exec.local_hooks_cnt++;
    }

    return n;
}

struct trace_set_local_events_struct {
    rb_iseq_events_t turnon_events;
    VALUE tpval;
    unsigned int target_line;
    int n;
    rb_ractor_t *r;
};

static void
iseq_add_local_tracepoint_i(const rb_iseq_t *iseq, void *p)
{
    struct trace_set_local_events_struct *data = (struct trace_set_local_events_struct *)p;
    data->n += iseq_add_local_tracepoint(iseq, data->turnon_events, data->tpval, data->target_line, data->r);
    iseq_iterate_children(iseq, iseq_add_local_tracepoint_i, p);
}

int
rb_iseq_add_local_tracepoint_recursively(const rb_iseq_t *iseq, rb_iseq_events_t turnon_events, VALUE tpval, unsigned int target_line, bool target_bmethod)
{
    ASSERT_vm_locking_with_barrier();
    struct trace_set_local_events_struct data;
    if (target_bmethod) {
        turnon_events = add_bmethod_events(turnon_events);
    }
    data.turnon_events = turnon_events;
    data.tpval = tpval;
    data.target_line = target_line;
    data.n = 0;
    data.r = GET_RACTOR();

    iseq_add_local_tracepoint_i(iseq, (void *)&data);
    if (0) {
        VALUE disasm = rb_iseq_disasm(iseq);
        fprintf(stderr, "Iseq disasm:\n:%.*s",
                RSTRING_LENINT(disasm), RSTRING_PTR(disasm));
    }
    return data.n;
}

static int
iseq_remove_local_tracepoint(const rb_iseq_t *iseq, VALUE tpval, rb_ractor_t *r)
{
    int n = 0;
    unsigned int num_hooks_left;
    unsigned int pc;
    const struct rb_iseq_constant_body *body;
    rb_iseq_t *iseq_mut = (rb_iseq_t*)iseq;
    rb_hook_list_t *hook_list;
    VALUE *iseq_encoded;
    ASSERT_vm_locking_with_barrier();

    hook_list = rb_iseq_local_hooks(iseq, r, false);

    if (hook_list) {
        rb_event_flag_t local_events = 0;

        rb_event_flag_t prev_events = hook_list->events;
        if (rb_hook_list_remove_local_tracepoint(hook_list, tpval)) {
            RUBY_ASSERT(iseq->aux.exec.local_hooks_cnt > 0);
            iseq_mut->aux.exec.local_hooks_cnt--;
            local_events = hook_list->events; // remaining events for this ractor
            num_hooks_left = rb_hook_list_count(hook_list);
            if (local_events == 0 && prev_events != 0) {
                st_delete(rb_ractor_targeted_hooks(r), (st_data_t*)&iseq, NULL);
                rb_hook_list_free(hook_list);
            }

            if (iseq->aux.exec.local_hooks_cnt == num_hooks_left) {
                body = ISEQ_BODY(iseq);
                iseq_encoded = (VALUE *)body->iseq_encoded;
                local_events = add_bmethod_events(local_events);
                for (pc = 0; pc<iseq_body_iseq_size(body);) {
                    rb_iseq_events_t pc_events = rb_iseq_events(iseq, pc);
                    pc += encoded_iseq_trace_instrument(&iseq_encoded[pc], pc_events & (local_events | iseq->aux.exec.global_trace_events), false);
                }
            }

            n++;
        }
    }
    return n;
}

struct trace_clear_local_events_struct {
    VALUE tpval;
    int n;
    rb_ractor_t *r;
};

static void
iseq_remove_local_tracepoint_i(const rb_iseq_t *iseq, void *p)
{
    struct trace_clear_local_events_struct *data = (struct trace_clear_local_events_struct *)p;
    data->n += iseq_remove_local_tracepoint(iseq, data->tpval, data->r);
    iseq_iterate_children(iseq, iseq_remove_local_tracepoint_i, p);
}

int
rb_iseq_remove_local_tracepoint_recursively(const rb_iseq_t *iseq, VALUE tpval, rb_ractor_t *r)
{
    struct trace_clear_local_events_struct data;
    ASSERT_vm_locking_with_barrier();
    data.tpval = tpval;
    data.n = 0;
    data.r = r;

    iseq_remove_local_tracepoint_i(iseq, (void *)&data);
    return data.n;
}

void
rb_iseq_trace_set(const rb_iseq_t *iseq, rb_iseq_events_t turnon_events)
{
    if (iseq->aux.exec.global_trace_events == turnon_events) {
        return;
    }

    if (!ISEQ_EXECUTABLE_P(iseq)) {
        /* this is building ISeq */
        return;
    }
    else {
        // NOTE: this does not need VM barrier if it's a new ISEQ
        unsigned int pc;
        const struct rb_iseq_constant_body *const body = ISEQ_BODY(iseq);

        VALUE *iseq_encoded = (VALUE *)body->iseq_encoded;
        rb_iseq_events_t enabled_events;
        rb_hook_list_t *local_hooks = rb_iseq_local_hooks(iseq, GET_RACTOR(), false);
        rb_event_flag_t local_events = local_hooks ? local_hooks->events : 0;
        ((rb_iseq_t *)iseq)->aux.exec.global_trace_events = turnon_events;
        enabled_events = add_bmethod_events(turnon_events | local_events);

        for (pc=0; pc<iseq_body_iseq_size(body);) {
            rb_iseq_events_t pc_events = rb_iseq_events(iseq, pc);
            pc += encoded_iseq_trace_instrument(&iseq_encoded[pc], pc_events & enabled_events, true);
        }
    }
}

void rb_vm_cc_general(const struct rb_callcache *cc);

static bool
clear_attr_cc(VALUE v)
{
    ASSERT_vm_locking_with_barrier();
    if (imemo_type_p(v, imemo_callcache) && vm_cc_ivar_p((const struct rb_callcache *)v)) {
        rb_vm_cc_general((struct rb_callcache *)v);
        return true;
    }
    else {
        return false;
    }
}

static bool
clear_bf_cc(VALUE v)
{
    ASSERT_vm_locking_with_barrier();
    if (imemo_type_p(v, imemo_callcache) && vm_cc_bf_p((const struct rb_callcache *)v)) {
        rb_vm_cc_general((struct rb_callcache *)v);
        return true;
    }
    else {
        return false;
    }
}

static int
clear_attr_ccs_i(void *vstart, void *vend, size_t stride, void *data)
{
    VALUE v = (VALUE)vstart;
    for (; v != (VALUE)vend; v += stride) {
        void *ptr = rb_asan_poisoned_object_p(v);
        rb_asan_unpoison_object(v, false);
        clear_attr_cc(v);
        asan_poison_object_if(ptr, v);
    }
    return 0;
}

void
rb_clear_attr_ccs(void)
{
    rb_objspace_each_objects(clear_attr_ccs_i, NULL);
}

static int
clear_bf_ccs_i(void *vstart, void *vend, size_t stride, void *data)
{
    VALUE v = (VALUE)vstart;
    for (; v != (VALUE)vend; v += stride) {
        void *ptr = rb_asan_poisoned_object_p(v);
        rb_asan_unpoison_object(v, false);
        clear_bf_cc(v);
        asan_poison_object_if(ptr, v);
    }
    return 0;
}

void
rb_clear_bf_ccs(void)
{
    rb_objspace_each_objects(clear_bf_ccs_i, NULL);
}

static int
trace_set_i(void *vstart, void *vend, size_t stride, void *data)
{
    rb_iseq_events_t turnon_events = *(rb_iseq_events_t *)data;

    VALUE v = (VALUE)vstart;
    for (; v != (VALUE)vend; v += stride) {
        void *ptr = rb_asan_poisoned_object_p(v);
        rb_asan_unpoison_object(v, false);

        if (rb_obj_is_iseq(v)) {
            rb_iseq_trace_set(rb_iseq_check((rb_iseq_t *)v), turnon_events);
        }
        else if (clear_attr_cc(v)) {
        }
        else if (clear_bf_cc(v)) {
        }

        asan_poison_object_if(ptr, v);
    }
    return 0;
}

void
rb_iseq_trace_set_all(rb_iseq_events_t turnon_events)
{
    rb_objspace_each_objects(trace_set_i, &turnon_events);
}

VALUE
rb_iseqw_local_variables(VALUE iseqval)
{
    return rb_iseq_local_variables(iseqw_check(iseqval));
}

/*
 *  call-seq:
 *     iseq.to_binary(extra_data = nil) -> binary str
 *
 *  Returns serialized iseq binary format data as a String object.
 *  A corresponding iseq object is created by
 *  RubyVM::InstructionSequence.load_from_binary() method.
 *
 *  String extra_data will be saved with binary data.
 *  You can access this data with
 *  RubyVM::InstructionSequence.load_from_binary_extra_data(binary).
 *
 *  Note that the translated binary data is not portable.
 *  You can not move this binary data to another machine.
 *  You can not use the binary data which is created by another
 *  version/another architecture of Ruby.
 */
static VALUE
iseqw_to_binary(int argc, VALUE *argv, VALUE self)
{
    VALUE opt = !rb_check_arity(argc, 0, 1) ? Qnil : argv[0];
    return rb_iseq_ibf_dump(iseqw_check(self), opt);
}

/*
 *  call-seq:
 *     RubyVM::InstructionSequence.load_from_binary(binary[, file[, path]]) -> iseq
 *
 *  Load an iseq object from binary format String object
 *  created by RubyVM::InstructionSequence.to_binary.
 *
 *  Optionally takes +file+ and +path+ which describe the file path and
 *  real path of the original Ruby code being loaded.
 *
 *  +file+ is used for +__FILE__+ and exception backtrace. +path+ is used for
 *  +require_relative+ base. It is recommended these should be the same full
 *  path. If not provided it defaults to the values provided or inferred during
 *  compilation.
 *
 *  This loader does not have a verifier, so that loading broken/modified
 *  binary causes critical problem.
 *
 *  You should not load binary data provided by others.
 *  You should only use binary data translated by yourself.
 */
static VALUE
iseqw_s_load_from_binary(int argc, VALUE* argv, VALUE self)
{
    rb_check_arity(argc, 1, 3);
    VALUE str = argv[0], fname = Qnil, path = Qnil;
    Check_Type(str, T_STRING);

    if (argc >= 2) {
        fname = argv[1];
        Check_Type(fname, T_STRING);

        if (argc >= 3) {
            path = argv[2];
            Check_Type(path, T_STRING);
        }
    }
    return iseqw_new(rb_iseq_ibf_load(str, fname, path));
}

VALUE
rb_iseq_load_from_binary(const char *ptr, size_t len, VALUE fname, VALUE path)
{
    return iseqw_new(rb_iseq_ibf_load_bytes(ptr, len, fname, path));
}

/*
 *  call-seq:
 *     RubyVM::InstructionSequence.load_from_binary_extra_data(binary) -> str
 *
 *  Load extra data embed into binary format String object.
 */
static VALUE
iseqw_s_load_from_binary_extra_data(VALUE self, VALUE str)
{
    return rb_iseq_ibf_load_extra_data(str);
}

/* An implementation of succinct bit-vector for insn_info table.
 *
 * A succinct bit-vector is a small and efficient data structure that provides
 * a bit-vector augmented with an index for O(1) rank operation:
 *
 *   rank(bv, n): the number of 1's within a range from index 0 to index n
 *
 * This can be used to lookup insn_info table from PC.
 * For example, consider the following iseq and insn_info_table:
 *
 *  iseq               insn_info_table
 *  PC  insn+operand   position  lineno event
 *   0: insn1                 0: 1      [Li]
 *   2: insn2                 2: 2      [Li]  <= (A)
 *   5: insn3                 8: 3      [Li]  <= (B)
 *   8: insn4
 *
 * In this case, a succinct bit-vector whose indexes 0, 2, 8 is "1" and
 * other indexes is "0", i.e., "101000001", is created.
 * To lookup the lineno of insn2, calculate rank("10100001", 2) = 2, so
 * the line (A) is the entry in question.
 * To lookup the lineno of insn4, calculate rank("10100001", 8) = 3, so
 * the line (B) is the entry in question.
 *
 * A naive implementation of succinct bit-vector works really well
 * not only for large size but also for small size.  However, it has
 * tiny overhead for very small size.  So, this implementation consist
 * of two parts: one part is the "immediate" table that keeps rank result
 * as a raw table, and the other part is a normal succinct bit-vector.
 */

#define IMMEDIATE_TABLE_SIZE 54 /* a multiple of 9, and < 128 */

struct succ_index_table {
    uint64_t imm_part[IMMEDIATE_TABLE_SIZE / 9];
    struct succ_dict_block {
        unsigned int rank;
        uint64_t small_block_ranks; /* 9 bits * 7 = 63 bits */
        uint64_t bits[512/64];
    } succ_part[FLEX_ARY_LEN];
};

#define imm_block_rank_set(v, i, r) (v) |= (uint64_t)(r) << (7 * (i))
#define imm_block_rank_get(v, i) (((int)((v) >> ((i) * 7))) & 0x7f)
#define small_block_rank_set(v, i, r) (v) |= (uint64_t)(r) << (9 * ((i) - 1))
#define small_block_rank_get(v, i) ((i) == 0 ? 0 : (((int)((v) >> (((i) - 1) * 9))) & 0x1ff))

static inline int
succ_index_table_imm_size(int max_pos)
{
    return (max_pos < IMMEDIATE_TABLE_SIZE ? max_pos + 8 : IMMEDIATE_TABLE_SIZE) / 9;
}

static inline int
succ_index_table_succ_size(int max_pos)
{
    return (max_pos < IMMEDIATE_TABLE_SIZE ? 0 : (max_pos - IMMEDIATE_TABLE_SIZE + 511)) / 512;
}

static size_t
succ_index_table_bytes(int max_pos)
{
    return rbimpl_size_add_or_raise(
        rbimpl_size_mul_or_raise(succ_index_table_imm_size(max_pos), sizeof(uint64_t)),
        rbimpl_size_mul_or_raise(succ_index_table_succ_size(max_pos), sizeof(struct succ_dict_block)));
}

static void
succ_index_table_fill(struct succ_index_table *sd, int max_pos, const int *data, int size)
{
    const int imm_size = succ_index_table_imm_size(max_pos);
    const int succ_size = succ_index_table_succ_size(max_pos);
    int i, j, k, r;

    memset(sd, 0, succ_index_table_bytes(max_pos));
    r = 0;
    for (j = 0; j < imm_size; j++) {
        for (i = 0; i < 9; i++) {
            if (r < size && data[r] == j * 9 + i) r++;
            imm_block_rank_set(sd->imm_part[j], i, r);
        }
    }
    for (k = 0; k < succ_size; k++) {
        struct succ_dict_block *sd_block = &sd->succ_part[k];
        int small_rank = 0;
        sd_block->rank = r;
        for (j = 0; j < 8; j++) {
            uint64_t bits = 0;
            if (j) small_block_rank_set(sd_block->small_block_ranks, j, small_rank);
            for (i = 0; i < 64; i++) {
                if (r < size && data[r] == k * 512 + j * 64 + i + IMMEDIATE_TABLE_SIZE) {
                    bits |= ((uint64_t)1) << i;
                    r++;
                }
            }
            sd_block->bits[j] = bits;
            small_rank += rb_popcount64(bits);
        }
    }
}

static int
succ_index_lookup(const struct succ_index_table *sd, int x)
{
    if (x < IMMEDIATE_TABLE_SIZE) {
        const int i = x / 9;
        const int j = x % 9;
        return imm_block_rank_get(sd->imm_part[i], j);
    }
    else {
        const int block_index = (x - IMMEDIATE_TABLE_SIZE) / 512;
        const struct succ_dict_block *block = &sd->succ_part[block_index];
        const int block_bit_index = (x - IMMEDIATE_TABLE_SIZE) % 512;
        const int small_block_index = block_bit_index / 64;
        const int small_block_popcount = small_block_rank_get(block->small_block_ranks, small_block_index);
        const int popcnt = rb_popcount64(block->bits[small_block_index] << (63 - block_bit_index % 64));

        return block->rank + small_block_popcount + popcnt;
    }
}


/*
 *  call-seq:
 *     iseq.script_lines -> array or nil
 *
 *  It returns recorded script lines if it is available.
 *  The script lines are not limited to the iseq range, but
 *  are entire lines of the source file.
 *
 *  Note that this is an API for ruby internal use, debugging,
 *  and research. Do not use this for any other purpose.
 *  The compatibility is not guaranteed.
 */
static VALUE
iseqw_script_lines(VALUE self)
{
    const rb_iseq_t *iseq = iseqw_check(self);
    return ISEQ_SCRIPT_LINES(iseq);
}

/* Returns the hash of the source this iseq was compiled from, or nil if it
 * is unavailable. */
static VALUE
iseqw_source_hash(VALUE self)
{
    const rb_iseq_t *iseq = iseqw_check(self);
    if (!ISEQ_BODY(iseq)->source_hash) return Qnil;
    return ULL2NUM(ISEQ_BODY(iseq)->source_hash);
}

/* Returns the node id of the AST node this iseq corresponds to. */
static VALUE
iseqw_node_id(VALUE self)
{
    const rb_iseq_t *iseq = iseqw_check(self);
    return INT2NUM(ISEQ_BODY(iseq)->location.node_id);
}

/*
 *  Document-class: RubyVM::InstructionSequence
 *
 *  The InstructionSequence class represents a compiled sequence of
 *  instructions for the Virtual Machine used in MRI. Not all implementations of Ruby
 *  may implement this class, and for the implementations that implement it,
 *  the methods defined and behavior of the methods can change in any version.
 *
 *  With it, you can get a handle to the instructions that make up a method or
 *  a proc, compile strings of Ruby code down to VM instructions, and
 *  disassemble instruction sequences to strings for easy inspection. It is
 *  mostly useful if you want to learn how YARV works, but it also lets
 *  you control various settings for the Ruby iseq compiler.
 *
 *  You can find the source for the VM instructions in +insns.def+ in the Ruby
 *  source.
 *
 *  The instruction sequence results will almost certainly change as Ruby
 *  changes, so example output in this documentation may be different from what
 *  you see.
 *
 *  Of course, this class is MRI specific.
 */

void
Init_ISeq(void)
{
    /* declare ::RubyVM::InstructionSequence */
    rb_cISeq = rb_define_class_under(rb_cRubyVM, "InstructionSequence", rb_cObject);
    rb_undef_alloc_func(rb_cISeq);
    rb_define_method(rb_cISeq, "inspect", iseqw_inspect, 0);
    rb_define_method(rb_cISeq, "disasm", iseqw_disasm, 0);
    rb_define_method(rb_cISeq, "disassemble", iseqw_disasm, 0);
    rb_define_method(rb_cISeq, "to_a", iseqw_to_a, 0);
    rb_define_method(rb_cISeq, "eval", iseqw_eval, 0);

    rb_define_method(rb_cISeq, "to_binary", iseqw_to_binary, -1);
    rb_define_singleton_method(rb_cISeq, "load_from_binary", iseqw_s_load_from_binary, -1);
    rb_define_singleton_method(rb_cISeq, "load_from_binary_extra_data", iseqw_s_load_from_binary_extra_data, 1);

    /* location APIs */
    rb_define_method(rb_cISeq, "path", iseqw_path, 0);
    rb_define_method(rb_cISeq, "absolute_path", iseqw_absolute_path, 0);
    rb_define_method(rb_cISeq, "label", iseqw_label, 0);
    rb_define_method(rb_cISeq, "base_label", iseqw_base_label, 0);
    rb_define_method(rb_cISeq, "first_lineno", iseqw_first_lineno, 0);
    rb_define_method(rb_cISeq, "trace_points", iseqw_trace_points, 0);
    rb_define_method(rb_cISeq, "each_child", iseqw_each_child, 0);

#if 0 /* TBD */
    rb_define_private_method(rb_cISeq, "marshal_dump", iseqw_marshal_dump, 0);
    rb_define_private_method(rb_cISeq, "marshal_load", iseqw_marshal_load, 1);
    /* disable this feature because there is no verifier. */
    rb_define_singleton_method(rb_cISeq, "load", iseq_s_load, -1);
#endif
    (void)iseq_s_load;

    rb_define_singleton_method(rb_cISeq, "compile", iseqw_s_compile, -1);
    rb_define_singleton_method(rb_cISeq, "compile_parsey", iseqw_s_compile_parsey, -1);
    rb_define_singleton_method(rb_cISeq, "compile_prism", iseqw_s_compile_prism, -1);
    rb_define_singleton_method(rb_cISeq, "compile_file_prism", iseqw_s_compile_file_prism, -1);
    rb_define_singleton_method(rb_cISeq, "new", iseqw_s_compile, -1);
    rb_define_singleton_method(rb_cISeq, "compile_file", iseqw_s_compile_file, -1);
    rb_define_singleton_method(rb_cISeq, "compile_option", iseqw_s_compile_option_get, 0);
    rb_define_singleton_method(rb_cISeq, "compile_option=", iseqw_s_compile_option_set, 1);
    rb_define_singleton_method(rb_cISeq, "disasm", iseqw_s_disasm, 1);
    rb_define_singleton_method(rb_cISeq, "disassemble", iseqw_s_disasm, 1);
    rb_define_singleton_method(rb_cISeq, "of", iseqw_s_of, 1);

    // script lines
    rb_define_method(rb_cISeq, "script_lines", iseqw_script_lines, 0);
    rb_define_method(rb_cISeq, "source_hash", iseqw_source_hash, 0);
    rb_define_method(rb_cISeq, "node_id", iseqw_node_id, 0);

    rb_undef_method(CLASS_OF(rb_cISeq), "translate");
    rb_undef_method(CLASS_OF(rb_cISeq), "load_iseq");

    rb_iseq_t *freed_root = rb_iseq_alloc_with_dummy_path(rb_fstring_lit("<top (freed)>"));
#if USE_ZJIT
    FL_SET_RAW((VALUE)freed_root, ISEQ_CREF_BOUND | ISEQ_CREF_REBOUND);
#endif
    rb_vm_register_global_object((VALUE)freed_root);
    rb_iseq_freed_root = freed_root;
}
