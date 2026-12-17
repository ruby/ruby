#include "internal.h"
#include "internal/sanitizers.h"
#include "internal/string.h"
#include "internal/hash.h"
#include "internal/variable.h"
#include "internal/compile.h"
#include "internal/class.h"
#include "internal/fixnum.h"
#include "internal/numeric.h"
#include "internal/gc.h"
#include "internal/vm.h"
#include "yjit.h"
#include "vm_core.h"
#include "vm_callinfo.h"
#include "builtin.h"
#include "insns.inc"
#include "insns_info.inc"
#include "zjit.h"
#include "vm_insnhelper.h"
#include "probes.h"
#include "probes_helper.h"
#include "constant.h"
#include "iseq.h"
#include "ruby/debug.h"
#include "internal/cont.h"
#include "internal/jit.h"
#include "ractor_core.h"
#include "shape.h"
#include "eval_intern.h"
#include "internal/object.h"

#ifndef _WIN32
#include <sys/mman.h>
#endif

// This build config impacts the pointer tagging scheme and we only want to
// support one scheme for simplicity.
STATIC_ASSERT(pointer_tagging_scheme, USE_FLONUM);

// ZJIT's control frame layout comes from the checked-in bindgen output, which doesn't include
// bp_check, so ZJIT would get the size of a control frame wrong in a build that has it.
#if VM_DEBUG_BP_CHECK
#error "ZJIT does not support VM_DEBUG_BP_CHECK"
#endif

enum zjit_struct_offsets {
    ISEQ_BODY_OFFSET_JIT_ENTRY = offsetof(struct rb_iseq_constant_body, jit_entry),
    ISEQ_BODY_OFFSET_STACK_MAX = offsetof(struct rb_iseq_constant_body, stack_max),
    ISEQ_BODY_OFFSET_LOCAL_TABLE_SIZE = offsetof(struct rb_iseq_constant_body, local_table_size),
    RUBY_OFFSET_THREAD_RACTOR = offsetof(rb_thread_t, ractor),
};

enum zjit_string_flags {
    RSTRING_DEPENDANT_MASK = STR_DEPENDANT_MASK,
};

// Struct offsets that cannot be constants in the checked-in bindgen output
// (zjit/src/cruby_bindings.inc.rs) because they vary with the build target
// and configuration. For example, offsetof(rb_ractor_t, newobj_cache) depends
// on the sizes of pthread types embedded in rb_ractor_t, which differ across
// architectures and OSes, as well as on VM_CHECK_MODE and RACTOR_CHECK_MODE.
// This table is filled out at C compile time and read by Rust at JIT compile
// time. Offsets that are identical on all supported builds should be added to
// enum zjit_struct_offsets above instead.
struct rb_zjit_runtime_offsets {
    int32_t ractor_newobj_cache;
    int32_t ractor_objspace;
};
const struct rb_zjit_runtime_offsets rb_zjit_runtime_offsets = {
    .ractor_newobj_cache = offsetof(rb_ractor_t, newobj_cache),
    .ractor_objspace = offsetof(rb_ractor_t, objspace),
};

// Special JITFrame used by all C method calls. We don't control the native
// stack layout for C frames, so cfp->jit_return points at this static frame
// via the ZJIT_JIT_RETURN_C_FRAME sentinel instead of a per-call allocation.
const zjit_jit_frame_t rb_zjit_c_frame = (zjit_jit_frame_t) {
    .pc = 0,
    .iseq = 0,
    .stack_map = NULL,
};

#if !defined(_WIN32) && defined(MAP_ANONYMOUS)
uint8_t *rb_jit_align_ptr(uint8_t *ptr, uint32_t multiple); // defined in jit.c

