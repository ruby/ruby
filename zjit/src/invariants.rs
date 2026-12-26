//! Code invalidation and patching for speculative optimizations.

use std::{collections::{HashMap, HashSet}, ffi::c_void, mem, ptr::NonNull};

use crate::{asm::CodeBlock, backend::lir::{Assembler, asm_comment}, cruby::{ID, IseqPtr, RedefinitionFlag, VALUE, iseq_name, rb_callable_method_entry_t, rb_gc_location, rb_jit_class_set_singleton_class_tracked, ruby_basic_operators, src_loc, with_vm_lock_lazy_barrier}, hir::Invariant, options::debug, state::{ZJITState, zjit_enabled_p, trace_invalidation}, virtualmem::CodePtr};
use crate::payload::{IseqStatus, IseqVersionRef, get_iseq_payload_ptr, get_or_create_iseq_payload, payload_ptr_as_mut};
use crate::codegen::{invalidate_compiled_version, invalidate_iseq_version};
use crate::cruby::{rb_iseq_reset_jit_func, rb_jit_iseq_ep_escape_recorded_p, rb_jit_iseq_mark_ep_escape_recorded, ruby_box_enabled};
use crate::cruby::{rb_const_path_t, const_path_ids, const_path_absolute_p};
use crate::stats::{Counter, incr_counter, incr_counter_by, with_time_stat};
use crate::stats::Counter::invalidation_time_ns;
use crate::cast::IntoU64;
use crate::cruby::{Qfalse, rb_cref_t, rb_gc_handle_weak_references_alive_p, rb_get_iseq_body_local_iseq, rb_zjit_cref_may_search_class_p};
use crate::gc::remove_gc_offsets;

/// Write a jump to the side exit at each patch point taken by the caller
/// for the assumption being invalidated.
///
/// Entries for other assumptions stay in place. Sharing can make those
/// entries redundant once their address has been patched. This is a known
/// metadata leak: removing them would require scanning the invariant tables
/// because they are keyed by assumption, not by patch address. If another
/// assumption is invalidated later, rewriting the jump is idempotent: shared
/// patch points have the same address and side exit.
macro_rules! compile_patch_points {
    ($lock:expr, $cb:expr, $patch_points:expr, $cause:ident, $($comment_args:tt)*) => {
        debug_assert!($lock.has_barrier());
        trace_invalidation($lock, || format!($($comment_args)*), || with_time_stat(invalidation_time_ns, || {
            for patch_point in $patch_points {
                let written_range = $cb.with_write_ptr(patch_point.patch_point_ptr, |cb| {
                    let mut asm = Assembler::new();
                    asm.new_block_without_id("invalidation");
                    asm_comment!(asm, $($comment_args)*);
                    asm.jmp(patch_point.side_exit_ptr.into());
                    asm.compile(cb).expect("can write existing code");
                });
                // Stop marking GC offsets corrupted by the jump instruction
                remove_gc_offsets(patch_point.version, &written_range);

                let mut version = patch_point.version;
                let iseq = unsafe { version.as_ref() }.iseq;
                if !iseq.is_null() {
                    if invalidate_iseq_version($cb, iseq, &mut version) {
                        incr_counter!(invalidation_count);
                        if let Some(counter) = invalidation_counter!($cause) {
                            incr_counter_by(counter, 1);
                        }
                    }
                    // Remember NoSingletonClass busts on the payload
                    if is_no_singleton_class!($cause) {
                        let payload = get_or_create_iseq_payload(iseq);
                        payload.was_invalidated_for_singleton_class_creation = true;
                    }
                }
            }
        }));
    };
}

macro_rules! is_no_singleton_class {
    (NoSingletonClass) => { true };
    ($_:ident) => { false };
}

/// The counter for ISEQ versions invalidated by a specific cause, in addition to invalidation_count
macro_rules! invalidation_counter {
    (Const) => { Some(Counter::constant_invalidation_count) };
    (CME) => { Some(Counter::method_invalidation_count) };
    ($_:ident) => { None };
}

/// When a PatchPoint is invalidated, it generates a jump instruction from `from` to `to`.
#[derive(Debug, Eq, Hash, PartialEq)]
struct PatchPoint {
    /// Code pointer to be invalidated
    patch_point_ptr: CodePtr,
    /// Code pointer to a side exit
    side_exit_ptr: CodePtr,
    /// ISEQ version to be invalidated
    version: IseqVersionRef,
}

