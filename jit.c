// Glue code shared between YJIT and ZJIT for use from Rust.
// For FFI safety and bindgen compatibility reasons, certain types of C
// functions require wrapping before they can be called from Rust. Those show
// up here.
//
// Code specific to YJIT and ZJIT should go to yjit.c and zjit.c respectively.

#include "cfguard.h"
#include "internal.h"
#include "vm_core.h"
#include "vm_callinfo.h"
#include "builtin.h"
#include "insns.inc"
#include "insns_info.inc"
#include "iseq.h"
#include "internal/compile.h"
#include "internal/gc.h"
#include "internal/jit.h"
#include "vm_sync.h"
#include "internal/fixnum.h"
#include "internal/hash.h"
#include "internal/string.h"
#include "internal/class.h"
#include "internal/imemo.h"
#include "internal/struct.h"
#include "ruby/internal/core/rtypeddata.h"
#include "zjit.h"

#ifndef _WIN32
#include <sys/mman.h>
#endif

enum jit_bindgen_constants {
    // Field offsets for the RObject struct
    ROBJECT_OFFSET_AS_HEAP_FIELDS = offsetof(struct RObject, as.extended),
    ROBJECT_OFFSET_AS_ARY = offsetof(struct RObject, as.ary),

    // Field offset for prime classext's fields_obj from a class pointer
    RCLASS_OFFSET_PRIME_FIELDS_OBJ = offsetof(struct RClass_and_rb_classext_t, classext.fields_obj),

    // Field offset for fields_obj in T_DATA
    TDATA_OFFSET_FIELDS_OBJ = offsetof(struct RTypedData, fields_obj),

    // Field offset for the RHash struct
    RUBY_OFFSET_RHASH_IFNONE = offsetof(struct RHash, ifnone),

    // Field offsets for the embedded ar_table in a hash
    RUBY_OFFSET_RHASH_AR_HINT = sizeof(struct RHash) + offsetof(ar_table, ar_hint),
    RUBY_OFFSET_RHASH_AR_PAIRS = sizeof(struct RHash) + offsetof(ar_table, pairs),

    // Max pairs an embedded ar_table hash holds before it converts to an st_table
    RUBY_RHASH_AR_TABLE_MAX_SIZE = RHASH_AR_TABLE_MAX_SIZE,

    // Field offsets for the RString struct
    RUBY_OFFSET_RSTRING_LEN = offsetof(struct RString, len),

    // Shape constant related to RBasic::flags. (See RBASIC_SET_SHAPE_ID())
    RB_SHAPE_FLAG_SHIFT = SHAPE_FLAG_SHIFT,

    // Field offsets for rb_execution_context_t
    RUBY_OFFSET_EC_CFP = offsetof(rb_execution_context_t, cfp),
    RUBY_OFFSET_EC_INTERRUPT_FLAG = offsetof(rb_execution_context_t, interrupt_flag),
    RUBY_OFFSET_EC_INTERRUPT_MASK = offsetof(rb_execution_context_t, interrupt_mask),
    RUBY_OFFSET_EC_THREAD_PTR = offsetof(rb_execution_context_t, thread_ptr),
    RUBY_OFFSET_EC_RACTOR_ID = offsetof(rb_execution_context_t, ractor_id),
};

// Manually bound in rust since this is out-of-range of `int`,
// so this can't be in a `enum`, and we avoid `static const`
// to avoid allocating storage for the constant.
const shape_id_t rb_invalid_shape_id = INVALID_SHAPE_ID;

unsigned int
rb_iseq_encoded_size(const rb_iseq_t *iseq)
{
    return iseq_body_iseq_size(ISEQ_BODY(iseq));
}

// Get the PC for a given index in an iseq
VALUE *
rb_iseq_pc_at_idx(const rb_iseq_t *iseq, uint32_t insn_idx)
{
    RUBY_ASSERT_ALWAYS(IMEMO_TYPE_P(iseq, imemo_iseq));
    RUBY_ASSERT_ALWAYS(insn_idx < iseq_body_iseq_size(ISEQ_BODY(iseq)));
    VALUE *encoded = ISEQ_BODY(iseq)->iseq_encoded;
    VALUE *pc = &encoded[insn_idx];
    return pc;
}

// Get the opcode given a program counter. Can return trace opcode variants.
int
rb_iseq_opcode_at_pc(const rb_iseq_t *iseq, const VALUE *pc)
{
    // YJIT should only use iseqs after AST to bytecode compilation.
    RUBY_ASSERT_ALWAYS(FL_TEST_RAW((VALUE)iseq, ISEQ_TRANSLATED));

    const VALUE at_pc = *pc;
    return rb_vm_insn_addr2opcode((const void *)at_pc);
}

// Get the bare opcode given a program counter. Always returns the base
// instruction, stripping trace/zjit variants.
int
rb_iseq_bare_opcode_at_pc(const rb_iseq_t *iseq, const VALUE *pc)
{
    RUBY_ASSERT_ALWAYS(FL_TEST_RAW((VALUE)iseq, ISEQ_TRANSLATED));

    const VALUE at_pc = *pc;
    return rb_vm_insn_addr2insn((const void *)at_pc);
}