// Reserve address space that lives entirely below INT32_MAX for JITFrame.
//
// When a JITFrame pointer fits in 32 bits, x86_64 can encode the store
// as `mov qword ptr [mem], imm32` (8 bytes) instead of `movabs` + a store,
// and arm64 materializes it in two instructions instead of four.
//
// Like rb_jit_reserve_addr_space in jit.c, this only reserves address space (PROT_NONE).
// VirtualMem is in charge of mapping physical memory into the reserved space page by page.
void *
rb_zjit_reserve_low_addr_space(size_t size)
{
    void *mem_block = MAP_FAILED;

    // Linux (x86_64): Use MAP_32BIT to map within the first 2GiB of address space.
    // This works only for x86_64, and the kernel restricts it to [1GiB, 2GiB).
  #ifdef MAP_32BIT
    mem_block = mmap(NULL, size, PROT_NONE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
  #endif

    // Linux (all arch): Probe a free hole below 2GiB if MAP_32BIT is not possible.
    // MAP_FIXED_NOREPLACE fails rather than clobbering an existing mapping.
  #if defined(MAP_FIXED_NOREPLACE) && defined(_SC_PAGESIZE)
    if (mem_block == MAP_FAILED) {
        // Distance between probes. 64MiB sweeps the usable 2GiB in at most 32 mmap calls.
        const uintptr_t probe_stride = 64 * 1024 * 1024;
        const uint32_t page_size = (uint32_t)sysconf(_SC_PAGESIZE);
        const uintptr_t limit = (uintptr_t)INT32_MAX - size;
        for (uintptr_t addr = probe_stride; addr < limit; addr += probe_stride) {
            // mmap only honors a hint that is page-aligned.
            void *req = rb_jit_align_ptr((uint8_t *)addr, page_size);
            mem_block = mmap(req, size, PROT_NONE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (mem_block != MAP_FAILED) break;
        }
    }
  #endif

    if (mem_block == MAP_FAILED) return NULL;

    // Both MAP_32BIT and MAP_FIXED_NOREPLACE are advisory in some platforms, e.g.
    // sandboxes or older kernels. Fallback to normal allocation if it doesn't work.
    if ((uintptr_t)mem_block + size > (uintptr_t)INT32_MAX) {
        munmap(mem_block, size);
        return NULL;
    }
    ruby_annotate_mmap(mem_block, size, "Ruby:rb_zjit_reserve_low_addr_space");
    return mem_block;
}

#else

// Windows not supported for now
void *rb_zjit_reserve_low_addr_space(size_t size) { return NULL; }

#endif

static VALUE
rb_zjit_total_compile_time_ns_get(rb_execution_context_t *ec, VALUE self)
{
    return ULL2NUM(rb_zjit_total_compile_time_ns);
}

static VALUE
rb_zjit_max_compile_time_ns_get(rb_execution_context_t *ec, VALUE self)
{
    return ULL2NUM(rb_zjit_max_compile_time_ns);
}

void rb_zjit_update_max_compile_time_ns(uint64_t max_compile_time_ns);

static VALUE
rb_zjit_max_compile_time_ns_set(rb_execution_context_t *ec, VALUE self, VALUE max_compile_time_ns)
{
    rb_zjit_update_max_compile_time_ns(NUM2ULL(max_compile_time_ns));
    return max_compile_time_ns;
}

void rb_zjit_profile_disable(const rb_iseq_t *iseq);
int rb_zjit_insn_to_bare_insn(int insn);

void
rb_zjit_compile_iseq(const rb_iseq_t *iseq, rb_execution_context_t *ec, bool jit_exception)
{
    RB_VM_LOCKING() {
        rb_vm_barrier();

        // Compile a block version starting at the current instruction
        uint8_t *rb_zjit_iseq_gen_entry_point(const rb_iseq_t *iseq, rb_execution_context_t *ec, bool jit_exception); // defined in Rust
        uintptr_t code_ptr = (uintptr_t)rb_zjit_iseq_gen_entry_point(iseq, ec, jit_exception);

        if (jit_exception) {
            rb_iseq_jit_data_must(iseq)->jit_exception = (rb_jit_func_t)code_ptr;
        }
        else {
            ISEQ_BODY(iseq)->jit_entry = (rb_jit_func_t)code_ptr;
        }
    }
}

// This is used by a function stub to install compiled code as the ISEQ's entry point.
void
rb_zjit_iseq_set_jit_entry(const rb_iseq_t *iseq, void *code_ptr)
{
    ISEQ_BODY(iseq)->jit_entry = (rb_jit_func_t)code_ptr;
}

extern VALUE *rb_vm_base_ptr(struct rb_control_frame_struct *cfp);

// Convert a given ISEQ's instructions to zjit_* instructions
void
rb_zjit_profile_enable(const rb_iseq_t *iseq)
{
    // This table encodes an opcode into the instruction's address
    const void *const *insn_table = rb_vm_get_insns_address_table();

    unsigned int insn_idx = 0;
    while (insn_idx < iseq_body_iseq_size(ISEQ_BODY(iseq))) {
        int insn = rb_vm_insn_addr2opcode((void *)ISEQ_BODY(iseq)->iseq_encoded[insn_idx]);
        int zjit_insn = vm_bare_insn_to_zjit_insn(insn);
        if (insn != zjit_insn) {
            ISEQ_BODY(iseq)->iseq_encoded[insn_idx] = vm_insn_repack_insn(ISEQ_BODY(iseq)->iseq_encoded[insn_idx], (VALUE)insn_table[zjit_insn]);
        }
        insn_idx += insn_len(insn);
    }
}

// Return false if a function stub has not collected enough profiles yet, enabling
// profiling instructions as needed. Return true once enough profiles are collected.
bool
rb_zjit_iseq_has_profiled_enough(const rb_iseq_t *iseq)
{
    struct rb_iseq_jit_data *jit_data = rb_iseq_jit_data_must(iseq);

    if (jit_data->entry_calls < rb_zjit_profile_threshold) {
        // Skip the unprofiled warmup. The compiled caller already establishes
        // that the callee is hot, so go straight to the profiling window.
        jit_data->entry_calls = rb_zjit_profile_threshold;
        rb_zjit_profile_enable(iseq);
    }
    else {
        jit_data->entry_calls++;
    }

    return jit_data->entry_calls >= rb_zjit_call_threshold;
}

// Convert a given ISEQ's ZJIT instructions to bare instructions
void
rb_zjit_profile_disable(const rb_iseq_t *iseq)
{
    // This table encodes an opcode into the instruction's address
    const void *const *insn_table = rb_vm_get_insns_address_table();

    unsigned int insn_idx = 0;
    while (insn_idx < iseq_body_iseq_size(ISEQ_BODY(iseq))) {
        int insn = rb_vm_insn_addr2opcode((void *)ISEQ_BODY(iseq)->iseq_encoded[insn_idx]);
        int bare_insn = vm_zjit_insn_to_bare_insn(insn);
        if (insn != bare_insn) {
            ISEQ_BODY(iseq)->iseq_encoded[insn_idx] = vm_insn_repack_insn(ISEQ_BODY(iseq)->iseq_encoded[insn_idx], (VALUE)insn_table[bare_insn]);
        }
        insn_idx += insn_len(insn);
    }
}

// Map `zjit_* instructions back to their bare form. This is an identity function for all others.
int
rb_zjit_insn_to_bare_insn(int insn)
{
    return vm_zjit_insn_to_bare_insn(insn);
}

// Update a YARV instruction to a given opcode (to disable ZJIT profiling).
void
rb_zjit_iseq_insn_set(const rb_iseq_t *iseq, unsigned int insn_idx, enum ruby_vminsn_type bare_insn)
{
#if RUBY_DEBUG
    int insn = rb_vm_insn_addr2opcode((void *)ISEQ_BODY(iseq)->iseq_encoded[insn_idx]);
    RUBY_ASSERT(vm_zjit_insn_to_bare_insn(insn) == (int)bare_insn);
#endif
    const void *const *insn_table = rb_vm_get_insns_address_table();
    ISEQ_BODY(iseq)->iseq_encoded[insn_idx] = vm_insn_repack_insn(ISEQ_BODY(iseq)->iseq_encoded[insn_idx], (VALUE)insn_table[bare_insn]);
}

void
rb_zjit_print_exception(void)
{
    VALUE exception = rb_errinfo();
    rb_set_errinfo(Qnil);
    assert(RTEST(exception));
    rb_warn("Ruby error: %"PRIsVALUE"", rb_funcall(exception, rb_intern("full_message"), 0));
}

bool
rb_zjit_singleton_class_p(VALUE klass)
{
    return RCLASS_SINGLETON_P(klass);
}

bool
rb_zjit_iclass_for_refinement_p(VALUE iclass)
{
    return RICLASS_FOR_REFINEMENT_P(iclass);
}

/* Sets all of the required shape flags for the object including the layout type,
 * the frozen status, and the slot size. Mimics `rb_newobj`.
 */
VALUE
rb_zjit_new_obj_shape(VALUE flags, size_t alloc_size)
{
    shape_id_t shape_id;
    switch (flags & T_MASK) {
      case T_OBJECT:
        shape_id = ROOT_SHAPE_ID;
        break;
      case T_STRUCT:
        shape_id = ROOT_SHAPE_ID | SHAPE_ID_LAYOUT_EXTENDED;
        break;
      case T_DATA:
        shape_id = ROOT_SHAPE_ID | SHAPE_ID_LAYOUT_RDATA;
        break;
      default:
        shape_id = ROOT_SHAPE_ID | SHAPE_ID_LAYOUT_OTHER;
        break;
    }

    if (flags & FL_FREEZE) {
        shape_id = rb_shape_transition_frozen(shape_id);
    }

    shape_id = rb_shape_transition_slot_size(shape_id, rb_gc_size_slot_size(alloc_size));

    return (flags & SHAPE_FLAG_MASK) | ((VALUE)shape_id << SHAPE_FLAG_SHIFT);
}

VALUE
rb_zjit_defined_ivar(VALUE obj, ID id, VALUE pushval)
{
    VALUE result = rb_ivar_defined(obj, id);
    return result ? pushval : Qnil;
}

bool
rb_zjit_method_tracing_currently_enabled(void)
{
    rb_event_flag_t tracing_events;
    if (rb_multi_ractor_p()) {
        tracing_events = ruby_vm_event_enabled_global_flags;
    }
    else {
        // At the time of writing, events are never removed from
        // ruby_vm_event_enabled_global_flags so always checking using it would
        // mean we don't compile even after tracing is disabled.
        tracing_events = rb_ec_ractor_hooks(GET_EC())->events;
    }

    return tracing_events & (RUBY_EVENT_C_CALL | RUBY_EVENT_C_RETURN);
}

// Check if any ISEQ trace events are currently enabled.
// Used to prevent ZJIT from compiling while tracing is active, since ZJIT's
// send fallback (rb_vm_opt_send_without_block) uses VM_EXEC which sets
// VM_FRAME_FLAG_FINISH on the callee frame, changing exception handling
// semantics for throw TAG_RETURN (e.g. return from rescue).
bool
rb_zjit_iseq_tracing_currently_enabled(void)
{
    rb_event_flag_t tracing_events;
    if (rb_multi_ractor_p()) {
        tracing_events = ruby_vm_event_enabled_global_flags;
    }
    else {
        tracing_events = rb_ec_ractor_hooks(GET_EC())->events;
    }

    return tracing_events & ISEQ_TRACE_EVENTS;
}

bool
rb_zjit_insn_leaf(int insn, const VALUE *opes)
{
    return insn_leaf(insn, opes);
}

struct rb_iseq_parameters
rb_zjit_iseq_params(const rb_iseq_t *iseq)
{
    struct rb_iseq_parameters params;
    rb_iseq_param_get(ISEQ_BODY(iseq), &params);
    return params;
}

ID
rb_zjit_local_id(const rb_iseq_t *iseq, unsigned idx)
{
    return ISEQ_BODY(iseq)->local_table[idx];
}

// Return true if unwinding a `break` or non-local `return` through a frame of `iseq`
// stopped at `epc` (the PC offset after the current instruction) would run an ensure
// clause, like vm_exec_handle_exception() does.
bool
rb_zjit_iseq_ensure_covers_p(const rb_iseq_t *iseq, unsigned int epc)
{
    const struct iseq_catch_table *ct = ISEQ_BODY(iseq)->catch_table;
    if (!ct) return false;
    for (unsigned int i = 0; i < ct->size; i++) {
        const struct iseq_catch_table_entry *entry = UNALIGNED_MEMBER_PTR(ct, entries[i]);
        if (entry->type == CATCH_TYPE_ENSURE && entry->start < epc && entry->end >= epc) {
            return true;
        }
    }
    return false;
}

// Return true if leaving a frame of `iseq` may have to fire a return or b_return event: a TracePoint
// for one of them has been enabled since the ISEQ was made, or one is targeted at the ISEQ. The
// interpreter fires them at `leave`, and for a `throw` when it unwinds the frame.
bool
rb_zjit_iseq_return_traced_p(const rb_iseq_t *iseq)
{
    return iseq->aux.exec.local_hooks_cnt > 0 ||
        (iseq->aux.exec.global_trace_events & (RUBY_EVENT_RETURN | RUBY_EVENT_B_RETURN)) != 0;
}

// Return true if a `break` from `block_iseq` lands at `epc`, the PC after its call in `iseq`.
// This mirrors the catch table lookup that vm_throw_start() does for `break`.
bool
rb_zjit_iseq_break_lands_p(const rb_iseq_t *iseq, const rb_iseq_t *block_iseq, unsigned int epc)
{
    const struct iseq_catch_table *ct = ISEQ_BODY(iseq)->catch_table;
    if (!ct) return false;
    for (unsigned int i = 0; i < ct->size; i++) {
        const struct iseq_catch_table_entry *entry = UNALIGNED_MEMBER_PTR(ct, entries[i]);
        if (entry->type == CATCH_TYPE_BREAK && entry->iseq == block_iseq &&
            entry->start < epc && entry->end >= epc) {
            return entry->cont == epc;
        }
    }
    return false;
}

bool rb_zjit_cme_is_cfunc(const rb_callable_method_entry_t *me, const void *func);

const struct rb_callable_method_entry_struct *
rb_zjit_vm_search_method(VALUE cd_owner, struct rb_call_data *cd, VALUE recv);

rb_alloc_func_t rb_zjit_class_get_alloc_func(VALUE klass);

// Defined in struct.c, where struct_alloc and the members ivar are visible.
bool rb_zjit_class_has_struct_allocator(VALUE klass);
rb_len_t rb_zjit_struct_num_members(VALUE klass);
ID rb_zjit_struct_member_id(VALUE klass, rb_len_t index);
bool rb_zjit_struct_embedded_p(rb_len_t num_members);
VALUE rb_struct_s_keyword_init(VALUE klass);

VALUE rb_class_allocate_instance(VALUE klass);

bool
rb_zjit_class_has_default_allocator(VALUE klass)
{
    assert(!RCLASS_SINGLETON_P(klass));
    rb_alloc_func_t alloc = rb_zjit_class_get_alloc_func(klass);
    return alloc == rb_class_allocate_instance;
}

bool
rb_zjit_callable_method_entry_is_undefined(const rb_callable_method_entry_t *cme)
{
    return UNDEFINED_METHOD_ENTRY_P(cme);
}

VALUE rb_vm_get_untagged_block_handler(rb_control_frame_t *reg_cfp);
bool rb_vm_once_done_value(VALUE once_storage, VALUE *result);

bool
rb_zjit_array_aref_with_adjusted_index(VALUE ary, rb_len_t index, VALUE *out)
{
    RUBY_ASSERT(RB_TYPE_P(ary, T_ARRAY));
    if (index >= 0 && index < RARRAY_LEN(ary)) {
        *out = RARRAY_AREF(ary, index);
        return true;
    }
    else {
        return false;
    }
}

rb_cref_t *rb_vm_get_cref(const VALUE *ep);

// Return true if ZJIT records the lexical scope `cref`: it's shareable, and no scope in it is pushed
// by eval, dynamic, or a singleton class
static bool
zjit_cref_recordable_p(const rb_cref_t *cref)
{
    // Another Ractor's local GC can free an unshareable cref without calling ZJIT's weak-reference
    // handler, but a local mark with more than one objspace keeps shareable crefs alive. Method
    // definitions make their crefs shareable (rb_vm_cref_make_shareable()), so few are rejected.
    if (cref && !RB_OBJ_SHAREABLE_P((VALUE)cref)) return false;

    for (const rb_cref_t *c = cref; c; c = CREF_NEXT(c)) {
        // rb_zjit_cref_may_search_class_p() can't use a cref pushed by eval, and constants aren't
        // folded under a dynamic cref. The class of a singleton cref (instance_eval with a string)
        // is the receiver's singleton class, so its code only runs for that receiver.
        if (CREF_PUSHED_BY_EVAL(c) || CREF_DYNAMIC(c) || CREF_SINGLETON(c)) return false;
    }
    return true;
}

// Return the lexical scope (cref) of an ISEQ frame, or NULL if ZJIT doesn't record it
const rb_cref_t *
rb_zjit_frame_cref(const rb_control_frame_t *cfp)
{
    const rb_cref_t *cref = rb_vm_get_cref(cfp->ep);
    return zjit_cref_recordable_p(cref) ? cref : NULL;
}

// Return the lexical scope (cref) of the frames of an ISEQ method, or NULL if ZJIT doesn't record
// it or `cme` is another type of method
const rb_cref_t *
rb_zjit_cme_cref(const rb_callable_method_entry_t *cme)
{
    if (cme->def->type != VM_METHOD_TYPE_ISEQ) return NULL;
    const rb_cref_t *cref = cme->def->body.iseq.cref;
    return zjit_cref_recordable_p(cref) ? cref : NULL;
}

static bool
zjit_class_has_only_heap_instances_p(VALUE klass)
{
    // Normal non-singleton classes with the default allocator that aren't ancestors
    // of Integer (ruling out BasicObject/Object/Numeric) only have heap instances.
    return RB_TYPE_P(klass, T_CLASS) &&
        !RCLASS_SINGLETON_P(klass) &&
        rb_zjit_class_has_default_allocator(klass) &&
        !rb_obj_is_kind_of(INT2FIX(0), klass);
}

// Called when defineclass or vm_define_method binds an ISEQ to a cref. On a
// second binding the ISEQ no longer has a single lexical scope or owning class.
static void
zjit_iseq_bound(const rb_iseq_t *iseq, VALUE method_klass)
{
    // Two Ractors may bind the same ISEQ at once, and both must not see it unbound
    RB_VM_LOCKING() {
        if (!FL_TEST_RAW((VALUE)iseq, ISEQ_CREF_BOUND)) {
            FL_SET_RAW((VALUE)iseq, ISEQ_CREF_BOUND);
            if (method_klass && zjit_class_has_only_heap_instances_p(method_klass)) {
                FL_SET_RAW((VALUE)iseq, ISEQ_SELF_IS_HEAP_OBJECT);
            }
        }
        else if (!FL_TEST_RAW((VALUE)iseq, ISEQ_CREF_REBOUND)) {
            bool had_heap_self = FL_TEST_RAW((VALUE)iseq, ISEQ_SELF_IS_HEAP_OBJECT);
            FL_UNSET_RAW((VALUE)iseq, ISEQ_SELF_IS_HEAP_OBJECT);
            FL_SET_RAW((VALUE)iseq, ISEQ_CREF_REBOUND);
            rb_zjit_iseq_cref_rebound(iseq, had_heap_self);
        }
    }
}

void
rb_zjit_iseq_cref_bound(const rb_iseq_t *iseq)
{
    zjit_iseq_bound(iseq, 0);
}

void
rb_zjit_iseq_method_bound(const rb_iseq_t *iseq, VALUE klass)
{
    zjit_iseq_bound(iseq, klass);
}

// Return true if `iseq` was bound once as a method on a class whose instances
// are always heap objects.
bool
rb_zjit_iseq_self_is_heap_object_p(const rb_iseq_t *iseq)
{
    return FL_TEST_RAW((VALUE)iseq, ISEQ_SELF_IS_HEAP_OBJECT);
}

// Return true if the cref of the ISEQ's frames comes from an ISEQ that was bound to a cref again.
// A block gets its cref from the method or the class body that it's in.
bool
rb_zjit_iseq_cref_rebound_p(const rb_iseq_t *iseq)
{
    const rb_iseq_t *local_iseq = ISEQ_LOCAL(iseq);
    return FL_TEST_RAW((VALUE)(local_iseq ? local_iseq : iseq), ISEQ_CREF_REBOUND);
}

// Return true if a constant lookup in the lexical scope `cref` may search `klass`. It checks the
// scopes and the ancestors that vm_get_ev_const() searches for a constant without a scope (`Foo`).
// `cref` is one that zjit_cref_recordable_p() accepts, so no scope in it is pushed by eval.
bool
rb_zjit_cref_may_search_class_p(const rb_cref_t *cref, VALUE klass)
{
    // Ancestors are per box, and the code may run in another box than the current one
    if (rb_box_available()) return true;

    for (const rb_cref_t *c = cref; c; c = CREF_NEXT(c)) {
        if (CREF_CLASS(c) == klass) return true;
    }
    VALUE cref_class = CREF_CLASS(cref);
    if (!RB_TYPE_P(cref_class, T_CLASS) && !RB_TYPE_P(cref_class, T_MODULE)) return true;
    if (rb_class_search_ancestor(cref_class, klass)) return true;
    // A module falls back to Object (rb_const_search())
    return RB_TYPE_P(cref_class, T_MODULE) && rb_class_search_ancestor(rb_cObject, klass);
}

void rb_zjit_handle_weak_references(void *objspace); // in Rust

static void
zjit_weak_references_handle(void *ptr, void *objspace)
{
    // If there are multiple Ractors, shareable weakref handling need to be skipped until global GC.
    if (!rb_gc_during_global_gc_p() && !rb_gc_single_objspace_p()) return;

    rb_zjit_handle_weak_references(objspace);
}

static const rb_data_type_t zjit_weak_references_type = {
    "ZJIT/weak_references",
    {NULL, NULL, NULL, NULL, zjit_weak_references_handle},
    0, 0, RUBY_TYPED_FREE_IMMEDIATELY | RUBY_TYPED_WB_PROTECTED
};

// Make the object that declares ZJIT's weak references to the GC. After marking, the GC calls
// rb_zjit_handle_weak_references() for it, which drops the references to dead objects.
VALUE
rb_zjit_weak_references_new(void)
{
    VALUE obj = TypedData_Wrap_Struct(0, &zjit_weak_references_type, NULL);
    rb_gc_declare_weak_references(obj);
    // The weakref values are all shareable, so this is okay.
    RB_OBJ_SET_SHAREABLE(obj);
    return obj;
}

// Interpreter jit_entry expects extra locals (past parameters + kw_bits) to be
// initialized to Qnil for GC/EP-escape safety. ZJIT unrolls this nil-fill up to
// a small cap to bound per-call-site code size without a runtime LIR loop.
#define ZJIT_MAX_DYNAMIC_PROC_EXTRA_LOCALS 8

extern bool rb_zjit_stats_p;
bool rb_zjit_iseq_compiled_p(const rb_iseq_t *iseq);

// Return `rb_proc_t *` if `recv` is a compiled lambda ISEQ whose `jit_entry`
// can be entered directly with caller arguments in caller order, else NULL.
const rb_proc_t *
rb_zjit_resolve_proc_iseq_dynamic(VALUE recv, const struct rb_call_data *cd)
{
    const rb_proc_t *proc = RTYPEDDATA_GET_DATA(recv);
    if (proc->header.type != block_type_iseq ||
        !proc->header.is_lambda ||
        proc->header.is_from_method ||
        proc->header.is_refined) {
        return NULL;
    }

    const rb_iseq_t *iseq = proc->captured.captured.code.iseq;
    const struct rb_iseq_constant_body *body = ISEQ_BODY(iseq);
    // NULL covers both uncompiled ISEQs and invalidated ones (rb_iseq_reset_jit_func() clears jit_entry).
    if (body->jit_entry == NULL) {
        return NULL;
    }
    // Under --zjit-stats, failed compilations install gen_compile_error_counter() into jit_entry.
    // It returns Qundef without materializing JIT frames, so JIT code must not call it directly.
    if (rb_zjit_stats_p && !rb_zjit_iseq_compiled_p(iseq)) {
        return NULL;
    }

    // has_kw with !has_rest && !has_kwrest also excludes forwardable,
    // accepts_no_kwarg, and ruby2_keywords.
    struct rb_iseq_param_flags flags = iseq_param_flags(body);
    if (!flags.has_kw ||
        flags.has_opt ||
        flags.has_rest ||
        flags.has_post ||
        flags.has_block ||
        flags.has_kwrest) {
        return NULL;
    }

    const struct rb_callinfo *ci = cd->ci;
    const struct rb_callinfo_kwarg *kwarg = vm_ci_kwarg(ci);
    int caller_kw_count = kwarg->keyword_len;
    // vm_ci_argc includes both positional arguments and keyword values.
    int caller_lead_num = (int)vm_ci_argc(ci) - caller_kw_count;
    // Require exact positional and keyword counts so no default-value setup or ArgumentError is needed.
    if (caller_lead_num != iseq_param_lead_num(body) ||
        caller_kw_count != iseq_param_kw_num(body)) {
        return NULL;
    }

    // +1 for the hidden kw_bits local; extra locals beyond the unroll limit fall back.
    int param_size = caller_lead_num + caller_kw_count + 1;
    if (body->local_table_size > (unsigned int)(param_size + ZJIT_MAX_DYNAMIC_PROC_EXTRA_LOCALS)) {
        return NULL;
    }

    // Require caller keywords to match callee's table in exact order so codegen can
    // copy arguments directly without reordering (permuted keywords fall back).
    const ID *callee_table = iseq_param_keyword_table(body);
    for (int i = 0; i < caller_kw_count; i++) {
        VALUE sym = kwarg->keywords[i];
        if (!STATIC_SYM_P(sym)) {
            return NULL;
        }
        ID caller_id = (ID)(sym >> RUBY_SPECIAL_SHIFT);
        RUBY_ASSERT(caller_id == SYM2ID(sym));
        if (caller_id != callee_table[i]) {
            return NULL;
        }
    }
    return proc;
}

VALUE rb_nil_to_s(VALUE obj);
VALUE rb_true_to_s(VALUE obj);
VALUE rb_false_to_s(VALUE obj);
VALUE rb_int_to_s(int argc, VALUE *argv, VALUE x);
VALUE rb_fix_to_s(VALUE x);
VALUE rb_mod_to_s(VALUE klass);

// Primitives used by zjit.rb. Don't put other functions below, which wouldn't use them.
VALUE rb_zjit_enable(rb_execution_context_t *ec, VALUE self);
VALUE rb_zjit_assert_compiles(rb_execution_context_t *ec, VALUE self);
VALUE rb_zjit_stats(rb_execution_context_t *ec, VALUE self, VALUE target_key);
VALUE rb_zjit_reset_stats_bang(rb_execution_context_t *ec, VALUE self);
VALUE rb_zjit_stats_enabled_p(rb_execution_context_t *ec, VALUE self);
VALUE rb_zjit_print_stats_p(rb_execution_context_t *ec, VALUE self);
VALUE rb_zjit_get_stats_file_path_p(rb_execution_context_t *ec, VALUE self);
VALUE rb_zjit_trace_exit_locations_enabled_p(rb_execution_context_t *ec, VALUE self);
VALUE rb_zjit_get_exit_locations(rb_execution_context_t *ec, VALUE self);

// Preprocessed zjit.rb generated during build
#include "zjit.rbinc"