impl PatchPoint {
    /// PatchPointer constructor
    fn new(patch_point_ptr: CodePtr, side_exit_ptr: CodePtr, version: IseqVersionRef) -> PatchPoint {
        Self {
            patch_point_ptr,
            side_exit_ptr,
            version,
        }
    }
}

/// A patch point for a folded constant path (`Invariant::StableConstantNames`)
#[derive(Debug, Eq, Hash, PartialEq)]
struct ConstantPatchPoint {
    patch_point: PatchPoint,
    /// The lexical scope of the path if the constant is its first segment (`Foo` in `Foo::Bar`).
    /// It's a weak reference, which [`Invariants::handle_weak_references`] drops when the cref dies.
    cref: Option<NonNull<rb_cref_t>>,
    /// Whether `cref` has kept this patch point on a change to the constant
    kept: bool,
}

impl ConstantPatchPoint {
    /// Return true if a change to the constant in `klass` can't change what the path resolves to
    fn survives_change_in(&self, klass: VALUE) -> bool {
        debug_assert_ne!(klass, Qfalse, "klass should be known");
        let Some(cref) = self.cref else { return false };
        !unsafe { rb_zjit_cref_may_search_class_p(cref.as_ptr(), klass) }
    }
}

/// Used to track all of the various block references that contain assumptions
/// about the state of the virtual machine.
#[derive(Default)]
pub struct Invariants {
    /// Map from ISEQ that's assumed to not escape EP to a set of patch points
    no_ep_escape_iseq_patch_points: HashMap<IseqPtr, HashSet<PatchPoint>>,

    /// Map from a class and its associated basic operator to a set of patch points
    bop_patch_points: HashMap<(RedefinitionFlag, ruby_basic_operators), HashSet<PatchPoint>>,

    /// Map from CME to patch points that assume the method hasn't been redefined
    cme_patch_points: HashMap<*const rb_callable_method_entry_t, HashSet<PatchPoint>>,

    /// Map from constant ID to patch points that assume the constant hasn't been redefined
    constant_state_patch_points: HashMap<ID, HashSet<ConstantPatchPoint>>,

    /// Map from ISEQ to the lexical scope (`rb_cref_t`) of its frames, recorded at the first compile
    /// trigger. It's not used once the ISEQ is bound to a cref again (`rb_zjit_iseq_cref_rebound_p()`).
    /// It's a weak reference, which [`Invariants::handle_weak_references`] drops when the cref dies.
    iseq_crefs: HashMap<IseqPtr, NonNull<rb_cref_t>>,

    /// Set of patch points that assume that the TracePoint is not enabled
    no_trace_point_patch_points: HashSet<PatchPoint>,

    /// Set of patch points that assume no NEWOBJ internal event hook is active
    no_newobj_hook_patch_points: HashSet<PatchPoint>,

    /// Set of patch points that assume that the interpreter is running with only one ractor
    single_ractor_patch_points: HashSet<PatchPoint>,

    /// Map from a class to a set of patch points that assume objects of the class
    /// will have no singleton class.
    no_singleton_class_patch_points: HashMap<VALUE, HashSet<PatchPoint>>,

    /// Set of patch points that assume only the root box is active
    root_box_patch_points: HashSet<PatchPoint>,

    /// Whether a non-root box has ever been created
    non_root_box_created: bool,
}

impl Invariants {
    pub fn new() -> Self {
        // Main-box creation predates ZJIT enabling, so its invalidation callback records nothing.
        Self { non_root_box_created: unsafe { ruby_box_enabled }, ..Self::default() }
    }

    /// Update object references in Invariants
    pub fn update_references(&mut self) {
        self.update_no_ep_escape_iseq_patch_points();
        self.update_cme_patch_points();
        self.update_no_singleton_class_patch_points();
        self.update_constant_state_patch_points();
        self.update_iseq_crefs();
    }

    /// Forget an ISEQ when freeing it. We need to because a) if the address is reused, we'd be
    /// tracking the wrong object b) dead VALUEs in the table can means we risk passing invalid
    /// VALUEs to `rb_gc_location()`.
    pub fn forget_iseq(&mut self, iseq: IseqPtr) {
        // Why not patch the patch points? If the ISEQ is dead then the GC also proved that all
        // generated code referencing the ISEQ are unreachable. We mark the ISEQs baked into
        // generated code.
        self.no_ep_escape_iseq_patch_points.remove(&iseq);
        self.iseq_crefs.remove(&iseq);
    }

    /// Record the lexical scope of `iseq` if it's not known yet
    pub fn record_iseq_cref(&mut self, iseq: IseqPtr, cref: NonNull<rb_cref_t>) {
        self.iseq_crefs.entry(iseq).or_insert_with(|| {
            // Like a WeakMap, remember the object so that a minor GC calls handle_weak_references() too
            ZJITState::get_weak_references().write_barrier(cref.into());
            cref
        });
    }