rb_len_t
rb_RSTRING_LEN(VALUE str)
{
    return RSTRING_LEN(str);
}

char *
rb_RSTRING_PTR(VALUE str)
{
    return RSTRING_PTR(str);
}

const char *
rb_insn_name(VALUE insn)
{
    return insn_name(insn);
}

unsigned int
rb_vm_ci_argc(const struct rb_callinfo *ci)
{
    return vm_ci_argc(ci);
}

ID
rb_vm_ci_mid(const struct rb_callinfo *ci)
{
    return vm_ci_mid(ci);
}

unsigned int
rb_vm_ci_flag(const struct rb_callinfo *ci)
{
    return vm_ci_flag(ci);
}

const struct rb_callinfo_kwarg *
rb_vm_ci_kwarg(const struct rb_callinfo *ci)
{
    return vm_ci_kwarg(ci);
}

int
rb_get_cikw_keyword_len(const struct rb_callinfo_kwarg *cikw)
{
    return cikw->keyword_len;
}

VALUE
rb_get_cikw_keywords_idx(const struct rb_callinfo_kwarg *cikw, int idx)
{
    return cikw->keywords[idx];
}

rb_method_visibility_t
rb_METHOD_ENTRY_VISI(const rb_callable_method_entry_t *me)
{
    return METHOD_ENTRY_VISI(me);
}

rb_method_type_t
rb_get_cme_def_type(const rb_callable_method_entry_t *cme)
{
    if (UNDEFINED_METHOD_ENTRY_P(cme)) {
        return VM_METHOD_TYPE_UNDEF;
    }
    else {
        return cme->def->type;
    }
}

ID
rb_get_cme_def_body_attr_id(const rb_callable_method_entry_t *cme)
{
    return cme->def->body.attr.id;
}

enum method_optimized_type
rb_get_cme_def_body_optimized_type(const rb_callable_method_entry_t *cme)
{
    return cme->def->body.optimized.type;
}

unsigned int
rb_get_cme_def_body_optimized_index(const rb_callable_method_entry_t *cme)
{
    return cme->def->body.optimized.index;
}

rb_method_cfunc_t *
rb_get_cme_def_body_cfunc(const rb_callable_method_entry_t *cme)
{
    return UNALIGNED_MEMBER_PTR(cme->def, body.cfunc);
}

uintptr_t
rb_get_def_method_serial(const rb_method_definition_t *def)
{
    return def->method_serial;
}

ID
rb_get_def_original_id(const rb_method_definition_t *def)
{
    return def->original_id;
}

VALUE
rb_get_def_bmethod_proc(rb_method_definition_t *def)
{
    RUBY_ASSERT(def->type == VM_METHOD_TYPE_BMETHOD);
    return def->body.bmethod.proc;
}

rb_proc_t *
rb_jit_get_proc_ptr(VALUE procv)
{
    rb_proc_t *proc;
    GetProcPtr(procv, proc);
    return proc;
}

VALUE
rb_optimized_call(VALUE recv, rb_execution_context_t *ec, int argc, VALUE *argv, int kw_splat, VALUE block_handler)
{
    rb_proc_t *proc;
    GetProcPtr(recv, proc);
    return rb_vm_invoke_proc(ec, proc, argc, argv, kw_splat, block_handler,
                             rb_proc_refinements_cref_for_call(recv));
}

unsigned int
rb_jit_iseq_builtin_attrs(const rb_iseq_t *iseq)
{
    return ISEQ_BODY(iseq)->builtin_attrs;
}

// Called by the JIT with VM lock and barrier, so no other Ractor writes the flags.
void
rb_jit_iseq_mark_ep_escape_recorded(const rb_iseq_t *iseq)
{
    ASSERT_vm_locking();
    FL_SET_RAW((VALUE)iseq, ISEQ_JIT_EP_ESCAPE_RECORDED);
}

// Whether an EP escape of this iseq has been reported to the enabled JIT.
bool
rb_jit_iseq_ep_escape_recorded_p(const rb_iseq_t *iseq)
{
    return FL_TEST_RAW((VALUE)iseq, ISEQ_JIT_EP_ESCAPE_RECORDED);
}

int
rb_get_mct_argc(const rb_method_cfunc_t *mct)
{
    return mct->argc;
}

void *
rb_get_mct_func(const rb_method_cfunc_t *mct)
{
    // this field is defined as type VALUE (*func)(ANYARGS)
    uintptr_t func = (uintptr_t)mct->func;
#ifdef RUBY_CFGUARD
    // The JITs embed this address in the code they generate
    rb_cfguard_check(mct, func, (uintptr_t)mct->invoker, mct->argc);
#endif
    return (void*)func;
}

// Where generated code may jump to.  False without --enable-cfguard.
bool
rb_jit_cfguard_region(uintptr_t *start, size_t *size)
{
#ifdef RUBY_CFGUARD
    *start = rb_cfguard_root.jit_start;
    *size = rb_cfguard_root.jit_size;
    return true;
#else
    return false;
#endif
}

