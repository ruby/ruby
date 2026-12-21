#include "ruby/ruby.h"
#include "ruby/debug.h"
#include "ruby/atomic.h"
#include "ruby/ractor.h"

VALUE tp_mBug;

struct tracepoint_track {
    size_t newobj_count;
    size_t free_count;
    size_t gc_start_count;
    size_t gc_end_mark_count;
    size_t gc_end_sweep_count;
    size_t objects_count;
    VALUE objects[10];
};

#define objects_max (sizeof(((struct tracepoint_track *)NULL)->objects)/sizeof(VALUE))

static void
tracepoint_track_objspace_events_i(VALUE tpval, void *data)
{
    rb_trace_arg_t *tparg = rb_tracearg_from_tracepoint(tpval);
    struct tracepoint_track *track = data;

    switch (rb_tracearg_event_flag(tparg)) {
      case RUBY_INTERNAL_EVENT_NEWOBJ:
        {
            VALUE obj = rb_tracearg_object(tparg);
            if (track->objects_count < objects_max)
                track->objects[track->objects_count++] = obj;
            track->newobj_count++;
            break;
        }
      case RUBY_INTERNAL_EVENT_FREEOBJ:
        {
            track->free_count++;
            break;
        }
      case RUBY_INTERNAL_EVENT_GC_START:
        {
            track->gc_start_count++;
            break;
        }
      case RUBY_INTERNAL_EVENT_GC_END_MARK:
        {
            track->gc_end_mark_count++;
            break;
        }
      case RUBY_INTERNAL_EVENT_GC_END_SWEEP:
        {
            track->gc_end_sweep_count++;
            break;
        }
      default:
        rb_raise(rb_eRuntimeError, "unknown event");
    }
}

static VALUE
tracepoint_track_objspace_events(VALUE self)
{
    struct tracepoint_track track = {0, 0, 0, 0, 0,};
    VALUE tpval = rb_tracepoint_new(0, RUBY_INTERNAL_EVENT_NEWOBJ | RUBY_INTERNAL_EVENT_FREEOBJ |
                                    RUBY_INTERNAL_EVENT_GC_START | RUBY_INTERNAL_EVENT_GC_END_MARK |
                                    RUBY_INTERNAL_EVENT_GC_END_SWEEP,
                                    tracepoint_track_objspace_events_i, &track);
    VALUE result = rb_ary_new();

    rb_tracepoint_enable(tpval);
    rb_ensure(rb_yield, Qundef, rb_tracepoint_disable, tpval);

    rb_ary_push(result, SIZET2NUM(track.newobj_count));
    rb_ary_push(result, SIZET2NUM(track.free_count));
    rb_ary_push(result, SIZET2NUM(track.gc_start_count));
    rb_ary_push(result, SIZET2NUM(track.gc_end_mark_count));
    rb_ary_push(result, SIZET2NUM(track.gc_end_sweep_count));
    rb_ary_cat(result, track.objects, track.objects_count);

    return result;
}

static rb_atomic_t gc_enter_count, gc_exit_count;

static void
tracepoint_count_gc_enter_exit_i(VALUE tpval, void *data)
{
    rb_trace_arg_t *tparg = rb_tracearg_from_tracepoint(tpval);
    /* Can run on other Ractors' threads, for their GCs */
    if (rb_tracearg_event_flag(tparg) == RUBY_INTERNAL_EVENT_GC_ENTER) {
        RUBY_ATOMIC_INC(gc_enter_count);
    }
    else {
        RUBY_ATOMIC_INC(gc_exit_count);
    }
}

static VALUE
tracepoint_count_gc_enter_exit(VALUE self)
{
    VALUE tpval = rb_tracepoint_new(0, RUBY_INTERNAL_EVENT_GC_ENTER | RUBY_INTERNAL_EVENT_GC_EXIT,
                                    tracepoint_count_gc_enter_exit_i, NULL);
    RUBY_ATOMIC_SET(gc_enter_count, 0);
    RUBY_ATOMIC_SET(gc_exit_count, 0);

    rb_tracepoint_enable(tpval);
    rb_ensure(rb_yield, Qundef, rb_tracepoint_disable, tpval);

    return rb_assoc_new(UINT2NUM(RUBY_ATOMIC_LOAD(gc_enter_count)), UINT2NUM(RUBY_ATOMIC_LOAD(gc_exit_count)));
}

static rb_atomic_t self_disabled_count;
static rb_ractor_local_key_t enabling_ractor_key;

static void
tracepoint_disable_self_i(VALUE tpval, void *data)
{
    /* Runs inside the GC, possibly of another Ractor */
    rb_tracepoint_disable(tpval);
    if (!rb_ractor_local_storage_ptr(enabling_ractor_key)) {
        RUBY_ATOMIC_INC(self_disabled_count);
    }
}

/* Enable a GC_ENTER/GC_EXIT TracePoint which disables itself from its callback,
 * counted only when that happens in another Ractor than the enabling one */
static VALUE
tracepoint_enable_self_disabling_gc_hook(VALUE self)
{
    VALUE tpval = rb_tracepoint_new(0, RUBY_INTERNAL_EVENT_GC_ENTER | RUBY_INTERNAL_EVENT_GC_EXIT,
                                    tracepoint_disable_self_i, NULL);
    rb_ractor_local_storage_ptr_set(enabling_ractor_key, (void *)1);
    rb_tracepoint_enable(tpval);
    return tpval;
}

static VALUE
tracepoint_self_disabled_count(VALUE self)
{
    return UINT2NUM(RUBY_ATOMIC_LOAD(self_disabled_count));
}

static VALUE
tracepoint_specify_normal_and_internal_events(VALUE self)
{
    VALUE tpval = rb_tracepoint_new(0, RUBY_INTERNAL_EVENT_NEWOBJ | RUBY_EVENT_CALL, 0, 0);
    rb_tracepoint_enable(tpval);
    return Qnil; /* should not be reached */
}

void Init_gc_hook(VALUE);

void
Init_tracepoint(void)
{
    tp_mBug = rb_define_module("Bug"); // GC root
    enabling_ractor_key = rb_ractor_local_storage_ptr_newkey(NULL);
    Init_gc_hook(tp_mBug);
    rb_define_module_function(tp_mBug, "tracepoint_track_objspace_events", tracepoint_track_objspace_events, 0);
    rb_define_module_function(tp_mBug, "tracepoint_count_gc_enter_exit", tracepoint_count_gc_enter_exit, 0);
    rb_define_module_function(tp_mBug, "tracepoint_enable_self_disabling_gc_hook", tracepoint_enable_self_disabling_gc_hook, 0);
    rb_define_module_function(tp_mBug, "tracepoint_self_disabled_count", tracepoint_self_disabled_count, 0);
    rb_define_module_function(tp_mBug, "tracepoint_specify_normal_and_internal_events", tracepoint_specify_normal_and_internal_events, 0);
}