    /// Return the lexical scope recorded for `iseq`, if any
    pub fn iseq_cref(&self, iseq: IseqPtr) -> Option<NonNull<rb_cref_t>> {
        self.iseq_crefs.get(&iseq).copied()
    }

    /// Forget a CME when freeing it. See [Self::forget_iseq] for reasoning.
    pub fn forget_cme(&mut self, cme: *const rb_callable_method_entry_t) {
        self.cme_patch_points.remove(&cme);
    }

    /// Forget a class when freeing it. See [Self::forget_iseq] for reasoning.
    pub fn forget_klass(&mut self, klass: VALUE) {
        self.no_singleton_class_patch_points.remove(&klass);
    }

    /// Update ISEQ references in Invariants::no_ep_escape_iseq_patch_points
    fn update_no_ep_escape_iseq_patch_points(&mut self) {
        let updated = std::mem::take(&mut self.no_ep_escape_iseq_patch_points)
            .into_iter()
            .map(|(iseq, patch_points)| {
                let new_iseq = unsafe { rb_gc_location(iseq.into()) };
                (new_iseq.as_iseq(), patch_points)
            })
            .collect();
        self.no_ep_escape_iseq_patch_points = updated;
    }

    fn update_cme_patch_points(&mut self) {
        let updated_cme_patch_points = std::mem::take(&mut self.cme_patch_points)
            .into_iter()
            .map(|(cme, patch_points)| {
                let new_cme = unsafe { rb_gc_location(cme.into()) };
                (new_cme.as_cme(), patch_points)
            })
            .collect();
        self.cme_patch_points = updated_cme_patch_points;
    }

    fn update_no_singleton_class_patch_points(&mut self) {
        let updated_no_singleton_class_patch_points = std::mem::take(&mut self.no_singleton_class_patch_points)
            .into_iter()
            .map(|(klass, patch_points)| {
                let new_klass = unsafe { rb_gc_location(klass) };
                (new_klass, patch_points)
            })
            .collect();
        self.no_singleton_class_patch_points = updated_no_singleton_class_patch_points;
    }

    /// Update crefs in Invariants::constant_state_patch_points. They are all alive since
    /// handle_weak_references() has dropped the dead ones after marking.
    fn update_constant_state_patch_points(&mut self) {
        for patch_points in self.constant_state_patch_points.values_mut() {
            *patch_points = mem::take(patch_points).into_iter().map(|patch_point| {
                let cref = patch_point.cref.and_then(|cref| NonNull::new(unsafe { rb_gc_location(cref.into()) }.as_mut_ptr()));
                ConstantPatchPoint { cref, ..patch_point }
            }).collect();
        }
    }

    /// Update ISEQs and crefs in Invariants::iseq_crefs. See update_constant_state_patch_points().
    fn update_iseq_crefs(&mut self) {
        self.iseq_crefs = mem::take(&mut self.iseq_crefs).into_iter().filter_map(|(iseq, cref)| {
            let new_iseq = unsafe { rb_gc_location(iseq.into()) }.as_iseq();
            let new_cref = NonNull::new(unsafe { rb_gc_location(cref.into()) }.as_mut_ptr())?;
            Some((new_iseq, new_cref))
        }).collect();
    }

    /// Drop the crefs in Invariants::iseq_crefs and Invariants::constant_state_patch_points that the
    /// GC is going to free. A patch point without a cref is invalidated on any change to the constant.
    pub fn handle_weak_references(&mut self, objspace: *mut c_void) {
        self.iseq_crefs.retain(|_, cref| unsafe { rb_gc_handle_weak_references_alive_p(objspace, (*cref).into()) });
        let dead = |patch_point: &ConstantPatchPoint| {
            patch_point.cref.is_some_and(|cref| !unsafe { rb_gc_handle_weak_references_alive_p(objspace, cref.into()) })
        };
        for patch_points in self.constant_state_patch_points.values_mut() {
            if patch_points.iter().any(dead) {
                *patch_points = mem::take(patch_points).into_iter().map(|patch_point| {
                    if dead(&patch_point) { ConstantPatchPoint { cref: None, ..patch_point } } else { patch_point }
                }).collect();
            }
        }
    }
}