// Called by generated code whose check failed
void
rb_jit_cfguard_violation(void)
{
#ifdef RUBY_CFGUARD
    rb_cfguard_violation();
#else
    rb_bug("rb_jit_cfguard_violation");
#endif
}

// The JITs embed this address in the code they generate
const void *
rb_get_builtin_func(const struct rb_builtin_function *bf)
{
    const void *func = bf->func_ptr;
#ifdef RUBY_CFGUARD
    rb_cfguard_check(bf, (uintptr_t)func, RB_CFGUARD_BUILTIN, bf->argc);
#endif
    return func;
}

const rb_iseq_t *
rb_get_def_iseq_ptr(rb_method_definition_t *def)
{
    return def_iseq_ptr(def);
}

const rb_iseq_t *
rb_get_iseq_body_local_iseq(const rb_iseq_t *iseq)
{
    return ISEQ_LOCAL(iseq);
}

const rb_iseq_t *
rb_get_iseq_body_parent_iseq(const rb_iseq_t *iseq)
{
    return ISEQ_PARENT(iseq);
}

unsigned int
rb_get_iseq_body_local_table_size(const rb_iseq_t *iseq)
{
    return ISEQ_BODY(iseq)->local_table_size;
}

VALUE *
rb_get_iseq_body_iseq_encoded(const rb_iseq_t *iseq)
{
    return ISEQ_BODY(iseq)->iseq_encoded;
}

unsigned
rb_get_iseq_body_stack_max(const rb_iseq_t *iseq)
{
    return ISEQ_BODY(iseq)->stack_max;
}

enum rb_iseq_type
rb_get_iseq_body_type(const rb_iseq_t *iseq)
{
    return ISEQ_BODY(iseq)->type;
}

bool
rb_get_iseq_flags_has_lead(const rb_iseq_t *iseq)
{
    return iseq_param_flags(ISEQ_BODY(iseq)).has_lead;
}

bool
rb_get_iseq_flags_has_opt(const rb_iseq_t *iseq)
{
    return iseq_param_flags(ISEQ_BODY(iseq)).has_opt;
}

bool
rb_get_iseq_flags_has_kw(const rb_iseq_t *iseq)
{
    return iseq_param_flags(ISEQ_BODY(iseq)).has_kw;
}

bool
rb_get_iseq_flags_has_post(const rb_iseq_t *iseq)
{
    return iseq_param_flags(ISEQ_BODY(iseq)).has_post;
}

bool
rb_get_iseq_flags_has_kwrest(const rb_iseq_t *iseq)
{
    return iseq_param_flags(ISEQ_BODY(iseq)).has_kwrest;
}

bool
rb_get_iseq_flags_anon_kwrest(const rb_iseq_t *iseq)
{
    return iseq_param_flags(ISEQ_BODY(iseq)).anon_kwrest;
}

bool
rb_get_iseq_flags_has_rest(const rb_iseq_t *iseq)
{
    return iseq_param_flags(ISEQ_BODY(iseq)).has_rest;
}

bool
rb_get_iseq_flags_ruby2_keywords(const rb_iseq_t *iseq)
{
    return iseq_param_flags(ISEQ_BODY(iseq)).ruby2_keywords;
}

bool
rb_get_iseq_flags_has_block(const rb_iseq_t *iseq)
{
    return iseq_param_flags(ISEQ_BODY(iseq)).has_block;
}

bool
rb_get_iseq_flags_ambiguous_param0(const rb_iseq_t *iseq)
{
    return iseq_param_flags(ISEQ_BODY(iseq)).ambiguous_param0;
}

bool
rb_get_iseq_flags_accepts_no_kwarg(const rb_iseq_t *iseq)
{
    return iseq_param_flags(ISEQ_BODY(iseq)).accepts_no_kwarg;
}

bool
rb_get_iseq_flags_forwardable(const rb_iseq_t *iseq)
{
    return iseq_param_flags(ISEQ_BODY(iseq)).forwardable;
}

int
rb_get_iseq_body_param_kw_num(const rb_iseq_t *iseq)
{
    return iseq_param_kw_num(ISEQ_BODY(iseq));
}

int
rb_get_iseq_body_param_kw_required_num(const rb_iseq_t *iseq)
{
    return iseq_param_kw_required_num(ISEQ_BODY(iseq));
}

int
rb_get_iseq_body_param_kw_bits_start(const rb_iseq_t *iseq)
{
    return iseq_param_kw_bits_start(ISEQ_BODY(iseq));
}

const VALUE *
rb_get_iseq_body_param_kw_default_values(const rb_iseq_t *iseq)
{
    return iseq_param_kw_default_values(ISEQ_BODY(iseq));
}

const ID *
rb_get_iseq_body_param_keyword_table(const rb_iseq_t *iseq)
{
    return iseq_param_keyword_table(ISEQ_BODY(iseq));
}

unsigned
rb_get_iseq_body_param_size(const rb_iseq_t *iseq)
{
    return iseq_param_size(ISEQ_BODY(iseq));
}

int
rb_get_iseq_body_param_lead_num(const rb_iseq_t *iseq)
{
    return iseq_param_lead_num(ISEQ_BODY(iseq));
}

int
rb_get_iseq_body_param_opt_num(const rb_iseq_t *iseq)
{
    return iseq_param_opt_num(ISEQ_BODY(iseq));
}

const VALUE *
rb_get_iseq_body_param_opt_table(const rb_iseq_t *iseq)
{
    return iseq_param_opt_table(ISEQ_BODY(iseq));
}

struct rb_control_frame_struct *
rb_get_ec_cfp(const rb_execution_context_t *ec)
{
    return ec->cfp;
}

const rb_iseq_t *
rb_get_cfp_iseq(struct rb_control_frame_struct *cfp)
{
    return CFP_ISEQ(cfp);
}

VALUE *
rb_get_cfp_pc(struct rb_control_frame_struct *cfp)
{
    return (VALUE*)cfp->pc;
}

VALUE *
rb_get_cfp_sp(struct rb_control_frame_struct *cfp)
{
    return cfp->sp;
}

VALUE
rb_get_cfp_self(struct rb_control_frame_struct *cfp)
{
    return cfp->self;
}

VALUE *
rb_get_cfp_ep(struct rb_control_frame_struct *cfp)
{
    return (VALUE*)cfp->ep;
}

const VALUE *
rb_get_cfp_ep_level(struct rb_control_frame_struct *cfp, uint32_t lv)
{
    uint32_t i;
    const VALUE *ep = (VALUE*)cfp->ep;
    for (i = 0; i < lv; i++) {
        ep = VM_ENV_PREV_EP(ep);
    }
    return ep;
}

VALUE
rb_yarv_class_of(VALUE obj)
{
    return rb_class_of(obj);
}

// The FL_TEST() macro
VALUE
rb_FL_TEST(VALUE obj, VALUE flags)
{
    return RB_FL_TEST(obj, flags);
}

// The FL_TEST_RAW() macro, normally an internal implementation detail
VALUE
rb_FL_TEST_RAW(VALUE obj, VALUE flags)
{
    return FL_TEST_RAW(obj, flags);
}

// The RB_TYPE_P macro
bool
rb_RB_TYPE_P(VALUE obj, enum ruby_value_type t)
{
    return RB_TYPE_P(obj, t);
}

rb_len_t
rb_RSTRUCT_LEN(VALUE st)
{
    return RSTRUCT_LEN(st);
}

const struct rb_callinfo *
rb_get_call_data_ci(const struct rb_call_data *cd)
{
    return cd->ci;
}

bool
rb_BASIC_OP_UNREDEFINED_P(enum ruby_basic_operators bop, uint32_t klass)
{
    return BASIC_OP_UNREDEFINED_P(bop, klass);
}

VALUE
rb_RCLASS_ORIGIN(VALUE c)
{
    return RCLASS_ORIGIN(c);
}

// For debug builds
void
rb_assert_iseq_handle(VALUE handle)
{
    RUBY_ASSERT_ALWAYS(IMEMO_TYPE_P(handle, imemo_iseq));
}

// Assert that we have the VM lock. Relevant mostly for multi ractor situations.
// The GC takes the lock before calling us, and this asserts that it indeed happens.
void
rb_assert_holding_vm_lock(void)
{
    ASSERT_vm_locking();
}

int
rb_IMEMO_TYPE_P(VALUE imemo, enum imemo_type imemo_type)
{
    return IMEMO_TYPE_P(imemo, imemo_type);
}

void
rb_assert_cme_handle(VALUE handle)
{
    RUBY_ASSERT_ALWAYS(!rb_objspace_garbage_object_p(handle));
    RUBY_ASSERT_ALWAYS(IMEMO_TYPE_P(handle, imemo_ment));
}

// YJIT and ZJIT need this function to never allocate and never raise
VALUE
rb_yarv_ary_entry_internal(VALUE ary, rb_len_t offset)
{
    return rb_ary_entry_internal(ary, offset);
}

rb_len_t
rb_jit_array_len(VALUE a)
{
    return rb_array_len(a);
}

// Return non-zero when `obj` is an array and its last item is a
// `ruby2_keywords` hash. The JITs don't support this kind of splat.
size_t
rb_jit_ruby2_keywords_splat_p(VALUE obj)
{
    if (!RB_TYPE_P(obj, T_ARRAY)) return 0;
    rb_len_t len = RARRAY_LEN(obj);
    if (len == 0) return 0;
    VALUE last = RARRAY_AREF(obj, len - 1);
    if (!RB_TYPE_P(last, T_HASH)) return 0;
    return FL_TEST_RAW(last, RHASH_PASS_AS_KEYWORDS);
}

void
rb_set_cfp_pc(struct rb_control_frame_struct *cfp, const VALUE *pc)
{
    cfp->pc = pc;
}

void
rb_set_cfp_sp(struct rb_control_frame_struct *cfp, VALUE *sp)
{
    cfp->sp = sp;
}

bool
rb_jit_shape_complex_p(shape_id_t shape_id)
{
    return rb_shape_complex_p(shape_id);
}

bool
rb_jit_multi_ractor_p(void)
{
    return rb_multi_ractor_p();
}