/// Called when a basic operator is redefined. Note that all the blocks assuming
/// the stability of different operators are invalidated together and we don't
/// do fine-grained tracking.
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_bop_redefined(klass: RedefinitionFlag, bop: ruby_basic_operators) {
    // If ZJIT isn't enabled, do nothing
    if !zjit_enabled_p() {
        return;
    }

    with_vm_lock_lazy_barrier(src_loc!(), |lock| {
        if !ZJITState::get_invariants().bop_patch_points.contains_key(&(klass, bop)) {
            return;
        }
        lock.barrier();
        let invariants = ZJITState::get_invariants();
        if let Some(patch_points) = invariants.bop_patch_points.remove(&(klass, bop)) {
            let cb = ZJITState::get_code_block();
            let bop = Invariant::BOPRedefined { klass, bop };
            debug!("BOP is redefined: {}", bop);

            // Invalidate all patch points for this BOP
            compile_patch_points!(lock, cb, patch_points, BOP, "BOP is redefined: {}", bop);

            cb.mark_all_executable();
        }
    });
}

/// Invalidate blocks for a given ISEQ that assumes environment pointer is
/// equal to base pointer.
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_invalidate_no_ep_escape(iseq: IseqPtr) {
    with_vm_lock_lazy_barrier(src_loc!(), |lock| {
        if unsafe { rb_jit_iseq_ep_escape_recorded_p(iseq) } {
            return;
        }
        lock.barrier();
        // Remember that this ISEQ may escape EP
        unsafe { rb_jit_iseq_mark_ep_escape_recorded(iseq) };
        let invariants = ZJITState::get_invariants();

        // If the ISEQ has been compiled assuming it doesn't escape EP, invalidate the JIT code.
        if let Some(patch_points) = invariants.no_ep_escape_iseq_patch_points.remove(&iseq) {
            debug!("EP is escaped: {}", iseq_name(iseq));

            // Collect the versions that contain these patch points before the macro
            // consumes them. A NoEPEscape(iseq) patch point may live in another
            // ISEQ's version when `iseq` was inlined into a caller.
            let mut patched_versions: Vec<IseqVersionRef> = patch_points.iter().map(|patch_point| patch_point.version).collect();

            // Invalidate the patch points for this ISEQ
            let cb = ZJITState::get_code_block();
            compile_patch_points!(lock, cb, patch_points, EP, "EP is escaped: {}", iseq_name(iseq));

            // Also invalidate every version that contains one of the patched points,
            // and this ISEQ's latest version, so that no new call runs the patched code.
            // NoEPEscape PatchPoint side exits use without_locals() and don't save
            // locals to the frame. If a PatchPoint fires on a later call (where EP
            // hasn't escaped), the interpreter would read stale locals (e.g., nil
            // instead of [] for keyword defaults).
            //
            // We can't rely on the invalidate_iseq_version() calls made by
            // compile_patch_points! because it skips when at MAX_ISEQ_VERSIONS
            // (to prevent unbounded recompilation). Instead, directly mark the
            // versions as invalidated, reset jit_func, and re-stub incoming
            // JIT-to-JIT calls so the interpreter takes over permanently.
            let payload = get_or_create_iseq_payload(iseq);
            patched_versions.extend(payload.versions.last());
            for mut version in patched_versions {
                use crate::payload::IseqStatus;
                let owner_iseq = unsafe { version.as_ref() }.iseq;
                if owner_iseq.is_null() {
                    continue;
                }
                if unsafe { version.as_ref() }.status != IseqStatus::Invalidated {
                    unsafe { version.as_mut() }.status = IseqStatus::Invalidated;
                    unsafe { rb_iseq_reset_jit_func(owner_iseq) };

                    // Re-stub incoming JIT-to-JIT calls. Resetting jit_func is not
                    // enough: SendDirect callers jump straight into the invalidated
                    // code, whose NoEPEscape patch points now side-exit with
                    // without_locals() frame states. A frame entered through a
                    // JIT-to-JIT call does not write locals to the stack, so resuming
                    // the interpreter through such an exit would read garbage locals.
                    for incoming in unsafe { version.as_ref() }.incoming.iter() {
                        if let Err(err) = crate::codegen::gen_iseq_call(cb, incoming) {
                            debug!("{err:?}: gen_iseq_call failed during EP escape invalidation: {}", iseq_name(owner_iseq));
                        }
                    }
                }
            }

            cb.mark_all_executable();
        }
    });
}

/// Track that JIT code for a ISEQ will assume that base pointer is equal to environment pointer.
pub fn track_no_ep_escape_assumption(
    iseq: IseqPtr,
    patch_point_ptr: CodePtr,
    side_exit_ptr: CodePtr,
    version: IseqVersionRef,
) {
    let invariants = ZJITState::get_invariants();
    invariants.no_ep_escape_iseq_patch_points.entry(iseq).or_default().insert(PatchPoint::new(
        patch_point_ptr,
        side_exit_ptr,
        version,
    ));
}