bool
rb_jit_constcache_shareable(const struct iseq_inline_constant_cache_entry *ice)
{
    return (ice->flags & IMEMO_CONST_CACHE_SHAREABLE) != 0;
}

ID
rb_jit_const_path_aref(rb_const_path_t const_path, size_t index)
{
    return const_path_aref(const_path, index);
}

bool
rb_jit_const_path_absolute_p(rb_const_path_t const_path)
{
    return const_path_absolute_p(const_path);
}

// Acquire the VM lock and then signal all other Ruby threads (ractors) to
// contend for the VM lock, putting them to sleep. ZJIT and YJIT use this to
// evict threads running inside generated code so among other things, it can
// safely change memory protection of regions housing generated code.
void
rb_jit_vm_lock_then_barrier(unsigned int *recursive_lock_level, const char *file, int line)
{
    rb_vm_lock_enter(recursive_lock_level, file, line);
    rb_vm_barrier();
}

// Release the VM lock. The lock level must point to the same integer used to
// acquire the lock.
void
rb_jit_vm_unlock(unsigned int *recursive_lock_level, const char *file, int line)
{
    rb_vm_lock_leave(recursive_lock_level, file, line);
}

// Acquire the VM lock without stopping other Ractors. Enough to read or update JIT
// bookkeeping guarded by the VM lock; call rb_vm_barrier() before patching code.
// Release with rb_jit_vm_unlock().
void
rb_jit_vm_lock(unsigned int *recursive_lock_level, const char *file, int line)
{
    rb_vm_lock_enter(recursive_lock_level, file, line);
}

// make_singleton_class() reads this without a lock, so it must only be written under a VM barrier.
void
rb_jit_class_set_singleton_class_tracked(VALUE klass, bool tracked)
{
    RCLASS_EXT_PRIME(klass)->jit_singleton_class_tracked = tracked;
}

void *
rb_iseq_get_jit_payload(const rb_iseq_t *iseq)
{
    RUBY_ASSERT_ALWAYS(IMEMO_TYPE_P(iseq, imemo_iseq));
    struct rb_iseq_jit_data *jit_data = rb_iseq_jit_data(iseq);
    return jit_data ? jit_data->payload : NULL;
}

void
rb_iseq_set_jit_payload(const rb_iseq_t *iseq, void *payload)
{
    RUBY_ASSERT_ALWAYS(IMEMO_TYPE_P(iseq, imemo_iseq));
    RUBY_ASSERT_ALWAYS(ISEQ_EXECUTABLE_P(iseq));
    struct rb_iseq_jit_data *jit_data = rb_iseq_jit_data_ensure(iseq);
    RUBY_ASSERT_ALWAYS(NULL == jit_data->payload);
    jit_data->payload = payload;
}

void
rb_iseq_clear_jit_payload(const rb_iseq_t *iseq)
{
    RUBY_ASSERT_ALWAYS(IMEMO_TYPE_P(iseq, imemo_iseq));
    struct rb_iseq_jit_data *jit_data = rb_iseq_jit_data(iseq);
    if (jit_data) jit_data->payload = NULL;
}

void
rb_iseq_reset_jit_func(const rb_iseq_t *iseq)
{
    RUBY_ASSERT_ALWAYS(IMEMO_TYPE_P(iseq, imemo_iseq));
    if (ISEQ_BODY(iseq)) {
        ISEQ_BODY(iseq)->jit_entry = NULL;
    }
    struct rb_iseq_jit_data *jit_data = rb_iseq_jit_data(iseq);
    if (jit_data) {
        jit_data->jit_exception = NULL;
        // Enable re-compiling this ISEQ. Event when it's invalidated for TracePoint,
        // we'd like to re-compile ISEQs that haven't been converted to trace_* insns.
        jit_data->entry_calls = 0;
        jit_data->exception_calls = 0;
    }
}

unsigned int
rb_jit_iseq_entry_calls(const rb_iseq_t *iseq)
{
    struct rb_iseq_jit_data *jit_data = rb_iseq_jit_data(iseq);
    return jit_data ? jit_data->entry_calls : 0;
}

// Callback data for rb_jit_for_each_iseq
struct iseq_callback_data {
    rb_iseq_callback callback;
    void *data;
};

// Heap-walking callback for rb_jit_for_each_iseq
static int
for_each_iseq_i(void *vstart, void *vend, size_t stride, void *data)
{
    const struct iseq_callback_data *callback_data = (struct iseq_callback_data *)data;
    VALUE v = (VALUE)vstart;
    for (; v != (VALUE)vend; v += stride) {
        void *ptr = rb_asan_poisoned_object_p(v);
        rb_asan_unpoison_object(v, false);

        // A failed ibf load can leave an iseq without a body, and one still being
        // built has no JIT state to visit.
        if (rb_obj_is_iseq(v) && ISEQ_EXECUTABLE_P(v)) {
            rb_iseq_t *iseq = (rb_iseq_t *)v;
            callback_data->callback(iseq, callback_data->data);
        }

        if (ptr) {
            rb_asan_poison_object(v);
        }
    }
    return 0;
}

uint32_t
rb_jit_get_page_size(void)
{
#if defined(_SC_PAGESIZE)
    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) rb_bug("jit: failed to get page size");

    // 1 GiB limit. x86 CPUs with PDPE1GB can do this and anything larger is unexpected.
    // Though our design sort of assume we have fine grained control over memory protection
    // which require small page sizes.
    if (page_size > 0x40000000l) rb_bug("jit page size too large");

    return (uint32_t)page_size;
#elif defined(_WIN32)
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (uint32_t)si.dwPageSize;
#else
#error "JIT supports POSIX and Windows only for now"
#endif
}

#if defined(_WIN32) || (defined(MAP_FIXED_NOREPLACE) && defined(_SC_PAGESIZE))
# define JIT_PROBE_NEAR_TEXT 1

// Round `ptr` up to the next multiple of `multiple` bytes. Shared with zjit.c.
uint8_t *
rb_jit_align_ptr(uint8_t *ptr, uint32_t multiple)
{
    // Compute the pointer modulo the given alignment boundary
    uint32_t rem = ((uint32_t)(uintptr_t)ptr) % multiple;

    // If the pointer is already aligned, stop
    if (rem == 0)
        return ptr;

    // Pad the pointer by the necessary amount to align it
    uint32_t pad = multiple - rem;

    return ptr + pad;
}
#endif

// Address space reservation. Memory pages are mapped on an as-needed basis.
// See virtualmem.rs for details.
#if defined(__linux__) && defined(__aarch64__) && defined(__ARM_FEATURE_BTI_DEFAULT)
# include <sys/auxv.h>
# ifndef PROT_BTI
#  define PROT_BTI 0x10
# endif
# ifndef HWCAP2_BTI
#  define HWCAP2_BTI (1 << 17)
# endif
// Extra protection bits for executable JIT pages.  With PROT_BTI, an indirect
// branch into them faults unless it lands on a BTI instruction.
static int jit_bti_prot;

static void
jit_init_bti(uint32_t mem_size)
{
    // The JITs only put landing pads where their own indirect branches go.  In
    // a region larger than the range of B, jumps between any two points in it
    // become indirect branches too, so it cannot be guarded.
    if (mem_size <= 128 * 1024 * 1024 && (getauxval(AT_HWCAP2) & HWCAP2_BTI)) {
        jit_bti_prot = PROT_BTI;
    }
}
#else
# define jit_bti_prot 0
static void jit_init_bti(uint32_t mem_size) { (void)mem_size; }
#endif

uint8_t *
rb_jit_reserve_addr_space(uint32_t mem_size)
{
    jit_init_bti(mem_size);
#ifdef JIT_PROBE_NEAR_TEXT
    // Probe for an address range close to this function to improve
    // odds of being in-range for a short call instruction.
    uint8_t *const cfunc_sample_addr = (void *)(uintptr_t)&rb_jit_reserve_addr_space;
    uint8_t *req_addr = ((uintptr_t)cfunc_sample_addr > mem_size)
        ? (cfunc_sample_addr - mem_size)
        : cfunc_sample_addr;
# if defined(__aarch64__) || defined(_M_ARM64)
    // On AArch64, aim for the +/-128MiB range of BL.
    const uintptr_t probe_stride = 2 * 1024 * 1024;
    const int max_probe_trials = 32;
# else
    // On x86-64, aim for the +/-2GiB range of near CALL,
    // balancing space probed and time spent probing.
    const uintptr_t probe_stride = 64 * 1024 * 1024;
    // Related to the stride. Any successful trial will be within INT32_MAX
    // range with slack for the binary size.
    const int max_probe_trials = 30;
# endif
#endif
#ifndef _WIN32
    uint8_t *mem_block = MAP_FAILED;

    // On Linux
    #if defined(MAP_FIXED_NOREPLACE) && defined(_SC_PAGESIZE)
        uint32_t const page_size = (uint32_t)sysconf(_SC_PAGESIZE);

        for (int i = 0; i < max_probe_trials; i++) {
            // The address space on x86-64/A64 Linux tends to look like:
            //
            //  high addr  +---------------+
            //      |      |    [stack]    |
            //      |      |   DSO  text   |
            //      |      |    [heap]     |
            //      |      | main exe text |
            //      v      |       0       |
            //   low addr  +---------------+
            //
            // We always probe downwards from one of the program text areas
            // to avoid getting in the way of the stack's downwards growth.
            // If we happen to start from the main text, we also avoid the heap.
            if ((uintptr_t)req_addr <= probe_stride) {
                break;
            }
            req_addr -= probe_stride;
            req_addr = rb_jit_align_ptr(req_addr, page_size);

            mem_block = mmap(
                req_addr,
                mem_size,
                PROT_NONE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
                -1,
                0
            );

            // If we succeeded, stop
            if (mem_block != MAP_FAILED) {
                ruby_annotate_mmap(mem_block, mem_size, "Ruby:rb_jit_reserve_addr_space");
                break;
            }
        }

    // On MacOS and other platforms
    #else
        // Try to map a chunk of memory as executable
        mem_block = mmap(
            (void *)rb_jit_reserve_addr_space,
            mem_size,
            PROT_NONE,
            MAP_PRIVATE | MAP_ANONYMOUS,
            -1,
            0
        );
    #endif

    // Fallback
    if (mem_block == MAP_FAILED) {
        // Try again without the address hint (e.g., valgrind)
        mem_block = mmap(
            NULL,
            mem_size,
            PROT_NONE,
            MAP_PRIVATE | MAP_ANONYMOUS,
            -1,
            0
        );

        if (mem_block != MAP_FAILED) {
            ruby_annotate_mmap(mem_block, mem_size, "Ruby:rb_jit_reserve_addr_space:fallback");
        }
    }

    // Check that the memory mapping was successful
    if (mem_block == MAP_FAILED) {
        perror("ruby: jit: Fatal mmap failure:");
        abort();
    }

#ifdef RUBY_CFGUARD
    rb_cfguard_set_jit_region(mem_block, mem_size);
#endif
    return mem_block;
#else
    // Only reserve the address space. rb_jit_mark_writable() commits pages.
    // Probe below this function as on Linux, aligned to the allocation
    // granularity that VirtualAlloc() rounds a reservation's address down to.
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uint8_t *mem_block = NULL;
    for (int i = 0; i < max_probe_trials; i++) {
        if ((uintptr_t)req_addr <= probe_stride) {
            break;
        }
        req_addr -= probe_stride;
        req_addr = rb_jit_align_ptr(req_addr, si.dwAllocationGranularity);
        mem_block = VirtualAlloc(req_addr, mem_size, MEM_RESERVE, PAGE_NOACCESS);
        if (mem_block != NULL) break;
    }
    if (mem_block == NULL) {
        mem_block = VirtualAlloc(NULL, mem_size, MEM_RESERVE, PAGE_NOACCESS);
    }
    if (mem_block == NULL) {
        errno = rb_w32_map_errno(GetLastError());
        perror("ruby: jit: Fatal VirtualAlloc failure:");
        abort();
    }
    return mem_block;
#endif
}