/// Returns true if a given ISEQ has previously escaped environment pointer.
pub fn iseq_seen_ep_escape(iseq: IseqPtr) -> bool {
    unsafe { rb_jit_iseq_ep_escape_recorded_p(iseq) }
}

/// Track a patch point for a basic operator in a given class.
pub fn track_bop_assumption(
    klass: RedefinitionFlag,
    bop: ruby_basic_operators,
    patch_point_ptr: CodePtr,
    side_exit_ptr: CodePtr,
    version: IseqVersionRef,
) {
    let invariants = ZJITState::get_invariants();
    invariants.bop_patch_points.entry((klass, bop)).or_default().insert(PatchPoint::new(
        patch_point_ptr,
        side_exit_ptr,
        version,
    ));
}

/// Track a patch point for a callable method entry (CME).
pub fn track_cme_assumption(
    cme: *const rb_callable_method_entry_t,
    patch_point_ptr: CodePtr,
    side_exit_ptr: CodePtr,
    version: IseqVersionRef,
) {
    let invariants = ZJITState::get_invariants();
    invariants.cme_patch_points.entry(cme).or_default().insert(PatchPoint::new(
        patch_point_ptr,
        side_exit_ptr,
        version,
    ));
}

/// Track a patch point for each constant name in a constant path assumption.
pub fn track_stable_constant_names_assumption(
    const_path: rb_const_path_t,
    cref: Option<NonNull<rb_cref_t>>,
    patch_point_ptr: CodePtr,
    side_exit_ptr: CodePtr,
    version: IseqVersionRef,
) {
    let invariants = ZJITState::get_invariants();

    // Only the first segment of a relative path (`Foo` in `Foo::Bar`) is looked up in the lexical
    // scope `cref`. An absolute path (`::Foo`) starts at Object, and the other segments are looked up
    // in what the previous one resolved to, so track them without `cref` to invalidate on any change.
    let absolute = const_path_absolute_p(const_path);
    for (idx, id) in const_path_ids(const_path).enumerate() {
        let cref = if idx == 0 && !absolute { cref } else { None };
        if let Some(cref) = cref {
            // Like a WeakMap, remember the object so that a minor GC calls handle_weak_references() too
            ZJITState::get_weak_references().write_barrier(cref.into());
        }
        invariants.constant_state_patch_points.entry(id).or_default().insert(ConstantPatchPoint {
            patch_point: PatchPoint::new(patch_point_ptr, side_exit_ptr, version),
            cref,
            kept: false,
        });
    }
}

/// Track a patch point for objects of a given class will have no singleton class.
pub fn track_no_singleton_class_assumption(
    klass: VALUE,
    patch_point_ptr: CodePtr,
    side_exit_ptr: CodePtr,
    version: IseqVersionRef,
) {
    let invariants = ZJITState::get_invariants();
    // Compilation holds the VM barrier, which this flag requires
    unsafe { rb_jit_class_set_singleton_class_tracked(klass, true) };
    invariants.no_singleton_class_patch_points.entry(klass).or_default().insert(PatchPoint::new(
        patch_point_ptr,
        side_exit_ptr,
        version,
    ));
}

/// Called when a method is redefined. Invalidates all JIT code that depends on the CME.
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_cme_invalidate(cme: *const rb_callable_method_entry_t) {
    // If ZJIT isn't enabled, do nothing
    if !zjit_enabled_p() {
        return;
    }

    // Most invalidated CMEs have no ZJIT code depending on them, so only stop every Ractor
    // when there are patch points to invalidate.
    with_vm_lock_lazy_barrier(src_loc!(), |lock| {
        if !ZJITState::get_invariants().cme_patch_points.contains_key(&cme) {
            return;
        }
        lock.barrier();
        let invariants = ZJITState::get_invariants();
        // Get the CMD's jumps and remove the entry from the map as it has been invalidated
        if let Some(patch_points) = invariants.cme_patch_points.remove(&cme) {
            let cb = ZJITState::get_code_block();
            debug!("CME is invalidated: {:?}", cme);
            incr_counter!(invalidation_event_count_cme);

            // Invalidate all patch points for this CME
            compile_patch_points!(lock, cb, patch_points, CME, "CME is invalidated: {:?}", cme);

            cb.mark_all_executable();
        }
    });
}