// Walk all ISEQs in the heap and invoke the callback - shared between YJIT and ZJIT
void
rb_jit_for_each_iseq(rb_iseq_callback callback, void *data)
{
    struct iseq_callback_data callback_data = { .callback = callback, .data = data };
    rb_objspace_each_objects(for_each_iseq_i, (void *)&callback_data);
}

#ifdef _WIN32
// The JITs pass the whole mapped region to rb_jit_mark_executable() at the
// end of every write session, and VirtualProtect() takes time for every page
// in the range, unlike mprotect() which skips mappings already protected so.
// Remember the ranges made writable, which all lie in that region, and protect
// only those again. The JITs call these only at boot or under the VM lock, so
// the record needs no lock of its own.

// The most separate ranges one write session can record.
#define JIT_WRITABLE_RANGES 64
// The ranges made writable since the last rb_jit_mark_executable(), each
// [start, end) and none overlapping or touching another.
static struct { uintptr_t start, end; } jit_writable[JIT_WRITABLE_RANGES];
// The number of ranges in use in jit_writable.
static int jit_writable_count;
// Set when a write session makes more separate ranges writable than
// jit_writable can hold. Recording then stops, and the next
// rb_jit_mark_executable() protects the whole region it is given instead,
// then clears the record and this flag.
static bool jit_writable_overflow;

// Record [start, end) as made writable, merging it with every recorded range
// it overlaps or touches. Set jit_writable_overflow when no slot is left.
static void
jit_writable_add(uintptr_t start, uintptr_t end)
{
    if (jit_writable_overflow) return;
    // The ranges stay apart from each other, so one pass finds every range to
    // merge.
    int kept = 0;
    for (int i = 0; i < jit_writable_count; i++) {
        if (start <= jit_writable[i].end && jit_writable[i].start <= end) {
            if (jit_writable[i].start < start) start = jit_writable[i].start;
            if (jit_writable[i].end > end) end = jit_writable[i].end;
        }
        else {
            jit_writable[kept++] = jit_writable[i];
        }
    }
    jit_writable_count = kept;
    if (jit_writable_count == JIT_WRITABLE_RANGES) {
        jit_writable_overflow = true;
        return;
    }
    jit_writable[jit_writable_count].start = start;
    jit_writable[jit_writable_count].end = end;
    jit_writable_count++;
}

static void
jit_protect_executable(void *mem_block, size_t mem_size)
{
    DWORD old_protect;
    if (!VirtualProtect(mem_block, mem_size, PAGE_EXECUTE_READ, &old_protect)) {
        rb_bug("Couldn't make JIT page (%p, %lu bytes) executable, error: %lu",
            mem_block, (unsigned long)mem_size, GetLastError());
    }
}
#endif

bool
rb_jit_mark_writable(void *mem_block, uint32_t mem_size)
{
#ifdef _WIN32
    // MEM_COMMIT also re-protects pages that are already committed.
    if (VirtualAlloc(mem_block, mem_size, MEM_COMMIT, PAGE_READWRITE) == NULL) {
        return false;
    }
    jit_writable_add((uintptr_t)mem_block, (uintptr_t)mem_block + mem_size);
    return true;
#else
    return mprotect(mem_block, mem_size, PROT_READ | PROT_WRITE) == 0;
#endif
}

void
rb_jit_mark_executable(void *mem_block, uint32_t mem_size)
{
    // Do not call mprotect when mem_size is zero. Some platforms may return
    // an error for it. https://github.com/Shopify/ruby/issues/450
    if (mem_size == 0) {
        return;
    }
#ifdef _WIN32
    if (jit_writable_overflow) {
        jit_protect_executable(mem_block, mem_size);
        jit_writable_count = 0;
        jit_writable_overflow = false;
        return;
    }
    uintptr_t start = (uintptr_t)mem_block, end = start + mem_size;
    int kept = 0;
    for (int i = 0; i < jit_writable_count; i++) {
        uintptr_t s = jit_writable[i].start, e = jit_writable[i].end;
        if (start <= s && e <= end) {
            jit_protect_executable((void *)s, e - s);
        }
        else {
            jit_writable[kept++] = jit_writable[i];
        }
    }
    jit_writable_count = kept;
#else
    if (mprotect(mem_block, mem_size, PROT_READ | PROT_EXEC | jit_bti_prot)) {
        rb_bug("Couldn't make JIT page (%p, %lu bytes) executable, errno: %s",
            mem_block, (unsigned long)mem_size, strerror(errno));
    }
#endif
}

// Discard the contents of the specified memory block and make it inaccessible.
bool
rb_jit_mark_unused(void *mem_block, uint32_t mem_size)
{
#ifdef _WIN32
    // Keep the pages committed, since rb_jit_mark_executable() protects the
    // whole mapped region once its record overflows, and VirtualProtect()
    // fails on decommitted pages.
    DWORD old_protect;
    VirtualAlloc(mem_block, mem_size, MEM_RESET, PAGE_NOACCESS);
    return VirtualProtect(mem_block, mem_size, PAGE_NOACCESS, &old_protect) != 0;
#else
    // On Linux, you need to use madvise MADV_DONTNEED to free memory.
    // We might not need to call this on macOS, but it's not really documented.
    // We generally prefer to do the same thing on both to ease testing too.
    madvise(mem_block, mem_size, MADV_DONTNEED);

    // On macOS, mprotect PROT_NONE seems to reduce RSS.
    // We also call this on Linux to avoid executing unused pages.
    return mprotect(mem_block, mem_size, PROT_NONE) == 0;
#endif
}

// Invalidate icache for arm64.
// `start` is inclusive and `end` is exclusive.
void
rb_jit_icache_invalidate(void *start, void *end)
{
    // Clear/invalidate the instruction cache. Compiles to nothing on x86_64
    // but required on ARM before running freshly written code.
    // On Darwin it's the same as calling sys_icache_invalidate().
#ifdef __GNUC__
    __builtin___clear_cache(start, end);
#elif defined(_M_ARM64)
    FlushInstructionCache(GetCurrentProcess(), start, (char *)end - (char *)start);
#elif defined(__aarch64__)
#error No instruction cache clear available with this compiler on Aarch64!
#endif
}

VALUE
rb_jit_fix_mod_fix(VALUE recv, VALUE obj)
{
    return rb_fix_mod_fix(recv, obj);
}

VALUE
rb_jit_fix_div_fix(VALUE recv, VALUE obj)
{
    return rb_fix_div_fix(recv, obj);
}

// YJIT/ZJIT need this function to never allocate and never raise
VALUE
rb_yarv_str_eql_internal(VALUE str1, VALUE str2)
{
    // We wrap this since it's static inline
    return rb_str_eql_internal(str1, str2);
}

void rb_jit_str_concat_codepoint(VALUE str, VALUE codepoint);
const void *rb_jit_io_buffer_readable_ptr(VALUE self, size_t offset, size_t length);

attr_index_t
rb_jit_shape_capacity(shape_id_t shape_id)
{
    return RSHAPE_CAPACITY(shape_id);
}

// Whether a frozen object's ivar layout (shape, field indices, embeddedness) can no longer
// change. Freezing rules out ivar writes, so for objects other than T_OBJECT the only
// remaining transition is adding an object_id, which is harmless unless the shape goes complex.
bool
rb_jit_frozen_obj_ivar_layout_stable_p(VALUE obj)
{
    if (RB_SPECIAL_CONST_P(obj)) return false;
    RUBY_ASSERT(OBJ_FROZEN(obj));

    switch (BUILTIN_TYPE(obj)) {
      case T_OBJECT:
        // Adding an object_id can unembed a full slot, and GC compaction can re-embed
        // or resize an object, so the layout of a frozen T_OBJECT can still change.
        return false;
      case T_CLASS:
      case T_MODULE:
        // class_object_id stores the id in the RClass, not in a field.
        return true;
      default:
        break;
    }

    shape_id_t shape_id = RBASIC_SHAPE_ID(obj);
    if (rb_shape_has_object_id(shape_id)) return true;
    if (rb_shape_complex_p(shape_id)) return false;
    // Only an existing child is guaranteed: creating one later can fail when the shape
    // tree is full, making the shape complex.
    return rb_shape_object_id_child_exists_p(shape_id);
}