/// Called when a constant is defined, removed, or changed in `klass` (Qfalse if unknown).
/// Invalidates JIT code that depends on the constant unless it can't see `klass`.
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_constant_state_changed(id: ID, klass: VALUE) {
    // If ZJIT isn't enabled, do nothing
    if !zjit_enabled_p() {
        return;
    }

    // Most constants that change have no ZJIT code depending on them,
    // so only stop every Ractor when there are patch points to invalidate.
    with_vm_lock_lazy_barrier(src_loc!(), |lock| {
        if !ZJITState::get_invariants().constant_state_patch_points.contains_key(&id) {
            return;
        }
        // Stop other Ractors before reading ancestors, which `include` changes without the VM lock.
        lock.barrier();
        let invariants = ZJITState::get_invariants();
        if let Some(patch_points) = invariants.constant_state_patch_points.remove(&id) {
            // Keep the patch points whose path can't be affected by `klass`, e.g. `Base` in
            // `module ActiveRecord` when `UserAgent::Browsers::Base` is defined.
            let klass_is_known = klass != Qfalse;
            let (kept, invalidated): (HashSet<_>, HashSet<_>) = patch_points.into_iter().partition(|patch_point| {
                klass_is_known && patch_point.survives_change_in(klass)
            });
            incr_counter_by(Counter::constant_invalidation_kept, kept.len().as_u64());
            if !kept.is_empty() {
                let kept = kept.into_iter().map(|patch_point| ConstantPatchPoint { kept: true, ..patch_point }).collect();
                invariants.constant_state_patch_points.insert(id, kept);
            }
            if invalidated.is_empty() {
                return;
            }

            let cb = ZJITState::get_code_block();
            debug!("Constant state changed: {id:?}: {}", id.contents_lossy());

            // Invalidate the other patch points for this constant ID
            let patch_points = invalidated.into_iter().map(|patch_point| patch_point.patch_point);
            compile_patch_points!(lock, cb, patch_points, Const, "Constant state changed: {id:?}: {}", id.contents_lossy());

            cb.mark_all_executable();
        }
    });
}

/// Invalidate any compiled version of `iseq` that assumed `self_is_heap_object`.
fn invalidate_self_is_heap_object(cb: &mut CodeBlock, iseq: IseqPtr) -> bool {
    let payload_ptr = get_iseq_payload_ptr(iseq);
    if payload_ptr.is_null() {
        return false;
    }
    let payload = payload_ptr_as_mut(payload_ptr);

    let mut invalidated = false;
    for version in &mut payload.versions {
        if matches!(unsafe { version.as_ref() }.status, IseqStatus::Compiled(_)) {
            invalidate_compiled_version(cb, iseq, version);
            invalidated = true;
        }
    }
    invalidated
}

/// Called when `iseq` is bound to a second cref (rb_zjit_iseq_cref_bound()). The crefs recorded for
/// it and for the blocks in it are not the lexical scope of all their frames anymore, so the patch
/// points with one of these crefs give up on it: invalidate the ones that the cref has kept on a
/// change, and let any change invalidate the others. A class body and the methods defined in it
/// share a cref, so this covers more patch points than the ones that came from `iseq`.
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_iseq_cref_rebound(iseq: IseqPtr, had_self_is_heap_object: bool) {
    // If ZJIT isn't enabled, do nothing
    if !zjit_enabled_p() {
        return;
    }

    with_vm_lock_lazy_barrier(src_loc!(), |lock| {
        incr_counter!(iseq_cref_rebound_count);
        let invariants = ZJITState::get_invariants();
        let crefs: HashSet<_> = invariants.iseq_crefs.iter()
            .filter(|&(&recorded_iseq, _)| unsafe { rb_get_iseq_body_local_iseq(recorded_iseq) } == iseq)
            .map(|(_, &cref)| cref)
            .collect();
        let needs_barrier = had_self_is_heap_object || invariants.constant_state_patch_points.values().flatten().any(|patch_point| {
            patch_point.kept && patch_point.cref.is_none_or(|cref| crefs.contains(&cref))
        });
        if needs_barrier {
            lock.barrier();
        }

        let invariants = ZJITState::get_invariants();
        let mut crefs = HashSet::new();
        invariants.iseq_crefs.retain(|&recorded_iseq, cref| {
            let rebound = unsafe { rb_get_iseq_body_local_iseq(recorded_iseq) } == iseq;
            if rebound {
                crefs.insert(*cref);
            }
            !rebound
        });

        // A kept patch point whose cref has died (handle_weak_references()) may have come from the
        // rebound ISEQ too, but without its cref there's no telling, so invalidate it as well.
        let mut invalidated = vec![];
        for patch_points in invariants.constant_state_patch_points.values_mut() {
            *patch_points = mem::take(patch_points).into_iter().filter_map(|patch_point| {
                let rebound = match patch_point.cref {
                    Some(cref) => crefs.contains(&cref),
                    None => patch_point.kept,
                };
                if !rebound {
                    Some(patch_point)
                } else if patch_point.kept {
                    invalidated.push(patch_point.patch_point);
                    None
                } else {
                    Some(ConstantPatchPoint { cref: None, ..patch_point })
                }
            }).collect();
        }
        if invalidated.is_empty() && !had_self_is_heap_object {
            return;
        }
        let cb = ZJITState::get_code_block();
        let self_invalidated = had_self_is_heap_object && invalidate_self_is_heap_object(cb, iseq);
        if invalidated.is_empty() && !self_invalidated {
            return;
        }

        if !invalidated.is_empty() {
            compile_patch_points!(lock, cb, invalidated, Const, "An ISEQ is bound to another cref");
        }

        cb.mark_all_executable();
    });
}

/// Track the JIT code that assumes that the interpreter is running with only one ractor
pub fn track_single_ractor_assumption(
    patch_point_ptr: CodePtr,
    side_exit_ptr: CodePtr,
    version: IseqVersionRef,
) {
    let invariants = ZJITState::get_invariants();
    invariants.single_ractor_patch_points.insert(PatchPoint::new(
        patch_point_ptr,
        side_exit_ptr,
        version,
    ));
}

/// Invalidate every block that assumes single-ractor mode. Called when Ruby
/// transitions from single-ractor to multi-ractor mode (i.e. a second ractor
/// is spawned).
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_invalidate_single_ractor() {
    // If ZJIT isn't enabled, do nothing
    if !zjit_enabled_p() {
        return;
    }

    with_vm_lock_lazy_barrier(src_loc!(), |lock| {
        if ZJITState::get_invariants().single_ractor_patch_points.is_empty() {
            return;
        }
        lock.barrier();
        let cb = ZJITState::get_code_block();
        let patch_points = mem::take(&mut ZJITState::get_invariants().single_ractor_patch_points);

        // Invalidate all patch points for single ractor mode
        compile_patch_points!(lock, cb, patch_points, Ractor, "Another ractor spawned, invalidating single ractor mode assumption");

        cb.mark_all_executable();
    });
}

pub fn track_no_trace_point_assumption(
    patch_point_ptr: CodePtr,
    side_exit_ptr: CodePtr,
    version: IseqVersionRef,
) {
    let invariants = ZJITState::get_invariants();
    invariants.no_trace_point_patch_points.insert(PatchPoint::new(
        patch_point_ptr,
        side_exit_ptr,
        version,
    ));
}

#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_tracing_invalidate_all() {
    use crate::payload::{get_or_create_iseq_payload, IseqStatus};
    use crate::cruby::for_each_iseq;

    if !zjit_enabled_p() {
        return;
    }

    // Stop other ractors since we are going to patch machine code.
    with_vm_lock_lazy_barrier(src_loc!(), |lock| {
        lock.barrier();
        debug!("Invalidating all ZJIT compiled code due to TracePoint");

        for_each_iseq(|iseq| {
            let payload = get_or_create_iseq_payload(iseq);

            if let Some(version) = payload.versions.last_mut() {
                unsafe { version.as_mut() }.status = IseqStatus::Invalidated;
            }
            unsafe { rb_iseq_reset_jit_func(iseq) };
        });

        let cb = ZJITState::get_code_block();
        let patch_points = mem::take(&mut ZJITState::get_invariants().no_trace_point_patch_points);

        compile_patch_points!(lock, cb, patch_points, TracePoint, "TracePoint is enabled, invalidating no TracePoint assumption");

        cb.mark_all_executable();
    });
}

/// Track the JIT code that assumes no NEWOBJ internal event hook is active
pub fn track_no_newobj_hook_assumption(
    patch_point_ptr: CodePtr,
    side_exit_ptr: CodePtr,
    version: IseqVersionRef,
) {
    let invariants = ZJITState::get_invariants();
    invariants.no_newobj_hook_patch_points.insert(PatchPoint::new(
        patch_point_ptr,
        side_exit_ptr,
        version,
    ));
}

/// Callback for when a NEWOBJ internal event hook is enabled. The inline
/// allocation fast path bypasses rb_newobj, so it never fires NEWOBJ; invalidate
/// every block that assumed no such hook was active so it falls back to the
/// interpreter, which fires the event.
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_invalidate_newobj_hook() {
    // If ZJIT isn't enabled, do nothing
    if !zjit_enabled_p() {
        return;
    }

    with_vm_lock_lazy_barrier(src_loc!(), |lock| {
        if ZJITState::get_invariants().no_newobj_hook_patch_points.is_empty() {
            return;
        }
        lock.barrier();
        let cb = ZJITState::get_code_block();
        let patch_points = mem::take(&mut ZJITState::get_invariants().no_newobj_hook_patch_points);

        // Invalidate all patch points for the no NEWOBJ hook assumption
        compile_patch_points!(lock, cb, patch_points, NewObjHook, "NEWOBJ hook enabled, invalidating no NEWOBJ hook assumption");

        cb.mark_all_executable();
    });
}

/// Track the JIT code that assumes only the root box is active
pub fn track_root_box_assumption(
    patch_point_ptr: CodePtr,
    side_exit_ptr: CodePtr,
    version: IseqVersionRef,
) {
    let invariants = ZJITState::get_invariants();
    invariants.root_box_patch_points.insert(PatchPoint::new(
        patch_point_ptr,
        side_exit_ptr,
        version,
    ));
}

/// Returns true if a non-root box has ever been created.
pub fn non_root_box_created() -> bool {
    ZJITState::get_invariants().non_root_box_created
}

/// Callback for when a non-root box is created. In that case we need to
/// invalidate every block that assumes root-box-only mode.
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_invalidate_root_box() {
    // If ZJIT isn't enabled, do nothing
    if !zjit_enabled_p() {
        return;
    }

    with_vm_lock_lazy_barrier(src_loc!(), |lock| {
        let invariants = ZJITState::get_invariants();
        invariants.non_root_box_created = true;
        if invariants.root_box_patch_points.is_empty() {
            return;
        }
        lock.barrier();
        let invariants = ZJITState::get_invariants();
        let cb = ZJITState::get_code_block();
        let patch_points = mem::take(&mut invariants.root_box_patch_points);

        // Invalidate all patch points for root box mode
        compile_patch_points!(lock, cb, patch_points, Box, "Non-root box created, invalidating root box assumption");

        cb.mark_all_executable();
    });
}

/// Returns true if JIT code assuming `klass` has no singleton class was invalidated
/// because one was created.
/// Singleton classes made before any such assumption aren't recorded.
/// This is used to avoid an invalidation loop where we repeatedly compile code
/// that assumes no singleton class, only to have it invalidated.
pub fn has_singleton_class_of(klass: VALUE) -> bool {
    ZJITState::get_invariants()
        .no_singleton_class_patch_points
        .get(&klass)
        .map_or(false, |patch_points| patch_points.is_empty())
}

#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_invalidate_no_singleton_class(klass: VALUE) {
    if !zjit_enabled_p() {
        return;
    }

    // Once a class's patch points are invalidated, its entry stays behind empty for
    // has_singleton_class_of(), so later singleton classes of it need no barrier.
    with_vm_lock_lazy_barrier(src_loc!(), |lock| {
        let needs_barrier = ZJITState::get_invariants().no_singleton_class_patch_points.get(&klass)
            .map_or(true, |patch_points| !patch_points.is_empty());
        if !needs_barrier {
            return;
        }
        lock.barrier();
        let invariants = ZJITState::get_invariants();
        match invariants.no_singleton_class_patch_points.get_mut(&klass) {
            Some(patch_points) => {
                // Invalidate existing patch points and let has_singleton_class_of()
                // return true when they are compiled again
                let patch_points = mem::take(patch_points);
                unsafe { rb_jit_class_set_singleton_class_tracked(klass, false) };
                if !patch_points.is_empty() {
                    let cb = ZJITState::get_code_block();
                    debug!("Singleton class created for {:?}", klass);
                    compile_patch_points!(lock, cb, patch_points, NoSingletonClass, "Singleton class created for {:?}", klass);
                    cb.mark_all_executable();
                }
            }
            None => {
                // Let has_singleton_class_of() return true for this class
                invariants.no_singleton_class_patch_points.insert(klass, HashSet::new());
                unsafe { rb_jit_class_set_singleton_class_tracked(klass, false) };
            }
        }
    });
}

#[cfg(test)]
mod tests {
    use crate::cruby::test_utils::eval;
    use super::has_singleton_class_of;

    #[test]
    fn test_has_singleton_class_of_for_untracked_class() {
        let klass = eval("
            class Untracked; end
            Untracked.new.singleton_class
            Untracked
        ");
        assert!(!has_singleton_class_of(klass));
    }
}
