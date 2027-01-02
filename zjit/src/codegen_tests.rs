#![cfg(test)]

use super::{gen_insn, JITState};
use crate::asm::CodeBlock;
use crate::backend::lir::Assembler;
use crate::cast::IntoUsize;
use crate::codegen::max_iseq_versions;
use crate::cruby::*;
use crate::hir::{Insn, iseq_to_hir};
use crate::options::{CallThreshold, disable_hir_opt, get_option, rb_zjit_prepare_options, set_call_threshold, set_exec_mem_bytes, set_inline_threshold, set_max_versions, set_mem_bytes, set_num_exits_until_invalidate};
use crate::payload::IseqVersion;
use crate::hir::tests::hir_build_tests::assert_contains_opcode;
use crate::payload::*;
use crate::stats::{Counter, counter_ptr};
use insta::assert_snapshot;

/// Run the Ruby fragment with the inliner enabled with the default inline
/// threshold for tests. Most inliner tests should use this. `with_inlining_threshold`
/// exists if you need to customize the inline threshold for a given test.
#[track_caller]
fn with_inlining<T>(ruby_fragment: impl FnMut() -> T) -> T {
    // 30 will compile common, smaller methods while not compiling the whole world.
    with_inlining_threshold(30, ruby_fragment)
}

/// Run the Ruby fragment with the inliner enabled with the given inline `threshold`.
#[track_caller]
fn with_inlining_threshold<T>(threshold: usize, mut ruby_fragment: impl FnMut() -> T) -> T {
    with_rubyvm(|| {
        let old_inline_threshold = get_option!(inline_threshold);
        let old_call_threshold = unsafe { crate::options::rb_zjit_call_threshold };

        set_inline_threshold(threshold);
        set_call_threshold(2);
        let result = ruby_fragment();
        set_call_threshold(old_call_threshold);
        set_inline_threshold(old_inline_threshold);

        result
    })
}

/// Like `assert_compiles`, but also asserts that the program inlined at least one method
/// while running. Inliner tests must call the entry method enough times to cross the call
/// threshold, otherwise the method is never compiled and the test code ends up running in
/// interpreter. Asserting on `inline_method_count` fails the test in that case.
#[track_caller]
fn assert_inlines(program: &str) -> String {
    ensure_rubyvm(); // ZJITState is not available until the VM is booted
    let counters = crate::state::ZJITState::get_counters();
    let inline_count_before = counters.inline_method_count;
    let result = assert_compiles(program);
    assert!(counters.inline_method_count > inline_count_before,
        "expected the program to inline at least one method, but inline_method_count did not increase");
    result
}

/// Like `assert_inlines`, but tolerates side exits. Use for inliner tests whose
/// inlined body legitimately exits at runtime, such as a `break` that unwinds out
/// of a literal block.
#[track_caller]
fn assert_inlines_allowing_exits(program: &str) -> String {
    ensure_rubyvm(); // ZJITState is not available until the VM is booted
    let counters = crate::state::ZJITState::get_counters();
    let inline_count_before = counters.inline_method_count;
    let result = assert_compiles_allowing_exits(program);
    assert!(counters.inline_method_count > inline_count_before,
        "expected the program to inline at least one method, but inline_method_count did not increase");
    result
}

/// Like `assert_compiles`, but also asserts that the program inlined at least one block
/// body into its yielding frame while running.
#[track_caller]
fn assert_inlines_block(program: &str) -> String {
    ensure_rubyvm(); // ZJITState is not available until the VM is booted
    let counters = crate::state::ZJITState::get_counters();
    let inline_count_before = counters.inline_block_count;
    let result = assert_compiles(program);
    assert!(counters.inline_block_count > inline_count_before,
        "expected the program to inline at least one block, but inline_block_count did not increase");
    result
}

/// Run `warmup`, which must compile at least one `throw` in an inlined block into a jump.
/// Then run `program` like `assert_compiles` and assert that it executes no `throw` instruction.
#[track_caller]
fn assert_inlines_throw(warmup: &str, program: &str) -> String {
    ensure_rubyvm(); // ZJITState is not available until the VM is booted
    let counters = crate::state::ZJITState::get_counters();
    let inline_throw_count_before = counters.inline_throw_count;
    eval(warmup);
    assert!(counters.inline_throw_count > inline_throw_count_before,
        "expected the warmup to compile a throw into a jump, but inline_throw_count did not increase");
    let throw_count_before = counters.throw_count;
    let result = assert_compiles(program);
    assert_eq!(counters.throw_count, throw_count_before, "Program executed a throw instruction");
    result
}

#[test]
fn test_breakpoint_hir_codegen() {
    rb_zjit_prepare_options();

    eval("def test_breakpoint_hir_codegen = nil");
    let iseq = crate::cruby::with_rubyvm(|| get_method_iseq("self", "test_breakpoint_hir_codegen"));
    unsafe { crate::cruby::rb_zjit_profile_disable(iseq) };
    let mut function = iseq_to_hir(iseq).unwrap();
    let breakpoint = function.push_insn(function.entries_block, Insn::BreakPoint);

    let mut jit = JITState::new(
        IseqVersion::new(iseq),
        function.num_insns(),
        function.num_blocks(),
        0,
        0,
    );
    let mut asm = Assembler::new();
    asm.new_block_without_id("test");
    let mut cb = CodeBlock::new_dummy();

    gen_insn(&mut cb, &mut jit, &mut asm, &function, breakpoint, &function.find(breakpoint)).unwrap();
    asm.compile_with_num_regs(&mut cb, 0);

    #[cfg(target_arch = "x86_64")]
    assert_eq!(cb.hexdump(), "cc");

    #[cfg(target_arch = "aarch64")]
    assert_eq!(cb.hexdump(), "00003ed4");
}

// The poison is only compiled in with runtime checks.
#[cfg(feature = "runtime_checks")]
#[test]
fn test_push_c_frame_poisons_pc_of_pushed_frame() {
    use super::{PC_POISON, PushFrameArgs, gen_push_frame};
    use crate::backend::lir::{self, CFP, Opnd};
    use crate::vm_frame::FrameLayout;

    rb_zjit_prepare_options();

    let mut asm = Assembler::new();
    asm.new_block_without_id("test");
    gen_push_frame(&mut asm, FrameLayout::for_cfunc(0), PushFrameArgs {
        recv: Qnil.into(),
        cme: std::ptr::null(),
        frame_type: VM_FRAME_MAGIC_CFUNC | VM_FRAME_FLAG_CFRAME | VM_ENV_FLAG_LOCAL,
        specval: VM_BLOCK_HANDLER_NONE.into(),
        write_block_code: false,
    });

    let poison = Opnd::const_ptr(PC_POISON.unwrap());
    let poisoned: Vec<Opnd> = asm.basic_blocks.iter()
        .flat_map(|block| block.insns.iter())
        .filter_map(|insn| match insn {
            lir::Insn::Mov { dest, src } | lir::Insn::Store { dest, src } if *src == poison => Some(*dest),
            _ => None,
        })
        .collect();

    // gen_push_frame() runs while the CFP register points at the caller's frame, so the new frame
    // is one control frame below the register. The caller's `cfp->pc` is at the register itself.
    let frame_size = i32::try_from(std::mem::size_of::<rb_control_frame_t>()).unwrap();
    let pc_offset = i32::try_from(std::mem::offset_of!(rb_control_frame_t, pc)).unwrap();
    assert_eq!(vec![Opnd::mem(64, CFP, pc_offset - frame_size)], poisoned);
}

#[test]
fn test_call_itself() {
    assert_snapshot!(inspect("
        def test = 42.itself
        test
        test
    "), @"42");
}

#[test]
fn test_nil() {
    assert_snapshot!(inspect("
        def test = nil
        test
        test
    "), @"nil");
}

#[test]
fn test_function_stub_profiles_before_compiling() {
    rb_zjit_prepare_options();
    set_inline_threshold(0);
    let num_profiles = get_option!(num_profiles);
    let call_threshold = CallThreshold::from(num_profiles) + 2;
    set_call_threshold(call_threshold);

    eval(&format!("
        class Integer
          def zjit_profile_stub_target = self + 1
        end

        def zjit_profile_stub_entry(run)
          1.zjit_profile_stub_target if run
        end

        i = 0
        while i < {call_threshold}
          zjit_profile_stub_entry(false)
          i += 1
        end
    "));

    let entry_iseq = get_method_iseq("self", "zjit_profile_stub_entry");
    let entry_payload = get_or_create_iseq_payload(entry_iseq);
    let entry_version = unsafe { entry_payload.versions.last().unwrap().as_ref() };
    assert_eq!(1, entry_version.outgoing.len(), "expected a JIT-to-JIT function stub");

    let target_iseq = get_method_iseq("1", "zjit_profile_stub_target");
    assert!(get_or_create_iseq_payload(target_iseq).versions.is_empty());

    // The first stub hit should interpret the callee without compiling it.
    assert_eq!(VALUE::fixnum_from_usize(2), eval("zjit_profile_stub_entry(true)"));
    assert!(get_or_create_iseq_payload(target_iseq).versions.is_empty());

    // That hit also enabled profiling instructions, so find `+` by looking for the profiling variant.
    let mut insn_idx = 0;
    let iseq_size = unsafe { get_iseq_encoded_size(target_iseq) };
    let plus_idx = loop {
        assert!(insn_idx < iseq_size, "target ISEQ is not profiling opt_plus");
        let opcode = iseq_opcode_at_idx(target_iseq, insn_idx);
        if opcode == YARVINSN_zjit_opt_plus {
            break insn_idx as usize;
        }
        insn_idx += insn_len(opcode as usize);
    };

    // Every remaining stub hit in the profiling window should interpret the callee
    // without compiling it.
    for _ in 1..num_profiles {
        assert_eq!(VALUE::fixnum_from_usize(2), eval("zjit_profile_stub_entry(true)"));
        assert!(get_or_create_iseq_payload(target_iseq).versions.is_empty());
    }

    // Verify that the interpreted executions populated the profile for `+`.
    assert_eq!(
        2,
        get_or_create_iseq_payload(target_iseq)
            .profile
            .get_operand_types(plus_idx)
            .unwrap()
            .len(),
    );

    // The following hit observes a completed profiling window and compiles.
    assert_eq!(VALUE::fixnum_from_usize(2), eval("zjit_profile_stub_entry(true)"));
    assert_eq!(1, get_or_create_iseq_payload(target_iseq).versions.len());
}

#[test]
fn test_function_stub_exit_with_optional_keyword_bits_and_block() {
    rb_zjit_prepare_options();
    set_inline_threshold(0);
    let num_profiles = get_option!(num_profiles);
    let call_threshold = CallThreshold::from(num_profiles) + 2;
    set_call_threshold(call_threshold);

    // With a known receiver, the caller can compile a direct call without profiling the callee
    // first. So, the first time the stub is hit it has to resume in the interpreter.
    eval(&format!(r#"
        def zjit_stub_fallback_kw_default = 2

        class Integer
          def zjit_stub_fallback_target(req, a = 10, b = 20, p1, p2, p3, p4, tail:, k: zjit_stub_fallback_kw_default, &blk)
            [req, a, b, p1, p2, p3, p4, tail, k, blk.call]
          end
        end

        def zjit_stub_fallback_entry(run)
          1.zjit_stub_fallback_target(1, 4, 5, 6, 7, tail: 9) {{ 3 }} if run
        end

        i = 0
        while i < {call_threshold}
          zjit_stub_fallback_entry(false)
          i += 1
        end
    "#));

    let entry_iseq = get_method_iseq("self", "zjit_stub_fallback_entry");
    let entry_payload = get_or_create_iseq_payload(entry_iseq);
    let entry_version = unsafe { entry_payload.versions.last().unwrap().as_ref() };
    assert_eq!(1, entry_version.outgoing.len(), "expected a JIT-to-JIT function stub");

    let target_iseq = get_method_iseq("1", "zjit_stub_fallback_target");
    assert!(get_or_create_iseq_payload(target_iseq).versions.is_empty());

    // The post-positionals and the required keyword have to be spilled past both omitted
    // positionals. With four post-positionals, the keyword bits and the block are passed on the
    // native stack on both x86_64 and arm64, so the stub has to read them from there.
    let call = "zjit_stub_fallback_entry(true)";
    let expected = "[1, 10, 20, 4, 5, 6, 7, 9, 2, 3]";
    assert_eq!(expected, inspect(call));
    assert!(get_or_create_iseq_payload(target_iseq).versions.is_empty());

    for _ in 0..num_profiles {
        assert_eq!(expected, inspect(call));
    }

    // A version is recorded for a failed compile too, so check that this one succeeded. Then
    // make the call once more so that it runs the compiled callee.
    let target_payload = get_or_create_iseq_payload(target_iseq);
    let target_version = unsafe { target_payload.versions.last().unwrap().as_ref() };
    assert!(matches!(target_version.status, IseqStatus::Compiled(_)));
    assert_eq!(expected, inspect(call));
}

#[test]
fn test_putobject() {
    assert_snapshot!(inspect("
        def test = 1
        test
        test
    "), @"1");
}

#[test]
fn test_recompile_exit_invalidates_on_first_exit() {
    set_call_threshold(2);
    set_num_exits_until_invalidate(1);
    eval("
        def recompile_on_first_exit(a, b) = a + b
        recompile_on_first_exit(1, 2)
        recompile_on_first_exit(1, 2)
    ");

    let iseq = get_method_iseq("self", "recompile_on_first_exit");
    let payload = get_or_create_iseq_payload(iseq);
    assert_eq!(1, payload.versions.len());
    assert!(!unsafe { payload.versions.last().unwrap().as_ref() }.is_invalidated());

    // With --zjit-num-exits-until-invalidate=1, the first recompile exit invalidates the version right
    // away, so subsequent calls re-profile every instruction in the interpreter before recompiling.
    eval("recompile_on_first_exit(1.5, 2.5)");
    let payload = get_or_create_iseq_payload(iseq);
    assert_eq!(1, payload.versions.len());
    assert!(unsafe { payload.versions.last().unwrap().as_ref() }.is_invalidated());
}

#[test]
fn test_recompile_exit_waits_for_exit_budget() {
    set_call_threshold(2);
    set_num_exits_until_invalidate(3);
    eval("
        def recompile_exit_budget(a, b) = a + b
        recompile_exit_budget(1, 2)
        recompile_exit_budget(1, 2)
    ");

    let iseq = get_method_iseq("self", "recompile_exit_budget");
    let payload = get_or_create_iseq_payload(iseq);
    assert_eq!(1, payload.versions.len());
    assert!(!unsafe { payload.versions.last().unwrap().as_ref() }.is_invalidated());

    // The first two recompile exits only decrement the budget. The compiled version keeps running.
    for _ in 0..2 {
        eval("recompile_exit_budget(1.5, 2.5)");
        let payload = get_or_create_iseq_payload(iseq);
        assert_eq!(1, payload.versions.len());
        assert!(!unsafe { payload.versions.last().unwrap().as_ref() }.is_invalidated());
    }

    // The third recompile exit exhausts the budget and invalidates the version.
    eval("recompile_exit_budget(1.5, 2.5)");
    let payload = get_or_create_iseq_payload(iseq);
    assert_eq!(1, payload.versions.len());
    assert!(unsafe { payload.versions.last().unwrap().as_ref() }.is_invalidated());
}

#[test]
fn test_recompile_exit_budget_follows_call_threshold() {
    set_call_threshold(40);
    eval("
        def recompile_exit_threshold(a, b) = a + b
        40.times { recompile_exit_threshold(1, 2) }
    ");

    let iseq = get_method_iseq("self", "recompile_exit_threshold");
    for _ in 0..39 {
        eval("recompile_exit_threshold(1.5, 2.5)");
        let payload = get_or_create_iseq_payload(iseq);
        assert_eq!(1, payload.versions.len());
        assert!(!unsafe { payload.versions.last().unwrap().as_ref() }.is_invalidated());
    }

    eval("recompile_exit_threshold(1.5, 2.5)");
    let payload = get_or_create_iseq_payload(iseq);
    assert_eq!(1, payload.versions.len());
    assert!(unsafe { payload.versions.last().unwrap().as_ref() }.is_invalidated());
}

#[test]
fn test_function_stub_reprofiles_after_invalidation() {
    rb_zjit_prepare_options();
    set_inline_threshold(0);
    set_num_exits_until_invalidate(1);
    let num_profiles = get_option!(num_profiles);
    let call_threshold = CallThreshold::from(num_profiles) + 2;
    set_call_threshold(call_threshold);

    eval(&format!("
        def stub_reprofile_target(n) = n + 1
        def stub_reprofile_entry(n) = stub_reprofile_target(n)

        i = 0
        while i < {call_threshold}
          stub_reprofile_entry(1)
          i += 1
        end
    "));

    let target_iseq = get_method_iseq("self", "stub_reprofile_target");
    let target_payload = get_or_create_iseq_payload(target_iseq);
    assert_eq!(1, target_payload.versions.len());
    assert!(!unsafe { target_payload.versions.last().unwrap().as_ref() }.is_invalidated());

    // The first Float argument misses the Fixnum guard in the callee, and the
    // recompile exit invalidates the callee right away, re-stubbing the
    // JIT-to-JIT call into it.
    assert_eq!(Qtrue, eval("stub_reprofile_entry(1.5) == 2.5"));
    let target_payload = get_or_create_iseq_payload(target_iseq);
    assert_eq!(1, target_payload.versions.len());
    assert!(unsafe { target_payload.versions.last().unwrap().as_ref() }.is_invalidated());

    // Every stub hit in the profiling window should interpret the invalidated
    // callee without recompiling it.
    for _ in 0..num_profiles {
        assert_eq!(Qtrue, eval("stub_reprofile_entry(1.5) == 2.5"));
        assert_eq!(1, get_or_create_iseq_payload(target_iseq).versions.len());
    }

    // The following hit observes a completed profiling window and recompiles.
    assert_eq!(Qtrue, eval("stub_reprofile_entry(1.5) == 2.5"));
    assert_eq!(2, get_or_create_iseq_payload(target_iseq).versions.len());
}

#[test]
fn test_dupstring() {
    eval(r##"
        def test = "#{""}"
        test
    "##);
    assert_contains_opcode("test", YARVINSN_dupstring);
    assert_snapshot!(assert_compiles(r##"test"##), @r#""""#);
}

#[test]
fn test_dupchilledstring() {
    eval(r#"
        def test = ""
        test
    "#);
    assert_contains_opcode("test", YARVINSN_dupchilledstring);
    assert_snapshot!(assert_compiles(r#"test"#), @r#""""#);
}

#[test]
fn test_leave_param() {
    assert_snapshot!(inspect("
        def test(n) = n
        test(5)
        test(5)
    "), @"5");
}

#[test]
fn test_getglobal_with_warning() {
    eval(r#"
        Warning[:deprecated] = true

        module Warning
          def warn(message)
            raise
          end
        end

        def test
          $=
        rescue
          "rescued"
        end
        $VERBOSE = true
        test
    "#);
    assert_contains_opcode("test", YARVINSN_getglobal);
    assert_snapshot!(assert_compiles_allowing_exits(r#"test"#), @r#""rescued""#);
}

#[test]
fn test_setglobal() {
    eval("
        def test
          $a = 1
          $a
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_setglobal);
    assert_snapshot!(assert_compiles("test"), @"1");
}

#[test]
fn test_string_intern() {
    eval(r#"
        def test
          :"foo#{123}"
        end
        test
    "#);
    assert_contains_opcode("test", YARVINSN_intern);
    assert_snapshot!(assert_compiles(r#"test"#), @":foo123");
}

#[test]
fn test_string_to_sym_invalid_encoding_unused() {
    eval(r#"
        def test(str)
          str.to_sym
          :converted
        end
    "#);
    assert_snapshot!(assert_compiles(r#"
        test("warmup")
        test("warmup")
        begin
          test("\xFF".force_encoding(Encoding::UTF_8))
        rescue EncodingError
          :encoding_error
        end
    "#), @":encoding_error");
}

#[test]
fn test_string_subclass_to_sym() {
    assert_snapshot!(assert_compiles(r#"
        class MyString < String; end
        def test(str) = str.to_sym
        value = MyString.new("key")
        test(value)
        test(value)
        [test(value), test(MyString.new("other"))]
    "#), @"[:key, :other]");
}

#[test]
fn test_string_subclass_to_sym_redefined() {
    assert_snapshot!(assert_compiles_allowing_exits(r#"
        class MyString < String; end
        def test(str) = str.to_sym
        value = MyString.new("key")
        test(value)
        test(value)
        original = test(value)
        MyString.class_eval { def to_sym = :overridden }
        [original, test(value)]
    "#), @"[:key, :overridden]");
}

#[test]
fn test_duphash() {
    eval("
        def test
          {a: 1}
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_duphash);
    assert_snapshot!(assert_compiles("test"), @"{a: 1}");
}

#[test]
fn test_pushtoarray() {
    eval("
        def test
          [*[], 1, 2, 3]
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_pushtoarray);
    assert_snapshot!(assert_compiles("test"), @"[1, 2, 3]");
}

#[test]
fn test_splatarray_new_array() {
    eval("
        def test a
          [*a, 3]
        end
        test [1, 2]
    ");
    assert_contains_opcode("test", YARVINSN_splatarray);
    assert_snapshot!(assert_compiles("test [1, 2]"), @"[1, 2, 3]");
}

#[test]
fn test_splatarray_existing_array() {
    eval("
        def foo v
          [1, 2, v]
        end
        def test a
          foo(*a)
        end
        test [3]
    ");
    assert_contains_opcode("test", YARVINSN_splatarray);
    assert_snapshot!(assert_compiles("test [3]"), @"[1, 2, 3]");
}

#[test]
fn test_concattoarray() {
    eval("
        def test(*a)
          [1, 2, *a]
        end
        test 3
    ");
    assert_contains_opcode("test", YARVINSN_concattoarray);
    assert_snapshot!(assert_compiles("test 3"), @"[1, 2, 3]");
}

#[test]
fn test_definedivar() {
    eval("
        def test
          v0 = defined?(@a)
          @a = nil
          v1 = defined?(@a)
          remove_instance_variable :@a
          v2 = defined?(@a)
          [v0, v1, v2]
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_definedivar);
    assert_snapshot!(assert_compiles("test"), @r#"[nil, "instance-variable", nil]"#);
}

#[test]
fn test_setglobal_with_trace_var_exception() {
    eval(r#"
        def test
          $a = 1
        rescue
          "rescued"
        end
        trace_var(:$a) { raise }
        test
    "#);
    assert_contains_opcode("test", YARVINSN_setglobal);
    assert_snapshot!(assert_compiles_allowing_exits(r#"test"#), @r#""rescued""#);
}

#[test]
fn test_getlocal_after_eval() {
    assert_snapshot!(inspect("
        def test
          a = 1
          eval('a = 2')
          a
        end
        test
        test
    "), @"2");
}

// Basic operator instructions fall back to a method call for receivers they aren't
// specialized for, and that method can write to the caller's locals.
#[test]
fn test_getlocal_after_basic_op_calling_eval() {
    assert_snapshot!(inspect("
        class EvalOp
          OPS = %i[+ - * == != < <= > >= & |]
          OPS.each { |op| alias_method op, :eval; public op }
        end

        EvalOp::OPS.map do |op|
          Object.class_eval <<~RUBY
            def test(a, b)
              y = 1
              a #{op} b
              y
            end
          RUBY
          # Polymorphic receivers make the instruction use the generic send fallback
          30.times do
            test(1, 1)
            test('', '') rescue nil
          end
          test(EvalOp.new, 'y = 2')
        end
    "), @"[2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2]");
}

// Same as above for the unary instructions, using a Binding since they can't pass a String to eval.
#[test]
fn test_getlocal_after_unary_basic_op_calling_binding() {
    assert_snapshot!(inspect("
        class BindingOp
          OPS = %i[nil? length size empty? succ !]
          OPS.each { |op| alias_method op, :binding; public op }
        end

        BindingOp::OPS.map do |op|
          Object.class_eval <<~RUBY
            def test(a)
              y = 1
              b = a.#{op}
              y += 1
              b.local_variable_get(:y) if Binding === b
            end
          RUBY
          30.times do
            test('a')
            test([]) rescue nil
          end
          test(BindingOp.new)
        end
    "), @"[2, 2, 2, 2, 2, 2]");
}

#[test]
fn test_getlocal_after_instance_eval() {
    assert_snapshot!(inspect("
        def test
          a = 1
          instance_eval('a = 2')
          a
        end
        test
        test
    "), @"2");
}

#[test]
fn test_getlocal_after_module_eval() {
    assert_snapshot!(inspect("
        def test
          a = 1
          Kernel.module_eval('a = 2')
          a
        end
        test
        test
    "), @"2");
}

#[test]
fn test_getlocal_after_class_eval() {
    assert_snapshot!(inspect("
        def test
          a = 1
          Kernel.class_eval('a = 2')
          a
        end
        test
        test
    "), @"2");
}

#[test]
fn test_setlocal() {
    assert_snapshot!(inspect("
        def test(n)
          m = n
          m
        end
        test(3)
        test(3)
    "), @"3");
}

#[test]
fn test_return_nonparam_local() {
    assert_snapshot!(inspect("
        def foo(a)
          if false
            x = nil
          end
          x
        end
        def test = foo(1)
        test
        test
    "), @"nil");
}

#[test]
fn test_nonparam_local_nil_in_jit_call() {
    assert_snapshot!(inspect(r#"
        def f(a)
          a ||= 1
          if false; b = 1; end
          eval("-> { p 'x#{b}' }")
        end

        4.times.map { f(1).call }
    "#), @r#"["x", "x", "x", "x"]"#);
}

#[test]
fn test_kwargs_with_exit_and_local_invalidation() {
    assert_snapshot!(inspect(r#"
        def a(b:, c:)
          if c == :b
            return -> {}
          end
          Class # invalidate locals

          raise "c is :b!" if c == :b
        end

        def test
          # note opposite order of kwargs
          a(c: :c, b: :b)
        end

        4.times { test }
        :ok
    "#), @":ok");
}

#[test]
fn test_kwargs_with_max_direct_send_arg_count() {
    assert_snapshot!(inspect("
        def kwargs(five, six, a:, b:, c:, d:, e:, f:)
          [a, b, c, d, five, six, e, f]
        end

        5.times.flat_map do
          [
            kwargs(5, 6, d: 4, c: 3, a: 1, b: 2, e: 7, f: 8),
            kwargs(5, 6, d: 4, c: 3, b: 2, a: 1, e: 7, f: 8)
          ]
        end.uniq
    "), @"[[1, 2, 3, 4, 5, 6, 7, 8]]");
}

#[test]
fn test_many_kwargs() {
    // More keyword parameters than fit in the packed parameter word
    assert_snapshot!(inspect(r#"
        eval("def req(#{Array.new(128) {|i| "r#{i}:" }.join(", ")}, **kw) = [r127, kw]")
        eval("def opt(#{Array.new(256) {|i| "o#{i}: #{i}" }.join(", ")}, o256: 1.succ) = [o255, o256]")
        def test(kw) = [req(**kw), req(**kw, x: 1), opt, opt(o255: :o, o256: :x)]

        kw = Array.new(128) {|i| [:"r#{i}", i] }.to_h
        4.times.map { test(kw) }.uniq
    "#), @"[[[127, {}], [127, {x: 1}], [255, 2], [:o, :x]]]");
}

#[test]
fn test_forwardable_callee_positional_args() {
    assert_snapshot!(inspect("
        def target(a, b) = a + b
        def fwd(...) = target(...)
        5.times.map { fwd(1, 2) }.uniq
    "), @"[3]");
}

#[test]
fn test_forwardable_callee_no_args() {
    assert_snapshot!(inspect("
        def target = :ok
        def fwd(...) = target(...)
        5.times.map { fwd }.uniq
    "), @"[:ok]");
}

#[test]
fn test_forwardable_callee_kwargs() {
    assert_snapshot!(inspect("
        def target(a, b:, c: 3) = [a, b, c]
        def fwd(...) = target(...)
        5.times.flat_map { [fwd(1, b: 2), fwd(1, c: 9, b: 2)] }.uniq
    "), @"[[1, 2, 3], [1, 2, 9]]");
}

#[test]
fn test_forwardable_callee_wrong_number_of_arguments() {
    assert_snapshot!(inspect(r#"
        def target(a, b) = a + b
        def fwd(...) = target(...)
        5.times.map { (fwd(1) rescue $!.message) }.uniq
    "#), @r#"["wrong number of arguments (given 1, expected 2)"]"#);
}

#[test]
fn test_forwardable_callee_unknown_keyword() {
    assert_snapshot!(inspect(r#"
        def target(a, b:) = [a, b]
        def fwd(...) = target(...)
        5.times.map { (fwd(1, z: 2) rescue $!.message) }.uniq
    "#), @r#"["missing keyword: :b"]"#);
}

#[test]
fn test_forwardable_callee_literal_block() {
    assert_snapshot!(inspect("
        def target(x) = yield(x)
        def fwd(...) = target(...)
        5.times.map { fwd(4) { |v| v * 2 } }.uniq
    "), @"[8]");
}

// Enabling a TracePoint invalidates the callee's PatchPoint NoTracePoint, so the interpreter takes
// over the frame that the direct send pushed and runs the forwarding call itself.
#[test]
fn test_forwardable_callee_side_exit() {
    assert_snapshot!(inspect("
        def target(a, b:) = [a, b]
        def fwd(...) = target(...)
        def call_fwd = fwd(1, b: 2)
        5.times { call_fwd }
        tp = TracePoint.new(:line) { |_| }
        tp.enable { 5.times.map { call_fwd }.uniq }
    "), @"[[1, 2]]");
}

#[test]
fn test_forwardable_callee_block_arg_proc() {
    assert_snapshot!(inspect("
        def target(x) = yield(x)
        def fwd(...) = target(...)
        block = proc { |v| v * 2 }
        5.times.map { fwd(4, &block) }.uniq
    "), @"[8]");
}

#[test]
fn test_forwardable_callee_block_arg_lambda() {
    assert_snapshot!(inspect("
        def target(x) = yield(x)
        def fwd(...) = target(...)
        block = ->(v) { v * 3 }
        5.times.map { fwd(4, &block) }.uniq
    "), @"[12]");
}

#[test]
fn test_forwardable_callee_block_arg_symbol() {
    assert_snapshot!(inspect(r#"
        def target(x) = yield(x)
        def fwd(...) = target(...)
        5.times.map { fwd("hello", &:upcase) }.uniq
    "#), @r#"["HELLO"]"#);
}

#[test]
fn test_forwardable_callee_block_arg_method() {
    assert_snapshot!(inspect("
        def target(x) = yield(x)
        def fwd(...) = target(...)
        def double(v) = v * 2
        5.times.map { fwd(4, &method(:double)) }.uniq
    "), @"[8]");
}

#[test]
fn test_forwardable_callee_block_arg_to_proc() {
    assert_snapshot!(inspect("
        class Doubler
          def to_proc = proc { |v| v * 2 }
        end
        def target(x) = yield(x)
        def fwd(...) = target(...)
        doubler = Doubler.new
        5.times.map { fwd(4, &doubler) }.uniq
    "), @"[8]");
}

#[test]
fn test_forwardable_callee_block_arg_nil() {
    assert_snapshot!(inspect("
        def target(x) = block_given? ? yield(x) : [:no_block, x]
        def fwd(...) = target(...)
        5.times.map { fwd(4, &nil) }.uniq
    "), @"[[:no_block, 4]]");
}

#[test]
fn test_forwardable_callee_block_arg_not_callable() {
    assert_snapshot!(inspect(r#"
        def target(x) = yield(x)
        def fwd(...) = target(...)
        5.times.map { (fwd(4, &42) rescue $!.class) }.uniq
    "#), @"[TypeError]");
}

#[test]
fn test_forwardable_callee_splat_call_site_stays_dynamic() {
    assert_snapshot!(inspect("
        def target(*a, **k) = [a, k]
        def fwd(...) = target(...)
        args = [1, 2]
        opts = { x: 1 }
        5.times.flat_map { [fwd(*args), fwd(**opts), fwd(&nil)] }.uniq
    "), @"[[[1, 2], {}], [[], {x: 1}], [[], {}]]");
}

#[test]
fn test_forwardable_callee_ruby2_keywords_flag_survives() {
    assert_snapshot!(inspect("
        def target(*a, **k) = [a, k]
        def fwd(...) = target(...)
        ruby2_keywords def r2k(*a) = fwd(*a)
        5.times.map { r2k(1, k: 2) }.uniq
    "), @"[[[1], {k: 2}]]");
}

#[test]
fn test_forwardable_callee_chained_forwarding() {
    assert_snapshot!(inspect("
        def target(a, b:) = [a, b]
        def inner(...) = target(...)
        def outer(...) = inner(...)
        5.times.map { outer(1, b: 2) }.uniq
    "), @"[[1, 2]]");
}

#[test]
fn test_forwardable_callee_with_extra_locals() {
    assert_snapshot!(inspect("
        def target(a) = a * 2
        def fwd(...)
          extra = 10
          extra + target(...)
        end
        5.times.map { fwd(3) }.uniq
    "), @"[16]");
}

#[test]
fn test_forwardable_callee_super() {
    assert_snapshot!(inspect(r#"
        class Base
          def run(*a, **k) = ["base", a, k]
        end
        class Child < Base
          def run(...) = super
        end
        c = Child.new
        5.times.map { c.run(1, k: 2) }.uniq
    "#), @r#"[["base", [1], {k: 2}]]"#);
}

#[test]
fn test_explicit_super_to_forwardable_callee() {
    assert_snapshot!(inspect(r#"
        class Base
          def run(...) = fin(...)
          def fin(a, b) = ["base", a, b]
        end
        class Child < Base
          def run(a, b) = super(a, b)
        end
        c = Child.new
        5.times.map { c.run(1, 2) }.uniq
    "#), @r#"[["base", 1, 2]]"#);
}

#[test]
fn test_zsuper_to_forwardable_callee() {
    assert_snapshot!(inspect(r#"
        class Base
          def run(...) = fin(...)
          def fin(a, b) = ["base", a, b]
        end
        class Child < Base
          def run(a, b) = super
        end
        c = Child.new
        5.times.map { c.run(3, 4) }.uniq
    "#), @r#"[["base", 3, 4]]"#);
}

#[test]
fn test_setlocal_on_eval() {
    assert_snapshot!(inspect("
        @b = binding
        eval('a = 1', @b)
        eval('a', @b)
    "), @"1");
}

#[test]
fn test_optional_arguments() {
    assert_snapshot!(inspect("
        def test(a, b = 2, c = 3)
          [a, b, c]
        end
        [test(1), test(10, 20), test(100, 200, 300)]
    "), @"[[1, 2, 3], [10, 20, 3], [100, 200, 300]]");
}

#[test]
fn test_optional_arguments_setlocal() {
    assert_snapshot!(inspect("
        def test(a = (b = 2))
          [a, b]
        end
        [test, test(1)]
    "), @"[[2, 2], [1, nil]]");
}

#[test]
fn test_optional_arguments_cyclic() {
    assert_snapshot!(inspect("
        test = proc { |a=a| a }
        [test.call, test.call(1)]
    "), @"[nil, 1]");
}

#[test]
fn test_getblockparamproxy() {
    eval("
        def test(&block)
          0.then(&block)
        end
        test { 1 }
    ");
    assert_contains_opcode("test", YARVINSN_getblockparamproxy);
    assert_snapshot!(assert_compiles("test { 1 }"), @"1");
}

#[test]
fn test_getblockparamproxy_modified() {
    eval("
        def test(&block)
          b = block
          0.then(&block)
        end
        test { 1 }
    ");
    assert_contains_opcode("test", YARVINSN_getblockparamproxy);
    assert_snapshot!(inspect("test { 1 }"), @"1");
}

#[test]
fn test_getblockparamproxy_modified_nested_block() {
    eval("
        def test(&block)
          proc do
            b = block
            0.then(&block)
          end
        end
        test { 1 }.call
    ");
    assert_snapshot!(inspect("test { 1 }.call"), @"1");
}

#[test]
fn test_getblockparamproxy_polymorphic_none_and_iseq() {
    set_call_threshold(3);
    eval("
        def test(&block)
          0.then(&block)
        end
        test
        test { 1 }
    ");
    assert_contains_opcode("test", YARVINSN_getblockparamproxy);
    assert_snapshot!(assert_compiles("test { 2 }"), @"2");
}

#[test]
fn test_getblockparamproxy_proc() {
    eval("
        val = proc { 1 }
        def test(&block)
          0.then(&block)
        end
        test(&val)
    ");
    assert_contains_opcode("test", YARVINSN_getblockparamproxy);
    assert_snapshot!(assert_compiles("val = proc { 2 }; test(&val)"), @"2");
}

#[test]
fn test_getblockparamproxy_dynamic_symbol() {
    eval(r#"
        # String#to_sym makes a dynamic symbol, which is a heap object unlike a static symbol.
        SYM = "zjit_dynamic_symbol_method".to_sym
        Integer.define_method(SYM) { self + 1 }
        def test(x, &block) = block.call(x)
        test(1, &SYM)
    "#);
    assert_contains_opcode("test", YARVINSN_getblockparamproxy);
    assert_snapshot!(inspect("test(2, &SYM)"), @"3");
}

#[test]
fn test_getblockparamproxy_polymorphic_none_and_iseq_and_proc() {
    set_call_threshold(4);
    eval("
        val = proc { 3 }
        def test(&block)
          0.then(&block)
        end
        test
        test { 1 }
        test(&val)
    ");
    assert_contains_opcode("test", YARVINSN_getblockparamproxy);
    assert_snapshot!(assert_compiles("val = proc { 2 }; test(&val)"), @"2");
}

#[test]
fn test_yield_inline_self_is_captured_self() {
    // The inlined frame's self must be the block's captured self, not the yielding receiver.
    set_call_threshold(2);
    eval("
        class Yielder
          def run = yield
        end
        class C
          def initialize(v) = @v = v
          def go(y) = y.run { @v * 2 }
        end
        Y = Yielder.new
        C.new(21).go(Y)
        C.new(21).go(Y)
    ");
    assert_snapshot!(assert_compiles("C.new(21).go(Y)"), @"42");
}

#[test]
fn test_yield_iseq_guard_miss_recompiles() {
    set_call_threshold(2);
    eval("
        def invoke = yield(41)
        invoke { |x| x * 2 }
        invoke { |x| x * 2 }
    ");
    assert_snapshot!(assert_compiles_allowing_exits("[invoke { |x| x + 1 }, invoke { |x| x * 2 }]"), @"[42, 82]");
}

#[test]
fn test_yield_polymorphic_blocks_dispatch_directly() {
    // A yield site shared by two call sites recompiles with a polymorphic ISEQ dispatch
    // chain after the monomorphic guard miss. Once the polymorphic version is installed,
    // both blocks must dispatch directly with no side exits.
    set_call_threshold(2);
    eval("
        def invoke = yield(10)
        def add_one = invoke { |x| x + 1 }
        def double = invoke { |x| x * 2 }
        add_one; double
        add_one; double
    ");
    // Drive the re-profile window so the invalidated monomorphic version is replaced.
    let num_profiles = get_option!(num_profiles);
    for _ in 0..num_profiles + 2 {
        eval("add_one; double");
    }
    assert_snapshot!(assert_compiles("[add_one, double]"), @"[11, 20]");
}

#[test]
fn test_yield_polymorphic_non_iseq_handler_falls_back() {
    // A proc handler at a polymorphic yield site fails the ISEQ tag check and takes the
    // generic InvokeBlock fallback in-line, without a side exit or another recompile.
    set_call_threshold(2);
    eval("
        def invoke = yield(10)
        def add_one = invoke { |x| x + 1 }
        def double = invoke { |x| x * 2 }
        def via_proc(l) = invoke(&l)
        add_one; double
        add_one; double
    ");
    let num_profiles = get_option!(num_profiles);
    for _ in 0..num_profiles + 2 {
        eval("add_one; double; via_proc(proc { |x| x * 3 })");
    }
    assert_snapshot!(assert_compiles("[add_one, double, via_proc(proc { |x| x * 3 })]"), @"[11, 20, 30]");
}

#[test]
fn test_yield_polymorphic_symbol_handler_falls_back() {
    // A symbol handler at a polymorphic yield site fails the ISEQ tag check and takes the
    // generic InvokeBlock fallback in-line, without a side exit or another recompile.
    set_call_threshold(2);
    eval("
        def invoke = yield(10)
        def add_one = invoke { |x| x + 1 }
        def double = invoke { |x| x * 2 }
        def via_sym = invoke(&:to_s)
        add_one; double
        add_one; double
    ");
    let num_profiles = get_option!(num_profiles);
    for _ in 0..num_profiles + 2 {
        eval("add_one; double; via_sym");
    }
    assert_snapshot!(assert_compiles("[add_one, double, via_sym]"), @r#"[11, 20, "10"]"#);
}

#[test]
fn test_yield_polymorphic_ifunc_handler_falls_back() {
    // An ifunc handler (Enumerator#each yields to the enumerator's C block) at a polymorphic
    // yield site fails the ISEQ tag check and takes the generic InvokeBlock fallback in-line.
    // Threshold 4 keeps calls 1-3 in the profile window (num_profiles defaults to 5), so
    // invoke's first compile already sees both blocks and installs the polymorphic dispatch;
    // the standalone version matters here because the Enumerator calls invoke from C.
    set_call_threshold(4);
    eval("
        def invoke = yield(10)
        def add_one = invoke { |x| x + 1 }
        def double = invoke { |x| x * 2 }
        def via_enum = to_enum(:invoke).to_a
        add_one; double
        add_one; double
    ");
    // Function stubs side-exit until callees are profiled enough (exit_function_stub_not_profiled)
    assert_snapshot!(assert_compiles_allowing_exits("[add_one, double, via_enum]"), @"[11, 20, [10]]");
}

#[test]
fn test_yield_single_iseq_and_ifunc_handlers_no_side_exits() {
    set_call_threshold(4);
    eval("
        def invoke = yield(10)
        def add_one = invoke { |x| x + 1 }
        def via_enum = to_enum(:invoke).to_a
        add_one; via_enum
        add_one; via_enum
        add_one; via_enum
    ");
    assert_snapshot!(assert_compiles("[add_one, via_enum, add_one, via_enum]"), @"[11, [10], 11, [10]]");
}

#[test]
fn test_yield_non_direct_iseq_profile_then_ifunc() {
    set_call_threshold(2);
    eval("
        def invoke = yield(10)
        def two = invoke { |a, b| [a, b] }
        def via_enum = to_enum(:invoke).to_a
        two; two
    ");
    assert_snapshot!(assert_compiles("[two, via_enum, via_enum]"), @"[[10, nil], [10], [10]]");
}

#[test]
fn test_yield_megamorphic_mixed_block_handlers() {
    // A yield site that sees ISEQ, proc, symbol, and ifunc handlers mixed together goes
    // megamorphic (each to_enum call profiles a distinct ifunc), so it compiles to the
    // generic InvokeBlock and must return the right result for every handler kind.
    set_call_threshold(2);
    eval("
        def invoke = yield(10)
        def add_one = invoke { |x| x + 1 }
        def double = invoke { |x| x * 2 }
        def via_proc(l) = invoke(&l)
        def via_sym = invoke(&:to_s)
        def via_enum = to_enum(:invoke).to_a
        PR = proc { |x| x * 3 }
        add_one; double
        add_one; double
    ");
    let num_profiles = get_option!(num_profiles);
    for _ in 0..num_profiles + 2 {
        eval("add_one; double; via_proc(PR); via_sym; via_enum");
    }
    assert_snapshot!(assert_compiles("[add_one, double, via_proc(PR), via_sym, via_enum]"), @r#"[11, 20, 30, "10", [10]]"#);
}

#[test]
fn test_yield_inline_invocation_with_args() {
    // Plain yield with two args to a matching-arity block inlines and returns correctly.
    set_call_threshold(2);
    eval("
        def foo = yield(3, 4)
        def test = foo { |a, b| a + b }
        test
        test
    ");
    assert_snapshot!(assert_compiles("test"), @"7");
}

#[test]
fn test_yield_with_more_args_than_abi_registers() {
    // `self` + eight yield args don't fit in C argument registers (6 on x86_64, 8 on
    // arm64), so the direct block invocation passes the overflow arguments on the
    // native stack.
    set_call_threshold(2);
    eval("
        def foo = yield(1, 2, 3, 4, 5, 6, 7, 8)
        def test = foo { |a, b, c, d, e, f, g, h| a + b + c + d + e + f + g + h }
        test
        test
    ");
    assert_snapshot!(assert_compiles("test"), @"36");
}

#[test]
fn test_send_direct_with_more_args_than_abi_registers() {
    // `self` + ten args don't fit in C argument registers (6 on x86_64, 8 on arm64),
    // so the JIT-to-JIT call passes the overflow arguments on the native stack, and
    // the callee's JIT entry loads them from above its frame.
    set_call_threshold(2);
    eval("
        def callee(a, b, c, d, e, f, g, h, i, j) = [a, b, c, d, e, f, g, h, i, j]
        def test = callee(1, 2, 3, 4, 5, 6, 7, 8, 9, 10)
        test
        test
    ");
    assert_snapshot!(assert_compiles("test"), @"[1, 2, 3, 4, 5, 6, 7, 8, 9, 10]");
}

#[test]
fn test_send_direct_with_equal_args_beyond_abi_registers() {
    // A pair of adjacent stack-passed arguments that are the same zero immediate
    // (false) or the same register lowers to an STP with an identical register
    // pair on arm64, e.g. `stp xzr, xzr`, which the assembler used to reject.
    // On arm64, c_args[8] and c_args[9] (arguments h and i below) form a pair.
    set_call_threshold(2);
    eval("
        def callee(a, b, c, d, e, f, g, h, i, j) = [a, b, c, d, e, f, g, h, i, j]
        def test(x = 9) = [callee(1, 2, 3, 4, 5, 6, 7, false, false, 10), callee(1, 2, 3, 4, 5, 6, 7, x, x, 10)]
        test
        test
    ");
    assert_snapshot!(assert_compiles("test"), @"[[1, 2, 3, 4, 5, 6, 7, false, false, 10], [1, 2, 3, 4, 5, 6, 7, 9, 9, 10]]");
}

#[test]
fn test_yield_inline_invocation_live_stack_below_args() {
    // A live value sits on the stack below the yield args; the no-receiver-slot SP math
    // must preserve it so `x +` sees the right operand.
    set_call_threshold(2);
    eval("
        def foo(x) = x + yield(1, 2)
        def test = foo(10) { |a, b| a + b }
        test
        test
    ");
    assert_snapshot!(assert_compiles("test"), @"13");
}

#[test]
fn test_inline_block_into_array_each() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_block("
            def test(a)
              sum = 0
              a.each { |x| sum += x }
              sum
            end
            test([1, 2, 3])
            test([1, 2, 3])
        "), @"6");
    });
}

#[test]
fn test_inline_block_self_is_captured_self() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_block("
            class InlineBlockSelf
              def initialize(v) = @v = v
              def run(a) = a.map { |x| x + @v }
            end
            O = InlineBlockSelf.new(10)
            def test = O.run([1, 2])
            test
            test
        "), @"[11, 12]");
    });
}

#[test]
fn test_inline_block_writes_outer_locals() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_block("
            def test(a)
              seen = []
              last = nil
              a.each { |x| seen << x; last = x }
              [seen, last]
            end
            test([1, 2])
            test([1, 2])
        "), @"[[1, 2], 2]");
    });
}

#[test]
fn test_inline_block_side_exit_materializes_block_frame() {
    with_inlining(|| {
        eval("
            def test(a)
              r = []
              a.each { |x| r << x + 1 }
              r
            end
            test([1, 2])
            test([1, 2])
        ");
        // Float + 1 fails the Fixnum guard inside the inlined block.
        assert_snapshot!(assert_compiles_allowing_exits("test([1, 2.5, 3])"), @"[2, 3.5, 4]");
    });
}

#[test]
fn test_inline_block_raise_has_block_frame_in_backtrace() {
    with_inlining(|| {
        eval("
            def test(a)
              a.each { |x| raise 'boom' if x == 2 }
            rescue => e
              e.backtrace_locations.map(&:label).first(3)
            end
            test([1])
            test([1])
        ");
        assert_snapshot!(assert_compiles_allowing_exits("test([1, 2])"), @r#"["block in Object#test", "Array#each", "Object#test"]"#);
    });
}

#[test]
fn test_inline_block_raise_with_caller_stack() {
    // The caller frames have stack slots below the inlined block frame. Materializing them
    // must account for `invokeblock` not having a receiver below the block's locals.
    with_inlining(|| {
        eval("
            def test(a)
              [:before, :before2, a.map { |x| x.fetch(9) }]
            rescue IndexError
              :rescued
            end
            test([[1]])
            test([[1]])
        ");
        assert_snapshot!(assert_compiles_allowing_exits("[test([[1]]), test([[1]])]"), @"[:rescued, :rescued]");
    });
}

#[test]
fn test_inline_block_yields_to_method_block() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_block("
            def each_twice(a)
              a.each { |x| yield x; yield x }
            end
            def test
              r = []
              each_twice([1, 2]) { |x| r << x }
              r
            end
            test
            test
        "), @"[1, 1, 2, 2]");
    });
}

#[test]
fn test_inline_block_defined_yield_checks_method_block() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_block("
            def foo(a)
              a.map { |x| defined?(yield) ? yield(x) : x }
            end
            def test = [foo([1]), foo([1]) { |x| x * 10 }]
            test
            test
        "), @"[[1], [10]]");
    });
}

#[test]
fn test_inline_block_break_jumps_to_caller() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_throw("
            def test(a) = a.each { |x| break x * 10 if x == 2 }
            test([1, 2, 3])
            test([1, 2, 3])
        ", "test([1, 2, 3])"), @"20");
        assert_snapshot!(assert_compiles("test([1, 3])"), @"[1, 3]");
    });
}

#[test]
fn test_inline_block_break_and_return_in_same_block() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_throw("
            def test(a)
              r = a.each do |x|
                return :ret if x == :r
                break :brk if x == :b
              end
              [r]
            end
            test([:b])
            test([:r])
        ", "test([:b])"), @"[:brk]");
        assert_snapshot!(assert_compiles("test([:r])"), @":ret");
        assert_snapshot!(assert_compiles("test([:x])"), @"[[:x]]");
    });
}

#[test]
fn test_inline_block_break_from_nested_block() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_throw("
            def test(a)
              a.map do |row|
                row.each { |x| break x if x > 1 }
              end
            end
            test([[1, 2], [3]])
            test([[1, 2], [3]])
        ", "test([[1, 2], [3]])"), @"[2, 3]");
    });
}

#[test]
fn test_inline_block_return_from_local_method() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_throw("
            def test(a, key)
              a.each do |h|
                v = h[key]
                return v if v
              end
              nil
            end
            A = [{}, { a: 1 }]
            test(A, :a)
            test(A, :a)
        ", "test(A, :a)"), @"1");
        assert_snapshot!(assert_compiles("test(A, :b)"), @"nil");
    });
}

#[test]
fn test_inline_block_return_from_inlined_local_method() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_throw("
            def find(a) = a.each { |x| return x if x.even? }
            def test(a) = [find(a)]
            test([1, 2])
            test([1, 2])
        ", "test([1, 2, 3])"), @"[2]");
        assert_snapshot!(assert_compiles("test([1, 3])"), @"[[1, 3]]");
    });
}

#[test]
fn test_inline_block_return_from_inlined_local_method_with_other_type() {
    with_inlining(|| {
        eval(r#"
            def find(a)
              a.each { |x| return x if x.is_a?(String) }
              0
            end
            def test(a) = find(a).succ
            test([1])
            test([1, "a"])
            test([1])
            test([1, "a"])
        "#);
        assert_snapshot!(assert_compiles_allowing_exits(r#"[test([1]), test([1, "a"])]"#), @r#"[1, "b"]"#);
    });
}

#[test]
fn test_inline_block_return_from_inlined_local_method_with_unprofiled_type() {
    with_inlining(|| {
        eval(r#"
            def find(a, s)
              a.each { |x| return s if x }
              0
            end
            def test(a, s) = find(a, s) * 2
            test([nil], "a")
            test([nil], "a")
        "#);
        assert_snapshot!(assert_compiles_allowing_exits(r#"[test([nil], "a"), test([1], "a")]"#), @r#"[0, "aa"]"#);
    });
}

#[test]
fn test_inline_block_return_skips_guard_in_inlined_local_method() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_throw(r##"
            def find(a, x)
              a.each { |e| return e if e }
              "#{x}"
            end
            def test(a, x)
              r = find(a, x)
              [r, "#{x}"]
            end
            test([nil], "s")
            test([1], "s")
            test([nil], "s")
            test([1], "s")
        "##, r#"test([1], "t")"#), @r#"[1, "t"]"#);
        assert_snapshot!(assert_compiles(r#"test([nil], "t")"#), @r#"["t", "t"]"#);
    });
}

#[test]
fn test_inline_block_return_in_loop_keeps_receiver_guard() {
    with_inlining(|| {
        eval(r"
            def find(cond, s, x)
              x.each { |e| return s if cond }
              [1, 2]
            end
            def test(cond, s)
              x = [1, 2]
              i = 0
              while i < 2
                x = find(cond, s, x)
                i += 1
              end
              x
            end
            test(false, 123)
            test(false, 123)
        ");
        assert_snapshot!(assert_compiles_allowing_exits(r"
            begin
              test(true, 123)
            rescue NoMethodError
              :ok
            end
        "), @":ok");
    });
}

#[test]
fn test_inline_large_block_with_return() {
    // The block is larger than the inline threshold, but it's inlined since its `return`
    // can skip a `throw`.
    with_inlining(|| {
        assert_snapshot!(assert_inlines_throw("
            def test(a)
              a.each do |x|
                y = x + 1; y = y + 1; y = y + 1; y = y + 1; y = y + 1; y = y + 1
                return y if y > 7
              end
            end
            test([1, 2])
            test([1, 2])
        ", "test([1, 2])"), @"8");
    });
}

#[test]
fn test_inline_large_block_with_break() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_throw("
            def test(a)
              a.each do |x|
                y = x + 1; y = y + 1; y = y + 1; y = y + 1; y = y + 1; y = y + 1
                break y if y > 7
              end
            end
            test([1, 2])
            test([1, 2])
        ", "test([1, 2])"), @"8");
    });
}

#[test]
fn test_inline_block_return_runs_block_ensure() {
    // The ensure clause in the block covers the return, so the return stays a throw.
    with_inlining(|| {
        eval("
            def test(a, log)
              a.each do |x|
                begin
                  return x
                ensure
                  log << x
                end
              end
            end
            test([1], [])
            test([1], [])
        ");
        assert_snapshot!(assert_compiles_allowing_exits("log = []; [test([1], log), log]"), @"[1, [1]]");
    });
}

#[test]
fn test_inline_block_throw_next_to_jump_runs_block_ensure() {
    with_inlining(|| {
        eval("
            def test(a, log)
              r = a.each do |x|
                return :first if x == 0
                begin
                  break x if x == 1
                  return x
                ensure
                  log << x
                end
              end
              [r]
            end
            test([1], [])
            test([2], [])
        ");
        assert_snapshot!(assert_compiles_allowing_exits("log = []; [test([1], log), test([2], log), log]"), @"[[1], 2, [1, 2]]");
    });
}

#[test]
fn test_inline_block_return_runs_yielder_ensure() {
    // The ensure clause in the method that yields must run, so the return stays a throw.
    with_inlining(|| {
        eval("
            def yielder(log)
              yield
            ensure
              log << :ensure
            end
            def test(log) = yielder(log) { return 1 }
            test([])
            test([])
        ");
        assert_snapshot!(assert_compiles_allowing_exits("log = []; [test(log), log]"), @"[1, [:ensure]]");
    });
}

#[test]
fn test_inline_block_return_runs_local_method_ensure() {
    // The ensure clause in the local method must run, so the return stays a throw.
    with_inlining(|| {
        eval("
            def test(a, log)
              begin
                a.each { |x| return x if x == 2 }
                nil
              ensure
                log << :ensure
              end
            end
            test([1, 2], [])
            test([1, 2], [])
        ");
        assert_snapshot!(assert_compiles_allowing_exits("log = []; [test([1, 2], log), log]"), @"[2, [:ensure]]");
    });
}

#[test]
fn test_inline_block_return_from_nested_block() {
    // The inner block's local frame is `test`, but the frame that calls the inner `each` is the
    // outer block frame, so the return stays a throw.
    with_inlining(|| {
        eval("
            def test(a)
              a.each do |x|
                a.each { |y| return [x, y] if y == 2 }
              end
              nil
            end
            test([1, 2])
            test([1, 2])
        ");
        assert_snapshot!(assert_compiles_allowing_exits("[test([1, 2]), test([1])]"), @"[[1, 2], nil]");
    });
}

#[test]
fn test_inline_block_break_fires_return_events() {
    assert_snapshot!(inspect(r#"
        events = []
        tp = TracePoint.new(:b_return, :return) do |tp|
          events << [tp.event, tp.method_id] if [:yielder, :test].include?(tp.method_id)
        end
        tp.enable
        tp.disable
        def yielder = (yield; :no)
        def test(x) = [yielder { break x * 2 }, :after]
        test(3)
        test(3)
        tp.enable
        result = test(3)
        tp.disable
        [result, events]
    "#), @"[[6, :after], [[:b_return, :test], [:return, :yielder], [:return, :test]]]");
}

#[test]
fn test_inline_block_break_fires_return_event_targeted_at_yielder() {
    assert_snapshot!(inspect(r#"
        events = []
        tp = TracePoint.new(:return) { |tp| events << tp.method_id }
        def yielder = (yield; :no)
        def test(x) = [yielder { break x * 2 }, :after]
        tp.enable(target: method(:yielder))
        test(3)
        test(3)
        result = test(3)
        tp.disable
        [result, events]
    "#), @"[[6, :after], [:yielder, :yielder, :yielder]]");
}

#[test]
fn test_inline_block_return_fires_return_events() {
    // Once a TracePoint has listened for them, b_return and return fire for the frames that a
    // `return` in an inlined block leaves, although nothing invalidates code when it's enabled again.
    assert_snapshot!(inspect(r#"
        events = []
        tp = TracePoint.new(:b_return, :return) do |tp|
          events << [tp.event, tp.method_id] if [:yielder, :test].include?(tp.method_id)
        end
        tp.enable
        tp.disable
        def yielder = yield
        def test(x) = (yielder { return x * 2 }; :no)
        test(3)
        test(3)
        tp.enable
        result = test(3)
        tp.disable
        [result, events]
    "#), @"[6, [[:b_return, :test], [:return, :yielder], [:return, :test]]]");
}

#[test]
fn test_inline_block_return_from_bmethod() {
    // The frame that calls `each` is a bmethod frame, not the block's local frame. Its ISEQ is a
    // block, which may also be called as a proc, so the return stays a throw. It returns from the
    // bmethod, not from `test`.
    with_inlining(|| {
        eval("
            define_method(:bmethod) do |a|
              a.each { |x| return x if x == 2 }
              nil
            end
            def test(a) = [bmethod(a), 3]
            test([1, 2])
            test([1, 2])
        ");
        assert_snapshot!(assert_compiles_allowing_exits("[bmethod([1, 2]), test([1, 2]), test([1])]"), @"[2, [2, 3], [nil, 3]]");
    });
}

#[test]
fn test_yield_to_throwing_block_not_inlined() {
    // The literal block can't be inlined since its EP escapes, so the yield calls the
    // block's JIT code, which throws. m3 runs in the interpreter at the depth of the block
    // frame, so the block frame's cfp->_iseq is m3's ISEQ when the `break` throws.
    with_inlining(|| {
        assert_snapshot!(assert_compiles_allowing_exits("
            def foo = yield
            def test(x)
              foo do
                l = -> { x }
                break l.call + 1 if x > 0
                0
              end
            end
            test(1)
            test(1)
            def m1 = m2
            def m2 = m3
            def m3 = 1
            m1
            [test(1), test(-10)]
        "), @"[2, 0]");
    });
}

#[test]
fn test_yield_inlined_caller_block_dispatches_without_guards() {
    // When the yielding method is inlined into a caller that passes a literal block, the block
    // handler is written into the inlined frame's EP from a compile-time constant, so the yield
    // dispatches with no tag/iseq guards. assert_inlines requires the method to actually inline
    // and to run with no side exits, exercising the guard-free InvokeBlockIseqDirect machine code.
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def two_yields = (yield 1) + (yield 2)
            def test = two_yields { |x| x * 10 }
            test
            test
        "), @"30");
    });
}

#[test]
fn test_yield_inlined_caller_block_after_ep_escape() {
    with_inlining(|| {
        assert_snapshot!(inspect("
            def escape_and_yield = (1.tap { $b = binding if $escape }; yield 7)
            def test(n) = escape_and_yield { |v| v + n }
            test(1)
            test(1)
            $escape = true
            [test(1), test(2)]
        "), @"[8, 9]");
    });
}

#[test]
fn test_yield_inlined_caller_block_after_ep_escape_in_loop() {
    // The call that escapes the EP comes after the yield in the bytecode
    with_inlining_threshold(100, || {
        assert_snapshot!(inspect("
            def escape_and_yield = (yield 1 while (1.tap { $b = binding if $escape }; $n += 1) < 3)
            def test(n) = ($n = 0; r = []; escape_and_yield { |v| r << v + n }; r)
            test(1)
            test(1)
            $escape = true
            test(2)
        "), @"[3, 3]");
    });
}

#[test]
fn test_inline_blockarg_proc_yield() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def sum2 = (yield 1) + (yield 2)
            def test(pr) = sum2(&pr)
            pr = proc { |x| x * 10 }
            test(pr)
            test(pr)
        "), @"30");
    });
}

#[test]
fn test_inline_blockarg_proc_block_given() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def maybe_yield = block_given? ? yield(10) : :no_block
            def test(pr) = maybe_yield(&pr)
            pr = proc { |x| x * 2 }
            test(pr)
            test(pr)
        "), @"20");
    });
}

#[test]
fn test_inline_blockarg_proc_lambda_strict_arity() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits(r#"
            def call_it = yield(1, 2)
            def test(l) = call_it(&l)
            lam = ->(x) { x }
            def run(l) = begin; test(l); rescue ArgumentError; :arg_error; end
            run(lam)
            run(lam)
        "#), @":arg_error");
    });
}

#[test]
fn test_inline_blockarg_proc_side_exit() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits("
            def compute(x) = yield(x + 1)
            def test(pr, x) = compute(x, &pr)
            pr = proc { |v| v * 10 }
            test(pr, 1)
            test(pr, 1)
            test(pr, 1.5)
        "), @"25.0");
    });
}

#[test]
fn test_inline_blockarg_proc_forwarded_block_param_inlines_inner() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def inner = yield(3)
            def outer(&b) = inner(&b)
            def test(pr) = outer(&pr)
            pr = proc { |x| x * 7 }
            test(pr)
            test(pr)
        "), @"21");
    });
}

#[test]
fn test_inline_blockarg_proc_non_local_return() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits("
            def run = yield
            def test
              pr = proc { return :returned }
              run(&pr)
              :not_returned
            end
            test
            test
        "), @":returned");
    });
}

#[test]
fn test_inline_blockarg_proc_break() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits("
            def run = yield
            def test
              pr = proc { break :broke }
              run(&pr)
            rescue LocalJumpError
              :local_jump_error
            end
            test
            test
        "), @":local_jump_error");
    });
}

#[test]
fn test_yield_block_iseq_guard_survives_compaction() {
    with_inlining_threshold(0, || {
        eval("
            def foo = yield
            def test = foo { 42 }
            # Call it enough times to compile both test and foo (through test's JIT-to-JIT stub)
            4.times { test }
            GC.verify_compaction_references(expand_heap: true, toward: :empty) if GC.respond_to?(:compact)
        ");
        assert_snapshot!(assert_compiles("test"), @"42");
    });
}

#[test]
fn test_yield_with_lambda_arg() {
    // A lambda passed via &l is a proc handler (not imemo_iseq): yield falls back but runs.
    set_call_threshold(2);
    eval("
        def foo = yield(5)
        def test = foo(&L)
        L = ->(x) { x * 10 }
        test
        test
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"50");
}

#[test]
fn test_yield_break() {
    set_call_threshold(2);
    eval("
        def foo = yield
        def test = foo { break 5 }
        test
        test
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"5");
}

#[test]
fn test_yield_non_local_return() {
    set_call_threshold(2);
    eval("
        def inner = yield
        def test
          inner { return 42 }
          99
        end
        test
        test
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"42");
}

#[test]
fn test_throw_break_with_value_from_each() {
    set_call_threshold(2);
    eval("
        def test(a) = a.each { |x| break x * 10 if x == 3 }
        test([1, 2, 3, 4])
        test([1, 2, 3, 4])
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test([1, 2, 3, 4])"), @"30");
}

#[test]
fn test_throw_no_break_returns_receiver() {
    set_call_threshold(2);
    eval("
        def test(a) = a.each { |x| break x if x == 99 }
        test([1, 2])
        test([1, 2])
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test([1, 2])"), @"[1, 2]");
}

#[test]
fn test_throw_break_across_jit_to_jit_call() {
    set_call_threshold(2);
    eval("
        def inner = yield
        def outer = inner { break 7 }
        def test = outer
        test
        test
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"7");
}

#[test]
fn test_throw_break_three_frames_deep() {
    set_call_threshold(2);
    eval("
        def innermost(a) = a.each { |x| break x if x.even? }
        def middle(a) = innermost(a)
        def test(a) = middle(a)
        test([1, 2, 3])
        test([1, 2, 3])
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test([1, 2, 3])"), @"2");
}

#[test]
fn test_throw_break_value_used_by_caller() {
    set_call_threshold(2);
    eval("
        def test(a)
          v = a.each { |x| break x + 100 if x > 1 }
          v.to_s
        end
        test([1, 2, 3])
        test([1, 2, 3])
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test([1, 2, 3])"), @r#""102""#);
}

#[test]
fn test_throw_break_search_loop() {
    set_call_threshold(2);
    eval("
        def test(a) = a.each_with_index { |x, i| break i if x == :b }
        test([:a, :b, :c])
        test([:a, :b, :c])
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test([:a, :b, :c])"), @"1");
}

#[test]
fn test_throw_break_runs_ensure() {
    set_call_threshold(2);
    eval("
        def test(a)
          log = []
          r = a.each do |x|
            begin
              break x if x == 2
            ensure
              log << x
            end
          end
          [r, log]
        end
        test([1, 2, 3])
        test([1, 2, 3])
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test([1, 2, 3])"), @"[2, [1, 2]]");
}

#[test]
fn test_throw_return_from_proc() {
    set_call_threshold(2);
    eval("
        def test
          p = proc { return 5 }
          p.call
          99
        end
        test
        test
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"5");
}

#[test]
fn test_throw_return_from_lambda() {
    set_call_threshold(2);
    eval("
        def test
          l = lambda { return 5 }
          l.call + 1
        end
        test
        test
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"6");
}

#[test]
fn test_throw_orphan_break_raises_local_jump_error() {
    set_call_threshold(2);
    eval("
        def test
          pr = proc { break 1 }
          begin
            pr.call
          rescue LocalJumpError => e
            e.class
          end
        end
        test
        test
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"LocalJumpError");
}

#[test]
fn test_throw_retry_in_rescue() {
    set_call_threshold(2);
    eval("
        def test
          tries = 0
          begin
            tries += 1
            raise 'boom' if tries < 3
            tries
          rescue
            retry
          end
        end
        test
        test
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"3");
}

#[test]
fn test_rescue_sees_locals_after_variadic_cfunc_raises() {
    set_call_threshold(2);
    // Kernel#raise is a variadic cfunc. With the HIR optimizer on, `keep` never
    // reaches EP memory on its own -- it is an SSA value in a register and nothing
    // marks it spilled -- so the rescue handler can only see it if the call site
    // registered a stack map for rb_zjit_materialize_frames() to walk.
    eval("
        def test
          keep = 42
          begin
            raise 'boom'
          rescue
            keep
          end
        end
        test
        test
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"42");
}

#[test]
fn test_rescue_sees_locals_after_cfunc_raises() {
    set_call_threshold(2);
    // Same as above for the non-variadic path: String#* takes a fixed argc.
    eval("
        def test
          keep = 42
          begin
            'a' * -1
          rescue ArgumentError
            keep
          end
        end
        test
        test
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"42");
}

#[test]
fn test_throw_next_with_ensure() {
    set_call_threshold(2);
    eval("
        def test(a)
          a.map do |x|
            begin
              next x * 2
            ensure
              nil
            end
          end
        end
        test([1, 2, 3])
        test([1, 2, 3])
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test([1, 2, 3])"), @"[2, 4, 6]");
}

#[test]
fn test_throw_break_inner_loop_repeatedly() {
    set_call_threshold(2);
    eval("
        def test(a)
          sum = 0
          a.each do |x|
            a.each do |y|
              break if y > 2
              sum += x * y
            end
          end
          sum
        end
        test([1, 2, 3])
        test([1, 2, 3])
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test([1, 2, 3])"), @"18");
}

#[test]
fn test_yield_autosplat() {
    // {|a, b|} auto-splats a single Array arg for yield (falls back).
    set_call_threshold(2);
    eval("
        def via_yield = yield([3, 4])
        def test_yield = via_yield { |a, b| a + b }
        test_yield; test_yield
    ");
    assert_snapshot!(assert_compiles_allowing_exits("test_yield"), @"7");
}

#[test]
fn test_yield_next() {
    // next(val) compiles to leave (not throw), so yield inlines invocation and returns val.
    set_call_threshold(2);
    eval("
        def via_yield = yield
        def test_yield = via_yield { next 7 }
        test_yield; test_yield
    ");
    assert_snapshot!(assert_compiles("test_yield"), @"7");
}

#[test]
fn test_yield_inline_ensure_runs() {
    // The ensure body must run on the normal inlined invocation yield path.
    set_call_threshold(2);
    eval("
        def foo = yield
        $log = []
        def driver
          foo do
            begin
              42
            ensure
              $log << :ensured
            end
          end
        end
        driver
        driver
    ");
    assert_snapshot!(assert_compiles_allowing_exits("$log.clear; [driver, $log]"), @"[42, [:ensured]]");
}

#[test]
fn test_getblockparam() {
    eval("
        def test(&blk)
          blk
        end
        test { 2 }.call
    ");
    assert_contains_opcode("test", YARVINSN_getblockparam);
    assert_snapshot!(assert_compiles("test { 2 }.call"), @"2");
}

#[test]
fn test_getblockparam_in_inlined_callee_escapes_caller_locals() {
    // GetBlockParam in the inlined callee makes a Proc from the caller's block, which
    // escapes the caller's EP while its locals only live in the stack map.
    assert_snapshot!(assert_inlines_allowing_exits("
        def escaper(gate)
          a = 1
          b = 2
          captor(gate) { }
        end

        def captor(gate, &blk) = gate ? blk : nil

        escaper(false)
        escaper(false)
        bnd = escaper(true).binding
        [bnd.local_variable_get(:a), bnd.local_variable_get(:b)]
    "), @"[1, 2]");
}

#[test]
fn test_setblockparam() {
    eval("
        def test(&block)
          block = proc { 3 }
          blk = block
          blk.call
        end
        test { 1 }
    ");
    assert_contains_opcode("test", YARVINSN_setblockparam);
    assert_snapshot!(assert_compiles("test { 1 }"), @"3");
}

#[test]
fn test_setblockparam_nested_block() {
    eval("
        def test(&block)
          proc do
            block = proc { 3 }
            blk = block
            blk.call
          end.call
        end
        test { 1 }
    ");
    assert_snapshot!(assert_compiles("test { 1 }"), @"3");
}

#[test]
fn test_getblockparamproxy_after_setblockparam() {
    eval("
        def test(&block)
          block = proc { 3 }
          block.call
        end
        test { 1 }
    ");
    assert_contains_opcode("test", YARVINSN_setblockparam);
    assert_snapshot!(assert_compiles("test { 1 }"), @"3");
}

#[test]
fn test_getblockparam_used_twice_in_args() {
    eval("
        def f(*args) = args
        def test(&blk)
          b = blk
          f(*[1], blk)
          blk
        end
        test {1}.call
    ");
    assert_contains_opcode("test", YARVINSN_getblockparam);
    assert_snapshot!(assert_compiles("test {1}.call"), @"1");
}

#[test]
fn test_optimized_method_call_proc_call() {
    eval("
        def test(p)
          p.call(1)
        end
        test(proc { |x| x * 2 })
    ");
    assert_contains_opcode("test", YARVINSN_opt_send_without_block);
    assert_snapshot!(assert_compiles("test(proc { |x| x * 2 })"), @"2");
}

#[test]
fn test_optimized_method_call_proc_aref() {
    eval("
        def test(p)
          p[2]
        end
        test(proc { |x| x * 2 })
    ");
    assert_contains_opcode("test", YARVINSN_opt_aref);
    assert_snapshot!(assert_compiles("test(proc { |x| x * 2 })"), @"4");
}

#[test]
fn test_optimized_method_call_proc_yield() {
    eval("
        def test(p)
          p.yield(3)
        end
        test(proc { |x| x * 2 })
    ");
    assert_contains_opcode("test", YARVINSN_opt_send_without_block);
    assert_snapshot!(assert_compiles("test(proc { |x| x * 2 })"), @"6");
}

#[test]
fn test_optimized_method_call_proc_kw_splat() {
    eval("
        def test(p, h)
          p.call(**h)
        end
        test(proc { |**kw| kw[:a] + kw[:b] }, { a: 1, b: 2 })
    ");
    assert_contains_opcode("test", YARVINSN_opt_send_without_block);
    assert_snapshot!(assert_compiles("test(proc { |**kw| kw[:a] + kw[:b] }, { a: 1, b: 2 })"), @"3");
}

#[test]
fn test_optimized_method_call_method_proc_empty_kw_splat() {
    eval("
        def target(*args, **kwargs) = [args, kwargs]
        def test(p, x, kwargs) = p.call(x, **kwargs)
        @pr = method(:target).to_proc
        test(@pr, 1, {})
    ");
    assert_snapshot!(assert_compiles("test(@pr, 1, {})"), @"[[1], {}]");
    assert_snapshot!(assert_compiles("test(@pr, {x: 1}, {})"), @"[[{x: 1}], {}]");
    assert_snapshot!(assert_compiles("test(@pr, {}, {})"), @"[[{}], {}]");
    assert_snapshot!(assert_compiles("test(@pr, 1, {z: 2})"), @"[[1], {z: 2}]");
}

#[test]
fn test_optimized_method_call_method_proc_empty_kw_splat_required_positional() {
    eval("
        def target(x, **kwargs) = [x, kwargs]
        def test(p, x, kwargs) = p.call(x, **kwargs)
        @pr = method(:target).to_proc
        test(@pr, {x: 1}, {})
    ");
    assert_snapshot!(assert_compiles("test(@pr, {x: 1}, {})"), @"[{x: 1}, {}]");
}

#[test]
fn test_optimized_method_call_non_iseq_proc_kw_splat() {
    eval("
        def test(p, kw) = p.call(1, **kw)
        def test_no_args(p, kw) = p.call(**kw)
        O = Object.new
        def O.to_hash = {a: 1}
        test(:to_s.to_proc, {})
        test_no_args(:itself.to_proc, {a: 1})
    ");
    assert_snapshot!(assert_compiles("[test(:to_s.to_proc, nil), test(method(:Array).to_proc, nil)]"), @r#"["1", [1]]"#);
    assert_snapshot!(assert_compiles("test_no_args(:itself.to_proc, O)"), @"{a: 1}");
    assert_snapshot!(inspect("test_no_args(:itself.to_proc, {}) rescue $!.class"), @"ArgumentError");
}

#[test]
fn test_optimized_method_call_proc_call_splat() {
    assert_snapshot!(inspect("
        p = proc { |x| x + 1 }
        def test(p)
          ary = [42]
          p.call(*ary)
        end
        test(p)
        test(p)
    "), @"43");
}

#[test]
fn test_optimized_method_call_proc_call_kwarg() {
    assert_snapshot!(inspect("
        p = proc { |a:| a }
        def test(p)
          p.call(a: 1)
        end
        test(p)
        test(p)
    "), @"1");
}

#[test]
fn test_local_access_straddling_inlined_noop_call() {
    // https://github.com/Shopify/ruby/issues/976
    set_call_threshold(2);
    eval("
        def foo(&) = 1
        def test
          a = 1
          foo { a = 'the surrounding block is dead code' }
          a
        end
        test
        test
    ");
    assert_snapshot!(assert_compiles("test"), @"1");
}

#[test]
fn test_setlocal_on_eval_with_spill() {
    assert_snapshot!(inspect("
        @b = binding
        eval('a = 1; itself', @b)
        eval('a', @b)
    "), @"1");
}

#[test]
fn test_eval_local_write_survives_send_without_hir_opt() {
    // https://github.com/Shopify/ruby/issues/970, reduced from ruby-spec.
    // `eval` writes `n` into this frame's memory behind the JIT's back. Without HIR
    // optimizations `ofor.nil?` stays a fallback Send, which used to spill every local
    // before the call, writing the JIT's stale `n = 0` over the 2 from `eval`.
    set_call_threshold(1);
    disable_hir_opt();
    eval(r#"
        def test
          ofor = nil
          n = 0
          eval("n = 2")
          raise unless ofor.nil? # commenting out this line dodges the bug
          raise "n=#{n} and !=2" unless n == 2
        end
        test
    "#);
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"nil");
}

#[test]
fn test_eval_local_write_survives_side_exit() {
    // Like test_eval_local_write_survives_send_without_hir_opt(), but through a side exit
    // instead of a send: the exit used to write the JIT's stale `n = 0` over the 2 from `eval`.
    set_call_threshold(2);
    eval(r#"
        def test
          n = 0
          eval("n = 2")
          ::RubyVM::ZJIT.induce_side_exit!
          n
        end
        test
        test
    "#);
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"2");
}

#[test]
fn test_nested_local_access() {
    assert_snapshot!(inspect("
        1.times do |l2|
          1.times do |l1|
            define_method(:test) do
              l1 = 1
              l2 = 2
              l3 = 3
              [l1, l2, l3]
            end
          end
        end

        test
        test
        test
    "), @"[1, 2, 3]");
}

#[test]
fn test_send_with_local_written_by_blockiseq() {
    assert_snapshot!(inspect("
        def test
          l1 = nil
          l2 = nil
          tap do |_|
            l1 = 1
            tap do |_|
              l2 = 2
            end
          end

          [l1, l2]
        end

        test
        test
    "), @"[1, 2]");
}

#[test]
fn test_send_does_not_reload_local_untouched_by_blockiseq() {
    // https://github.com/Shopify/ruby/issues/976: a call with a block must not
    // reload locals the block never assigns, otherwise it reads a stale stack
    // slot and clobbers the correct SSA value (here, `a`).
    eval("
        def foo(&block) = 1

        def test
          a = 1
          foo {}
          a
        end

        test
    ");
    assert_contains_opcode("test", YARVINSN_send);
    assert_snapshot!(assert_compiles("test"), @"1");
}

#[test]
fn test_no_ep_escape_patch_point_after_send_does_not_repeat_send() {
    eval(r#"
        $send_count = 0

        def test
          captured = nil
          tap do |_|
            $send_count += 1
            -> { captured } if $send_count == 2
          end
          $send_count
        end
    "#);
    assert_contains_opcode("test", YARVINSN_send);
    assert_snapshot!(assert_compiles_allowing_exits("[test, test, test]"), @"[1, 2, 3]");
}

#[test]
fn test_function_stub_hit_from_many_ractors() {
    // The callee's stack_max is too large to compile, so every Ractor keeps hitting its stub
    set_call_threshold(2);
    assert_snapshot!(inspect(r#"
        eval "def zjit_ractor_callee(a) = [#{(['a'] * 130).join(', ')}].size + a"
        def zjit_ractor_caller(a) = zjit_ractor_callee(a) + 1
        ractors = 8.times.map { Ractor.new { 2000.times.sum { |i| zjit_ractor_caller(i) } } }
        ractors.map(&:value).uniq
    "#), @"[2261000]");
}

#[test]
fn test_function_stub_exit_initializes_block_param() {
    set_exec_mem_bytes(1024 * 1024);
    set_inline_threshold(0);
    set_call_threshold(2);
    assert_snapshot!(inspect(r#"
        # Make the callee big enough that compiling it exhausts the code region, so the
        # stub hit fails with OutOfMemory and falls back to the interpreter.
        body = (0...400).map { |k| "u#{k} = #{k} + n" }.join("
")
        # Using a bmethod forces a Proc allocation for &blk in the EP at call time
        Integer.class_eval <<~BMETHOD
          define_method(:zjit_blk_callee) do |n, &blk|
            #{body}
            blk.nil?
          end
        BMETHOD

        # Compile the call site, which generates the function stub, without running it,
        # so the callee is still uncompiled when the stub is first hit.
        def kaller(run) = run ? 1.zjit_blk_callee(2) : nil
        300.times { kaller(false) }

        # No block is passed, so the callee must see a nil block parameter.
        kaller(true)
    "#), @"true");
}

const NO_COMPILES_AFTER_OOM: &str = r#"
    body = (0...100).map { |k| "u#{k} = #{k} + n" }.join("\n")
    20.times do |i|
      eval "def callee#{i}(n)\n#{body}\nu99\nend"
      eval "def kaller#{i}(run) = run ? callee#{i}(1) : nil"
    end
    # Run each callee once while its kaller is profiled, then compile the kaller with a function
    # stub for the callee, which stays uncompiled
    20.times { |i| send(:"kaller#{i}", true); 3.times { send(:"kaller#{i}", false) } }

    # Compile big methods until one of them doesn't compile
    i = 0
    loop do
      compiled = RubyVM::ZJIT.stats[:compiled_iseq_count]
      eval "def big#{i}(n)\n#{body}\nu99\nend"
      3.times { send(:"big#{i}", 1) }
      i += 1
      break if RubyVM::ZJIT.stats[:compiled_iseq_count] == compiled || i == 5000
    end
    compiled = RubyVM::ZJIT.stats[:compiled_iseq_count]

    results = 20.times.map { |i| 5.times.map { send(:"kaller#{i}", true) }.last }
    5.times { |k| eval "def late#{k}(n)\n#{body}\nu99\nend"; 3.times { send(:"late#{k}", 1) } }
    [i < 5000, RubyVM::ZJIT.stats[:compiled_iseq_count] - compiled, results.uniq]
"#;

#[test]
fn test_no_compiles_after_exec_region_is_full() {
    set_exec_mem_bytes(1024 * 1024);
    set_inline_threshold(0);
    set_call_threshold(2);
    assert_snapshot!(inspect(NO_COMPILES_AFTER_OOM), @"[true, 0, [100]]");
    assert!(!unsafe { crate::state::rb_zjit_compiling_p });
}

#[test]
fn test_no_compiles_after_mem_size_is_reached() {
    set_mem_bytes(4 * 1024 * 1024);
    set_inline_threshold(0);
    set_call_threshold(2);
    assert_snapshot!(inspect(NO_COMPILES_AFTER_OOM), @"[true, 0, [100]]");
    assert!(!unsafe { crate::state::rb_zjit_compiling_p });
}

#[test]
fn test_no_stub_hit_compiles_after_mem_size_is_reached() {
    set_inline_threshold(0);
    set_call_threshold(2);
    eval(r#"
        body = (0...100).map { |k| "u#{k} = #{k} + n" }.join("\n")
        eval "def callee(n)\n#{body}\nu99\nend"
        def kaller(run) = run ? callee(1) : nil
        # Run callee once while kaller is profiled, then compile kaller with a function stub for
        # callee, which stays uncompiled
        kaller(true); kaller(false); kaller(false); kaller(false)
    "#);
    // Reach --zjit-mem-size, so that the first compile to notice it is a stub hit
    set_mem_bytes(crate::stats::total_mem_bytes());
    let compiled_iseq_count = || unsafe { *crate::stats::counter_ptr(crate::stats::Counter::compiled_iseq_count) };
    let compiled = compiled_iseq_count();
    assert_snapshot!(inspect("kaller(true); kaller(true); kaller(true); kaller(true); kaller(true)"), @"100");
    assert_eq!(compiled, compiled_iseq_count(), "a stub hit compiled callee over --zjit-mem-size");
}

#[test]
fn test_jit_frame_region_counts_toward_mem_size() {
    set_call_threshold(2);
    // Compile methods so that the JITFrame region maps some pages
    eval("100.times { |i| eval \"def warm#{i} = #{i}; warm#{i}; warm#{i}\" }");
    let Some(jit_frame_allocator) = crate::state::ZJITState::get_jit_frame_allocator() else {
        // Without low address space (e.g. on macOS), JITFrames are on the Rust heap, which
        // zjit_alloc_bytes() counts.
        return;
    };
    let jit_frame_region_bytes = jit_frame_allocator.mapped_bytes();
    assert!(jit_frame_region_bytes > 0, "no JITFrame region page was mapped");
    // Leave room under --zjit-mem-size for everything but half of the JITFrame region
    let code_region_bytes = crate::state::ZJITState::get_code_block().mapped_region_size();
    set_mem_bytes(code_region_bytes + crate::stats::zjit_alloc_bytes() + jit_frame_region_bytes / 2);
    assert!(!crate::state::can_start_compile(), "a compile can start over --zjit-mem-size");
}

#[test]
fn test_compile_over_mem_size_by_temporary_memory_keeps_compiling() {
    set_inline_threshold(0);
    set_call_threshold(2);
    ensure_rubyvm();
    // Leave less room under --zjit-mem-size than compiling big() allocates for its HIR and LIR,
    // but more than the memory the compile keeps afterwards.
    set_mem_bytes(crate::stats::total_mem_bytes() + 512 * 1024);
    assert_snapshot!(inspect(r#"
        body = (0...400).map { |k| "u#{k} = #{k} + n" }.join("\n")
        eval "def big(n)\n#{body}\nu399\nend"
        def small = 1
        RubyVM::ZJIT.stats # compile RubyVM::ZJIT.stats at the next call, before big and small
        compiled = RubyVM::ZJIT.stats[:compiled_iseq_count]
        big(1); big(1); big(1)
        small; small; small
        RubyVM::ZJIT.stats[:compiled_iseq_count] - compiled
    "#), @"2");
    assert!(unsafe { crate::state::rb_zjit_compiling_p });
}

#[test]
fn test_stub_hit_keeps_gc_enabled_only_for_uncompilable_callees() {
    set_inline_threshold(0);
    set_call_threshold(2);
    assert_snapshot!(inspect(r#"
        # Compile each kaller with a function stub for its callee, which stays uncompiled
        bodies = ["n", "n", "::RubyVM::ZJIT.induce_compile_failure!; n"]
        bodies.each_with_index do |body, i|
          eval "def callee#{i}(n) = (#{body})\ndef kaller#{i}(run) = run ? callee#{i}(1) : nil"
          send(:"kaller#{i}", true)
          3.times { send(:"kaller#{i}", false) }
        end

        # Compiling a callee at its stub hit disables the GC, and then leaves it as it was
        kaller0(true)
        enabled = !GC.disable
        kaller1(true)
        disabled = GC.enable

        # A stub hit on a callee that failed to compile keeps the GC enabled, so it doesn't finish
        # a lazy sweep. Leave garbage on every page so that a sweep step doesn't sweep them all.
        # This depends on how the GC paces lazy sweeping and on when ZJIT profiles the interpreter.
        # It only checks a performance property, so feel free to remove it if it goes flaky.
        keep = []
        200_000.times { |i| object = Object.new; keep << object if i.even? }
        def stub_hit_while_sweeping
          count = GC.count
          # Freeze the object so that the allocation isn't elided
          Object.new.freeze while GC.count == count
          [GC.latest_gc_info(:state), kaller2(true), GC.latest_gc_info(:state)]
        end
        # Compile it, since profiling the interpreter also disables the GC
        3.times { stub_hit_while_sweeping }
        [enabled, disabled, stub_hit_while_sweeping]
    "#), @"[true, true, [:sweeping, 1, :sweeping]]");
}

// This test depends on how the GC paces lazy sweeping, so it may go flaky when that changes.
// It only checks a performance property, so feel free to remove it then.
#[test]
fn test_constant_state_changed_keeps_gc_enabled() {
    set_call_threshold(100);
    assert_snapshot!(inspect(r#"
        def lazy_sweep_pending?
          10.times do
            100_000.times { "x" * 20 }
            GC.start(immediate_sweep: false)
            return true if GC.latest_gc_info(:state) == :sweeping
          end
          false
        end

        Object.const_set(:HookTestPatched, 1)
        def read_const = HookTestPatched
        200.times { read_const }

        # Disabling the GC would finish the lazy sweep, which leaves the GC state :none
        pending = lazy_sweep_pending?
        Object.const_set(:HookTestConst, 1)
        nothing_to_patch = [pending, GC.latest_gc_info(:state)]

        # A definition in a class that read_const can't see keeps its code
        other = Module.new
        pending = lazy_sweep_pending?
        other.const_set(:HookTestPatched, 2)
        all_kept = [pending, GC.latest_gc_info(:state)]

        # Patching the code that reads the constant keeps GC enabled
        pending = lazy_sweep_pending?
        Object.send(:remove_const, :HookTestPatched)
        patched = [pending, GC.latest_gc_info(:state)]
        invalidated = begin
          read_const
        rescue NameError
          true
        end
        [nothing_to_patch, all_kept, patched, invalidated]
    "#), @"[[true, :sweeping], [true, :sweeping], [true, :sweeping], true]");
}

#[test]
fn test_non_compiling_paths_keep_gc_enabled() {
    set_inline_threshold(0);
    set_call_threshold(4);
    assert_snapshot!(inspect(r#"
        def lazy_sweep_pending?
          10.times do
            100_000.times { "x" * 20 }
            GC.start(immediate_sweep: false)
            return true if GC.latest_gc_info(:state) == :sweeping
          end
          false
        end

        def compiled_callee(x) = x + 1
        def call_compiled(run, x) = run ? compiled_callee(x) : nil
        call_compiled(true, 1)
        4.times { compiled_callee(1) }
        5.times { call_compiled(false, 0) }

        def unprofiled_callee(x) = x + 2
        def call_unprofiled(run, x) = run ? unprofiled_callee(x) : nil
        call_unprofiled(true, 1)
        5.times { call_unprofiled(false, 0) }

        def with_rescue(flag)
          raise if flag
          :ok
        rescue
          :rescued
        end
        5.times { with_rescue(false) }
        3.times { with_rescue(true) }

        def redefined_target = 1
        def call_redefined = redefined_target
        5.times { call_redefined }

        p1 = lazy_sweep_pending?
        r1 = [p1, call_compiled(true, 1), GC.latest_gc_info(:state)]

        p2 = lazy_sweep_pending?
        r2 = [p2, call_unprofiled(true, 1), GC.latest_gc_info(:state)]

        p3 = lazy_sweep_pending?
        r3 = [p3, with_rescue(true), GC.latest_gc_info(:state)]

        p4 = lazy_sweep_pending?
        def redefined_target = 2
        r4 = [p4, GC.latest_gc_info(:state), call_redefined]

        [r1, r2, r3, r4]
    "#), @"[[true, 2, :sweeping], [true, 3, :sweeping], [true, :rescued, :sweeping], [true, :sweeping, 2]]");
}

#[test]
fn test_no_ep_escape_side_exit_restores_locals_while_oom() {
    // A regression test for stub compilation failures on OOM. At the time of writing, functions
    // patched by NoEPEscape is unsafe to enter (FrameState used without_locals() which doesn't
    // spill the entry state), so even under OOM, the re-stub after invalidation must succeed.
    set_exec_mem_bytes(2 * 1024 * 1024);
    set_inline_threshold(0);
    set_call_threshold(2);
    assert_snapshot!(inspect(r#"
        class Foo
          def initialize = @perm = 7
          def callee(esc, local_to_spill = "spilled", perm = @perm)
            binding if esc
            local_to_spill
          end
        end
        def kaller(foo, esc) = foo.callee(esc)

        foo = Foo.new
        300.times { kaller(foo, false) } # compile callee (with its NoEPEscape patch point) and the kaller->callee edge

        # Fill the code region so the re-stub after the EP escape fails with OutOfMemory.
        1000.times do |i|
          body = (0...25).map { |k| "u#{k} = #{i} + #{k}; s += u#{k}" }.join("; ")
          eval "def big#{i}(a = 1); s = 0; #{body}; s; end"
        end
        1000.times { |i| 2.times { send(:"big#{i}") } }

        kaller(foo, true) # escape callee's EP; the kaller->callee re-stub OOMs
        # Re-enter the patched callee. Each call must still return "spilled"; on the buggy
        # build local_to_spill is read from a stale stack slot and comes back as junk.
        300.times.all? { kaller(foo, false) == "spilled" }
    "#), @"true");
}

#[test]
fn test_send_without_block() {
    assert_snapshot!(inspect("
        def foo = 1
        def bar(a) = a - 1
        def baz(a, b) = a - b

        def test1 = foo
        def test2 = bar(3)
        def test3 = baz(4, 1)

        [test1, test2, test3]
    "), @"[1, 2, 3]");
}

#[test]
fn test_send_with_six_args() {
    assert_snapshot!(inspect("
        def foo(a1, a2, a3, a4, a5, a6)
          [a1, a2, a3, a4, a5, a6]
        end

        def test
          foo(1, 2, 3, 4, 5, 6)
        end

        test # profile send
        test
    "), @"[1, 2, 3, 4, 5, 6]");
}

#[test]
fn test_send_optional_arguments() {
    assert_snapshot!(inspect("
        def test(a, b = 2) = [a, b]
        def entry = [test(1), test(3, 4)]
        entry
        entry
    "), @"[[1, 2], [3, 4]]");
}

#[test]
fn test_send_rest_arguments() {
    eval("
        def test(*args) = args
        def entry = test(1, 2, 3)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"[1, 2, 3]");
}

#[test]
fn test_send_many_rest_arguments() {
    eval("
        def test(*args) = args.length
        def entry = test(1, 2, 3, 4, 5, 6, 7)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"7");
}

#[test]
fn test_send_rest_arguments_with_post() {
    eval("
        def test(a, *args, z) = [a, args, z]
        def entry = test(1, 2, 3, 4)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"[1, [2, 3], 4]");
}

#[test]
fn test_send_rest_arguments_with_keyword() {
    eval("
        def test(*args, k:) = [args, k]
        def entry = test(1, 2, k: 40)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"[[1, 2], 40]");
}

#[test]
fn test_send_rest_arguments_with_optional_keyword_default() {
    eval("
        def test(*args, k: 40) = [args, k]
        def entry = test(1, 2)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"[[1, 2], 40]");
}

#[test]
fn test_send_optional_and_rest_arguments() {
    eval("
        def test(a, b = 2, *rest) = [a, b, rest]
        def entry = [test(1), test(3, 4), test(5, 6, 7, 8)]
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"[[1, 2, []], [3, 4, []], [5, 6, [7, 8]]]");
}

#[test]
fn test_send_optional_return_default_without_argument() {
    eval("
        def test(arg = nil || (return :default)) = arg
        def entry = test
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @":default");
}

#[test]
fn test_send_optional_return_default_with_argument() {
    eval("
        def test(arg = nil || (return :default)) = arg
        def entry = test(1)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"1");
}

#[test]
fn test_send_keyword_to_positional_hash() {
    eval("
        def test(arg) = arg
        def entry = test(k: 1)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"{k: 1}");
}

#[test]
fn test_send_multiple_keywords_to_positional_hash() {
    eval("
        def test(arg) = arg
        def entry = test(k: 1, v: 2)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"{k: 1, v: 2}");
}

#[test]
fn test_send_positional_and_keyword_to_positional_hash() {
    eval("
        def test(a, b) = [a, b]
        def entry = test(1, k: 2)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"[1, {k: 2}]");
}

#[test]
fn test_send_optional_and_keyword_to_positional_hash() {
    eval("
        def test(a, b = 2) = [a, b]
        def entry = test(k: 1)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"[{k: 1}, 2]");
}

#[test]
fn test_send_rest_arguments_with_keyword_to_positional_hash() {
    eval("
        def test(*args) = args
        def entry = test(k: 1)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"[{k: 1}]");
}

#[test]
fn test_send_optional_and_rest_arguments_with_keyword_to_positional_hash() {
    eval("
        def test(a, b = 2, *rest) = [a, b, rest]
        def entry = test(1, k: 3)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"[1, {k: 3}, []]");
}

#[test]
fn test_send_rest_and_post_arguments_with_keyword_to_positional_hash() {
    eval("
        def test(a, *rest, b) = [a, rest, b]
        def entry = test(1, 2, k: 3)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"[1, [2], {k: 3}]");
}

#[test]
fn test_send_keyword_splat_to_positional_hash_fallback() {
    eval("
        def test(arg) = arg
        def entry = test(**{ k: 1 })
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"{k: 1}");
}

#[test]
fn test_send_no_kwarg_to_positional_hash_fallback() {
    eval("
        def test(arg, **nil) = arg
        def entry
          test(k: 1)
        rescue ArgumentError
          :argument_error
        end
        entry
    ");
    assert_snapshot!(assert_compiles_allowing_exits("entry"), @":argument_error");
}

#[test]
fn test_send_ruby2_keywords_to_positional_hash_fallback() {
    eval("
        def target(k:) = k
        ruby2_keywords def forward(*args) = target(*args)
        def entry = forward(k: 1)
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"1");
}

#[test]
fn test_send_rest_arguments_with_block_literal() {
    eval("
        def test(*args) = yield args.length
        def entry = test(1, 2, 3) { |n| n + 4 }
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"7");
}

#[test]
fn test_send_rest_arguments_with_block_param() {
    eval("
        def test(*args, &block) = block.call(args.length)
        def entry = test(1, 2, 3) { |n| n + 5 }
        entry
    ");
    assert_snapshot!(assert_compiles("entry"), @"8");
}

#[test]
fn test_send_nil_block_arg() {
    assert_snapshot!(inspect("
        def test = block_given?
        def entry = test(&nil)
        test
        test
    "), @"false");
}

#[test]
fn test_send_proc_block_arg() {
    assert_snapshot!(inspect("
        def foo = yield 3
        def test
          blk = proc { |x| x * 2 }
          foo(&blk)
        end
        test
        test
    "), @"6");
}

#[test]
fn test_send_proc_block_arg_side_exit() {
    assert_snapshot!(inspect("
        def foo = yield 3
        def test(blk) = foo(&blk)
        test(proc { |x| x * 2 })
        test(proc { |x| x * 2 })
        [test(proc { |x| x * 2 }), test(:succ)]
    "), @"[6, 4]");
}

#[test]
fn test_send_proc_block_arg_lambda() {
    assert_snapshot!(inspect("
        def foo = yield 3
        def test
          blk = lambda { |x| x * 2 }
          foo(&blk)
        end
        test
        test
    "), @"6");
}

#[test]
fn test_send_symbol_block_arg_direct() {
    assert_snapshot!(inspect("
        def foo = yield 3
        def test = foo(&:succ)
        test
        test
    "), @"4");
}

#[test]
fn test_send_symbol_block_arg_to_cfunc() {
    assert_snapshot!(inspect("
        def test(array) = [array.reject(&:odd?), array.sum(&:succ)]
        test([1, 2, 3])
        test([1, 2, 3])
    "), @"[[2], 9]");
}

#[test]
fn test_send_symbol_block_arg_side_exit() {
    assert_snapshot!(inspect(r#"
        class Integer
          def method_missing(name, *) = name.start_with?("dynamic_") ? -self : super
        end
        def foo = block_given? ? yield(3) : :none
        def test(blk) = foo(&blk)
        test(:succ)
        test(:succ)
        [test(:succ), test(nil), test(proc { |x| x * 2 }), test("dynamic_#{$$}".to_sym), test(:pred)]
    "#), @"[4, :none, 6, -3, 2]");
}

#[test]
fn test_send_symbol_block_arg_to_proc_redefined_after_compile() {
    assert_snapshot!(inspect("
        def foo = yield 3
        def iseq = foo(&:succ)
        def cfunc = [3].flat_map(&:succ)
        def variadic_cfunc = [3].sum(&:succ)
        iseq; iseq
        cfunc; cfunc
        variadic_cfunc; variadic_cfunc
        class Symbol
          def to_proc
            Object.class_eval 'def foo = yield 30'
            proc { |x| x * 10 }
          end
        end
        [iseq, cfunc, variadic_cfunc]
    "), @"[300, [30], 30]");
}

#[test]
fn test_send_symbol_block_arg_to_proc_redefined_before_compile() {
    assert_snapshot!(inspect("
        $calls = 0
        class Symbol
          def to_proc
            $calls += 1
            Object.class_eval \"def foo = yield #{$calls * 10}\"
            proc { |x| x + 1 }
          end
        end
        def foo = yield 0
        def test = foo(&:succ)
        [test, test, test]
    "), @"[11, 21, 31]");
}

#[test]
fn test_send_symbol_block_arg_to_proc_redefined_with_itself() {
    assert_snapshot!(inspect("
        module Doubling
          refine(Integer) { def double = self * 2 }
        end
        def foo = yield 3
        module Refined
          using Doubling
          def self.iseq = foo(&:double)
          def self.cfunc = proc(&:double)
          def self.variadic_cfunc = Proc.new(&:double)
        end
        def test = [(Refined.iseq rescue $!.class), (Refined.cfunc.call(3) rescue $!.class), (Refined.variadic_cfunc.call(3) rescue $!.class)]
        before = [test, test].last
        Symbol.define_method(:to_proc, Symbol.instance_method(:to_proc))
        [before, test]
    "), @"[[6, 6, 6], [NoMethodError, NoMethodError, NoMethodError]]");
}

#[test]
fn test_send_symbol_block_arg_guard_precedes_to_proc() {
    assert_snapshot!(inspect("
        def foo = yield 3
        def test(blk) = foo(&blk)
        redefine = Object.new
        def redefine.to_proc
          Object.class_eval 'def foo = yield 30'
          proc { |x| x + 1 }
        end
        test(:succ)
        test(:succ)
        test(redefine)
    "), @"31");
}

#[test]
fn test_send_symbol_block_arg_with_refinements() {
    assert_snapshot!(inspect("
        module Doubling
          refine(Integer) do
            def double = self * 2
            def ten = self + 10
            def twenty = self + 20
            def thirty = self + 30
          end
        end
        def foo = yield 3
        module Refined
          using Doubling
          def self.iseq = foo(&:double)
          def self.cfunc = [[3].flat_map(&:double), [3].sum(&:double)]
          def self.uncached(a, b, c) = [foo(&a), [3].flat_map(&b), [3].sum(&c)]
        end
        def inlined = Refined.iseq
        def unrefined = foo(&:double)
        def error = yield.class
        Refined.iseq
        Refined.cfunc
        Refined.uncached(:double, :double, :double)
        inlined
        unrefined rescue nil
        GC.stress = true
        result = [Refined.iseq, Refined.cfunc, Refined.uncached(:ten, :twenty, :thirty), inlined]
        GC.stress = false
        result << error { unrefined rescue $! }
    "), @"[6, [[6], 6], [13, [23], 33], 6, NoMethodError]");
}

#[test]
fn test_send_symbol_block_arg_with_refinements_activated_after_compile() {
    assert_snapshot!(inspect("
        module Doubling
          refine(Integer) { def double = self * 2 }
        end
        def foo = yield 3
        test = -> { [(foo(&:double) rescue $!.class), ([3].flat_map(&:double) rescue $!.class), ([3].sum(&:double) rescue $!.class)] }
        before = [test.(), test.()].last
        using Doubling
        [before, test.()]
    "), @"[[NoMethodError, NoMethodError, NoMethodError], [6, [6], 6]]");
}

#[test]
fn test_send_symbol_block_arg_in_bmethod_with_refinements() {
    assert_snapshot!(inspect("
        module Doubling
          refine(Integer) { def double = self * 2 }
        end
        class Integer
          def double = :unrefined
        end
        def foo = yield 3
        class Refined
          using Doubling
          define_method(:iseq) { foo(&:double) }
          define_method(:cfunc) { [3].flat_map(&:double) }
          define_method(:nested) { [[3]].map { |a| a.flat_map(&:double) } }
          def self.call(other) = [other.iseq, other.cfunc]
        end
        class Unrefined
          define_method(:iseq) { foo(&:double) }
          define_method(:cfunc) { [3].flat_map(&:double) }
        end
        refined = Refined.new
        unrefined = Unrefined.new
        test = -> { [refined.iseq, refined.cfunc, refined.nested, unrefined.iseq, unrefined.cfunc, Refined.call(unrefined)] }
        test.()
        test.()
        test.()
    "), @"[6, [6], [[6]], :unrefined, [:unrefined], [:unrefined, [:unrefined]]]");
}

#[test]
fn test_send_symbol_block_arg_to_proc_redefined_with_itself_keeps_proc_identity() {
    assert_snapshot!(inspect("
        SYMS = 200.times.map { |i| :\"evict_#{i}\" }
        def materialize(expected, &b)
          SYMS.each(&:to_proc)
          b.equal?(expected)
        end
        def test(expected) = materialize(expected, &:succ)
        test(:succ.to_proc)
        test(:succ.to_proc)
        Symbol.define_method(:to_proc, Symbol.instance_method(:to_proc))
        test(:succ.to_proc)
    "), @"true");
}

#[test]
fn test_send_symbol_block_arg_block_param() {
    assert_snapshot!(inspect("
        def foo(&blk) = [block_given?, blk.lambda?, blk.arity, blk.call(3)]
        def test = foo(&:succ)
        test
        test
    "), @"[true, true, -2, 4]");
}

#[test]
fn test_send_symbol_block_arg_errors() {
    assert_snapshot!(inspect("
        class Foo
          def boom = raise('boom')
          private def secret = 1
        end
        def none = yield
        def one(x) = yield(x)
        def no_receiver = none(&:succ)
        def private_call(x) = one(x, &:secret)
        def raising(x) = one(x, &:boom)
        def message
          yield
        rescue => e
          [e.class, e.message[/\\A[\\w ]+/], e.backtrace_locations.first(3).map(&:base_label)]
        end
        foo = Foo.new
        2.times { message { no_receiver }; message { private_call(foo) }; message { raising(foo) } }
        [message { no_receiver }, message { private_call(foo) }, message { raising(foo) }]
    "), @r#"[[ArgumentError, "no receiver given", ["none", "no_receiver", "<compiled>"]], [NoMethodError, "private method ", ["one", "private_call", "<compiled>"]], [RuntimeError, "boom", ["boom", "one", "raising"]]]"#);
}

#[test]
fn test_send_symbol_block_arg_with_refined_to_proc() {
    assert_snapshot!(inspect("
        module CustomToProc
          refine(Symbol) do
            def to_proc = proc { |x| x + 10 }
          end
        end
        def foo = yield 3
        def unrefined = [foo(&:succ), [3].flat_map(&:succ)]
        module Refined
          using CustomToProc
          def self.test = [foo(&:succ), [3].flat_map(&:succ)]
        end
        unrefined; unrefined
        Refined.test; Refined.test
        [unrefined, Refined.test]
    "), @"[[4, [4]], [4, [4]]]");
}

#[test]
fn test_send_proc_block_arg_rest_optional_keyword_callee() {
    // Callee has rest/optional/keyword params (so `prepare_direct_send_args` builds
    // a `NewArray` for the rest param) and also `yield`s, so it's eligible for the
    // guarded-Proc block-arg direct-send specialization. The NewArray allocation
    // happens between the Proc guard and the callee send.
    assert_snapshot!(inspect("
        def foo(opt = 10, *rest, kw: 20) = yield(opt + rest.sum + kw)
        def test
          blk = proc { |x| x + 1 }
          foo(1, 2, &blk)
        end
        test
        test
    "), @"24");
}

#[test]
fn test_send_proc_block_arg_to_block_param_callee() {
    // A guarded Proc reaches `&block` callees through SendDirect, or through an inlined
    // frame. The callee must see the same Proc, and reassigning `block` must not affect
    // the block.
    let program = "
        def foo(opt = 10, *rest, kw: 20, &block) = [block, block.lambda?, yield(opt + rest.sum + kw)]
        def bar(&block) = (block = nil; [block, block_given?, yield(3)])
        def test(blk) = [foo(1, 2, &blk), bar(&blk)]
        blk = lambda { |x| x + 1 }
        test(blk)
        (value, reassigned) = test(blk)
        [value[0].equal?(blk), value[1], value[2], reassigned]
    ";
    set_inline_threshold(0);
    // Snapshot only after both runs: insta's first snapshot can spawn `cargo metadata`,
    // and its SIGCHLD would interrupt the JIT code under test.
    let sent_direct = assert_compiles(program);
    let inlined = with_inlining(|| assert_inlines(program));
    assert_snapshot!(format!("{sent_direct}\n{inlined}"), @"
    [true, true, 24, [nil, true, 4]]
    [true, true, 24, [nil, true, 4]]
    ");
}

#[test]
fn test_send_proc_subclass_block_arg_falls_back() {
    // A Proc subclass instance is not an exact-class Proc, so the block arg's
    // profiled type should not match `is_proc` (which requires class_exact:Proc),
    // and the call should fall back to a dynamic send rather than being
    // (incorrectly) treated as a guardable exact Proc.
    assert_snapshot!(inspect("
        class MyProc < Proc; end

        def foo = yield 3
        def test
          blk = MyProc.new { |x| x * 2 }
          foo(&blk)
        end
        test
        test
    "), @"6");
}

#[test]
fn test_forward_block_param_proxy() {
    eval("
        def yielder(x) = yield(x) + (block_given? ? 10 : 0)
        def forward(x, &block) = yielder(x, &block)
        def forward_twice(x, &block) = forward(x, &block)
        def test = [forward(1) { _1 * 2 }, forward_twice(2) { _1 * 3 }]
        test; test
    ");
    assert_snapshot!(inspect("test"), @"[12, 16]");
}

#[test]
fn test_forward_block_param_proxy_or_nil() {
    eval("
        def yielder = block_given? ? yield : :no_block
        def forward(&block) = yielder(&block)
        def forward_twice(&block) = forward(&block)
        def test(i) = i % 3 == 0 ? forward_twice : forward_twice { :block }
        6.times { test(_1) }
    ");
    assert_snapshot!(inspect("[test(0), test(1), test(3), test(4)]"), @"[:no_block, :block, :no_block, :block]");
}

#[test]
fn test_forward_block_param_proxy_after_reassignment() {
    eval("
        def given = block_given? ? yield : :none
        def forward(mode, &block)
          block = nil if mode == :nil
          block = -> { :other } if mode == :other
          given(&block)
        end
        3.times { forward(:keep) { :block } }
    ");
    assert_snapshot!(inspect("[forward(:keep) { :block }, forward(:nil) { :block }, forward(:other) { :block }, forward(:keep), forward(:keep, &-> { :lambda })]"),
        @"[:block, :none, :other, :none, :lambda]");
}

#[test]
fn test_forward_block_param_proxy_with_break_and_return() {
    eval("
        def yielder = yield
        def forward(&block) = yielder(&block)
        def broken = forward { break :broken }
        def returned
          forward { return :returned }
          :not_returned
        end
        3.times { broken; returned }
    ");
    assert_snapshot!(inspect("[broken, returned]"), @"[:broken, :returned]");
}

#[test]
fn test_forward_block_param_proxy_from_block() {
    eval("
        def yielder(x) = yield(x)
        def forward(&block) = [1, 2].map { |x| yielder(x, &block) }
        3.times { forward { _1 * 10 } }
    ");
    assert_snapshot!(inspect("forward { _1 * 100 }"), @"[100, 200]");
}

#[test]
fn test_forward_block_param_proxy_ifunc() {
    assert_snapshot!(inspect("
        class ForwardEach
          include Enumerable
          def initialize(a) = @a = a
          def inner = yield(@a)
          def each(&block) = inner(&block)
        end
        e = ForwardEach.new(3)
        3.times { e.map { |x| x * 2 } }
        e.map { |x| x * 2 }
    "), @"[6]");
}

#[test]
fn test_forward_block_param_proxy_with_splat() {
    eval("
        def callee(a = 10, *r, z) = [a, r, z, block_given? ? yield(a + z) : :none]
        def forward(*args, &block) = callee(*args, &block)
        ruby2_keywords def kw_forward(*args, &block) = kw_callee(*args, &block)
        def kw_callee(a, k: 0) = [a, k, block_given? ? yield(a + k) : :none]
        3.times { forward(1, 2, 3) { _1 * 2 }; kw_forward(1) { _1 + 1 } }
    ");
    assert_snapshot!(inspect("
        obj = Object.new
        def obj.to_a = [4, 5]
        [
          forward(1, 2, 3) { _1 * 2 },
          forward(7) { _1 * 2 },
          forward(1, 2),
          (forward { 1 } rescue $!.class),
          forward(*obj) { _1 * 10 },
          kw_forward(2, k: 5) { _1 * 3 },
        ]
    "), @"[[1, [2], 3, 8], [10, [], 7, 34], [1, [], 2, :none], ArgumentError, [4, [], 5, 90], [2, 5, 21]]");
}

#[test]
fn test_forward_block_param_proxy_to_forwardable() {
    eval("
        def leaf(x, k: 0) = [x, k, block_given? ? yield(x + k) : :none]
        def mid(...) = leaf(...)
        def forward(x, &block) = mid(x, k: 3, &block)
        def splat_forward(*args, &block) = mid(*args, &block)
        3.times { forward(1) { _1 * 2 }; splat_forward(1) { _1 * 2 } }
    ");
    assert_snapshot!(inspect("[forward(4) { _1 * 10 }, forward(4), splat_forward(5) { _1 * 3 }]"),
        @"[[4, 3, 70], [4, 3, :none], [5, 0, 15]]");
}

#[test]
fn test_forward_block_param_proxy_with_ep_escape_and_compaction() {
    eval("
        def capture(&b) = b
        def yielder(x) = yield(x)
        def forward(escape, *args, &block)
          b = binding if escape
          [yielder(*args, &block), b.class]
        end
        def cap_forward(&block) = capture(&block)
        3.times { forward(false, 1) { _1 + 2 }; cap_forward { |x| x + 1 } }
    ");
    assert_snapshot!(inspect("
        GC.verify_compaction_references(expand_heap: true, toward: :empty)
        pr = cap_forward { |x| x * 10 }
        [forward(false, 5) { _1 + 2 }, forward(true, 6) { _1 + 2 }, pr.call(4)]
    "), @"[[7, NilClass], [8, Binding], 40]");
}

#[test]
fn test_send_symbol_block_arg() {
    assert_snapshot!(inspect("
        def test = [1, 2].map(&:to_s)
        test
        test
    "), @r#"["1", "2"]"#);
}

#[test]
fn test_send_variadic_with_block() {
    assert_snapshot!(inspect("
        A = [1, 2, 3]
        B = [\"a\", \"b\", \"c\"]

        def test
          result = []
          A.zip(B) { |x, y| result << [x, y] }
          result
        end

        test; test
    "), @r#"[[1, "a"], [2, "b"], [3, "c"]]"#);
}

#[test]
fn test_send_kwarg_optional() {
    assert_snapshot!(inspect("
        def test(a: 1, b: 2) = [a, b]
        def entry = test
        entry
        entry
    "), @"[1, 2]");
}

#[test]
fn test_send_kwarg_optional_too_many() {
    assert_snapshot!(inspect("
        def test(a: 1, b: 2, c: 3, d: 4, e: 5, f: 6, g: 7, h: 8, i: 9, j: 10) = [a, b, c, d, e, f, g, h, i, j]
        def entry = test
        entry
        entry
    "), @"[1, 2, 3, 4, 5, 6, 7, 8, 9, 10]");
}

#[test]
fn test_send_kwarg_required_and_optional() {
    assert_snapshot!(inspect("
        def test(a:, b: 2) = [a, b]
        def entry = test(a: 3)
        entry
        entry
    "), @"[3, 2]");
}

#[test]
fn test_send_kwarg_to_hash() {
    assert_snapshot!(inspect("
        def test(hash) = hash
        def entry = test(a: 3)
        entry
        entry
    "), @"{a: 3}");
}

#[test]
fn test_send_kwarg_to_ccall() {
    assert_snapshot!(inspect(r#"
        def test(s) = s.each_line(chomp: true).to_a
        def entry = test(%(a\nb\nc))
        entry
        entry
    "#), @r#"["a", "b", "c"]"#);
}

#[test]
fn test_send_kwarg_and_block_to_ccall() {
    assert_snapshot!(inspect(r#"
        def test(s)
          a = []
          s.each_line(chomp: true) { |l| a << l }
          a
        end
        def entry = test(%(a\nb\nc))
        entry
        entry
    "#), @r#"["a", "b", "c"]"#);
}

#[test]
fn test_send_kwarg_with_too_many_args_to_c_call() {
    assert_snapshot!(inspect(r#"
        def test(a:, b:, c:, d:, e:) = sprintf("%s %s %s %s %s", a, b, c, d, kwargs: e)
        def entry = test(e: :e, d: :d, c: :c, a: :a, b: :b)
        entry
        entry
    "#), @r#""a b c d {kwargs: :e}""#);
}

#[test]
fn test_send_kwsplat() {
    assert_snapshot!(inspect("
        def test(a:) = a
        def entry = test(**{a: 3})
        entry
        entry
    "), @"3");
}

#[test]
fn test_send_kwrest() {
    assert_snapshot!(inspect("
        def test(**kwargs) = kwargs
        def entry = test(a: 3)
        entry
        entry
    "), @"{a: 3}");
}

#[test]
fn test_send_req_kwreq() {
    assert_snapshot!(inspect("
        def test(a, c:) = [a, c]
        def entry = test(1, c: 3)
        entry
        entry
    "), @"[1, 3]");
}

#[test]
fn test_send_req_opt_kwreq() {
    assert_snapshot!(inspect("
        def test(a, b = 2, c:) = [a, b, c]
        def entry = [test(1, c: 3), test(-1, -2, c: -3)]
        entry
        entry
    "), @"[[1, 2, 3], [-1, -2, -3]]");
}

#[test]
fn test_send_req_opt_kwreq_kwopt() {
    assert_snapshot!(inspect("
        def test(a, b = 2, c:, d: 4) = [a, b, c, d]
        def entry = [test(1, c: 3), test(-1, -2, d: -4, c: -3)]
        entry
        entry
    "), @"[[1, 2, 3, 4], [-1, -2, -3, -4]]");
}

#[test]
fn test_send_unexpected_keyword() {
    assert_snapshot!(inspect("
        def test(a: 1) = a*2
        def entry
          test(z: 2)
        rescue ArgumentError
          :error
        end

        entry
        entry
    "), @":error");
}

#[test]
fn test_pos_optional_with_maybe_too_many_args() {
    // The last call passes 8 args, which together with self exceed the C argument
    // registers (6 on x86_64, 8 on arm64), so it runs through the dynamic send path.
    assert_snapshot!(inspect("
        def target(a = 1, b = 2, c = 3, d = 4, e = 5, f = 6, g = 7, h:) = [a, b, c, d, e, f, g, h]
        def test = [target(h: 8), target(10, 20, 30, h: 8), target(10, 20, 30, 40, 50, 60, 70, h: 80)]
        test
        test
    "), @"[[1, 2, 3, 4, 5, 6, 7, 8], [10, 20, 30, 4, 5, 6, 7, 8], [10, 20, 30, 40, 50, 60, 70, 80]]");
}

#[test]
fn test_send_kwarg_partial_optional() {
    assert_snapshot!(inspect("
        def test(a: 1, b: 2, c: 3) = [a, b, c]
        def entry = [test, test(b: 20), test(c: 30, a: 10)]
        entry
        entry
    "), @"[[1, 2, 3], [1, 20, 3], [10, 2, 30]]");
}

#[test]
fn test_send_kwarg_optional_a_lot() {
    assert_snapshot!(inspect("
        def test(a: 1, b: 2, c: 3, d: 4, e: 5, f: 6) = [a, b, c, d, e, f]
        def entry = [test, test(d: 7, f: 9, e: 8), test(f: 12, e: 10, d: 8, c: 6, b: 4, a: 2)]
        entry
        entry
    "), @"[[1, 2, 3, 4, 5, 6], [1, 2, 3, 7, 8, 9], [2, 4, 6, 8, 10, 12]]");
}

#[test]
fn test_send_kwarg_non_constant_default() {
    assert_snapshot!(inspect("
        def make_default = 2
        def test(a: 1, b: make_default) = [a, b]
        def entry = [test, test(a: 10)]
        entry
        entry
    "), @"[[1, 2], [10, 2]]");
}

#[test]
fn test_send_kwarg_optional_static_with_side_exit() {
    assert_snapshot!(inspect("
        def callee(a: 1, b: 2)
          x = binding.local_variable_get(:a)
          [a, b, x]
        end

        def entry
          callee(a: 10)
        end

        entry
        entry
    "), @"[10, 2, 10]");
}

#[test]
fn test_send_hash_to_kwarg_only_method() {
    assert_snapshot!(inspect(r#"
        def callee(a:) = a

        def entry
          callee({a: 1})
        rescue ArgumentError
          "ArgumentError"
        end

        entry
        entry
    "#), @r#""ArgumentError""#);
}

#[test]
fn test_send_hash_to_optional_kwarg_only_method() {
    assert_snapshot!(inspect(r#"
        def callee(a: nil) = a

        def entry
          callee({a: 1})
        rescue ArgumentError
          "ArgumentError"
        end

        entry
        entry
    "#), @r#""ArgumentError""#);
}

#[test]
fn test_send_all_arg_types() {
    assert_snapshot!(inspect("
        def test(a, b = :opt, c, d:, e: :kwo) = [a, b, c, d, e, block_given?]
        def entry = test(:req, :post, d: :kwr) {}
        entry
        entry
    "), @"[:req, :opt, :post, :kwr, :kwo, true]");
}

#[test]
fn test_send_ccall_variadic_with_different_receiver_classes() {
    assert_snapshot!(inspect(r#"
        def test(obj) = obj.start_with?("a")
        [test("abc"), test(:abc)]
    "#), @"[true, true]");
}

#[test]
fn test_forwardable_iseq() {
    assert_snapshot!(inspect("
        def test(...) = 1
        test
        test
    "), @"1");
}

#[test]
fn test_sendforward() {
    eval("
        def callee(a, b) = [a, b]
        def test(...) = callee(...)
        test(1, 2)
    ");
    assert_contains_opcode("test", YARVINSN_sendforward);
    assert_snapshot!(assert_compiles("test(1, 2)"), @"[1, 2]");
}

#[test]
fn test_iseq_with_optional_arguments() {
    assert_snapshot!(inspect("
        def test(a, b = 2) = [a, b]
        [test(1), test(3, 4)]
    "), @"[[1, 2], [3, 4]]");
}

#[test]
fn test_invokesuper() {
    assert_snapshot!(inspect("
        class Foo
          def foo(a) = a + 1
          def bar(a) = a + 10
        end

        class Bar < Foo
          def foo(a) = super(a) + 2
          def bar(a) = super + 20
        end

        bar = Bar.new
        [bar.foo(3), bar.bar(30)]
    "), @"[6, 60]");
}

#[test]
fn test_invokesuper_outside_method() {
    // `super` in a frame without a method entry raises. Profiling it must not record a NULL method entry.
    assert_snapshot!(inspect(r#"
        iseq = RubyVM::InstructionSequence.compile("begin; super; rescue NoMethodError => e; e.message; end")
        class SuperInClassBody
          RESULT = 3.times.map { begin; super; rescue NoMethodError => e; e.message; end }
        end
        [3.times.map { begin; super; rescue NoMethodError => e; e.message; end }, 3.times.map { iseq.eval }, SuperInClassBody::RESULT].uniq
    "#), @r#"[["super called outside of method", "super called outside of method", "super called outside of method"]]"#);
}

#[test]
fn test_invokesuper_to_iseq() {
    assert_snapshot!(inspect(r#"
        class A
          def foo
            "A"
          end
        end

        class B < A
          def foo
            ["B", super]
          end
        end

        def test
          B.new.foo
        end

        test  # profile invokesuper
        test  # compile + run compiled code
    "#), @r#"["B", "A"]"#);
}

#[test]
fn test_invokesuper_to_attr_writer() {
    assert_snapshot!(inspect(r#"
        class A
          attr_writer :foo
        end

        class B < A
          def foo=(val)
            super
          end
        end

        def test(b)
          [b.foo = 42, b.instance_variable_get(:@foo)]
        end

        test(B.new)  # profile invokesuper
        test(B.new)  # compile + run compiled code
    "#), @"[42, 42]");
}

#[test]
fn test_invokesuper_from_refined_method_skips_other_refinements() {
    assert_snapshot!(inspect(r#"
        class A
          def foo = "A"
        end

        module R1
          refine(A) { def foo = "R1 " + super }
        end

        module R2
          refine(A) { def foo = "R2 " + super }
        end

        module Client
          using R1
          using R2
          def self.test(a) = a.foo
        end

        a = A.new
        Client.test(a) # profile invokesuper
        Client.test(a) # compile + run compiled code
    "#), @r#""R2 A""#);
}

#[test]
fn test_invokesuper_with_args() {
    assert_snapshot!(inspect(r#"
        class A
          def foo(x)
            x * 2
          end
        end

        class B < A
          def foo(x)
            ["B", super(x) + 1]
          end
        end

        def test
          B.new.foo(5)
        end

        test  # profile invokesuper
        test  # compile + run compiled code
    "#), @r#"["B", 11]"#);
}

#[test]
fn test_invokesuper_with_args_to_rest_param() {
    assert_snapshot!(inspect(r#"
        class A
          def foo(x, *rest)
            [x, rest]
          end
        end

        class B < A
          def foo(x, y, z)
            ["B", *super(x, y, z)]
          end
        end

        def test
          B.new.foo("a", "b", "c")
        end

        test  # profile invokesuper
        test  # compile + run compiled code
    "#), @r#"["B", "a", ["b", "c"]]"#);
}

#[test]
fn test_invokesuper_with_block() {
    assert_snapshot!(inspect(r#"
        class A
          def foo
            block_given? ? yield : "no_block"
          end
        end

        class B < A
          def foo
            ["B", super { "from_block" }]
          end
        end

        def test
          B.new.foo
        end

        test  # profile invokesuper
        test  # compile + run compiled code
    "#), @r#"["B", "from_block"]"#);
}

#[test]
fn test_invokesuper_to_cfunc_no_args() {
    assert_snapshot!(inspect(r#"
        class MyString < String
          def length
            ["MyString", super]
          end
        end

        def test
          MyString.new("abc").length
        end

        test  # profile invokesuper
        test  # compile + run compiled code
    "#), @r#"["MyString", 3]"#);
}

#[test]
fn test_invokesuper_to_cfunc_simple_args() {
    assert_snapshot!(inspect(r#"
        class MyString < String
          def include?(other)
            ["MyString", super(other)]
          end
        end

        def test
          MyString.new("abc").include?("bc")
        end

        test  # profile invokesuper
        test  # compile + run compiled code
    "#), @r#"["MyString", true]"#);
}

#[test]
fn test_invokesuper_to_cfunc_with_optional_arg() {
    assert_snapshot!(inspect(r#"
        class MyString < String
          def byteindex(needle, offset = 0)
            ["MyString", super(needle, offset)]
          end
        end

        def test
          MyString.new("hello world").byteindex("world")
        end

        test  # profile invokesuper
        test  # compile + run compiled code
    "#), @r#"["MyString", 6]"#);
}

#[test]
fn test_invokesuper_to_cfunc_varargs() {
    assert_snapshot!(inspect(r#"
        class MyString < String
          def end_with?(str)
            ["MyString", super(str)]
          end
        end

        def test
          MyString.new("abc").end_with?("bc")
        end

        test  # profile invokesuper
        test  # compile + run compiled code
    "#), @r#"["MyString", true]"#);
}

#[test]
fn test_invokesuper_to_cfunc_with_too_many_args_exits() {
    // `self` + eight args don't fit in C argument registers (6 on x86_64, 8 on arm64),
    // so the invokesuper to the cfunc must side-exit instead of emitting a CCall.
    unsafe extern "C" fn test_super_eight_args(
        _self: VALUE,
        a: VALUE,
        b: VALUE,
        c: VALUE,
        d: VALUE,
        e: VALUE,
        f: VALUE,
        g: VALUE,
        h: VALUE,
    ) -> VALUE {
        unsafe { rb_ary_new_from_args(8, a, b, c, d, e, f, g, h) }
    }

    with_rubyvm(|| {
        let superclass = define_class("ZJITSuperEightArgs", unsafe { rb_cObject });
        unsafe {
            rb_define_method(
                superclass,
                c"eight".as_ptr(),
                Some(std::mem::transmute::<
                    unsafe extern "C" fn(VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE) -> VALUE,
                    unsafe extern "C" fn(VALUE) -> VALUE,
                >(test_super_eight_args)),
                8,
            );
        }
    });

    assert_snapshot!(assert_compiles_allowing_exits(r#"
        class ZJITSuperEightArgsSubclass < ZJITSuperEightArgs
          def eight(a, b, c, d, e, f, g, h)
            super
          end
        end

        def test
          ZJITSuperEightArgsSubclass.new.eight(1, 2, 3, 4, 5, 6, 7, 8)
        end

        test
        test
        test
    "#), @"[1, 2, 3, 4, 5, 6, 7, 8]");
}

// Repro for the production "Failed to get_opnd(vN)" panic
// (PriceRs::PricingService#build_rust_adjustment_from_row, introduced by #17186).
//
// A regular send to a C method with 8 fixed args is reduced to a CCallWithFrame
// with recv + 8 = 9 operands, which exceeds C_ARG_OPNDS.len() (6 on x86_64, 8 on
// arm64). gen_insn bails with `return Err(*state)`; the caller emits a side exit and
// `break`s out of the block. But the call's *result* is stored in a local and used in
// a *later* basic block (the `if` arm here). Because codegen bailed before assigning
// a LIR operand to the result, compiling that later block calls get_opnd(result) on a
// None entry and panics. The existing `test_invokesuper_to_cfunc_with_too_many_args_exits`
// does not catch this because there the call result is the method's tail value and is
// not referenced past the bailed block.
//
// NOTE: This currently ABORTS with `Failed to get_opnd(vN)` (the bug). The snapshot
// below is the expected behavior once the backend exits cleanly: `flag` is true so
// `test` returns the cfunc's result, the array [1, 2, 3, 4, 5, 6, 7, 8].
#[test]
fn test_ccall_with_frame_too_many_args_result_used_in_later_block() {
    unsafe extern "C" fn test_eight_args(
        _self: VALUE,
        a: VALUE,
        b: VALUE,
        c: VALUE,
        d: VALUE,
        e: VALUE,
        f: VALUE,
        g: VALUE,
        h: VALUE,
    ) -> VALUE {
        unsafe { rb_ary_new_from_args(8, a, b, c, d, e, f, g, h) }
    }

    with_rubyvm(|| {
        let klass = define_class("ZJITEightArgs", unsafe { rb_cObject });
        unsafe {
            rb_define_method(
                klass,
                c"eight".as_ptr(),
                Some(std::mem::transmute::<
                    unsafe extern "C" fn(VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE) -> VALUE,
                    unsafe extern "C" fn(VALUE) -> VALUE,
                >(test_eight_args)),
                8,
            );
        }
    });

    assert_snapshot!(assert_compiles_allowing_exits(r#"
        def test(obj, flag)
          priceable = obj.eight(1, 2, 3, 4, 5, 6, 7, 8)
          if flag
            priceable
          else
            nil
          end
        end

        obj = ZJITEightArgs.new
        test(obj, true)  # profile receiver class
        test(obj, true)  # compile -> currently panics: Failed to get_opnd(vN)
        test(obj, true)
    "#), @"[1, 2, 3, 4, 5, 6, 7, 8]");
}

// Assert that a C method defined with rb_define_method() observes exactly the
// argument values that were passed at the Ruby level. The 7-arg method plus
// the receiver fills all 8 AAPCS64 argument registers on arm64 (x86_64 falls
// back to a dynamic send); the 10-arg method exceeds the argument registers
// on both platforms.
#[test]
fn test_cfunc_asserts_argument_values() {
    unsafe extern "C" fn assert_seven_args(
        _self: VALUE,
        a: VALUE,
        b: VALUE,
        c: VALUE,
        d: VALUE,
        e: VALUE,
        f: VALUE,
        g: VALUE,
    ) -> VALUE {
        assert_eq!(a, VALUE::fixnum_from_usize(1));
        assert_eq!(b, VALUE::fixnum_from_usize(2));
        assert_eq!(c, VALUE::fixnum_from_usize(3));
        assert_eq!(d, VALUE::fixnum_from_usize(4));
        assert_eq!(e, VALUE::fixnum_from_usize(5));
        assert_eq!(f, VALUE::fixnum_from_usize(6));
        assert_eq!(g, VALUE::fixnum_from_usize(7));
        Qtrue
    }

    unsafe extern "C" fn assert_ten_args(
        _self: VALUE,
        a: VALUE,
        b: VALUE,
        c: VALUE,
        d: VALUE,
        e: VALUE,
        f: VALUE,
        g: VALUE,
        h: VALUE,
        i: VALUE,
        j: VALUE,
    ) -> VALUE {
        assert_eq!(a, VALUE::fixnum_from_usize(1));
        assert_eq!(b, VALUE::fixnum_from_usize(2));
        assert_eq!(c, VALUE::fixnum_from_usize(3));
        assert_eq!(d, VALUE::fixnum_from_usize(4));
        assert_eq!(e, VALUE::fixnum_from_usize(5));
        assert_eq!(f, VALUE::fixnum_from_usize(6));
        assert_eq!(g, VALUE::fixnum_from_usize(7));
        assert_eq!(h, VALUE::fixnum_from_usize(8));
        assert_eq!(i, VALUE::fixnum_from_usize(9));
        assert_eq!(j, VALUE::fixnum_from_usize(10));
        Qtrue
    }

    with_rubyvm(|| {
        let klass = define_class("ZJITArgValues", unsafe { rb_cObject });
        unsafe {
            rb_define_method(
                klass,
                c"seven".as_ptr(),
                Some(std::mem::transmute::<
                    unsafe extern "C" fn(VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE) -> VALUE,
                    unsafe extern "C" fn(VALUE) -> VALUE,
                >(assert_seven_args)),
                7,
            );
            rb_define_method(
                klass,
                c"ten".as_ptr(),
                Some(std::mem::transmute::<
                    unsafe extern "C" fn(VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE) -> VALUE,
                    unsafe extern "C" fn(VALUE) -> VALUE,
                >(assert_ten_args)),
                10,
            );
        }
    });

    assert_snapshot!(assert_compiles_allowing_exits(r#"
        def test(obj)
          [obj.seven(1, 2, 3, 4, 5, 6, 7), obj.ten(1, 2, 3, 4, 5, 6, 7, 8, 9, 10)]
        end

        obj = ZJITArgValues.new
        test(obj)
        test(obj)
        test(obj)
    "#), @"[true, true]");
}

#[test]
fn test_ccall_keeps_caller_stack_across_call() {
    unsafe extern "C" fn two_with_callback(recv: VALUE, a: VALUE, b: VALUE) -> VALUE {
        unsafe {
            rb_funcallv(recv, rb_intern(c"callback".as_ptr()), 0, std::ptr::null());
            rb_ary_new_from_args(2, a, b)
        }
    }

    unsafe extern "C" fn variadic_with_callback(argc: std::os::raw::c_int, argv: *const VALUE, recv: VALUE) -> VALUE {
        unsafe {
            rb_funcallv(recv, rb_intern(c"callback".as_ptr()), 0, std::ptr::null());
            let ary = rb_ary_new_capa(argc.into());
            for i in 0..usize::try_from(argc).unwrap() {
                rb_ary_push(ary, *argv.add(i));
            }
            ary
        }
    }

    with_rubyvm(|| {
        let klass = define_class("ZJITCallbackC", unsafe { rb_cObject });
        unsafe {
            rb_define_method(
                klass,
                c"two".as_ptr(),
                Some(std::mem::transmute::<
                    unsafe extern "C" fn(VALUE, VALUE, VALUE) -> VALUE,
                    unsafe extern "C" fn(VALUE) -> VALUE,
                >(two_with_callback)),
                2,
            );
            rb_define_method(
                klass,
                c"var".as_ptr(),
                Some(std::mem::transmute::<
                    unsafe extern "C" fn(std::os::raw::c_int, *const VALUE, VALUE) -> VALUE,
                    unsafe extern "C" fn(VALUE) -> VALUE,
                >(variadic_with_callback)),
                -1,
            );
        }
    });

    assert_snapshot!(assert_compiles_allowing_exits(r#"
        class ZJITCallbackC
          attr_writer :raise_error

          def callback
            GC.start
            Array.new(100) { |i| "garbage#{i}" }
            raise "error" if @raise_error
          end
        end

        def test(obj, s)
          [s + "a", [s].first, obj.two(s + "b", 2), obj.var(s + "c", 3, s + "d"), s + "e"]
        end

        def test_rescue(obj, s)
          [s + "a", (obj.two(s + "b", 2) rescue s + "r"), (obj.var(s + "c", 3) rescue s + "v"), s + "e"]
        end

        obj = ZJITCallbackC.new
        raising = ZJITCallbackC.new
        raising.raise_error = true
        test(obj, "s")
        test(obj, "s")
        test_rescue(raising, "s")
        test_rescue(raising, "s")
        [test(obj, "s"), test_rescue(raising, "s"), test_rescue(obj, "s")]
    "#), @r#"[["sa", "s", ["sb", 2], ["sc", 3, "sd"], "se"], ["sa", "sr", "sv", "se"], ["sa", ["sb", 2], ["sc", 3], "se"]]"#);
}

#[test]
fn test_string_new_preserves_string_arg() {
    assert_snapshot!(inspect(r#"
        def test
          str = "hello"
          String.new(str)
          :ok
        end

        test
        test
    "#), @":ok");
}

#[test]
fn test_invokesuper_multilevel() {
    assert_snapshot!(inspect(r#"
        class A
          def foo
            "A"
          end
        end

        class B < A
          def foo
            ["B", super]
          end
        end

        class C < B
          def foo
            ["C", super]
          end
        end

        def test
          C.new.foo
        end

        test  # profile invokesuper
        test  # compile + run compiled code
    "#), @r#"["C", ["B", "A"]]"#);
}

#[test]
fn test_invokesuper_forwards_block_implicitly() {
    assert_snapshot!(inspect(r#"
        class A
          def foo
            block_given? ? yield : "no_block"
          end
        end

        class B < A
          def foo
            ["B", super]  # should forward the block from caller
          end
        end

        def test
          B.new.foo { "forwarded_block" }
        end

        test  # profile invokesuper
        test  # compile + run compiled code
    "#), @r#"["B", "forwarded_block"]"#);
}

#[test]
fn test_invokesuper_forwards_block_implicitly_with_args() {
    eval(r#"
        class A
          def foo(x)
            [x, (block_given? ? yield : "no_block")]
          end
        end

        class B < A
          def foo(x)
            ["B", super(x)]  # explicit args, but block should still be forwarded
          end
        end

        def test
          B.new.foo("arg_value") { "forwarded" }
        end

        test  # profile
    "#);
    assert_snapshot!(assert_compiles("test"), @r#"["B", ["arg_value", "forwarded"]]"#);
}

#[test]
fn test_invokesuper_recompiles_when_block_appears() {
    set_call_threshold(2);
    eval(r#"
        class A
          def foo(x) = block_given? ? yield(x) : x
        end

        class B < A
          def foo(x) = super(x)
        end

        B.new.foo(1); B.new.foo(1)
    "#);
    let num_profiles = get_option!(num_profiles);
    for _ in 0..num_profiles + 2 {
        eval("B.new.foo(1) { _1 + 1 }");
    }
    assert_snapshot!(assert_compiles("[B.new.foo(1), B.new.foo(1) { _1 + 1 }]"), @"[1, 2]");
}

#[test]
fn test_invokesuper_with_own_block_ignores_frame_block() {
    set_call_threshold(2);
    eval(r#"
        class A
          def implicit = block_given?
          def block_arg = block_given?
          def literal_block = block_given?
        end

        class B < A
          def implicit = super
          def block_arg(&b) = super(&b)
          def literal_block = super { 1 }
        end
    "#);
    for _ in 0..get_option!(num_profiles) + 2 {
        eval("b = B.new; b.implicit { 0 }; b.block_arg { 0 }; b.literal_block { 0 }");
    }
    let saw_block = |name: &str| {
        let iseq = get_method_iseq("B.new", name);
        let payload = get_or_create_iseq_payload(iseq);
        let size = unsafe { get_iseq_encoded_size(iseq) } as usize;
        assert!((0..size).any(|idx| payload.profile.get_super_method_entry(idx).is_some()), "{name} was not profiled");
        (0..size).any(|idx| payload.profile.super_saw_block(idx))
    };
    assert!(saw_block("implicit"));
    assert!(!saw_block("block_arg"));
    assert!(!saw_block("literal_block"));
}

#[test]
fn test_invokesuper_forwards_block_implicitly_no_block_given() {
    assert_snapshot!(inspect(r#"
        class A
          def foo
            block_given? ? yield : "no_block"
          end
        end

        class B < A
          def foo
            ["B", super]  # no block given by caller
          end
        end

        def test
          B.new.foo  # called without a block
        end

        test  # profile
        test  # compile + run compiled code
    "#), @r#"["B", "no_block"]"#);
}

#[test]
fn test_invokesuper_forwards_block_implicitly_multilevel() {
    assert_snapshot!(inspect(r#"
        class A
          def foo
            block_given? ? yield : "no_block"
          end
        end

        class B < A
          def foo
            ["B", super]  # forwards block to A
          end
        end

        class C < B
          def foo
            ["C", super]  # forwards block to B, which forwards to A
          end
        end

        def test
          C.new.foo { "deep_block" }
        end

        test  # profile
        test  # compile + run compiled code
    "#), @r#"["C", ["B", "deep_block"]]"#);
}

#[test]
fn test_invokesuper_forwards_block_param() {
    assert_snapshot!(inspect(r#"
        class A
          def foo
            block_given? ? yield : "no_block"
          end
        end

        class B < A
          def foo(&block)
            ["B", super]  # should forward &block implicitly
          end
        end

        def test
          B.new.foo { "block_param_forwarded" }
        end

        test  # profile
        test  # compile + run compiled code
    "#), @r#"["B", "block_param_forwarded"]"#);
}

#[test]
fn test_invokesuper_with_blockarg() {
    assert_snapshot!(inspect(r#"
        class A
          def foo
            block_given? ? yield : "no block"
          end
        end

        class B < A
          def foo(&blk)
            other_block = proc { "different block" }
            ["B", super(&other_block)]
          end
        end

        def test
          B.new.foo { "passed block" }
        end

        test  # profile
        test  # compile + run compiled code
    "#), @r#"["B", "different block"]"#);
}

#[test]
fn test_invokesuper_with_symbol_to_proc() {
    assert_snapshot!(inspect(r#"
        class A
          def foo(items, &blk)
            items.map(&blk)
          end
        end

        class B < A
          def foo(items)
            ["B", super(items, &:succ)]
          end
        end

        def test
          B.new.foo([2, 4, 6])
        end

        test  # profile
        test  # compile + run compiled code
    "#), @r#"["B", [3, 5, 7]]"#);
}

#[test]
fn test_invokesuper_with_splat() {
    assert_snapshot!(inspect(r#"
        class A
          def foo(a, b, c)
            a + b + c
          end
        end

        class B < A
          def foo(*args)
            ["B", super(*args)]
          end
        end

        def test
          B.new.foo(1, 2, 3)
        end

        test  # profile
        test  # compile + run compiled code
    "#), @r#"["B", 6]"#);
}

#[test]
fn test_invokesuper_with_kwargs() {
    assert_snapshot!(inspect(r#"
        class A
          def foo(x:, y:)
            "x=#{x}, y=#{y}"
          end
        end

        class B < A
          def foo(x:, y:)
            ["B", super(x: x, y: y)]
          end
        end

        def test
          B.new.foo(x: 1, y: 2)
        end

        test  # profile
        test  # compile + run compiled code
    "#), @r#"["B", "x=1, y=2"]"#);
}

#[test]
fn test_invokesuper_with_kw_splat() {
    assert_snapshot!(inspect(r#"
        class A
          def foo(x:, y:)
            "x=#{x}, y=#{y}"
          end
        end

        class B < A
          def foo(**kwargs)
            ["B", super(**kwargs)]
          end
        end

        def test
          B.new.foo(x: 1, y: 2)
        end

        test  # profile
        test  # compile + run compiled code
    "#), @r#"["B", "x=1, y=2"]"#);
}

#[test]
fn test_invokesuper_with_include() {
    assert_snapshot!(inspect(r#"
        class A
          def foo
            "A"
          end
        end

        class B < A
          def foo
            ["B", super]
          end
        end

        def test
          B.new.foo
        end

        test  # profile invokesuper (super -> A#foo)
        test  # compile with super -> A#foo

        # Now include a module in B that defines foo - super should go to M#foo instead
        module M
          def foo
            "M"
          end
        end
        B.include(M)

        test  # should call M#foo, not A#foo
    "#), @r#"["B", "M"]"#);
}

#[test]
fn test_invokesuper_with_prepend() {
    assert_snapshot!(inspect(r#"
        class A
          def foo
            "A"
          end
        end

        class B < A
          def foo
            ["B", super]
          end
        end

        def test
          B.new.foo
        end

        test  # profile invokesuper (super -> A#foo)
        test  # compile with super -> A#foo

        # Now prepend a module that defines foo - super should go to M#foo instead
        module M
          def foo
            "M"
          end
        end
        A.prepend(M)

        test  # should call M#foo, not A#foo
    "#), @r#"["B", "M"]"#);
}

#[test]
fn test_invokesuper_with_keyword_args() {
    assert_snapshot!(inspect(r#"
        class A
          def foo(attributes = {})
            @attributes = attributes
          end
        end

        class B < A
          def foo(content = '')
            super(content: content)
          end
        end

        def test
          B.new.foo("image data")
        end

        test
        test
    "#), @r#"{content: "image data"}"#);
}

#[test]
fn test_invokesuper_with_optional_keyword_args() {
    assert_snapshot!(inspect("
        class Parent
          def foo(a, b: 2, c: 3) = [a, b, c]
        end

        class Child < Parent
          def foo(a) = super(a)
        end

        def test = Child.new.foo(1)

        test
        test
    "), @"[1, 2, 3]");
}

#[test]
fn test_invokesuperforward() {
    assert_snapshot!(inspect("
        class A
          def foo(a,b,c) = [a,b,c]
        end

        class B < A
          def foo(...) = super
        end

        def test
          B.new.foo(1, 2, 3)
        end

        test
        test
    "), @"[1, 2, 3]");
}

#[test]
fn test_invokesuperforward_with_args_kwargs_and_block() {
    assert_snapshot!(inspect("
        class A
          def foo(*args, **kwargs, &block)
            [args, kwargs, block&.call]
          end
        end

        class B < A
          def foo(...) = super
        end

        def test
          B.new.foo(1, 2, x: 3) { 4 }
        end

        test
        test
    "), @"[[1, 2], {x: 3}, 4]");
}

#[test]
fn test_send_with_non_constant_keyword_default() {
    assert_snapshot!(inspect("
        def dbl(x = 1) = x * 2

        def foo(a: dbl, b: dbl(2), c: dbl(2 ** 3))
          [a, b, c]
        end

        def test
          [
            foo,
            foo(a: 10),
            foo(b: 20),
            foo(c: 30),
            foo(a: 10, b: 20, c: 30)
          ]
        end

        test
        test
    "), @"[[2, 4, 16], [10, 4, 16], [2, 20, 16], [2, 4, 30], [10, 20, 30]]");
}

#[test]
fn test_send_with_non_constant_keyword_default_not_evaluated_when_provided() {
    assert_snapshot!(inspect("
        def foo(a: raise, b: raise, c: raise)
          [a, b, c]
        end

        def test
          foo(a: 1, b: 2, c: 3)
        end

        test
        test
    "), @"[1, 2, 3]");
}

#[test]
fn test_send_with_non_constant_keyword_default_evaluated_when_not_provided() {
    assert_snapshot!(inspect(r#"
        def raise_a = raise "a"
        def raise_b = raise "b"
        def raise_c = raise "c"

        def foo(a: raise_a, b: raise_b, c: raise_c)
          [a, b, c]
        end

        def test_a
          foo(b: 2, c: 3)
        rescue RuntimeError => e
          e.message
        end

        def test_b
          foo(a: 1, c: 3)
        rescue RuntimeError => e
          e.message
        end

        def test_c
          foo(a: 1, b: 2)
        rescue RuntimeError => e
          e.message
        end

        def test
          [test_a, test_b, test_c]
        end

        test
        test
    "#), @r#"["a", "b", "c"]"#);
}

#[test]
fn test_send_with_non_constant_keyword_default_jit_to_jit() {
    assert_snapshot!(inspect("
        def make_default(x) = x * 2

        def callee(a: make_default(1), b: make_default(2), c: make_default(3))
          [a, b, c]
        end

        def caller_method
          callee
        end

        # Warm up callee first so it gets JITted
        callee
        callee

        # Now warm up caller - this creates JIT-to-JIT call
        caller_method
        caller_method
    "), @"[2, 4, 6]");
}

#[test]
fn test_send_with_non_constant_keyword_default_side_exit() {
    assert_snapshot!(inspect("
        def make_b = 2

        def callee(a: 1, b: make_b, c: 3)
          x = binding.local_variable_get(:a)
          y = binding.local_variable_get(:b)
          z = binding.local_variable_get(:c)
          [x, y, z]
        end

        def test
          callee(a: 10, c: 30)
        end

        test
        test
    "), @"[10, 2, 30]");
}

#[test]
fn test_send_with_non_constant_keyword_default_evaluation_order() {
    assert_snapshot!(inspect(r#"
        def log(x)
          $order << x
          x
        end

        def foo(a: log("a"), b: log("b"), c: log("c"))
          [a, b, c]
        end

        def test
          results = []

          $order = []
          foo
          results << $order.dup

          $order = []
          foo(a: "A")
          results << $order.dup

          $order = []
          foo(b: "B")
          results << $order.dup

          $order = []
          foo(c: "C")
          results << $order.dup

          results
        end

        test
        test
    "#), @r#"[["a", "b", "c"], ["b", "c"], ["a", "c"], ["a", "b"]]"#);
}

#[test]
fn test_send_with_too_many_non_constant_keyword_defaults() {
    assert_snapshot!(inspect("
        def many_kwargs( k1: 1, k2: 2, k3: 3, k4: 4, k5: 5, k6: 6, k7: 7, k8: 8, k9: 9, k10: 10, k11: 11, k12: 12, k13: 13, k14: 14, k15: 15, k16: 16, k17: 17, k18: 18, k19: 19, k20: 20, k21: 21, k22: 22, k23: 23, k24: 24, k25: 25, k26: 26, k27: 27, k28: 28, k29: 29, k30: 30, k31: 31, k32: 32, k33: 33, k34: k33 + 1) = k1 + k34
        def t = many_kwargs
        t
        t
    "), @"35");
}

#[test]
fn test_invokebuiltin_delegate() {
    assert_snapshot!(inspect("
        def test = [].clone(freeze: true)
        r = test
        r2 = test
        [r2, r2.frozen?]
    "), @"[[], true]");
}

#[test]
fn test_invokebuiltin_many_args() {
    // Time#initialize calls the time_init_args builtin with 7 arguments
    // (9 C arguments including ec and self), which don't fit in argument
    // registers and exercise stack arguments in CCall.
    assert_snapshot!(inspect("
        def test = Time.new(1992, 9, 23, 23, 0, 0, 3600)
        test
        test
    "), @"1992-09-23 23:00:00 +0100");
}

#[test]
fn test_kernel_integer_exception_false_returns_nil() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits("
            def test = Integer('x', exception: false) ? 1 : 0;
            test
            test
        "), @"0");
    });
}

#[test]
fn test_kernel_float_exception_false_returns_nil() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits("
            def test = Float('x', exception: false) ? 1 : 0;
            test
            test
        "), @"0");
    });
}

#[test]
fn test_opt_plus_const() {
    assert_snapshot!(inspect("
        def test = 1 + 2
        test # profile opt_plus
        test
    "), @"3");
}

#[test]
fn test_opt_plus_fixnum() {
    assert_snapshot!(inspect("
        def test(a, b) = a + b
        test(0, 1) # profile opt_plus
        test(1, 2)
    "), @"3");
}

#[test]
fn test_opt_plus_chain() {
    assert_snapshot!(inspect("
        def test(a, b, c) = a + b + c
        test(0, 1, 2) # profile opt_plus
        test(1, 2, 3)
    "), @"6");
}

#[test]
fn test_opt_plus_left_imm() {
    assert_snapshot!(inspect("
        def test(a) = 1 + a
        test(1) # profile opt_plus
        test(2)
    "), @"3");
}

#[test]
fn test_opt_plus_type_guard_exit() {
    assert_snapshot!(inspect("
        def test(a) = 1 + a
        test(1) # profile opt_plus
        [test(2), test(2.0)]
    "), @"[3, 3.0]");
}

#[test]
fn test_opt_plus_type_guard_exit_with_locals() {
    assert_snapshot!(inspect("
        def test(a)
          local = 3
          1 + a + local
        end
        test(1) # profile opt_plus
        [test(2), test(2.0)]
    "), @"[6, 6.0]");
}

#[test]
fn test_opt_plus_type_guard_nested_exit() {
    assert_snapshot!(inspect("
        def side_exit(n) = 1 + n
        def jit_frame(n) = 1 + side_exit(n)
        def entry(n) = jit_frame(n)
        entry(2) # profile send
        [entry(2), entry(2.0)]
    "), @"[4, 4.0]");
}

#[test]
fn test_opt_plus_type_guard_nested_exit_with_locals() {
    assert_snapshot!(inspect("
        def side_exit(n)
          local = 2
          1 + n + local
        end
        def jit_frame(n)
          local = 3
          1 + side_exit(n) + local
        end
        def entry(n) = jit_frame(n)
        entry(2) # profile send
        [entry(2), entry(2.0)]
    "), @"[9, 9.0]");
}

#[test]
fn test_opt_minus() {
    assert_snapshot!(inspect("
        def test(a, b) = a - b
        test(2, 1) # profile opt_minus
        test(6, 4)
    "), @"2");
}

#[test]
fn test_opt_mult() {
    assert_snapshot!(inspect("
        def test(a, b) = a * b
        test(1, 2) # profile opt_mult
        test(2, 3)
    "), @"6");
}

#[test]
fn test_opt_mult_overflow() {
    assert_snapshot!(inspect("
        def test(a, b)
          a * b
        end
        test(1, 1) # profile opt_mult

        r1 = test(2, 3)
        r2 = test(2, -3)
        r3 = test(2 << 40, 2 << 41)
        r4 = test(2 << 40, -2 << 41)
        r5 = test(1 << 62, 1 << 62)

        [r1, r2, r3, r4, r5]
    "), @"[6, -6, 9671406556917033397649408, -9671406556917033397649408, 21267647932558653966460912964485513216]");
}

#[test]
fn test_opt_plus_overflow() {
    assert_snapshot!(inspect("
        def test(a, b)
          a + b
        end
        test(1, 2) # profile opt_plus

        r1 = test(2, 3)
        r2 = test(4611686018427387903, 1)    # FIXNUM_MAX + 1 overflows
        r3 = test(-4611686018427387904, -1)  # FIXNUM_MIN - 1 overflows

        [r1, r2, r3]
    "), @"[5, 4611686018427387904, -4611686018427387905]");
}

#[test]
fn test_side_exit_count_without_stats() {
    // side_exit_count is incremented by materialize_exit_trampoline, not by --zjit-stats code.
    ensure_rubyvm(); // ZJITState and options are not available until the VM is booted
    assert!(!get_option!(stats));
    let exits_before = crate::stats::total_exit_count();
    let side_exit_count_before = crate::state::ZJITState::get_counters().side_exit_count;
    assert_snapshot!(assert_compiles_allowing_exits("
        def test(a, b) = a + b
        test(1, 2) # profile opt_plus
        test(1, 2) # compile
        [test(4611686018427387903, 1), test(-4611686018427387904, -1)] # overflow twice
    "), @"[4611686018427387904, -4611686018427387905]");
    let side_exit_count = crate::state::ZJITState::get_counters().side_exit_count - side_exit_count_before;
    assert_eq!(2, crate::stats::total_exit_count() - exits_before);
    assert_eq!(2, side_exit_count);
}

#[test]
fn test_opt_minus_overflow() {
    assert_snapshot!(inspect("
        def test(a, b)
          a - b
        end
        test(6, 4) # profile opt_minus

        r1 = test(6, 4)
        r2 = test(4611686018427387903, -1)   # FIXNUM_MAX - (-1) overflows
        r3 = test(-4611686018427387904, 1)   # FIXNUM_MIN - 1 overflows

        [r1, r2, r3]
    "), @"[2, 4611686018427387904, -4611686018427387905]");
}

#[test]
fn test_fixnum_lshift() {
    assert_snapshot!(inspect("
        def test(a) = a << 3
        test(1) # profile opt_ltlt

        [test(5), test(0), test(-5)]
    "), @"[40, 0, -40]");
}

#[test]
fn test_fixnum_lshift_overflow() {
    assert_snapshot!(inspect("
        def test(a) = a << 3
        test(1) # profile opt_ltlt

        r1 = test(1 << 60)
        r2 = test(-(1 << 60))

        [r1, r2]
    "), @"[9223372036854775808, -9223372036854775808]");
}

#[test]
fn test_opt_eq() {
    eval("
        def test(a, b) = a == b
        test(0, 2) # profile opt_eq
    ");
    assert_contains_opcode("test", YARVINSN_opt_eq);
    assert_snapshot!(assert_compiles("[test(1, 1), test(0, 1)]"), @"[true, false]");
}

#[test]
fn test_opt_eq_with_minus_one() {
    eval("
        def test(a) = a == -1
        test(1) # profile opt_eq
    ");
    assert_contains_opcode("test", YARVINSN_opt_eq);
    assert_snapshot!(assert_compiles("[test(0), test(-1)]"), @"[false, true]");
}

#[test]
fn test_opt_neq_dynamic() {
    eval("
        def test(a, b) = a != b
        test(0, 2) # profile opt_neq
    ");
    assert_contains_opcode("test", YARVINSN_opt_neq);
    assert_snapshot!(assert_compiles("[test(1, 1), test(0, 1)]"), @"[false, true]");
}

#[test]
fn test_opt_neq_fixnum() {
    assert_snapshot!(inspect("
        def test(a, b) = a != b
        test(0, 2) # profile opt_neq
        [test(1, 1), test(0, 1)]
    "), @"[false, true]");
}

#[test]
fn test_opt_neq_string_nil() {
    assert_snapshot!(inspect(r#"
        def test(str) = str != nil
        test("x") # profile opt_neq
        [test("x"), test(nil)]
    "#), @"[true, false]");
}

#[test]
fn test_opt_neq_polymorphic() {
    set_call_threshold(5);
    eval("
        class AlwaysEqual
          def ==(other) = true
        end
        def test(type) = type != :aria && type != :class
        test(nil)
        test(:data)
        test(nil)
        test(:aria)
    ");
    assert_contains_opcode("test", YARVINSN_opt_neq);
    // An unprofiled receiver uses the original Send without leaving compiled code.
    assert_snapshot!(assert_compiles("[test(nil), test(:data), test(:aria), test(:class), test(AlwaysEqual.new)]"), @"[true, true, false, false, false]");
}

#[test]
fn test_opt_neq_polymorphic_redefined_neq() {
    set_call_threshold(5);
    eval("
        class CustomNeq
          def !=(other) = :custom
        end
        def test(a, b) = a != b
        test(nil, 1)
        test(CustomNeq.new, 1)
        test(nil, 1)
        test(CustomNeq.new, 1)
    ");
    assert_snapshot!(assert_compiles_allowing_exits("
        result = [test(nil, 1), test(CustomNeq.new, 1)]
        class NilClass
          def !=(other) = :redefined
        end
        result << test(nil, 1) << test(CustomNeq.new, 1)
    "), @"[true, :custom, :redefined, :custom]");
}

#[test]
fn test_opt_neq_polymorphic_redefined_eq() {
    set_call_threshold(5);
    eval("
        class IdentityEq; end
        class CustomEq
          def ==(other) = other == 1
        end
        def test(a, b) = a != b
        $obj = IdentityEq.new
        test($obj, 1)
        test(CustomEq.new, 1)
        test($obj, 1)
        test(CustomEq.new, 1)
    ");
    assert_snapshot!(assert_compiles_allowing_exits("
        result = [test($obj, $obj), test(CustomEq.new, 1), test(CustomEq.new, 2)]
        class IdentityEq
          def ==(other) = false
        end
        result << test($obj, $obj)
    "), @"[false, false, true, true]");
}

#[test]
fn test_opt_neq_polymorphic_refined() {
    set_call_threshold(5);
    // BasicObject#!= calls #== without the caller's refinements.
    assert_snapshot!(inspect("
        module NeqRefine
          refine(NilClass) { def !=(other) = :refined }
          refine(Symbol) { def ==(other) = true }
        end
        def plain(a, b) = a != b
        using NeqRefine
        def refined(a, b) = a != b
        calls = -> { [refined(nil, 1), refined(:a, 1), plain(nil, 1), plain(:a, 1)] }
        4.times { calls.() }
        calls.()
    "), @"[:refined, true, true, true]");
}

#[test]
fn test_opt_neq_polymorphic_method_missing() {
    set_call_threshold(5);
    eval("
        class MissingNeq
          undef_method :!=
          def method_missing(name, *args) = [name, args]
        end
        class MissingEq
          undef_method :==
          def method_missing(name, *args) = [name, args]
        end
        def test(a, b) = a != b
        test(MissingNeq.new, 1)
        test(MissingEq.new, 1)
        test(MissingNeq.new, 1)
        test(MissingEq.new, 1)
    ");
    assert_snapshot!(assert_compiles("[test(MissingNeq.new, 1), test(MissingEq.new, 1)]"), @"[[:!=, [1]], false]");
}

#[test]
fn test_opt_neq_polymorphic_truthiness() {
    set_call_threshold(5);
    eval("
        class EqResult
          def initialize(result) = @result = result
          def ==(other) = @result
        end
        class EqOther < EqResult; end
        def test(a, b) = a != b
        test(EqResult.new(nil), 1)
        test(EqOther.new(0), 1)
        test(EqResult.new(false), 1)
        test(EqOther.new(true), 1)
    ");
    assert_snapshot!(assert_compiles("
        [nil, false, true, 0, :sym, Object.new].flat_map { [test(EqResult.new(it), 1), test(EqOther.new(it), 1)] }
    "), @"[true, true, true, true, false, false, false, false, false, false, false, false]");
}

#[test]
fn test_opt_neq_polymorphic_basic_object() {
    set_call_threshold(5);
    eval("
        class Bare < BasicObject; end
        class BareEq < BasicObject
          def ==(other) = :equal
        end
        def test(a, b) = a != b
        $bare = Bare.new
        test($bare, 1)
        test(BareEq.new, 1)
        test($bare, 1)
        test(BareEq.new, 1)
    ");
    assert_snapshot!(assert_compiles("[test($bare, $bare), test($bare, 1), test(BareEq.new, 1), test(BasicObject.new, 1)]"), @"[false, true, false, true]");
}

#[test]
fn test_array_eq_nil_respond_to_missing_defined() {
    eval("
        $calls = 0
        def test(ary) = ary == nil
        test([])
    ");
    assert_contains_opcode("test", YARVINSN_opt_eq);
    // Array#== asks nil whether it responds to to_ary, which calls respond_to_missing?
    assert_snapshot!(assert_compiles("
        result = [test([])]
        class NilClass
          def respond_to_missing?(name, include_private) = name == :to_ary ? ($calls += 1; false) : super
        end
        result << test([]) << $calls
    "), @"[false, false, 1]");
}

#[test]
fn test_string_eq_nil_respond_to_missing_defined() {
    eval(r#"
        $calls = 0
        def test(str) = str == nil
        test("x")
    "#);
    assert_contains_opcode("test", YARVINSN_opt_eq);
    // String#== asks nil whether it responds to to_str, which calls respond_to_missing?
    assert_snapshot!(assert_compiles(r#"
        result = [test("x")]
        class NilClass
          def respond_to_missing?(name, include_private) = name == :to_str ? ($calls += 1; false) : super
        end
        result << test("x") << $calls
    "#), @"[false, false, 1]");
}

#[test]
fn test_respond_to_private_respond_to_missing_defined() {
    eval("
        class C
          private def foo = 1
        end
        def test(o) = o.respond_to?(:foo)
        test(C.new)
    ");
    assert_contains_opcode("test", YARVINSN_opt_send_without_block);
    // respond_to? falls back to respond_to_missing? for private methods
    assert_snapshot!(assert_compiles("
        result = [test(C.new)]
        class C
          def respond_to_missing?(name, include_private) = name == :foo || super
        end
        result << test(C.new)
    "), @"[false, true]");
}

#[test]
fn test_opt_neq_truthy_result_with_overridden_not() {
    eval(r#"
        class TruthyResult
          def ! = :overridden
        end
        class CustomEq
          def ==(other) = TruthyResult.new
        end
        def test(obj) = obj != nil
        obj = CustomEq.new
        test(obj)
        test(obj)
    "#);
    assert_snapshot!(assert_compiles("test(CustomEq.new)"), @"false");
}

#[test]
fn test_opt_neq_truthiness() {
    with_inlining(|| {
        eval(r#"
            class CustomEq
              def initialize(result) = @result = result
              def ==(other) = @result
            end
            def test(obj) = obj != nil
            test(CustomEq.new(nil))
            test(CustomEq.new(false))
            test(CustomEq.new(true))
            test(CustomEq.new(0))
            test(CustomEq.new(Object.new))
        "#);
        assert_snapshot!(assert_compiles(r#"
            [test(CustomEq.new(nil)), test(CustomEq.new(false)),
             test(CustomEq.new(true)), test(CustomEq.new(0)),
             test(CustomEq.new(Object.new))]
        "#), @"[true, true, false, false, false]");
    });
}

#[test]
fn test_opt_neq_unused_result_preserves_eq_side_effect() {
    with_inlining(|| {
        eval(r#"
            class CustomEq
              attr_reader :calls
              def initialize = @calls = 0
              def ==(other)
                @calls += 1
                nil
              end
            end
            def test(obj)
              obj != nil
              5
            end
            $obj = CustomEq.new
            test($obj)
            test($obj)
        "#);
        assert_snapshot!(assert_compiles("[test($obj), $obj.calls]"), @"[5, 3]");
    });
}

#[test]
fn test_opt_neq_inlined_eq_side_exit_preserves_negation() {
    with_inlining(|| {
        eval(r#"
            class CustomEq
              def initialize = @value = true
              def ==(other) = @value
            end
            def test(obj) = obj != nil
            $obj = CustomEq.new
            test($obj)
            test($obj)
        "#);
        assert_snapshot!(assert_compiles_allowing_exits(r#"
            $obj.instance_variable_set(:@extra, 1)
            test($obj)
        "#), @"false");
    });
}

#[test]
fn test_opt_neq_string_same_operand() {
    assert_snapshot!(inspect(r#"
        def test(s) = s != s
        test("x") # profile opt_neq
        [test("x"), test("y")]
    "#), @"[false, false]");
    assert_contains_opcode("test", YARVINSN_opt_neq);
}

#[test]
fn test_opt_neq_string_distinct_literals() {
    assert_snapshot!(inspect(r#"
        def test = "a" != "b"
        test # profile opt_neq
        [test, test]
    "#), @"[true, true]");
    assert_contains_opcode("test", YARVINSN_opt_neq);
}

#[test]
fn test_opt_neq_string_one_side_known_literal() {
    assert_snapshot!(inspect(r#"
        def test(s) = "a" != s
        test("a") # profile opt_neq
        [test("a"), test("b")]
    "#), @"[false, true]");
    assert_contains_opcode("test", YARVINSN_opt_neq);
}

#[test]
fn test_opt_neq_string_distinct_objects() {
    assert_snapshot!(inspect(r#"
        def test(s, t) = s != t
        test("x", "x") # profile opt_neq
        [test("x", "x"), test("x", "y")]
    "#), @"[false, true]");
    assert_contains_opcode("test", YARVINSN_opt_neq);
}

#[test]
fn test_opt_eq_string_same_operand() {
    assert_snapshot!(inspect(r#"
        def test(s) = s == s
        test("x") # profile opt_eq
        [test("x"), test("y")]
    "#), @"[true, true]");
    assert_contains_opcode("test", YARVINSN_opt_eq);
}

#[test]
fn test_opt_eq_string_distinct_literals() {
    assert_snapshot!(inspect(r#"
        def test = "a" == "b"
        test # profile opt_eq
        [test, test]
    "#), @"[false, false]");
    assert_contains_opcode("test", YARVINSN_opt_eq);
}

#[test]
fn test_opt_eq_string_one_side_known_literal() {
    assert_snapshot!(inspect(r#"
        def test(s) = "a" == s
        test("a") # profile opt_eq
        [test("a"), test("b")]
    "#), @"[true, false]");
    assert_contains_opcode("test", YARVINSN_opt_eq);
}

#[test]
fn test_opt_eq_string_distinct_objects() {
    assert_snapshot!(inspect(r#"
        def test(s, t) = s == t
        test("x", "x") # profile opt_eq
        [test("x", "x"), test("x", "y")]
    "#), @"[true, false]");
    assert_contains_opcode("test", YARVINSN_opt_eq);
}

#[test]
fn test_opt_eq_string_symbol_arg_after_inlining() {
    eval(r#"
        # frozen_string_literal: true
        class Foo
          def self.bar(l, r) = l == r
        end
        def test(flag)
          foo = Foo
          if flag
            foo.bar("a", "b")
          else
            foo.bar("a", :sym)
          end
        end
    "#);
    assert_snapshot!(inspect(r#"
        test(true) # profile opt_eq in bar
        test(true) # compile test, inlining bar with a Symbol argument on the untaken branch
        [test(true), test(false)]
    "#), @"[false, false]");
}

#[test]
fn test_opt_eqq_string_same_operand() {
    assert_snapshot!(inspect(r#"
        def test(s) = s === s
        test("x") # profile opt_send_without_block
        [test("x"), test("y")]
    "#), @"[true, true]");
    assert_contains_opcode("test", YARVINSN_opt_send_without_block);
}

#[test]
fn test_opt_lt() {
    eval("
        def test(a, b) = a < b
        test(2, 3) # profile opt_lt
    ");
    assert_contains_opcode("test", YARVINSN_opt_lt);
    assert_snapshot!(assert_compiles("[test(0, 1), test(0, 0), test(1, 0)]"), @"[true, false, false]");
}

#[test]
fn test_opt_lt_with_literal_lhs() {
    eval("
        def test(n) = 2 < n
        test(2) # profile opt_lt
    ");
    assert_contains_opcode("test", YARVINSN_opt_lt);
    assert_snapshot!(assert_compiles("[test(1), test(2), test(3)]"), @"[false, false, true]");
}

#[test]
fn test_opt_le() {
    eval("
        def test(a, b) = a <= b
        test(2, 3) # profile opt_le
    ");
    assert_contains_opcode("test", YARVINSN_opt_le);
    assert_snapshot!(assert_compiles("[test(0, 1), test(0, 0), test(1, 0)]"), @"[true, true, false]");
}

#[test]
fn test_opt_gt() {
    eval("
        def test(a, b) = a > b
        test(2, 3) # profile opt_gt
    ");
    assert_contains_opcode("test", YARVINSN_opt_gt);
    assert_snapshot!(assert_compiles("[test(0, 1), test(0, 0), test(1, 0)]"), @"[false, false, true]");
}

#[test]
fn test_opt_empty_p() {
    eval("
        def test(x) = x.empty?
    ");
    assert_contains_opcode("test", YARVINSN_opt_empty_p);
    assert_snapshot!(assert_compiles_allowing_exits("[test([1]), test(\"1\"), test({})]"), @"[false, false, true]");
}

#[test]
fn test_opt_succ() {
    eval("
        def test(obj) = obj.succ
    ");
    assert_contains_opcode("test", YARVINSN_opt_succ);
    assert_snapshot!(assert_compiles_allowing_exits(r#"[test(-1), test("A")]"#), @r#"[0, "B"]"#);
}

#[test]
fn test_opt_and() {
    eval("
        def test(x, y) = x & y
    ");
    assert_contains_opcode("test", YARVINSN_opt_and);
    assert_snapshot!(assert_compiles_allowing_exits("[test(0b1101, 3), test([3, 2, 1, 4], [8, 1, 2, 3])]"), @"[1, [3, 2, 1]]");
}

#[test]
fn test_opt_or() {
    eval("
        def test(x, y) = x | y
    ");
    assert_contains_opcode("test", YARVINSN_opt_or);
    assert_snapshot!(assert_compiles_allowing_exits("[test(0b1000, 3), test([3, 2, 1], [1, 2, 3])]"), @"[11, [3, 2, 1]]");
}

#[test]
fn test_fixnum_and() {
    eval("
        def test(a, b) = a & b
    ");
    assert_contains_opcode("test", YARVINSN_opt_and);
    assert_snapshot!(assert_compiles("
        [
                  test(5, 3),
                  test(0b011, 0b110),
                  test(-0b011, 0b110)
                ]
    "), @"[1, 2, 4]");
}

#[test]
fn test_fixnum_and_side_exit() {
    eval("
        def test(a, b) = a & b
    ");
    assert_contains_opcode("test", YARVINSN_opt_and);
    assert_snapshot!(assert_compiles_allowing_exits("
        [
                  test(2, 2),
                  test(0b011, 0b110),
                  test(true, false)
                ]
    "), @"[2, 2, false]");
}

#[test]
fn test_fixnum_or() {
    eval("
        def test(a, b) = a | b
    ");
    assert_contains_opcode("test", YARVINSN_opt_or);
    assert_snapshot!(assert_compiles("
        [
                  test(5, 3),
                  test(1, 2),
                  test(1, -4)
                ]
    "), @"[7, 3, -3]");
}

#[test]
fn test_fixnum_or_side_exit() {
    eval("
        def test(a, b) = a | b
    ");
    assert_contains_opcode("test", YARVINSN_opt_or);
    assert_snapshot!(assert_compiles_allowing_exits("
        [
                  test(1, 2),
                  test(2, 2),
                  test(true, false)
                ]
    "), @"[3, 2, true]");
}

#[test]
fn test_fixnum_xor() {
    assert_snapshot!(inspect("
        def test(a, b) = a ^ b
        [
          test(5, 3),
          test(-5, 3),
          test(1, 2)
        ]
    "), @"[6, -8, 3]");
}

#[test]
fn test_fixnum_xor_side_exit() {
    assert_snapshot!(inspect("
        def test(a, b) = a ^ b
        [
          test(5, 3),
          test(5, 3),
          test(true, false)
        ]
    "), @"[6, 6, true]");
}

#[test]
fn test_fixnum_mul() {
    eval("
        C = 3
        def test(n) = C * n
        test(4)
        test(4)
    ");
    assert_contains_opcode("test", YARVINSN_opt_mult);
    assert_snapshot!(assert_compiles("test(4)"), @"12");
}

#[test]
fn test_fixnum_div() {
    eval("
        C = 48
        def test(n) = C / n
        test(4)
    ");
    assert_contains_opcode("test", YARVINSN_opt_div);
    assert_snapshot!(assert_compiles("test(4)"), @"12");
}

#[test]
fn test_fixnum_floor() {
    eval("
        C = 3
        def test(n) = C / n
        test(4)
    ");
    assert_contains_opcode("test", YARVINSN_opt_div);
    assert_snapshot!(assert_compiles("test(4)"), @"0");
}

#[test]
fn test_fixnum_mod() {
    eval("
        def test(a, b) = a % b
        test(13, 4) # profile opt_mod
    ");
    assert_contains_opcode("test", YARVINSN_opt_mod);
    assert_snapshot!(assert_compiles("[test(13, 4), test(13, 13), test(5, 7)]"), @"[1, 0, 5]");
}

#[test]
fn test_fixnum_mod_negative() {
    eval("
        def test(a, b) = a % b
        test(7, 3) # profile opt_mod
    ");
    assert_contains_opcode("test", YARVINSN_opt_mod);
    assert_snapshot!(assert_compiles("[test(-7, 3), test(7, -3), test(-7, -3)]"), @"[2, -2, -1]");
}

#[test]
fn test_fixnum_mod_pow2_constant() {
    // Modulo by a positive power-of-two constant is strength-reduced to FixnumAnd
    eval("
        def test(a) = a % 8
        test(13) # profile opt_mod
    ");
    assert_contains_opcode("test", YARVINSN_opt_mod);
    assert_snapshot!(assert_compiles("[test(13), test(8), test(0), test(-1), test(-8), test(4611686018427387903), test(-4611686018427387904)]"), @"[5, 0, 0, 7, 0, 7, 0]");
}

#[test]
fn test_fixnum_mod_one_constant() {
    eval("
        def test(a) = a % 1
        test(13) # profile opt_mod
    ");
    assert_contains_opcode("test", YARVINSN_opt_mod);
    assert_snapshot!(assert_compiles("[test(13), test(-13)]"), @"[0, 0]");
}

#[test]
fn test_fixnum_mod_negative_pow2_constant() {
    // Only positive power-of-two divisors are strength-reduced
    eval("
        def test(a) = a % -8
        test(13) # profile opt_mod
    ");
    assert_contains_opcode("test", YARVINSN_opt_mod);
    assert_snapshot!(assert_compiles("[test(13), test(-13)]"), @"[-3, -5]");
}

#[test]
fn test_fixnum_div_pow2_constant() {
    // Division by a positive power-of-two constant is strength-reduced to FixnumRShift
    eval("
        def test(a) = a / 8
        test(13) # profile opt_div
    ");
    assert_contains_opcode("test", YARVINSN_opt_div);
    assert_snapshot!(assert_compiles("[test(13), test(-13), test(0), test(-1), test(4611686018427387903), test(-4611686018427387904)]"), @"[1, -2, 0, -1, 576460752303423487, -576460752303423488]");
}

#[test]
fn test_fixnum_div_negative_pow2_constant() {
    // Only positive power-of-two divisors are strength-reduced
    eval("
        def test(a) = a / -8
        test(13) # profile opt_div
    ");
    assert_contains_opcode("test", YARVINSN_opt_div);
    assert_snapshot!(assert_compiles("[test(13), test(-13)]"), @"[-2, 1]");
}

#[test]
fn test_fixnum_aref_constant_index() {
    eval("
        def test(a) = a[12]
        test(4096) # profile opt_aref
    ");
    assert_contains_opcode("test", YARVINSN_opt_aref);
    assert_snapshot!(assert_compiles("[test(4096), test(4095), test(0), test(-1), test(-4096)]"), @"[1, 0, 0, 1, 1]");
}

#[test]
fn test_fixnum_aref_constant_index_beyond_fixnum_width() {
    // An index beyond the fixnum width is not strength-reduced; FixnumAref handles it
    eval("
        def test(a) = a[100]
        test(1) # profile opt_aref
    ");
    assert_contains_opcode("test", YARVINSN_opt_aref);
    assert_snapshot!(assert_compiles("[test(1), test(-1), test(4611686018427387903), test(-4611686018427387904)]"), @"[0, 1, 0, 1]");
}

#[test]
fn test_fixnum_aref_constant_index_bignum_receiver() {
    // A Bignum receiver fails the Fixnum guard and side-exits to the correct result
    eval("
        def test(a) = a[1]
        test(5) # profile opt_aref
    ");
    assert_contains_opcode("test", YARVINSN_opt_aref);
    assert_snapshot!(assert_compiles_allowing_exits("[test(5), test(2**100 + 2)]"), @"[0, 1]");
}

#[test]
fn test_fixnum_mod_by_zero() {
    eval("
        def test(a, b) = a % b rescue :zero_div
        test(13, 4) # profile opt_mod
    ");
    assert_contains_opcode("test", YARVINSN_opt_mod);
    assert_snapshot!(assert_compiles_allowing_exits("test(13, 0)"), @":zero_div");
}

#[test]
fn test_fixnum_div_min_by_neg_one() {
    // FIXNUM_MIN / -1 overflows to a Bignum: the JIT must side exit, not return a mistyped Fixnum.
    eval("
        def test(a, b) = a / b
        test(10, 3) # profile opt_div
    ");
    assert_contains_opcode("test", YARVINSN_opt_div);
    assert_snapshot!(assert_compiles_allowing_exits("test(-4611686018427387904, -1)"), @"4611686018427387904");
}

#[test]
fn test_fixnum_div_overflow_propagation() {
    // The div must side exit before its Bignum result reaches the specialized (a / b) & 1 op.
    eval("
        def test(a, b) = (a / b) & 1
        test(10, 3) # profile opt_div
    ");
    assert_contains_opcode("test", YARVINSN_opt_div);
    assert_snapshot!(assert_compiles_allowing_exits("test(-4611686018427387904, -1)"), @"0");
}

#[test]
fn test_fixnum_div_by_neg_one_is_fine() {
    // x / -1 (x != FIXNUM_MIN) is a normal Fixnum and must NOT trip the overflow guard.
    eval("
        def test(a, b) = a / b
        test(10, 3) # profile opt_div
    ");
    assert_contains_opcode("test", YARVINSN_opt_div);
    assert_snapshot!(assert_compiles("test(10, -1)"), @"-10");
}

#[test]
fn test_opt_not() {
    eval("
        def test(obj) = !obj
    ");
    assert_contains_opcode("test", YARVINSN_opt_not);
    assert_snapshot!(assert_compiles_allowing_exits("[test(nil), test(false), test(0)]"), @"[true, true, false]");
}

#[test]
fn test_opt_regexpmatch2() {
    eval("
        def test(haystack) = /needle/ =~ haystack
    ");
    assert_contains_opcode("test", YARVINSN_opt_regexpmatch2);
    assert_snapshot!(assert_compiles(r#"[test("kneedle"), test("")]"#), @"[1, nil]");
}

#[test]
fn test_opt_ge() {
    eval("
        def test(a, b) = a >= b
        test(2, 3) # profile opt_ge
    ");
    assert_contains_opcode("test", YARVINSN_opt_ge);
    assert_snapshot!(assert_compiles("[test(0, 1), test(0, 0), test(1, 0)]"), @"[false, true, true]");
}

#[test]
fn test_opt_new_does_not_push_frame() {
    eval("
        class Foo
          attr_reader :backtrace
          def initialize
            @backtrace = caller
          end
        end
        def test = Foo.new
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_new);
    assert_snapshot!(assert_compiles("
        foo = test
        foo.backtrace.find { |frame| frame.include?('Class#new') }
    "), @"nil");
}

#[test]
fn test_opt_new_with_redefined() {
    eval(r#"
        class Foo
          def self.new = "foo"
          def initialize = raise("unreachable")
        end
        def test = Foo.new
        test
    "#);
    assert_contains_opcode("test", YARVINSN_opt_new);
    assert_snapshot!(assert_compiles(r#"test"#), @r#""foo""#);
}

#[test]
fn test_opt_new_invalidate_new() {
    eval(r#"
        class Foo; end
        def test = Foo.new
        test
    "#);
    assert_contains_opcode("test", YARVINSN_opt_new);
    assert_snapshot!(assert_compiles(r#"
        result = [test.class.name]
        def Foo.new = "foo"
        result << test
    "#), @r#"["Foo", "foo"]"#);
}

#[test]
fn test_opt_newarray_send_include_p() {
    eval("
        def test(x)
          [:y, 1, Object.new].include?(x)
        end
        test(1)
    ");
    assert_contains_opcode("test", YARVINSN_opt_newarray_send);
    assert_snapshot!(assert_compiles("[test(1), test(\"n\")]"), @"[true, false]");
}

#[test]
fn test_opt_newarray_send_include_p_redefined() {
    eval("
        class Array
          alias_method :old_include?, :include?
          def include?(x)
            old_include?(x) ? :true : :false
          end
        end
        def test(x)
          [:y, 1, Object.new].include?(x)
        end
    ");
    assert_contains_opcode("test", YARVINSN_opt_newarray_send);
    assert_snapshot!(assert_compiles_allowing_exits("
        def test(x)
          [:y, 1, Object.new].include?(x)
        end
        test(1)
        [test(1), test(\"n\")]
    "), @"[:true, :false]");
}

#[test]
fn test_opt_duparray_send_include_p() {
    eval("
        def test(x)
          [:y, 1].include?(x)
        end
        test(1)
    ");
    assert_contains_opcode("test", YARVINSN_opt_duparray_send);
    assert_snapshot!(assert_compiles("[test(1), test(\"n\")]"), @"[true, false]");
}

#[test]
fn test_opt_duparray_send_include_p_redefined() {
    eval("
        class Array
          alias_method :old_include?, :include?
          def include?(x)
            old_include?(x) ? :true : :false
          end
        end
        def test(x)
          [:y, 1].include?(x)
        end
    ");
    assert_contains_opcode("test", YARVINSN_opt_duparray_send);
    assert_snapshot!(assert_compiles_allowing_exits("
        def test(x)
          [:y, 1].include?(x)
        end
        test(1)
        [test(1), test(\"n\")]
    "), @"[:true, :false]");
}

#[test]
fn test_opt_newarray_send_pack() {
    eval(r#"
        def test(num)
          [num].pack('C')
        end
        test(65)
    "#);
    assert_contains_opcode("test", YARVINSN_opt_newarray_send);
    assert_snapshot!(assert_compiles(r#"
        [test(65), test(66), test(67)]
    "#), @r#"["A", "B", "C"]"#);
}

#[test]
fn test_opt_newarray_send_pack_redefined() {
    eval(r#"
        class Array
          alias_method :old_pack, :pack
          def pack(fmt, buffer: nil)
            "override:#{old_pack(fmt, buffer: buffer)}"
          end
        end
        def test(num)
          [num].pack('C')
        end
    "#);
    assert_contains_opcode("test", YARVINSN_opt_newarray_send);
    assert_snapshot!(assert_compiles_allowing_exits(r#"
        [test(65), test(66), test(67)]
    "#), @r#"["override:A", "override:B", "override:C"]"#);
}

#[test]
fn test_opt_newarray_send_pack_buffer() {
    eval(r#"
        def test(num, buffer)
          [num].pack('C', buffer:)
        end
        test(65, "")
    "#);
    assert_contains_opcode("test", YARVINSN_opt_newarray_send);
    assert_snapshot!(assert_compiles(r#"
        buf = ""
        [test(65, buf), test(66, buf), test(67, buf), buf]
    "#), @r#"["ABC", "ABC", "ABC", "ABC"]"#);
}

#[test]
fn test_opt_newarray_send_pack_buffer_redefined() {
    eval(r#"
        class Array
          alias_method :old_pack, :pack
          def pack(fmt, buffer: nil)
            old_pack(fmt, buffer: buffer)
            "b"
          end
        end
        def test(num, buffer)
          [num].pack('C', buffer:)
        end
    "#);
    assert_contains_opcode("test", YARVINSN_opt_newarray_send);
    assert_snapshot!(assert_compiles_allowing_exits(r#"
        def test(num, buffer)
          [num].pack('C', buffer:)
        end
        buf = ""
        test(65, buf)
        buf = ""
        [test(65, buf), buf]
    "#), @r#"["b", "A"]"#);
}

#[test]
fn test_opt_newarray_send_hash() {
    eval("
        def test(x)
          [1, 2, x].hash
        end
        test(20)
    ");
    assert_contains_opcode("test", YARVINSN_opt_newarray_send);
    assert_snapshot!(assert_compiles("test(20).class"), @"Integer");
}

#[test]
fn test_opt_newarray_send_hash_redefined() {
    eval("
        Array.class_eval { def hash = 42 }
        def test(x)
          [1, 2, x].hash
        end
        test(20)
    ");
    assert_contains_opcode("test", YARVINSN_opt_newarray_send);
    assert_snapshot!(assert_compiles_allowing_exits("test(20)"), @"42");
}

#[test]
fn test_opt_newarray_send_max() {
    eval("
        def test(a,b) = [a,b].max
        test(10, 20)
    ");
    assert_contains_opcode("test", YARVINSN_opt_newarray_send);
    assert_snapshot!(assert_compiles("[test(10, 20), test(40, 30)]"), @"[20, 40]");
}

#[test]
fn test_opt_newarray_send_max_redefined() {
    eval("
        class Array
          alias_method :old_max, :max
          def max
            old_max * 2
          end
        end
        def test(a,b) = [a,b].max
    ");
    assert_contains_opcode("test", YARVINSN_opt_newarray_send);
    assert_snapshot!(assert_compiles_allowing_exits("
        def test(a,b) = [a,b].max
        test(15, 30)
        [test(15, 30), test(45, 35)]
    "), @"[60, 90]");
}

#[test]
fn test_opt_newarray_send_min() {
    eval("
        def test(a,b) = [a,b].min
        test(10, 20)
    ");
    assert_contains_opcode("test", YARVINSN_opt_newarray_send);
    assert_snapshot!(assert_compiles("[test(10, 20), test(40, 30)]"), @"[10, 30]");
}

#[test]
fn test_opt_newarray_send_min_redefined() {
    eval("
        class Array
          alias_method :old_min, :min
          def min
            old_min * 2
          end
        end
        def test(a,b) = [a,b].min
    ");
    assert_contains_opcode("test", YARVINSN_opt_newarray_send);
    assert_snapshot!(assert_compiles_allowing_exits("
        def test(a,b) = [a,b].min
        test(15, 30)
        [test(15, 30), test(45, 35)]
    "), @"[30, 70]");
}

#[test]
fn test_new_hash_empty() {
    eval("
        def test = {}
        test
    ");
    assert_contains_opcode("test", YARVINSN_newhash);
    assert_snapshot!(assert_compiles("test"), @"{}");
}

// Exercises the empty-hash GC fast path under GC pressure. Guards against
// baking object flags as a GC-managed VALUE: T_HASH (8) has no immediate-mask
// bits set, so misclassifying it as a heap object records a bogus GC offset
// and crashes during marking.
#[test]
fn test_new_hash_empty_gc_stress() {
    eval("
        def make = {}
    ");
    assert_contains_opcode("make", YARVINSN_newhash);
    assert_snapshot!(assert_compiles(r#"
        begin
          GC.stress = true
          make
          h = make
          h[:a] = 1
          [h.class, h.size, h.default, h]
        ensure
          GC.stress = false
        end
    "#), @"[Hash, 1, nil, {a: 1}]");
}

// Static-symbol keys hash and compare without running Ruby, so NewHash takes the
// leaf bulk-insert fast path into an inline-allocated ar_table. Runs under GC
// stress to guard the leaf-call preparation.
#[test]
fn test_new_hash_static_sym_keys_gc_stress() {
    eval("
        def make(a, b) = {x: a, y: b}
    ");
    assert_contains_opcode("make", YARVINSN_newhash);
    assert_snapshot!(assert_compiles(r#"
        begin
          GC.stress = true
          make(1, 2)
          h = make(:foo, [3])
          [h.class, h.size, h[:x], h[:y], h[:z], h.default, h]
        ensure
          GC.stress = false
        end
    "#), @"[Hash, 2, :foo, [3], nil, nil, {x: :foo, y: [3]}]");
}

// Eight pairs fills an inline embedded ar_table (the fast path); nine crosses
// RHASH_AR_TABLE_MAX_SIZE, so it's built as a pre-sized st_table instead. Both stay
// on the static-symbol leaf path, so this guards the ar_table and st_table routes.
#[test]
fn test_new_hash_static_sym_ar_table_boundary() {
    eval("
        def eight(v) = {a:v,b:v,c:v,d:v,e:v,f:v,g:v,h:v}
        def nine(v)  = {a:v,b:v,c:v,d:v,e:v,f:v,g:v,h:v,i:v}
    ");
    assert_contains_opcode("eight", YARVINSN_newhash);
    assert_contains_opcode("nine", YARVINSN_newhash);
    assert_snapshot!(assert_compiles(r#"
        begin
          GC.stress = true
          [eight(7).size, eight(7)[:h], nine([9]).size, nine([9])[:i]]
        ensure
          GC.stress = false
        end
    "#), @"[8, 7, 9, [9]]");
}

// Dynamic symbol keys hash and compare without running Ruby, so NewHash takes the
// leaf bulk-insert fast path into an inline-allocated ar_table. Runs under GC
// stress to guard the leaf-call preparation.
#[test]
fn test_new_hash_dynamic_sym_keys_gc_stress() {
    eval(r#"
        def make(k, v) = { :"x_#{k}" => v, :"y_#{k}" => v }
    "#);
    assert_contains_opcode("make", YARVINSN_newhash);
    assert_contains_opcode("make", YARVINSN_intern);
    assert_snapshot!(assert_compiles(r#"
        begin
          GC.stress = true
          make("warm", 0)
          h = make("k", [3])
          [h.class, h.size, h[:"x_k"], h[:"y_k"]]
        ensure
          GC.stress = false
        end
    "#), @r#"[Hash, 2, [3], [3]]"#);
}

// The NewHash inline-alloc fast path must bake the slot-size shape_id into the
// object flags. Without it, a cross-ractor move sizes the destination object
// from a zero shape_id, so the moved hash is allocated too small and its keys
// are corrupted.
#[test]
fn test_new_hash_sym_keys_ractor_move() {
    eval("
        def create_hash
          { an_object: Array.new, hi: true, bonjour: true }
        end
    ");
    assert_contains_opcode("create_hash", YARVINSN_newhash);
    assert_snapshot!(inspect("
        r = Ractor.new do
          h = receive
          30.times { |i| h[i] = true }
          h.keys.delete_if { |k| Integer === k }
        end

        create_hash
        create_hash

        h = create_hash
        r.send(h, move: true)
        r.value
    "), @"[:an_object, :hi, :bonjour]");
}

#[test]
fn test_object_alloc_gc_stress() {
    eval("
        class Foo
          def initialize
            @a = 1
            @b = 2
          end
          def sum = @a + @b
        end
        def make = Foo.new
    ");
    assert_contains_opcode("make", YARVINSN_opt_new);
    assert_snapshot!(assert_compiles(r#"
        begin
          GC.stress = true
          make
          foo = make
          foo.instance_variable_set(:@c, 3)
          [foo.class, foo.sum, foo.instance_variables]
        ensure
          GC.stress = false
        end
    "#), @"[Foo, 3, [:@a, :@b, :@c]]");
}

#[test]
fn test_string_copy_gc_stress() {
    eval(r#"
        # frozen_string_literal: false
        def make = "hello world"
    "#);
    assert_contains_opcode("make", YARVINSN_dupstring);
    assert_snapshot!(assert_compiles(r#"
        begin
          GC.stress = true
          make
          s = make
          orig = s.dup
          s << "!"
          [s.class, s, s.frozen?, s.encoding.name, s.length, orig]
        ensure
          GC.stress = false
        end
    "#), @r#"[String, "hello world!", false, "UTF-8", 12, "hello world"]"#);
}

#[test]
fn test_string_copy_large_gc_stress() {
    eval(r#"
        # frozen_string_literal: false
        def make = "the quick brown fox jumps over the lazy dog, the quick brown fox jumps over"
    "#);
    assert_contains_opcode("make", YARVINSN_dupstring);
    assert_snapshot!(assert_compiles(r#"
        begin
          GC.stress = true
          make
          s = make
          s << "!"
          [s.class, s.frozen?, s.length, s.end_with?("!")]
        ensure
          GC.stress = false
        end
    "#), @"[String, false, 76, true]");
}

#[test]
fn test_string_copy_memcpy_gc_stress() {
    eval(r#"
        # frozen_string_literal: false
        def make = "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz"
    "#);
    assert_contains_opcode("make", YARVINSN_dupstring);
    assert_snapshot!(assert_compiles(r#"
        begin
          GC.stress = true
          make
          s = make
          s << "!"
          [s.class, s.frozen?, s.length, s.end_with?("!")]
        ensure
          GC.stress = false
        end
    "#), @"[String, false, 157, true]");
}

#[test]
fn test_string_copy_chilled_gc_stress() {
    eval(r#"
        def make = "hello world"
    "#);
    assert_contains_opcode("make", YARVINSN_dupchilledstring);
    assert_snapshot!(assert_compiles(r#"
        begin
          GC.stress = true
          make
          s = make
          orig = s.dup
          s << "!"
          [s.class, s, s.frozen?, s.encoding.name, s.length, orig]
        ensure
          GC.stress = false
        end
    "#), @r#"[String, "hello world!", false, "UTF-8", 12, "hello world"]"#);
}

// Runs both `StringCoderange` paths: the first five strings are built at runtime so their code range
// is UNKNOWN. `valid_encoding?` will force a code range scan since UNKNOWN is never returned in Ruby.
// The String literals will have a precomputed code range so we can use the flag bits directly.
#[test]
fn test_string_valid_encoding_unknown_coderange() {
    eval(r#"
        def test(s) = s.valid_encoding?
        test("iron")
    "#);
    assert_snapshot!(assert_compiles(r#"
        [
          test(["ascii"].pack("a*").force_encoding(Encoding::UTF_8).freeze),
          test(String.new("", encoding: Encoding::UTF_8).freeze),
          test("\xC3\xA9".b.force_encoding(Encoding::UTF_8).freeze),
          test("\xFF".b.force_encoding(Encoding::UTF_8).freeze),
          test("\xE2\x82".b.force_encoding(Encoding::UTF_8).freeze),
          test("ascii".b.force_encoding(Encoding::UTF_8).freeze),
          test("\xFF".b.freeze)
        ]
    "#), @"[true, true, true, false, false, true, true]");
}

// Same inputs and rationale as `test_string_valid_encoding_unknown_coderange`. Here, we're
// testing the `ascii_only?` path handles the code range (scanned or already cached) properly.
#[test]
fn test_string_ascii_only_unknown_coderange() {
    eval(r#"
        def test(s) = s.ascii_only?
        test("iron")
    "#);
    assert_snapshot!(assert_compiles(r#"
        [
          test(["ascii"].pack("a*").force_encoding(Encoding::UTF_8).freeze),
          test(String.new("", encoding: Encoding::UTF_8).freeze),
          test("\xC3\xA9".b.force_encoding(Encoding::UTF_8).freeze),
          test("\xFF".b.force_encoding(Encoding::UTF_8).freeze),
          test("\xE2\x82".b.force_encoding(Encoding::UTF_8).freeze),
          test("ascii".b.force_encoding(Encoding::UTF_8).freeze),
          test("\xFF".b.freeze)
        ]
    "#), @"[true, true, false, false, false, true, false]");
}

// `ascii_only?` and `valid_encoding?` will force a code range scan if necessary and the code range
// will be stored in the object header. This test intermingles operations that would invalidate the
// code range so we ensure we aren't reporting stale values on subsequent calls.
#[test]
fn test_string_coderange_after_mutation() {
    eval(r#"
        def test(s)
          original = [s.valid_encoding?, s.ascii_only?]
          s.setbyte(0, 0xFF)
          broken = [s.valid_encoding?, s.ascii_only?]
          s.force_encoding(Encoding::BINARY)
          binary = [s.valid_encoding?, s.ascii_only?]
          s.force_encoding(Encoding::UTF_8)
          utf8 = [s.valid_encoding?, s.ascii_only?]
          [original, broken, binary, utf8]
        end
        test(+"abc")
    "#);
    assert_snapshot!(assert_compiles(r#"test(+"abc")"#),
        @"[[true, true], [false, false], [true, false], [false, false]]");
}

#[test]
fn test_string_append_same_encoding() {
    eval(r#"
        def test(s, x) = s << x
    "#);
    assert_contains_opcode("test", YARVINSN_opt_ltlt);
    assert_snapshot!(assert_compiles(r#"
        s = +"abc"
        test(s, "déf")
        test(s, "ghé")
        [s, s.encoding.name, s.valid_encoding?]
    "#), @r#"["abcdéfghé", "UTF-8", true]"#);
}

#[test]
fn test_string_append_encoding_mismatch() {
    eval(r#"
        def test(s, x) = s << x
    "#);
    assert_contains_opcode("test", YARVINSN_opt_ltlt);
    // The first append takes the mismatched-encoding path and switches the
    // empty BINARY receiver to UTF-8; later appends take the fast path.
    assert_snapshot!(assert_compiles(r#"
        s = String.new(encoding: Encoding::BINARY)
        test(s, "é")
        test(s, "é")
        [s, s.encoding.name, s.valid_encoding?]
    "#), @r#"["éé", "UTF-8", true]"#);
}

#[test]
fn test_string_append_encoding_mutation_between_appends() {
    eval(r#"
        def test(string, first, second)
          string << first
          string << second
        end
    "#);
    assert_contains_opcode("test", YARVINSN_opt_ltlt);
    assert_snapshot!(assert_compiles(r#"
        string = String.new(encoding: Encoding::BINARY)
        begin
          test(string, "é", "\xFF".b)
          :no_error
        rescue Encoding::CompatibilityError
          [string.bytes, string.encoding.name, string.valid_encoding?]
        end
    "#), @"[[195, 169], \"UTF-8\", true]");
}

#[test]
fn test_string_append_incompatible_encoding() {
    eval(r#"
        def test(s, x) = s << x
    "#);
    assert_contains_opcode("test", YARVINSN_opt_ltlt);
    assert_snapshot!(assert_compiles(r#"
        s = "\xFF".b
        begin
          test(s, "é")
          :no_error
        rescue Encoding::CompatibilityError
          :compatibility_error
        end
    "#), @":compatibility_error");
}

#[test]
fn test_string_append_broken_coderange() {
    eval(r#"
        def test(s, x) = s << x
    "#);
    assert_contains_opcode("test", YARVINSN_opt_ltlt);
    // Same encoding, but the appended bytes break the receiver's coderange.
    assert_snapshot!(assert_compiles(r#"
        s = +"abc"
        test(s, "\xFF".dup.force_encoding(Encoding::UTF_8))
        [s.bytesize, s.valid_encoding?]
    "#), @"[4, false]");
}

/// The code range cached on the String that `program` evaluates to. Unlike `valid_encoding?`
/// and `ascii_only?`, this doesn't scan the string when nothing is cached.
fn cached_coderange(program: &str) -> ruby_coderange_type {
    let flags = eval(program).builtin_flags();
    (flags & RUBY_ENC_CODERANGE_MASK.to_usize()).try_into().unwrap()
}

// [Bug #22551] Appending leaves the receiver with the same cached code range as the interpreter
// does. Clearing it would be correct too, since the code range is only a cache, but then the next
// String#length or String#[] on the receiver has to scan all of it again.
#[test]
fn test_string_append_keeps_coderange() {
    eval(r#"
        def test(s, x) = s << x
        test(+"abc", "def")

        def scanned(s) = s.dup.tap(&:valid_encoding?)
        def unscanned(s) = [s].pack("a*").force_encoding(Encoding::UTF_8)
        $ascii = scanned("abc")
        $valid = scanned("é")
        $broken = scanned("\xE3".dup.force_encoding(Encoding::UTF_8))
        $unscanned = unscanned("é")
        $unscanned_broken = unscanned("\xE3")
    "#);
    assert_contains_opcode("test", YARVINSN_opt_ltlt);
    assert_eq!(RUBY_ENC_CODERANGE_UNKNOWN, cached_coderange("$unscanned"));
    assert_eq!(RUBY_ENC_CODERANGE_UNKNOWN, cached_coderange("$unscanned_broken"));
    // Nothing here may ask about the results, since that would scan them. The unscanned receivers
    // go first: appending $unscanned scans it, and String#dup copies the cached code range.
    assert_snapshot!(assert_compiles(r#"
        $unscanned_valid = test($unscanned.dup, $valid)
        $unscanned_broken_valid = test($unscanned_broken.dup, $valid)
        $ascii_ascii = test($ascii.dup, $ascii)
        $ascii_valid = test($ascii.dup, $valid)
        $valid_ascii = test($valid.dup, $ascii)
        $valid_valid = test($valid.dup, $valid)
        $valid_unscanned = test($valid.dup, $unscanned)
        $valid_broken = test($valid.dup, $broken)
        :done
    "#), @":done");
    // A receiver that hasn't been scanned stays that way. Its bytes might be broken, so it can't
    // take on the code range of what gets appended.
    assert_eq!(RUBY_ENC_CODERANGE_UNKNOWN, cached_coderange("$unscanned_valid"));
    assert_eq!(RUBY_ENC_CODERANGE_UNKNOWN, cached_coderange("$unscanned_broken_valid"));
    assert_eq!(RUBY_ENC_CODERANGE_7BIT, cached_coderange("$ascii_ascii"));
    assert_eq!(RUBY_ENC_CODERANGE_VALID, cached_coderange("$ascii_valid"));
    assert_eq!(RUBY_ENC_CODERANGE_VALID, cached_coderange("$valid_ascii"));
    assert_eq!(RUBY_ENC_CODERANGE_VALID, cached_coderange("$valid_valid"));
    // Not a saved scan: rb_str_buf_append() scans an argument that hasn't been scanned yet, so the
    // work only moves from the next read of the receiver to the append.
    assert_eq!(RUBY_ENC_CODERANGE_VALID, cached_coderange("$valid_unscanned"));
    assert_eq!(RUBY_ENC_CODERANGE_BROKEN, cached_coderange("$valid_broken"));
    assert_snapshot!(inspect("$unscanned_broken_valid.valid_encoding?"), @"false");
}

#[test]
fn test_string_append_broken_strings_into_valid() {
    eval(r#"
        def test(s, x) = s << x
        test(+"abc", "def")
    "#);
    assert_contains_opcode("test", YARVINSN_opt_ltlt);
    // Two halves of one character. The result must not be left marked broken.
    assert_snapshot!(assert_compiles(r#"
        head = "\xE3".dup.force_encoding(Encoding::UTF_8)
        tail = "\x81\x82".dup.force_encoding(Encoding::UTF_8)
        halves = [head.valid_encoding?, tail.valid_encoding?]
        test(head, tail)
        [halves, head, head.valid_encoding?]
    "#), @r#"[[false, false], "あ", true]"#);
}

#[test]
fn test_string_append_empty_string_to_frozen() {
    eval(r#"
        def test(s, x) = s << x
        test(+"abc", "def")
    "#);
    assert_contains_opcode("test", YARVINSN_opt_ltlt);
    assert_snapshot!(assert_compiles(r#"
        begin
          test("abc".freeze, "")
          :no_error
        rescue FrozenError
          :frozen_error
        end
    "#), @":frozen_error");
}

#[test]
fn test_new_hash_nonempty() {
    eval(r#"
        def test
          key = "key"
          value = "value"
          num = 42
          result = 100
          {key => value, num => result}
        end
        test
    "#);
    assert_contains_opcode("test", YARVINSN_newhash);
    assert_snapshot!(assert_compiles(r#"test"#), @r#"{"key" => "value", 42 => 100}"#);
}

#[test]
fn test_new_hash_single_key_value() {
    eval(r#"
        def test = {"key" => "value"}
        test
    "#);
    assert_contains_opcode("test", YARVINSN_newhash);
    assert_snapshot!(assert_compiles(r#"test"#), @r#"{"key" => "value"}"#);
}

#[test]
fn test_new_hash_with_computation() {
    eval(r#"
        def test(a, b)
          {"sum" => a + b, "product" => a * b}
        end
        test(2, 3)
    "#);
    assert_contains_opcode("test", YARVINSN_newhash);
    assert_snapshot!(assert_compiles(r#"test(2, 3)"#), @r#"{"sum" => 5, "product" => 6}"#);
}

#[test]
fn test_new_hash_with_user_defined_hash_method() {
    assert_snapshot!(inspect(r#"
        class CustomKey
          attr_reader :val
          def initialize(val)
            @val = val
          end
          def hash
            @val.hash
          end
          def eql?(other)
            other.is_a?(CustomKey) && @val == other.val
          end
        end
        def test
          key = CustomKey.new("key")
          hash = {key => "value"}
          hash[key] == "value"
        end
        test
        test
    "#), @"true");
}

#[test]
fn test_new_hash_with_user_hash_method_exception() {
    assert_snapshot!(inspect(r#"
        class BadKey
          def hash
            raise "Hash method failed!"
          end
        end
        def test
          key = BadKey.new
          {key => "value"}
        end
        begin
          test
        rescue => e
          e.class
        end
        begin
          test
        rescue => e
          e.class
        end
    "#), @"RuntimeError");
}

#[test]
fn test_new_hash_with_user_eql_method_exception() {
    assert_snapshot!(inspect(r#"
        class BadKey
          def hash
            42
          end
          def eql?(other)
            raise "Eql method failed!"
          end
        end
        def test
          key1 = BadKey.new
          key2 = BadKey.new
          {key1 => "value1", key2 => "value2"}
        end
        begin
          test
        rescue => e
          e.class
        end
        begin
          test
        rescue => e
          e.class
        end
    "#), @"RuntimeError");
}

#[test]
fn test_opt_hash_freeze() {
    eval("
        def test = {}.freeze
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_hash_freeze);
    assert_snapshot!(assert_compiles("
        result = [test]
        class Hash
          def freeze = 5
        end
        result << test
    "), @"[{}, 5]");
}

#[test]
fn test_opt_hash_freeze_rewritten() {
    eval("
        class Hash
          def freeze = 5
        end
        def test = {}.freeze
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_hash_freeze);
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"5");
}

#[test]
fn test_opt_aset_hash() {
    eval("
        def test(h, k, v)
          h[k] = v
        end
        test({}, :key, 42)
    ");
    assert_contains_opcode("test", YARVINSN_opt_aset);
    assert_snapshot!(assert_compiles("h = {}; test(h, :key, 42); h[:key]"), @"42");
}

#[test]
fn test_opt_aset_hash_returns_value() {
    assert_snapshot!(inspect("
        def test(h, k, v)
          h[k] = v
        end
        test({}, :key, 100)
        test({}, :key, 100)
    "), @"100");
}

#[test]
fn test_opt_aset_hash_string_key() {
    assert_snapshot!(inspect(r#"
        def test(h, k, v)
          h[k] = v
        end
        h = {}
        test(h, "foo", "bar")
        test(h, "foo", "bar")
        h["foo"]
    "#), @r#""bar""#);
}

#[test]
fn test_opt_aset_hash_subclass() {
    assert_snapshot!(inspect("
        class MyHash < Hash; end
        def test(h, k, v)
          h[k] = v
        end
        h = MyHash.new
        test(h, :key, 42)
        test(h, :key, 42)
        h[:key]
    "), @"42");
}

#[test]
fn test_opt_aset_hash_too_few_args() {
    assert_snapshot!(inspect(r#"
        def test(h)
          h.[]= 123
        rescue ArgumentError
          "ArgumentError"
        end
        test({})
        test({})
    "#), @r#""ArgumentError""#);
}

#[test]
fn test_opt_aset_hash_too_many_args() {
    assert_snapshot!(inspect(r#"
        def test(h)
          h[:a, :b] = :c
        rescue ArgumentError
          "ArgumentError"
        end
        test({})
        test({})
    "#), @r#""ArgumentError""#);
}

#[test]
fn test_opt_ary_freeze() {
    eval("
        def test = [].freeze
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_ary_freeze);
    assert_snapshot!(assert_compiles("
        result = [test]
        class Array
          def freeze = 5
        end
        result << test
    "), @"[[], 5]");
}

#[test]
fn test_opt_ary_freeze_rewritten() {
    eval("
        class Array
          def freeze = 5
        end
        def test = [].freeze
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_ary_freeze);
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"5");
}

#[test]
fn test_opt_str_freeze() {
    eval("
        def test = ''.freeze
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_str_freeze);
    assert_snapshot!(assert_compiles(r#"
        result = [test]
        class String
          def freeze = 5
        end
        result << test
    "#), @r#"["", 5]"#);
}

#[test]
fn test_opt_str_freeze_rewritten() {
    eval("
        class String
          def freeze = 5
        end
        def test = ''.freeze
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_str_freeze);
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"5");
}

#[test]
fn test_opt_str_uminus() {
    eval("
        def test = -''
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_str_uminus);
    assert_snapshot!(assert_compiles(r#"
        result = [test]
        class String
          def -@ = 5
        end
        result << test
    "#), @r#"["", 5]"#);
}

#[test]
fn test_send_uminus_fstring_identity() {
    eval("
        FSTR = -'abc'.dup
        NON_FSTR = 'xyz'.dup.freeze
        def test = [(-FSTR).equal?(FSTR), (-NON_FSTR).equal?(NON_FSTR), (-NON_FSTR).equal?(-'xyz')]
        test
    ");
    assert_snapshot!(assert_compiles(r#"
        result = [test]
        class String
          def -@ = 5
        end
        result << test
    "#), @"[[true, false, true], [false, false, true]]");
}

#[test]
fn test_opt_str_uminus_rewritten() {
    eval("
        class String
          def -@ = 5
        end
        def test = -''
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_str_uminus);
    assert_snapshot!(assert_compiles_allowing_exits("test"), @"5");
}

#[test]
fn test_new_array_empty() {
    eval("
        def test = []
        test
    ");
    assert_contains_opcode("test", YARVINSN_newarray);
    assert_snapshot!(assert_compiles("test"), @"[]");
}

#[test]
fn test_new_array_nonempty() {
    assert_snapshot!(inspect("
        def a = 5
        def test = [a]
        test
        test
    "), @"[5]");
}

#[test]
fn test_new_array_order() {
    assert_snapshot!(inspect("
        def a = 3
        def b = 2
        def c = 1
        def test = [a, b, c]
        test
        test
    "), @"[3, 2, 1]");
}

#[test]
fn test_new_array_embedded_gc_stress() {
    eval(r#"
        def make(a) = [a, a, a]
    "#);
    assert_contains_opcode("make", YARVINSN_newarray);
    assert_snapshot!(assert_compiles(r#"
        begin
          GC.stress = true
          s = "x"
          make(s)
          a = make(s)
          a << :extra
          [a.frozen?, a.class, a]
        ensure
          GC.stress = false
        end
    "#), @r#"[false, Array, ["x", "x", "x", :extra]]"#);
}

#[test]
fn test_new_array_embedded_memcpy_gc_stress() {
    eval(r#"
        def make(a) = [a, a, a, a, a, a, a, a, a, a, a, a, a, a, a, a, a] # size: 17
    "#);
    assert_contains_opcode("make", YARVINSN_newarray);
    assert_snapshot!(assert_compiles(r#"
        begin
          GC.stress = true
          s = "y"
          make(s)
          m = make(s)
          [m.frozen?, m.length, m.class]
        ensure
          GC.stress = false
        end
    "#), @r#"[false, 17, Array]"#);
}

#[test]
fn test_array_dup() {
    assert_snapshot!(inspect("
        def test = [1,2,3]
        test
        test
    "), @"[1, 2, 3]");
}

#[test]
fn test_array_dup_embedded_gc_stress() {
    eval(r#"
        def make = [1, 100000000000000000000, :sym]
    "#);
    assert_contains_opcode("make", YARVINSN_duparray);
    assert_snapshot!(assert_compiles(r#"
        begin
          GC.stress = true
          make
          a = make
          a << :extra
          [a.frozen?, a.class, a]
        ensure
          GC.stress = false
        end
    "#), @r#"[false, Array, [1, 100000000000000000000, :sym, :extra]]"#);
}

#[test]
fn test_array_dup_non_embedded_gc_stress() {
    eval("
        def make = [10, 20, 30, 40, 50]
    ");
    assert_contains_opcode("make", YARVINSN_duparray);
    assert_snapshot!(assert_compiles(r#"
        begin
          GC.stress = true
          make
          m = make
          [m.frozen?, m]
        ensure
          GC.stress = false
        end
    "#), @"[false, [10, 20, 30, 40, 50]]");
}

#[test]
fn test_array_fixnum_aref() {
    eval("
        def test(x) = [1,2,3][x]
        test(2)
    ");
    assert_contains_opcode("test", YARVINSN_opt_aref);
    assert_snapshot!(assert_compiles("test(2)"), @"3");
}

#[test]
fn test_array_fixnum_aref_negative_index() {
    eval("
        def test(x) = [1,2,3][x]
        test(-1)
    ");
    assert_contains_opcode("test", YARVINSN_opt_aref);
    assert_snapshot!(assert_compiles("test(-1)"), @"3");
}

#[test]
fn test_array_fixnum_aref_out_of_bounds_positive() {
    eval("
        def test(x) = [1,2,3][x]
        test(10)
    ");
    assert_contains_opcode("test", YARVINSN_opt_aref);
    assert_snapshot!(assert_compiles_allowing_exits("test(10)"), @"nil");
}

#[test]
fn test_array_fixnum_aref_out_of_bounds_negative() {
    eval("
        def test(x) = [1,2,3][x]
        test(-10)
    ");
    assert_contains_opcode("test", YARVINSN_opt_aref);
    assert_snapshot!(assert_compiles_allowing_exits("test(-10)"), @"nil");
}

#[test]
fn test_array_fixnum_aref_array_subclass() {
    eval("
        class MyArray < Array; end
        def test(arr, idx) = arr[idx]
        test(MyArray[1,2,3], 2)
    ");
    assert_contains_opcode("test", YARVINSN_opt_aref);
    assert_snapshot!(assert_compiles("test(MyArray[1,2,3], 2)"), @"3");
}

#[test]
fn test_array_aref_non_fixnum_index() {
    assert_snapshot!(inspect(r#"
        def test(arr, idx) = arr[idx]
        test([1,2,3], 1)
        test([1,2,3], 1)
        begin
          test([1,2,3], "1")
        rescue => e
          e.class
        end
    "#), @"TypeError");
}

#[test]
fn test_array_fixnum_aset() {
    eval("
        def test(arr, idx)
          arr[idx] = 7
        end
        test([1,2,3], 2)
    ");
    assert_contains_opcode("test", YARVINSN_opt_aset);
    assert_snapshot!(assert_compiles("arr = [1,2,3]; test(arr, 2); arr"), @"[1, 2, 7]");
}

#[test]
fn test_array_fixnum_aset_returns_value() {
    eval("
        def test(arr, idx)
          arr[idx] = 7
        end
        test([1,2,3], 2)
    ");
    assert_contains_opcode("test", YARVINSN_opt_aset);
    assert_snapshot!(assert_compiles("test([1,2,3], 2)"), @"7");
}

#[test]
fn test_array_fixnum_aset_out_of_bounds() {
    assert_snapshot!(inspect("
        def test(arr)
          arr[5] = 7
        end
        arr = [1,2,3]
        test(arr)
        arr = [1,2,3]
        test(arr)
        arr
    "), @"[1, 2, 3, nil, nil, 7]");
}

#[test]
fn test_array_fixnum_aset_push_at_length() {
    eval("
        def test
          a = []
          a[0] = 1
          a[1] = 2
          i = 2
          while i < 20
            a[i] = i
            i += 1
          end
          a
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_aset);
    assert_snapshot!(assert_compiles("test"), @"[1, 2, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19]");
}

#[test]
fn test_array_fixnum_aset_out_of_bounds_compiled() {
    eval("
        def test(arr, idx)
          arr[idx] = 7
        end
        test([1,2,3], 0)
    ");
    assert_snapshot!(assert_compiles("[test(a = [1,2,3], 5), a, test(b = [1,2,3], -1), b, test(c = [1,2,3], 3), c]"), @"[7, [1, 2, 3, nil, nil, 7], 7, [1, 2, 7], 7, [1, 2, 3, 7]]");
}

#[test]
fn test_array_fixnum_aset_negative_index_out_of_range() {
    eval("
        def test(arr, idx)
          arr[idx] = 7
        end
        test([1,2,3], 0)
    ");
    assert_snapshot!(assert_compiles("
        begin
          test([1,2,3], -4)
        rescue IndexError => e
          e.message
        end
    "), @r#""index -4 too small for array; minimum: -3""#);
}

#[test]
fn test_array_fixnum_aset_push_frozen() {
    assert_snapshot!(inspect("
        def test(arr, idx, val)
          arr[idx] = val
        end
        arr = [1,2,3]
        test(arr, 3, 9)
        test(arr, 4, 9)
        arr.freeze
        begin
          test(arr, 5, 9)
        rescue => e
          [e.class, arr]
        end
    "), @"[FrozenError, [1, 2, 3, 9, 9]]");
}

#[test]
fn test_array_fixnum_aset_push_shared() {
    assert_snapshot!(inspect("
        def test(arr, idx, val)
          arr[idx] = val
        end
        arr = (0..50).to_a
        test(arr, 51, -1)
        test(arr, 52, -2)
        shared = arr[10, 20]
        test(shared, 20, 999)
        [arr.size, arr[30], shared.size, shared[20]]
    "), @"[53, 30, 21, 999]");
}

#[test]
fn test_array_fixnum_aset_negative_index() {
    assert_snapshot!(inspect("
        def test(arr)
          arr[-1] = 7
        end
        arr = [1,2,3]
        test(arr)
        arr = [1,2,3]
        test(arr)
        arr
    "), @"[1, 2, 7]");
}

#[test]
fn test_array_fixnum_aset_shared() {
    assert_snapshot!(inspect("
        def test(arr, idx, val)
          arr[idx] = val
        end
        arr = (0..50).to_a
        test(arr, 0, -1)
        test(arr, 1, -2)
        shared = arr[10, 20]
        test(shared, 0, 999)
        [arr[10], shared[0], arr[0], arr[1]]
    "), @"[10, 999, -1, -2]");
}

#[test]
fn test_array_fixnum_aset_frozen() {
    assert_snapshot!(inspect("
        def test(arr, idx, val)
          arr[idx] = val
        end
        arr = [1,2,3]
        test(arr, 1, 9)
        test(arr, 1, 9)
        arr.freeze
        begin
          test(arr, 1, 9)
        rescue => e
          e.class
        end
    "), @"FrozenError");
}

// A call that resolves to rb_ary_aset without going through opt_aset checks
// for a frozen receiver before it checks the index.
#[test]
fn test_array_aset_alias_frozen_out_of_bounds() {
    assert_snapshot!(inspect("
        class Array; alias set []=; end
        def test(arr, idx, val)
          arr.set(idx, val)
        end
        test([1,2,3], 1, 9)
        test([1,2,3], 1, 9)
        begin
          test([1,2,3].freeze, -10, 9)
        rescue => e
          e.class
        end
    "), @"FrozenError");
}

#[test]
fn test_array_fixnum_aset_in_place_write_barrier() {
    eval("
        def test(arr, idx, val)
          arr[idx] = val
        end
        test([1,2,3], 1, 'x')
    ");
    assert_snapshot!(assert_compiles("
        arr = [1,2,3]
        4.times { GC.start }
        test(arr, 1, 'x' * 2)
        GC.verify_internal_consistency
        arr
    "), @r#"[1, "xx", 3]"#);
}

#[test]
fn test_array_fixnum_aset_in_place_frozen_and_shared() {
    eval("
        def test(arr, idx, val)
          arr[idx] = val
        end
        test([1,2,3], 1, 9)
    ");
    // A frozen receiver side-exits at the guard_not_frozen before ArrayStore
    assert_snapshot!(assert_compiles_allowing_exits("
        arr = (0..50).to_a
        shared = arr[10, 20]
        test(shared, 0, 999)
        frozen = [1,2,3].freeze
        error = begin
          test(frozen, 1, 9)
        rescue => e
          e.class
        end
        [arr[10], shared[0], error, frozen]
    "), @"[10, 999, FrozenError, [1, 2, 3]]");
}

#[test]
fn test_array_fixnum_aset_array_subclass() {
    eval("
        class MyArray < Array; end
        def test(arr, idx)
          arr[idx] = 7
        end
        test(MyArray.new, 0)
    ");
    assert_contains_opcode("test", YARVINSN_opt_aset);
    assert_snapshot!(assert_compiles("arr = MyArray.new; test(arr, 0); arr[0]"), @"7");
}

#[test]
fn test_array_aset_non_fixnum_index() {
    assert_snapshot!(inspect(r#"
        def test(arr, idx)
          arr[idx] = 7
        end
        test([1,2,3], 0)
        test([1,2,3], 0)
        begin
          test([1,2,3], "0")
        rescue => e
          e.class
        end
    "#), @"TypeError");
}

#[test]
fn test_empty_array_pop() {
    assert_snapshot!(inspect("
        def test(arr) = arr.pop
        test([])
        test([])
    "), @"nil");
}

#[test]
fn test_array_last() {
    assert_snapshot!(inspect("
        def test(arr) = arr.last
        test([32, 33, 42])
        test([32, 33, 42])
    "), @"42");
}

#[test]
fn test_array_last_empty() {
    assert_snapshot!(inspect("
        def test(arr) = arr.last
        test([])
        test([])
    "), @"nil");
}

#[test]
fn test_array_pop_no_arg() {
    assert_snapshot!(inspect("
        def test(arr) = arr.pop
        test([32, 33, 42])
        test([32, 33, 42])
    "), @"42");
}

#[test]
fn test_array_pop_arg() {
    assert_snapshot!(inspect("
        def test(arr) = arr.pop(2)
        test([32, 33, 42])
        test([32, 33, 42])
    "), @"[33, 42]");
}

#[test]
fn test_string_byteslice_basic() {
    assert_snapshot!(inspect(r#"
        def test(s, beg, len) = s.byteslice(beg, len)
        test("hello", 1, 3)
        test("hello", 1, 3)
    "#), @r#""ell""#);
}

#[test]
fn test_string_byteslice_out_of_range_returns_nil() {
    assert_snapshot!(inspect(r#"
        def test(s, beg, len) = s.byteslice(beg, len)
        test("hello", 1, 3)
        test("hello", 1, 3)
        test("hello", 6, 1)
    "#), @"nil");
}

#[test]
fn test_string_byteslice_one_arg() {
    assert_snapshot!(inspect(r#"
        def test(s, beg) = s.byteslice(beg)
        test("hello", 1)
        test("hello", 1)
    "#), @r#""e""#);
}

#[test]
fn test_string_byteslice_three_args_raises() {
    assert_snapshot!(inspect(r#"
        def test(s, beg, len, extra)
          s.byteslice(beg, len, extra)
        rescue ArgumentError
          "ArgumentError"
        end
        test("hello", 1, 3, 5)
        test("hello", 1, 3, 5)
    "#), @r#""ArgumentError""#);
}

#[test]
fn test_string_byteslice_bignum_arg_falls_back() {
    assert_snapshot!(inspect(r#"
        def test(s, beg, len) = s.byteslice(beg, len)
        fixnum_result = test("hello", 0, 3)
        bignum_result = test("hello", 0, 2**62)
        [fixnum_result, bignum_result]
    "#), @r#"["hel", "hello"]"#);
}

#[test]
fn test_new_range_inclusive() {
    assert_snapshot!(inspect("
        def test(a, b) = a..b
        test(1, 5)
        test(1, 5)
    "), @"1..5");
}

#[test]
fn test_new_range_exclusive() {
    assert_snapshot!(inspect("
        def test(a, b) = a...b
        test(1, 5)
        test(1, 5)
    "), @"1...5");
}

#[test]
fn test_new_range_with_literal() {
    assert_snapshot!(inspect("
        def test(n) = n..10
        test(3)
        test(3)
    "), @"3..10");
}

#[test]
fn test_new_range_fixnum_both_literals_inclusive() {
    eval("
        def test()
          a = 2
          (1..a)
        end
    ");
    assert_contains_opcode("test", YARVINSN_newrange);
    assert_snapshot!(assert_compiles("test; test"), @"1..2");
}

#[test]
fn test_new_range_fixnum_both_literals_exclusive() {
    eval("
        def test()
          a = 2
          (1...a)
        end
    ");
    assert_contains_opcode("test", YARVINSN_newrange);
    assert_snapshot!(assert_compiles("test; test"), @"1...2");
}

#[test]
fn test_new_range_fixnum_low_literal_inclusive() {
    eval("
        def test(a) = (1..a)
    ");
    assert_contains_opcode("test", YARVINSN_newrange);
    assert_snapshot!(assert_compiles("test(2); test(3)"), @"1..3");
}

#[test]
fn test_new_range_fixnum_low_literal_exclusive() {
    eval("
        def test(a) = (1...a)
    ");
    assert_contains_opcode("test", YARVINSN_newrange);
    assert_snapshot!(assert_compiles("test(2); test(3)"), @"1...3");
}

#[test]
fn test_new_range_fixnum_high_literal_inclusive() {
    eval("
        def test(a) = (a..10)
    ");
    assert_contains_opcode("test", YARVINSN_newrange);
    assert_snapshot!(assert_compiles("test(2); test(3)"), @"3..10");
}

#[test]
fn test_new_range_fixnum_high_literal_exclusive() {
    eval("
        def test(a) = (a...10)
    ");
    assert_contains_opcode("test", YARVINSN_newrange);
    assert_snapshot!(assert_compiles("test(2); test(3)"), @"3...10");
}

#[test]
fn test_if() {
    assert_snapshot!(inspect("
        def test(n)
          if n < 5
            0
          end
        end
        test(3)
        [test(3), test(7)]
    "), @"[0, nil]");
}

#[test]
fn test_if_else() {
    assert_snapshot!(inspect("
        def test(n)
          if n < 5
            0
          else
            1
          end
        end
        test(3)
        [test(3), test(7)]
    "), @"[0, 1]");
}

#[test]
fn test_if_else_params() {
    assert_snapshot!(inspect("
        def test(n, a, b)
          if n < 5
            a
          else
            b
          end
        end
        test(3, 1, 2)
        [test(3, 1, 2), test(7, 10, 20)]
    "), @"[1, 20]");
}

#[test]
fn test_if_else_nested() {
    assert_snapshot!(inspect("
        def test(a, b, c, d, e)
          if 2 < a
            if a < 4
              b
            else
              c
            end
          else
            if a < 0
              d
            else
              e
            end
          end
        end
        test(-1, 1, 2, 3, 4)
        [
          test(-1,  1,  2,  3,  4),
          test( 0,  5,  6,  7,  8),
          test( 3,  9, 10, 11, 12),
          test( 5, 13, 14, 15, 16),
        ]
    "), @"[3, 8, 9, 14]");
}

#[test]
fn test_if_else_chained() {
    assert_snapshot!(inspect("
        def test(a)
          (if 2 < a then 1 else 2 end) + (if a < 4 then 10 else 20 end)
        end
        test(0)
        [test(0), test(3), test(5)]
    "), @"[12, 11, 21]");
}

#[test]
fn test_if_elsif_else() {
    assert_snapshot!(inspect("
        def test(n)
          if n < 5
            0
          elsif 8 < n
            1
          else
            2
          end
        end
        test(3)
        [test(3), test(7), test(9)]
    "), @"[0, 2, 1]");
}

#[test]
fn test_ternary_operator() {
    assert_snapshot!(inspect("
        def test(n, a, b)
          n < 5 ? a : b
        end
        test(3, 1, 2)
        [test(3, 1, 2), test(7, 10, 20)]
    "), @"[1, 20]");
}

#[test]
fn test_ternary_operator_nested() {
    assert_snapshot!(inspect("
        def test(n, a, b)
          (n < 5 ? a : b) + 1
        end
        test(3, 1, 2)
        [test(3, 1, 2), test(7, 10, 20)]
    "), @"[2, 21]");
}

#[test]
fn test_while_loop() {
    assert_snapshot!(inspect("
        def test(n)
          i = 0
          while i < n
            i = i + 1
          end
          i
        end
        test(10)
        test(10)
    "), @"10");
}

#[test]
fn test_while_loop_chain() {
    assert_snapshot!(inspect("
        def test(n)
          i = 0
          while i < n
            i = i + 1
          end
          while i < n * 10
            i = i * 3
          end
          i
        end
        test(5)
        [test(5), test(10)]
    "), @"[135, 270]");
}

#[test]
fn test_while_loop_nested() {
    assert_snapshot!(inspect("
        def test(n, m)
          i = 0
          while i < n
            j = 0
            while j < m
              j += 2
            end
            i += j
          end
          i
        end
        test(0, 0)
        [test(0, 0), test(1, 3), test(10, 5)]
    "), @"[0, 4, 12]");
}

#[test]
fn test_while_loop_if_else() {
    assert_snapshot!(inspect("
        def test(n)
          i = 0
          while i < n
            if n >= 10
              return -1
            else
              i = i + 1
            end
          end
          i
        end
        test(9)
        [test(9), test(10)]
    "), @"[9, -1]");
}

#[test]
fn test_if_while_loop() {
    assert_snapshot!(inspect("
        def test(n)
          i = 0
          if n < 10
            while i < n
              i += 1
            end
          else
            while i < n
              i += 3
            end
          end
          i
        end
        test(9)
        [test(9), test(10)]
    "), @"[9, 12]");
}

#[test]
fn test_live_reg_past_ccall() {
    assert_snapshot!(inspect("
        def callee = 1
        def test = callee + callee
        test
        test
    "), @"2");
}

#[test]
fn test_method_call() {
    assert_snapshot!(inspect("
        def callee(a, b)
          a - b
        end
        def test
          callee(4, 2) + 10
        end
        test
        test
    "), @"12");
}

#[test]
fn test_polymorphic_iseq_dispatch_same_site() {
    assert_snapshot!(inspect("
        class A; def foo = 1; end
        class B; def foo = 2; end
        def test(obj) = obj.foo
        test(A.new); test(A.new)   # warm up and specialize the call site for A
        [test(A.new), test(B.new)]
    "), @"[1, 2]");
}

#[test]
fn test_recursive_fact() {
    assert_snapshot!(inspect("
        def fact(n)
          if n == 0
            return 1
          end
          return n * fact(n-1)
        end
        fact(0)
        [fact(0), fact(3), fact(6)]
    "), @"[1, 6, 720]");
}

#[test]
fn test_recursive_fib() {
    assert_snapshot!(inspect("
        def fib(n)
          if n < 2
            return n
          end
          return fib(n-1) + fib(n-2)
        end
        fib(0)
        [fib(0), fib(3), fib(4)]
    "), @"[0, 2, 3]");
}

#[test]
fn test_spilled_basic_block_args() {
    assert_snapshot!(inspect("
        def test(n1, n2)
          n3 = 3
          n4 = 4
          n5 = 5
          n6 = 6
          n7 = 7
          n8 = 8
          n9 = 9
          n10 = 10
          if n1 < n2
            n1 + n2 + n3 + n4 + n5 + n6 + n7 + n8 + n9 + n10
          end
        end
        test(1, 2)
        test(1, 2)
    "), @"55");
}

#[test]
fn test_putself() {
    assert_snapshot!(inspect("
        class Integer
          def minus(a)
            self - a
          end
        end
        5.minus(2)
        5.minus(2)
    "), @"3");
}

#[test]
fn test_getinstancevariable_nil() {
    assert_snapshot!(inspect("
        def test() = @foo
        test()
        test()
    "), @"nil");
}

#[test]
fn test_getinstancevariable() {
    assert_snapshot!(inspect("
        @foo = 3
        def test() = @foo
        test()
        test()
    "), @"3");
}

#[test]
fn test_getinstancevariable_miss() {
    assert_snapshot!(inspect("
        class C
          def foo
            @foo
          end
          def foo_then_bar
            @foo = 1
            @bar = 2
          end
          def bar_then_foo
            @bar = 3
            @foo = 4
          end
        end
        o1 = C.new
        o1.foo_then_bar
        result = []
        result << o1.foo
        result << o1.foo
        o2 = C.new
        o2.bar_then_foo
        result << o2.foo
        result
    "), @"[1, 1, 4]");
}

#[test]
fn test_setinstancevariable() {
    assert_snapshot!(inspect("
        def test() = @foo = 1
        test()
        test()
        @foo
    "), @"1");
}

#[test]
fn test_polymorphic_setinstancevariable_with_shape_transitions() {
    set_call_threshold(3);
    assert_snapshot!(inspect(r#"
        class C
          def set(value) = @a = value
        end

        normal = C.new
        with_b = C.new
        with_b.instance_variable_set(:@b, true)
        normal.set(:profile_normal)
        with_b.set(:profile_with_b)

        normal = C.new
        with_b = C.new
        with_b.instance_variable_set(:@b, true)
        results = [normal.set(:normal), with_b.set(:with_b)]
        results << normal.instance_variable_get(:@a)
        results << with_b.instance_variable_get(:@a)
    "#), @"[:normal, :with_b, :normal, :with_b]");
}

#[test]
fn test_getclassvariable() {
    assert_snapshot!(inspect("
        class Foo
          def self.test = @@x
        end
        Foo.class_variable_set(:@@x, 42)
        Foo.test()
        Foo.test()
    "), @"42");
}

#[test]
fn test_getclassvariable_raises() {
    assert_snapshot!(inspect(r#"
        class Foo
          def self.test = @@x
        end
        begin
          Foo.test
          Foo.test
        rescue NameError => e
          e.message
        end
    "#), @r#""uninitialized class variable @@x in Foo""#);
}

#[test]
fn test_setclassvariable() {
    assert_snapshot!(inspect("
        class Foo
          def self.test = @@x = 42
        end
        Foo.test()
        Foo.test()
        Foo.class_variable_get(:@@x)
    "), @"42");
}

#[test]
fn test_setclassvariable_raises() {
    assert_snapshot!(inspect(r#"
        class Foo
          def self.test = @@x = 42
          freeze
        end
        begin
          Foo.test
          Foo.test
        rescue FrozenError => e
          e.message
        end
    "#), @r#""can't modify frozen Class: Foo""#);
}

#[test]
fn test_attr_reader() {
    eval("
        class C
          attr_reader :foo
          def initialize
            @foo = 4
          end
        end
        def test(c) = c.foo
        test(C.new)
    ");
    assert_contains_opcode("test", YARVINSN_opt_send_without_block);
    assert_snapshot!(assert_compiles("c = C.new; [test(c), test(c)]"), @"[4, 4]");
}

#[test]
fn test_attr_reader_with_multiple_shapes() {
    // The call isn't specialized for a shape, so it reads @foo with its own inline cache
    eval("
        class C
          attr_reader :foo
          def foo_then_bar = (@foo = 1; @bar = 2; self)
          def bar_then_foo = (@bar = 3; @foo = 4; self)
          def only_bar = (@bar = 5; self)
        end
        class S < String
          attr_reader :foo
          def initialize = (super; @foo = 6)
        end
        O1 = C.new.foo_then_bar
        O2 = C.new.bar_then_foo
        def test(o) = o.foo
        test(O1)
        test(O2)
    ");
    assert_contains_opcode("test", YARVINSN_opt_send_without_block);
    assert_snapshot!(assert_compiles_allowing_exits("
        many = C.new.foo_then_bar
        20.times { |i| many.instance_variable_set(:\"@v#{i}\", i) }
        [test(O1), test(O2), test(O1), test(C.new.only_bar), test(C.new), test(many), test(S.new), test(O2)]
    "), @"[1, 4, 1, nil, nil, 1, 6, 4]");
}

#[test]
fn test_attr_accessor_getivar() {
    eval("
        class C
          attr_accessor :foo
          def initialize
            @foo = 4
          end
        end
        def test(c) = c.foo
        test(C.new)
    ");
    assert_contains_opcode("test", YARVINSN_opt_send_without_block);
    assert_snapshot!(assert_compiles("c = C.new; [test(c), test(c)]"), @"[4, 4]");
}

#[test]
fn test_getivar_t_data_then_string() {
    // This is a regression test for a type confusion miscomp where
    // we end up reading the fields object using an offset off of a
    // string, assuming that it has a the same layout as a T_DATA object.
    // At the time of writing the fields object of strings are stored
    // in a global table, out-of-line of each string.
    // The string and the thread end up sharing one shape ID.
    set_call_threshold(2);
    eval(r#"
      module GetThousand
        def test = @var1000
      end
      class Thread
        include GetThousand
      end
      class String
        include GetThousand
      end
      OBJ = Thread.new { }
      OBJ.join
      STR = +''
      (0..1000).each do |i|
        ivar_name = :"@var#{i}"
        OBJ.instance_variable_set(ivar_name, i)
        STR.instance_variable_set(ivar_name, i)
      end
      OBJ.test; OBJ.test # profile and compile for Thread (T_DATA)
    "#);
    assert_snapshot!(assert_compiles_allowing_exits("[STR.test, STR.test]"), @"[1000, 1000]");
}

#[test]
fn test_getivar_t_object_then_string() {
    // This test construct an object and a string that have the same set of ivars.
    // They wouldn't share the same shape ID, though, and we rely on this fact in
    // our guards.
    set_call_threshold(2);
    eval(r#"
      module GetThousand
        def test = @var1000
      end
      class MyObject
        include GetThousand
      end
      class String
        include GetThousand
      end
      OBJ = MyObject.new
      STR = +''
      (0..1000).each do |i|
        ivar_name = :"@var#{i}"
        OBJ.instance_variable_set(ivar_name, i)
        STR.instance_variable_set(ivar_name, i)
      end
      OBJ.test; OBJ.test # profile and compile for MyObject
    "#);
    assert_snapshot!(assert_compiles_allowing_exits("[STR.test, STR.test]"), @"[1000, 1000]");
}

#[test]
fn test_getivar_t_class_then_string() {
    // This is a regression test for a type confusion miscomp where
    // we end up reading the fields object using an offset off of a
    // string, assuming that it has a the same layout as a T_CLASS object.
    // At the time of writing the fields object of strings are stored
    // in a global table, out-of-line of each string.
    // The string and the class end up sharing one shape ID.
    set_call_threshold(2);
    eval(r#"
      module GetThousand
        def test = @var1000
      end
      class MyClass
        extend GetThousand
      end
      class String
        include GetThousand
      end
      STR = +''
      (0..1000).each do |i|
        ivar_name = :"@var#{i}"
        MyClass.instance_variable_set(ivar_name, i)
        STR.instance_variable_set(ivar_name, i)
      end
      p MyClass.test; p MyClass.test # profile and compile for MyClass
      p STR.test
    "#);
    assert_snapshot!(assert_compiles_allowing_exits("[STR.test, STR.test]"), @"[1000, 1000]");
}

#[test]
fn test_getivar_frozen_constant_with_other_shape() {
    // This is a regression test for an internal compiler error where LoadField
    // for an embedded ivar was constant-folded by reading a frozen constant
    // receiver at that offset, even though the constant stores its ivars
    // out-of-line and therefore has a different shape than the profiled one.
    set_call_threshold(2);
    eval(r#"
      class Box
        def initialize(n)
          n.times { |i| instance_variable_set(:"@a#{i}", i) }
          @v = :v
          freeze
        end

        def v = @v
      end
      EMBEDDED = Box.new(0)
      EXTENDED = Box.new(20)
      EMBEDDED.v; EMBEDDED.v # profile and compile Box#v for embedded ivars
      def test = EXTENDED.v
    "#);
    assert_snapshot!(assert_compiles_allowing_exits("[test, test]"), @"[:v, :v]");
}

#[test]
fn test_getivar_frozen_constant_gains_object_id() {
    // Regression test: the shape of a frozen constant was folded into the compiled code,
    // but hashing it adds an object_id, which moves its fields out of a full embedded
    // slot. The compiled embedded read of @a then returned the fields IMemo.
    set_call_threshold(2);
    eval(r#"
      class C
        attr_reader :a
        def initialize
          @a = :a
          @b = :b
          @c = +"unshareable"
        end
      end
      10.times { C.new }
      OBJ = C.new.freeze
      def test = OBJ.a
      test; test
      $h = { OBJ => 1 }
    "#);
    assert_snapshot!(assert_compiles_allowing_exits("[test.class, test]"), @"[Symbol, :a]");
}

#[test]
fn test_getivar_frozen_constant_reembedded_by_compaction() {
    // Regression test: the shape of a frozen constant with out-of-line fields was folded
    // into the compiled code, but GC compaction re-embeds it, so the compiled load of its
    // fields object read @a instead and dereferenced it.
    set_call_threshold(2);
    eval(r#"
      class C
        attr_reader :a
        def initialize
          @a = :a
          20.times { |i| instance_variable_set(:"@x#{i}", i) }
          freeze
        end
      end
      OBJ = C.new
      OBJ.object_id
      def test = OBJ.a
      test; test
      GC.verify_compaction_references(expand_heap: true, toward: :empty) if GC.respond_to?(:compact)
    "#);
    assert_snapshot!(assert_compiles_allowing_exits("[test.class, test]"), @"[Symbol, :a]");
}

#[test]
fn test_getivar_frozen_generic_fields_constant_gains_object_id() {
    // Objects with generic fields keep their fields in a separate fields object, which
    // adding an object_id may replace without changing the ivar indices.
    set_call_threshold(2);
    eval(r#"
      class C < String
        attr_reader :a
      end
      def make = C.new("str").tap { it.instance_variable_set(:@a, :a); it.instance_variable_set(:@b, []); it.freeze }
      make.object_id
      OBJ = make
      def test = OBJ.a
      test; test
      OBJ.object_id
    "#);
    assert_snapshot!(assert_compiles_allowing_exits("[test.class, test]"), @"[Symbol, :a]");
}

#[test]
fn test_attr_accessor_setivar() {
    eval("
        class C
          attr_accessor :foo
          def initialize
            @foo = 4
          end
        end
        def test(c)
          c.foo = 5
          c.foo
        end
        test(C.new)
    ");
    assert_contains_opcode("test", YARVINSN_opt_send_without_block);
    assert_snapshot!(assert_compiles("c = C.new; [test(c), test(c)]"), @"[5, 5]");
}

#[test]
fn test_attr_writer_overridden_on_singleton_class() {
    // The receiver's class is known statically from C.new, so there is no
    // class guard after the hook that could notice the new singleton class.
    assert_snapshot!(assert_compiles_allowing_exits(r#"
        class C
          attr_accessor :foo
          def initialize = @foo = 0
        end
        def test(hook)
          c = C.new
          hook.call(c)
          c.foo = 5
          c
        end
        nop = proc { |c| }
        test(nop)
        test(nop)
        c = test(proc { |c| def c.foo=(v); @foo = v * 100; end })
        [c.foo, test(nop).foo]
    "#), @"[500, 5]");
    let iseq = get_method_iseq("self", "test");
    assert!(!get_or_create_iseq_payload(iseq).versions.is_empty());
}

#[test]
fn test_attr_writer() {
    eval("
        class C
          attr_writer :foo
          def initialize
            @foo = 4
          end
          def get_foo = @foo
        end
        def test(c)
          c.foo = 5
          c.get_foo
        end
        test(C.new)
    ");
    assert_contains_opcode("test", YARVINSN_opt_send_without_block);
    assert_snapshot!(assert_compiles("c = C.new; [test(c), test(c)]"), @"[5, 5]");
}

#[test]
fn test_attr_writer_shape_guard_recompiles() {
    set_inline_threshold(0);
    set_call_threshold(4);
    rb_zjit_prepare_options();
    eval("
        class C
          attr_accessor :foo
          def initialize(extra = false)
            @bar = 0 if extra
            @foo = 1
          end
        end

        class Holder
          def initialize
            @h1 = 1
            @h2 = 2
          end

          def write(other, v)
            other.foo = v
          end
        end

        holder = Holder.new
        c1 = C.new
        c2 = C.new(true)
        i = 0
        while i < 4
          holder.write(c1, 10)
          i += 1
        end
        i = 0
        while i < 50
          holder.write(c2, 20)
          i += 1
        end
    ");
    let iseq = get_method_iseq("Holder.new", "write");
    assert!(get_or_create_iseq_payload(iseq).versions.len() >= 2);
    let exits = unsafe { *crate::stats::counter_ptr(crate::stats::Counter::exit_guard_shape_failure) };
    assert!(exits < 20, "expected recompile to stop shape exits, got {exits}");
    assert_eq!(eval("c = C.new(true); Holder.new.write(c, 99); c.foo"), VALUE::fixnum_from_usize(99));
}

#[test]
fn test_attr_writer_with_keyword_argument() {
    eval("
        class C
          attr_writer :foo
          alias set_foo foo=
          def initialize
            @foo = 4
          end
          def get_foo = @foo
        end
        def test(c)
          c.set_foo(k: 5)
          c.get_foo
        end
        test(C.new)
    ");
    assert_snapshot!(assert_compiles("c = C.new; [test(c), test(c)]"), @"[{k: 5}, {k: 5}]");
}

#[test]
fn test_getconstant() {
    eval("
        class Foo
          CONST = 1
        end
        def test(klass)
          klass::CONST
        end
        test(Foo)
    ");
    assert_contains_opcode("test", YARVINSN_getconstant);
    assert_snapshot!(assert_compiles("test(Foo)"), @"1");
}

#[test]
fn test_expandarray_no_splat() {
    eval("
        def test(o)
          a, b = o
          [a, b]
        end
        test [3, 4]
    ");
    assert_contains_opcode("test", YARVINSN_expandarray);
    assert_snapshot!(assert_compiles("test [3, 4]"), @"[3, 4]");
}

#[test]
fn test_expandarray_splat() {
    eval("
        def test(o)
          a, *b = o
          [a, b]
        end
        test [3, 4]
    ");
    assert_contains_opcode("test", YARVINSN_expandarray);
    assert_snapshot!(assert_compiles("test [3, 4]"), @"[3, [4]]");
}

#[test]
fn test_expandarray_splat_short() {
    eval("
        def test(o)
          a, b, *rest = o
          [a, b, rest]
        end
        test [1, 2, 3]
    ");
    assert_snapshot!(assert_compiles("test([1])"), @"[1, nil, []]");
}

#[test]
fn test_expandarray_splat_only() {
    eval("
        def test(o)
          *rest = o
          rest
        end
        test [1, 2]
    ");
    assert_contains_opcode("test", YARVINSN_expandarray);
    assert_snapshot!(assert_compiles("test([1, 2])"), @"[1, 2]");
}

#[test]
fn test_expandarray_splat_post() {
    eval("
        def test(o)
          a, *b, c = o
          [a, b, c]
        end
        test [3, 4, 5]
    ");
    assert_contains_opcode("test", YARVINSN_expandarray);
    assert_snapshot!(assert_compiles_allowing_exits("test [3, 4, 5]"), @"[3, [4], 5]");
}

#[test]
fn test_expandarray_nil() {
    eval("
        def test
          a, b = nil
          [a, b]
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_expandarray);
    assert_snapshot!(assert_compiles("test"), @"[nil, nil]");
}

#[test]
fn test_expandarray_nil_splat() {
    eval("
        def test
          a, *b = nil
          [a, b]
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_expandarray);
    assert_snapshot!(assert_compiles("test"), @"[nil, []]");
}

#[test]
fn test_expandarray_nil_splat_only() {
    eval("
        def test
          *rest = nil
          rest
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_expandarray);
    assert_snapshot!(assert_compiles("test"), @"[nil]");
}

#[test]
fn test_expandarray_nil_to_ary_defined() {
    eval("
        def test
          a, b = nil
          [a, b]
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_expandarray);
    assert_snapshot!(assert_compiles("
        result = [test]
        class NilClass
          def to_ary = [1, 2]
        end
        result << test
    "), @"[[nil, nil], [1, 2]]");
}

#[test]
fn test_expandarray_nil_method_missing_defined() {
    eval("
        def test
          a, b = nil
          [a, b]
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_expandarray);
    assert_snapshot!(assert_compiles("
        result = [test]
        class NilClass
          def method_missing(name, *) = name == :to_ary ? [3, 4] : super
        end
        result << test
    "), @"[[nil, nil], [3, 4]]");
}

#[test]
fn test_expandarray_profiled_nil_param() {
    eval("
        def test(x)
          a, b = x
          [a, b]
        end
        test(nil)
    ");
    assert_contains_opcode("test", YARVINSN_expandarray);
    assert_snapshot!(assert_compiles("test(nil)"), @"[nil, nil]");
}

#[test]
fn test_expandarray_profiled_nil_then_array() {
    eval("
        def test(x)
          a, b = x
          [a, b]
        end
        test(nil)
    ");
    assert_contains_opcode("test", YARVINSN_expandarray);
    // The NilClass guard fails for an Array and falls back to the interpreter.
    assert_snapshot!(assert_compiles_allowing_exits("[test(nil), test([1, 2]), test(nil)]"), @"[[nil, nil], [1, 2], [nil, nil]]");
}

#[test]
fn test_constant_invalidation() {
    eval("
        class C; end
        def test = C
        test
        test
        C = 123
    ");
    assert_contains_opcode("test", YARVINSN_opt_getconstant_path);
    assert_snapshot!(assert_compiles("test"), @"123");
}

#[test]
fn test_constant_path_invalidation() {
    eval("
        module A
          module B; end
        end
        module Foo
          C = 'Foo::C'
        end
        A::B = Foo
        def test = A::B::C
    ");
    assert_contains_opcode("test", YARVINSN_opt_getconstant_path);
    assert_snapshot!(assert_compiles(r#"
        module A
          module B; end
        end
        module Foo
          C = "Foo::C"
        end
        module Bar
          C = "Bar::C"
        end
        A::B = Foo
        def test = A::B::C
        result = []
        result << test
        result << test
        A::B = Bar
        result << test
        result
    "#), @r#"["Foo::C", "Foo::C", "Bar::C"]"#);
}

fn is_last_version_invalidated(iseq: IseqPtr) -> bool {
    let payload = get_or_create_iseq_payload(iseq);
    unsafe { payload.versions.last().unwrap().as_ref() }.is_invalidated()
}

#[test]
fn test_constant_definition_outside_lexical_scope_keeps_code() {
    eval("
        module KeepA
          class Base; end
          def self.test = Base
        end
        KeepA.test
        KeepA.test
        module KeepB
          class Base; end
        end
    ");
    assert!(!is_last_version_invalidated(get_method_iseq("KeepA", "test")));
    assert_snapshot!(assert_compiles("KeepA.test"), @"KeepA::Base");
}

#[test]
fn test_constant_definition_outside_lexical_scope_keeps_code_after_compaction() {
    // The cref may move. Both the patch points of the compiled code and the cref recorded for the
    // ISEQ, which the next compile reads, must see the moved one.
    eval("
        module KeepCompactA
          class Base; end
          def self.test = Base
        end
        KeepCompactA.test
        KeepCompactA.test
        GC.verify_compaction_references(expand_heap: true, toward: :empty) if GC.respond_to?(:compact)
        module KeepCompactB
          class Base; end
        end
    ");
    let iseq = get_method_iseq("KeepCompactA", "test");
    assert!(!is_last_version_invalidated(iseq));
    eval("
        module KeepCompactA
          remove_const(:Base)
          class Base; end
        end
        KeepCompactA.test
        KeepCompactA.test
        module KeepCompactC
          class Base; end
        end
    ");
    assert_eq!(2, get_or_create_iseq_payload(iseq).versions.len());
    assert!(!is_last_version_invalidated(iseq));
    assert_snapshot!(assert_compiles("KeepCompactA.test"), @"KeepCompactA::Base");
}

#[test]
fn test_constant_in_inlined_method_keeps_its_lexical_scope() {
    // The caller and the inlined callee fold the same path `Base` in different lexical scopes, so
    // their patch points must not be merged into the caller's.
    eval("
        class Base; end
        module ScopeCallee
          def self.callee = Base
        end
        module ScopeCaller
          def self.test = [Base, ScopeCallee.callee]
        end
        ScopeCallee.callee
        ScopeCallee.callee
        ScopeCaller.test
        ScopeCaller.test
        module ScopeCallee
          class Base; end
        end
    ");
    assert_snapshot!(assert_compiles_allowing_exits("ScopeCaller.test.inspect"), @r#""[Base, ScopeCallee::Base]""#);
}

#[test]
fn test_constant_in_inlined_method_not_compiled_yet_keeps_code() {
    // `test` is compiled before `callee` is compiled on its own, so the lexical scope of the
    // inlined `callee` comes from its method entry.
    eval("
        module InlineKeepA
          class Base; end
          def self.callee = Base
        end
        def inline_keep_test = InlineKeepA.callee
        inline_keep_test
        inline_keep_test
    ");
    let iseq = get_method_iseq("self", "inline_keep_test");
    assert!(get_or_create_iseq_payload(get_method_iseq("InlineKeepA", "callee")).versions.is_empty());
    assert_eq!(1, get_or_create_iseq_payload(iseq).versions.len());
    eval("
        module InlineKeepB
          class Base; end
        end
    ");
    assert!(!is_last_version_invalidated(iseq));
    assert_snapshot!(assert_compiles("inline_keep_test"), @"InlineKeepA::Base");
}

#[test]
fn test_constant_definition_in_lexical_scope_invalidates_code() {
    eval("
        X = :outer
        module ShadowA
          def self.test = X
        end
        ShadowA.test
        ShadowA.test
        module ShadowA
          X = :inner
        end
    ");
    assert!(is_last_version_invalidated(get_method_iseq("ShadowA", "test")));
    assert_snapshot!(assert_compiles("ShadowA.test"), @":inner");
}

#[test]
fn test_constant_definition_in_ancestor_invalidates_code() {
    eval("
        module ShadowMixin; end
        class ShadowB
          include ShadowMixin
          def test = Y
        end
        Y = :outer
        ShadowB.new.test
        ShadowB.new.test
        module ShadowMixin
          Y = :mixin
        end
    ");
    assert!(is_last_version_invalidated(get_instance_method_iseq("ShadowB", "test")));
    assert_snapshot!(assert_compiles("ShadowB.new.test"), @":mixin");
}

#[test]
fn test_constant_in_method_of_class_body_that_runs_again() {
    // `module RebindM` makes a new module after remove_const, and both share the ISEQ of `value`
    assert_snapshot!(inspect("
        [:old, :new].map do |value|
          module RebindM
            def self.value = C
          end
          RebindM::C = value
          RebindM.value
          result = RebindM.value
          Object.send(:remove_const, :RebindM)
          result
        end
    "), @"[:old, :new]");
}

#[test]
fn test_constant_kept_before_class_body_runs_again() {
    // `class RebindFoo::Bar` reopens ::RebindFoo::Bar first, and RebindOuter::RebindFoo::Bar once
    // it's defined. Its REBIND_C is outside of the first lexical scope of `value`.
    assert_snapshot!(inspect("
        class RebindFoo; class Bar; end; end
        REBIND_C = :top
        module RebindOuter
          RESULT = 2.times.map do |i|
            class RebindFoo::Bar
              def self.value = REBIND_C
            end
            RebindFoo::Bar.value
            result = RebindFoo::Bar.value
            class RebindFoo; class Bar; REBIND_C = :inner; end; end if i == 0
            result
          end
        end
        RebindOuter::RESULT
    "), @"[:top, :inner]");
}

#[test]
fn test_constant_kept_with_dead_cref_before_class_body_runs_again() {
    // The first DeadCrefM and its cref die after `m` is kept on DeadCrefK::DEAD_CREF_C. The same
    // `module DeadCrefM` then runs with DeadCrefM naming DeadCrefK, where DEAD_CREF_C is :k.
    assert_snapshot!(inspect(r#"
        DEAD_CREF_C = :top
        module DeadCrefK; end
        DEAD_CREF_DEFINE = proc do
          module DeadCrefM
            def self.m = DEAD_CREF_C
          end
        end
        # Run in a thread so that nothing on the main stack keeps the first DeadCrefM alive
        Thread.new do
          DEAD_CREF_DEFINE.call
          # Each call is in its own eval so that no call site holds on to DeadCrefM
          5.times { eval("DeadCrefM.m") }
          DeadCrefK::DEAD_CREF_C = :k
          Object.send(:remove_const, :DeadCrefM)
        end.join
        4.times { GC.start }
        DeadCrefM = DeadCrefK
        DEAD_CREF_DEFINE.call
        DeadCrefK.m
    "#), @":k");
}

#[test]
fn test_constant_kept_when_unrelated_class_body_runs_again() {
    // `kept` has survived a definition of Base, `fresh` hasn't. A class body that neither of
    // them is in runs twice, which must not invalidate `kept` or take the cref of `fresh`.
    eval("
        module RebindKeepA
          class Base; end
          def self.kept = Base
        end
        RebindKeepA.kept
        RebindKeepA.kept
        module RebindKeepB
          class Base; end
        end
        module RebindKeepA
          def self.fresh = Base
        end
        RebindKeepA.fresh
        RebindKeepA.fresh
        2.times { class RebindKeepUnrelated; end }
    ");
    assert!(!is_last_version_invalidated(get_method_iseq("RebindKeepA", "kept")));
    eval("
        module RebindKeepC
          class Base; end
        end
    ");
    assert!(!is_last_version_invalidated(get_method_iseq("RebindKeepA", "kept")));
    assert!(!is_last_version_invalidated(get_method_iseq("RebindKeepA", "fresh")));
}

#[test]
fn test_constant_in_method_defined_again_under_class_eval() {
    // The block with the `def` comes from two runs of the module body. The second one defines the
    // method under class_eval, with an eval cref on top of the cref of the second module.
    assert_snapshot!(inspect("
        mods = 2.times.map do
          module RebindEval
            DEFINER = proc { def value = REBIND_EVAL_C }
          end
          mod = RebindEval
          Object.send(:remove_const, :RebindEval)
          mod
        end
        mods[0].const_set(:REBIND_EVAL_C, :first)
        mods[0]::DEFINER.call
        obj = Object.new.extend(mods[0])
        obj.value
        first = obj.value
        host = Class.new
        host.class_eval(&mods[1]::DEFINER)
        mods[1].const_set(:REBIND_EVAL_C, :second)
        [first, host.new.value]
    "), @"[:first, :second]");
}

#[test]
fn test_constant_in_method_defined_twice_before_compilation() {
    // Both modules have a method with the ISEQ of `value`, which is compiled with the cref of the
    // second one. REBIND_E of the first one is outside of that lexical scope.
    assert_snapshot!(inspect("
        REBIND_E = :top
        mods = 2.times.map do
          mod = Module.new
          Object.const_set(:RebindTwice, mod)
          module RebindTwice
            def self.value = REBIND_E
          end
          Object.send(:remove_const, :RebindTwice)
          mod
        end
        mods[1].value
        mods[1].value
        before = [mods[0].value, mods[1].value]
        mods[0].const_set(:REBIND_E, :first)
        [before, mods[0].value]
    "), @"[[:top, :top], :first]");
}

#[test]
fn test_instance_eval_cref_does_not_retain_receiver() {
    // A block at the top level gets no recorded cref anyway, so make it in a method. Make the
    // receivers in a thread so that nothing on the main stack keeps one of them alive.
    eval("
        def retain_block = proc { @x }
        RetainBlock = retain_block
        def make_receivers(wmap) = 20.times do
          obj = Object.new
          obj.instance_variable_set(:@x, 1)
          wmap[obj] = true
          obj.instance_eval(&RetainBlock)
        end
        RetainWMap = ObjectSpace::WeakMap.new
        Thread.new { make_receivers(RetainWMap) }.join
    ");
    assert!(crate::state::ZJITState::get_invariants().iseq_cref(get_proc_iseq("RetainBlock")).is_none());
    assert_snapshot!(inspect("4.times { GC.start }; RetainWMap.keys.size"), @"0");
}

#[test]
fn test_singleton_cref_does_not_retain_receiver() {
    // instance_eval with a string and `class << obj` push a cref that is not pushed by eval,
    // and its class is the receiver's singleton class.
    eval(r#"
        def make_eval_receivers(wmap) = 20.times do
          obj = Object.new
          obj.instance_eval("def blah = 1")
          obj.blah; obj.blah
          wmap[obj] = true
        end
        def make_singleton_class_receivers(wmap) = 20.times do
          obj = Object.new
          class << obj
            def blah = 1
          end
          obj.blah; obj.blah
          wmap[obj] = true
        end
        SingletonCrefWMap = ObjectSpace::WeakMap.new
        make_eval_receivers(SingletonCrefWMap)
        make_singleton_class_receivers(SingletonCrefWMap)
    "#);
    // Conservative stack scanning may keep one of them alive by chance, e.g. through a register
    // that holds a VALUE with its low byte overwritten. Retaining receivers keeps 20 of them.
    assert_snapshot!(inspect("4.times { GC.start }; SingletonCrefWMap.keys.size < 5"), @"true");
}

#[test]
fn test_recorded_cref_does_not_retain_module() {
    // The ISEQ of `test` is compiled and never freed, and the cref recorded for it has the module
    eval(r#"
        def make_reloaded_modules(wmap) = 20.times do
          eval("module ReloadedM; def self.test = 1; end; ReloadedM.test; ReloadedM.test")
          wmap[Object.send(:remove_const, :ReloadedM)] = true
        end
        ReloadedWMap = ObjectSpace::WeakMap.new
        make_reloaded_modules(ReloadedWMap)
    "#);
    // See test_singleton_cref_does_not_retain_receiver for the threshold
    assert_snapshot!(inspect("4.times { GC.start }; ReloadedWMap.keys.size < 5"), @"true");
}

#[test]
fn test_cref_freed_by_local_gc_of_another_ractor() {
    // The cref of the class body in the Ractor is unshareable since no method is defined in it.
    // The Ractor's local GC frees it without calling ZJIT's weak-reference handler, and the strings
    // reuse its slot before the definition of LOCAL_GC_C checks the cref.
    set_call_threshold(2);
    assert_snapshot!(inspect(r#"
        LOCAL_GC_C = 1
        class LocalGCFoo; end
        Ractor.new do
          class LocalGCFoo
            3.times { LOCAL_GC_C }
          end
          GC.start(global: false)
          s = Array.new(1000) { "A" * 15 }
          Class.new.const_set(:LOCAL_GC_C, 2)
          :ok
        end.value
    "#), @":ok");
}

#[test]
fn test_hoisted_patch_point_exit_runs_skipped_code_once() {
    eval("
        FLAG = :old

        class HoistedPatchPointTest
          attr_reader :increments

          def initialize = @increments = 0

          def set_flag(value)
            Object.send(:remove_const, :FLAG)
            Object.const_set(:FLAG, value)
          end

          # `set_flag` is inlined, and its call to `const_set` ends the PatchPoint span. So,
          # `FLAG`'s PatchPoint is hoisted from just before the read of `FLAG` into `set_flag`'s
          # inlined frame, right after that call, putting it ahead of `@increments += 1`. This test
          # passes without the hoist as well, so `test_hoisted_patch_point_moves_above_skipped_code`
          # asserts that placement in the HIR.
          def test(value)
            set_flag(value)
            @increments += 1
            FLAG
          end
        end

        $obj = HoistedPatchPointTest.new
        $obj.test(:old)
    ");

    // Run the compiled `test` once. The inlined `set_flag` reassigns `FLAG`, which invalidates
    // `FLAG`'s PatchPoint while `test` is still running. So, when the call to `const_set` returns,
    // `test` leaves the compiled code through that PatchPoint, still inside `set_flag`'s inlined
    // frame, and the interpreter runs the rest of both methods.
    let flag_exits = || crate::state::ZJITState::get_counters().exit_patchpoint_stable_constant_names;
    let exits_before = flag_exits();
    let result = assert_compiles_allowing_exits("
        increments_before = $obj.increments
        flag = $obj.test(:new)
        [flag, $obj.increments - increments_before]
    ");
    let exits = flag_exits() - exits_before;

    // Verify the call did take the PatchPoint's exit.
    assert_eq!(1, exits, "expected test to take FLAG's PatchPoint exit");

    // Verify the call returned the new `FLAG`, and `@increments += 1` ran exactly once. The exit
    // comes before the compiled increment, so the interpreter has to run it.
    assert_snapshot!(result, @"[:new, 1]");
}

#[test]
fn test_elided_nested_inline_frames_patch_point_reexecutes_send() {
    with_inlining(|| {
        // With max_versions == 1, invalidating `FLAG` can't trigger a recompile of `test`,
        // so the next call takes the PatchPoint's side exit.
        let old_max_versions = get_option!(max_versions);
        set_max_versions(1);
        eval("
            FLAG = false
            def inner(x) = FLAG ? x : 0
            def outer(x) = inner(x)
            def test(a, x) = outer(x) + a
            test(1, 5)
            test(1, 5)
            test(1, 5)
        ");
        let flag_exits = || crate::state::ZJITState::get_counters().exit_patchpoint_stable_constant_names;
        let exits_before = flag_exits();
        let result = assert_compiles_allowing_exits("
            before = test(1, 5)
            Object.send(:remove_const, :FLAG)
            FLAG = true

            # This call takes FLAG's `PatchPoint` exit. The `+ a` in `test` only runs if the exit
            # resumes `test` before its call to `outer`.
            [before, test(1, 5)]
        ");
        let exits = flag_exits() - exits_before;
        set_max_versions(old_max_versions);

        assert_snapshot!(result, @"[1, 6]");
        assert_eq!(1, exits, "expected the second call of test to take FLAG's PatchPoint exit");
    });
}

#[test]
fn test_elided_inline_frame_patch_point_exits_into_kept_inline_frame() {
    with_inlining(|| {
        // With max_versions == 1, invalidating `FLAG` can't trigger a recompile of `test`,
        // so the next call takes the PatchPoint's side exit.
        let old_max_versions = get_option!(max_versions);
        set_max_versions(1);

        // `inner`'s frame is elided, but `outer`'s is kept, and the call to `concat` before
        // `inner`'s `PatchPoint` could invalidate it. That keeps the `PatchPoint` in `outer`'s
        // frame, so the exit lands inside `outer`'s inlined frame, after the call to `concat`.
        eval("
            FLAG = false
            $log = []
            def inner = FLAG ? 10 : 20
            def outer(x) = $log.concat([x]).size + inner
            def test(x) = outer(x)
            test(1)
            test(1)
            test(1)
        ");
        let flag_exits = || crate::state::ZJITState::get_counters().exit_patchpoint_stable_constant_names;
        let exits_before = flag_exits();
        let result = assert_compiles_allowing_exits("
            $log = []
            before = test(1)
            Object.send(:remove_const, :FLAG)
            FLAG = true

            # If the exit re-executed the call to `concat`, `$log` would end up with three elements.
            [before, test(1), $log]
        ");
        let exits = flag_exits() - exits_before;
        set_max_versions(old_max_versions);

        assert_snapshot!(result, @"[21, 12, [1, 1]]");
        assert_eq!(1, exits, "expected the second call of test to take FLAG's PatchPoint exit");
    });
}

#[test]
fn test_hoisted_caller_patch_point_exits_into_callee_frame() {
    with_inlining(|| {
        // With max_versions == 1, invalidating `FLAG2` can't trigger a recompile of `test`,
        // so the next call takes the PatchPoint's side exit.
        let old_max_versions = get_option!(max_versions);
        set_max_versions(1);

        // `$log << x` ends the span inside `inner`, so the NoEPEscape PatchPoint right after it
        // starts a new one with `inner`'s FrameState. `FLAG2`'s PatchPoint in `test` hoists
        // across PopInlineFrame into that span and adopts `inner`'s FrameState.
        eval("
            FLAG = 10
            FLAG2 = 20
            $log = []
            def inner(x) = ($log << x; FLAG)
            def test(x) = inner(x) + FLAG2
            test(1)
            test(1)
            test(1)
        ");
        let flag_exits = || crate::state::ZJITState::get_counters().exit_patchpoint_stable_constant_names;
        let exits_before = flag_exits();
        let result = assert_compiles_allowing_exits("
            $log = []
            before = test(1)
            Object.send(:remove_const, :FLAG2)
            FLAG2 = 30

            # Taking `FLAG2`'s exit resumes inside `inner` after `$log << x`, returns
            # `FLAG` to `test`, and adds the new `FLAG2`.
            [before, test(2), $log]
        ");
        let exits = flag_exits() - exits_before;
        set_max_versions(old_max_versions);

        assert_snapshot!(result, @"[30, 40, [1, 2]]");
        assert_eq!(1, exits, "expected the second call of test to take FLAG2's PatchPoint exit");
    });
}

#[test]
fn test_hoisted_patch_point_uses_inline_frame_exit_state() {
    with_inlining(|| {
        // With max_versions == 1, redefining `inner_reply` can't trigger a recompile of
        // `call_kw`, so the next call takes the PatchPoint's side exit.
        let old_max_versions = get_option!(max_versions);
        set_max_versions(1);

        // Building the keyword hash for `leaf` ends the span, so `leaf`'s `PushInlineFrame`
        // starts a new one and `inner_reply`'s `PatchPoint` is hoisted to just before the push.
        // It exits with the push's `exit_state`, which describes the original send. That has
        // `x` and `y` on the stack, not the hash they were packed into, and `:prefix` below the
        // receiver.
        eval("
            def inner_reply(h) = h
            def leaf(h) = inner_reply(h)
            def call_kw(x, y) = [:prefix, leaf(a: x, b: y)]

            call_kw(1, 2)
            call_kw(1, 2)
            call_kw(1, 2)
        ");
        let method_exits = || crate::state::ZJITState::get_counters().exit_patchpoint_method_redefined;
        let exits_before = method_exits();
        let result = assert_compiles_allowing_exits("
            def inner_reply(h) = [:changed, h]
            call_kw(11, 22)
        ");
        let exits = method_exits() - exits_before;
        set_max_versions(old_max_versions);

        assert_snapshot!(result, @"[:prefix, [:changed, {a: 11, b: 22}]]");
        assert_eq!(1, exits, "expected call_kw to take inner_reply's PatchPoint exit");
    });
}

#[test]
fn test_dupn() {
    eval("
        def test(array) = (array[1, 2] ||= :rhs)
        test([1, 1])
    ");
    assert_contains_opcode("test", YARVINSN_dupn);
    assert_snapshot!(assert_compiles_allowing_exits("
        one = [1, 1]
        start_empty = []
        [test(one), one, test(start_empty), start_empty]
    "), @"[[1], [1, 1], :rhs, [nil, :rhs]]");
}

#[test]
fn test_bop_invalidation() {
    assert_snapshot!(inspect(r#"
        def test
          eval("class Integer; def +(_) = 100; end")
          1 + 2
        end
        test
        test
    "#), @"100");
}

#[test]
fn test_defined_with_defined_values() {
    eval("
        class Foo; end
        def bar; end
        $ruby = 1
        def test = [defined?(Foo), defined?(bar), defined?($ruby)]
        test
    ");
    assert_contains_opcode("test", YARVINSN_defined);
    assert_snapshot!(assert_compiles("test"), @r#"["constant", "method", "global-variable"]"#);
}

#[test]
fn test_defined_with_undefined_values() {
    eval("
        def test = [defined?(FooUndef), defined?(bar_undef), defined?($ruby_undef)]
        test
    ");
    assert_contains_opcode("test", YARVINSN_defined);
    assert_snapshot!(assert_compiles("test"), @"[nil, nil, nil]");
}

#[test]
fn test_defined_with_method_call() {
    eval(r#"
        def test = [defined?("x".reverse(1)), defined?("x".reverse(1).reverse)]
        test
    "#);
    assert_contains_opcode("test", YARVINSN_defined);
    assert_snapshot!(assert_compiles_allowing_exits(r#"test"#), @r#"["method", nil]"#);
}

#[test]
fn test_defined_method_raise() {
    assert_snapshot!(inspect(r#"
        class C
          def assert_equal expected, actual
            if expected != actual
              raise "NO"
            end
          end
          def test_defined_method
            assert_equal(nil, defined?("x".reverse(1).reverse))
          end
        end
        c = C.new
        result = []
        result << c.test_defined_method
        result << c.test_defined_method
        result << c.test_defined_method
        result
    "#), @"[nil, nil, nil]");
}

#[test]
fn test_defined_yield() {
    eval("
        def test = defined?(yield)
    ");
    assert_contains_opcode("test", YARVINSN_defined);
    assert_snapshot!(assert_compiles("[test, test, test{}]"), @r#"[nil, nil, "yield"]"#);
}

#[test]
fn test_defined_yield_from_block() {
    assert_snapshot!(inspect("
        def test
          yield_self { yield_self { defined?(yield) } }
        end
        [test, test, test{}]
    "), @r#"[nil, nil, "yield"]"#);
}

#[test]
fn test_block_given_p() {
    assert_snapshot!(inspect("
        def test = block_given?
        [test, test, test{}]
    "), @"[false, false, true]");
}

#[test]
fn test_block_given_p_from_block() {
    assert_snapshot!(inspect("
        def test
          yield_self { yield_self { block_given? } }
        end
        [test, test, test{}]
    "), @"[false, false, true]");
}

#[test]
fn test_invokeblock_without_block_after_jit_call() {
    assert_snapshot!(inspect(r#"
        def test(*arr, &b)
          arr.class
          yield
        end
        test { }
        begin
          test
        rescue => e
          e.message
        end
    "#), @r#""no block given (yield)""#);
}

#[test]
fn test_putspecialobject_vm_core_and_cbase() {
    eval("
        def test
          alias bar test
          10
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_putspecialobject);
    assert_snapshot!(assert_compiles("bar"), @"10");
}

#[test]
fn test_putspecialobject_const_base() {
    assert_snapshot!(inspect("
        Foo = 1
        def test = Foo
        test
        test
    "), @"1");
}

#[test]
fn test_branchnil() {
    eval("
        def test(x)
          x&.succ
        end
        test(0)
    ");
    assert_contains_opcode("test", YARVINSN_branchnil);
    assert_snapshot!(assert_compiles("[test(1), test(nil)]"), @"[2, nil]");
}

#[test]
fn test_nil_nil() {
    eval("
        def test = nil.nil?
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles("test"), @"true");
}

#[test]
fn test_non_nil_nil() {
    eval("
        def test = 1.nil?
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles("test"), @"false");
}

#[test]
fn test_getspecial_last_match() {
    eval(r#"
        def test(str)
          str =~ /hello/
          $&
        end
        test("hello world")
    "#);
    assert_contains_opcode("test", YARVINSN_getspecial);
    assert_snapshot!(assert_compiles(r#"test("hello world")"#), @r#""hello""#);
}

#[test]
fn test_getspecial_match_pre() {
    eval(r#"
        def test(str)
          str =~ /world/
          $`
        end
        test("hello world")
    "#);
    assert_contains_opcode("test", YARVINSN_getspecial);
    assert_snapshot!(assert_compiles(r#"test("hello world")"#), @r#""hello ""#);
}

#[test]
fn test_getspecial_match_post() {
    eval(r#"
        def test(str)
          str =~ /hello/
          $'
        end
        test("hello world")
    "#);
    assert_contains_opcode("test", YARVINSN_getspecial);
    assert_snapshot!(assert_compiles(r#"test("hello world")"#), @r#"" world""#);
}

#[test]
fn test_getspecial_match_last_group() {
    eval(r#"
        def test(str)
          str =~ /(hello) (world)/
          $+
        end
        test("hello world")
    "#);
    assert_contains_opcode("test", YARVINSN_getspecial);
    assert_snapshot!(assert_compiles(r#"test("hello world")"#), @r#""world""#);
}

#[test]
fn test_getspecial_numbered_match_1() {
    eval(r#"
        def test(str)
          str =~ /(hello) (world)/
          $1
        end
        test("hello world")
    "#);
    assert_contains_opcode("test", YARVINSN_getspecial);
    assert_snapshot!(assert_compiles(r#"test("hello world")"#), @r#""hello""#);
}

#[test]
fn test_getspecial_numbered_match_2() {
    eval(r#"
        def test(str)
          str =~ /(hello) (world)/
          $2
        end
        test("hello world")
    "#);
    assert_contains_opcode("test", YARVINSN_getspecial);
    assert_snapshot!(assert_compiles(r#"test("hello world")"#), @r#""world""#);
}

#[test]
fn test_getspecial_numbered_match_nonexistent() {
    eval(r#"
        def test(str)
          str =~ /(hello)/
          $2
        end
        test("hello world")
    "#);
    assert_contains_opcode("test", YARVINSN_getspecial);
    assert_snapshot!(assert_compiles(r#"test("hello world")"#), @"nil");
}

#[test]
fn test_getspecial_no_match() {
    eval(r#"
        def test(str)
          str =~ /xyz/
          $&
        end
        test("hello world")
    "#);
    assert_contains_opcode("test", YARVINSN_getspecial);
    assert_snapshot!(assert_compiles(r#"test("hello world")"#), @"nil");
}

#[test]
fn test_getspecial_complex_pattern() {
    eval(r#"
        def test(str)
          str =~ /(\d+)/
          $1
        end
        test("abc123def")
    "#);
    assert_contains_opcode("test", YARVINSN_getspecial);
    assert_snapshot!(assert_compiles(r#"test("abc123def")"#), @r#""123""#);
}

#[test]
fn test_getspecial_multiple_groups() {
    eval(r#"
        def test(str)
          str =~ /(\d+)-(\d+)/
          $2
        end
        test("123-456")
    "#);
    assert_contains_opcode("test", YARVINSN_getspecial);
    assert_snapshot!(assert_compiles(r#"test("123-456")"#), @r#""456""#);
}

// In a JIT-to-JIT call, the callee's cfp->jit_return is published at entry.
// Putting $& as the first C call in the callee exercises CFP_ZJIT_FRAME before
// gen_save_pc_for_gc has a chance to update the entry JITFrame.
#[test]
fn test_getspecial_symbol_in_jit_to_jit_callee() {
    eval(r#"
        def callee = $&
        def caller_method = callee

        # Warm up callee so it JITs
        callee
        callee

        caller_method
        caller_method
    "#);
    assert_contains_opcode("callee", YARVINSN_getspecial);
    assert_snapshot!(assert_compiles("caller_method"), @"nil");
}

// Same JIT-to-JIT setup, exercising gen_getspecial_number ($N).
#[test]
fn test_getspecial_number_in_jit_to_jit_callee() {
    eval(r#"
        def callee = $1
        def caller_method = callee

        callee
        callee

        caller_method
        caller_method
    "#);
    assert_contains_opcode("callee", YARVINSN_getspecial);
    assert_snapshot!(assert_compiles("caller_method"), @"nil");
}

#[cfg(all(
    any(target_os = "linux", target_os = "macos"),
    any(target_arch = "x86_64", target_arch = "aarch64"),
))]
mod signal_profiler {
    use super::*;
    use std::ptr::null_mut;
    use std::sync::Arc;
    use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
    use std::thread::{self, JoinHandle};
    use std::time::Duration;

    use libc::{self, c_int};

    const PROFILE_FRAMES_LIMIT: usize = 128;

    static SAMPLES: AtomicUsize = AtomicUsize::new(0);
    static IN_HANDLER: AtomicBool = AtomicBool::new(false);

    extern "C" fn sample_profile_frames(signum: c_int) {
        if signum != libc::SIGPROF || IN_HANDLER.swap(true, Ordering::Relaxed) {
            return;
        }

        let mut frames = [VALUE(0); PROFILE_FRAMES_LIMIT];
        let mut lines = [0; PROFILE_FRAMES_LIMIT];
        let collected_size = unsafe {
            rb_profile_frames(
                0,
                PROFILE_FRAMES_LIMIT as c_int,
                frames.as_mut_ptr(),
                lines.as_mut_ptr(),
            )
        };
        if collected_size > 0 {
            SAMPLES.fetch_add(1, Ordering::Relaxed);
        }

        IN_HANDLER.store(false, Ordering::Relaxed);
    }

    struct TargetThread(libc::pthread_t);

    // pthread_t is valid to pass to pthread_kill from another thread.
    unsafe impl Send for TargetThread {}

    pub struct Profiler {
        old_sigprof: libc::sigaction,
        stop_sampler: Arc<AtomicBool>,
        sampler: Option<JoinHandle<()>>,
    }

    impl Profiler {
        pub fn start(interval_usec: u64) -> Self {
            assert!(interval_usec > 0);
            SAMPLES.store(0, Ordering::Relaxed);
            IN_HANDLER.store(false, Ordering::Relaxed);

            let mut handler: libc::sigaction = unsafe { std::mem::zeroed() };
            assert_eq!(unsafe { libc::sigemptyset(&mut handler.sa_mask) }, 0, "sigemptyset failed");
            handler.sa_sigaction = sample_profile_frames as *const () as libc::sighandler_t;
            handler.sa_flags = libc::SA_RESTART;

            let mut old_sigprof: libc::sigaction = unsafe { std::mem::zeroed() };
            assert_eq!(
                unsafe { libc::sigaction(libc::SIGPROF, &handler, &mut old_sigprof) },
                0,
                "sigaction failed",
            );

            let target_thread = TargetThread(unsafe { libc::pthread_self() });
            let stop_sampler = Arc::new(AtomicBool::new(false));
            let sampler_stop = Arc::clone(&stop_sampler);
            let interval = Duration::from_micros(interval_usec);
            let sampler = thread::spawn(move || {
                while !sampler_stop.load(Ordering::Relaxed) {
                    unsafe {
                        libc::pthread_kill(target_thread.0, libc::SIGPROF);
                    }
                    thread::sleep(interval);
                }
            });

            Self {
                old_sigprof,
                stop_sampler,
                sampler: Some(sampler),
            }
        }

        pub fn samples(&self) -> usize {
            SAMPLES.load(Ordering::Relaxed)
        }
    }

    impl Drop for Profiler {
        fn drop(&mut self) {
            self.stop_sampler.store(true, Ordering::Relaxed);
            if let Some(sampler) = self.sampler.take() {
                let _ = sampler.join();
            }
            unsafe {
                libc::sigaction(libc::SIGPROF, &self.old_sigprof, null_mut());
            }
        }
    }
}

// Simulate sampling profilers such as stackprof/vernier: a SIGPROF handler
// interrupts a JIT frame and calls rb_profile_frames().
#[cfg(all(
    any(target_os = "linux", target_os = "macos"),
    any(target_arch = "x86_64", target_arch = "aarch64"),
))]
#[test]
fn test_profile_frames_from_signal_handler() {
    eval(r#"
        def profiled_leaf_loop(n)
          i = 0
          while i < n
            i += 1
          end
          i
        end

        # Compile the method before arming the timer so samples land in JIT code.
        profiled_leaf_loop(1)
        profiled_leaf_loop(1)
    "#);

    let profiler = signal_profiler::Profiler::start(100);
    assert_snapshot!(assert_compiles("profiled_leaf_loop(20_000_000)"), @"20000000");
    assert!(profiler.samples() > 0, "rb_profile_frames was not called from SIGPROF handler");
}

// A direct JIT-to-JIT call switches the CFP register before entering the callee.
// Signal profilers must not observe the callee through ec->cfp until the callee's
// cfp->jit_return points at a valid JITFrame.
#[cfg(all(
    any(target_os = "linux", target_os = "macos"),
    any(target_arch = "x86_64", target_arch = "aarch64"),
))]
#[test]
fn test_profile_frames_during_direct_jit_to_jit_entry() {
    with_inlining_threshold(0, || {
        eval(r#"
            def profiled_direct_callee(value)
              value + 1
            end

            def profiled_direct_loop(n)
              i = 0
              value = 0
              while i < n
                value = profiled_direct_callee(value)
                i += 1
              end
              value
            end

            # Compile both methods and patch the caller's SendDirect site before
            # arming the sampler.
            profiled_direct_callee(0)
            profiled_direct_callee(0)
            profiled_direct_loop(1)
            profiled_direct_loop(1)
            profiled_direct_loop(1)
        "#);

        let profiler = signal_profiler::Profiler::start(10);
        assert_snapshot!(assert_compiles("profiled_direct_loop(1_000_000)"), @"1000000");
        assert!(profiler.samples() > 0, "rb_profile_frames was not called from SIGPROF handler");
    });
}

// Same as test_profile_frames_during_direct_jit_to_jit_entry, but for a direct `yield` to an ISEQ block.
#[cfg(all(
    any(target_os = "linux", target_os = "macos"),
    any(target_arch = "x86_64", target_arch = "aarch64"),
))]
#[test]
fn test_profile_frames_during_direct_block_entry() {
    with_inlining_threshold(0, || {
        eval(r#"
            def profiled_yield_each(n)
              i = 0
              while i < n
                yield i
                i += 1
              end
            end

            def profiled_yield_shallow(n)
              sum = 0
              profiled_yield_each(n) { |x| sum += x }
              sum
            end

            # Same VM frame depth as profiled_yield_shallow, on a deeper native stack
            def profiled_yield_deep(n)
              [n].each { |m| return __send__(:profiled_yield_shallow, m) }
            end

            def profiled_yield_loop(n)
              i = 0
              sum = 0
              while i < n
                sum += profiled_yield_deep(1)
                sum += profiled_yield_shallow(2)
                i += 1
              end
              sum
            end

            profiled_yield_loop(3)
            profiled_yield_loop(3)
            profiled_yield_loop(3)
        "#);

        let profiler = signal_profiler::Profiler::start(10);
        assert_snapshot!(assert_compiles_allowing_exits("profiled_yield_loop(1_000_000)"), @"1000000");
        assert!(profiler.samples() > 0, "rb_profile_frames was not called from SIGPROF handler");
    });
}

#[test]
fn test_profiled_proc_block_handler_does_not_retain_proc() {
    // Profile more than one call so that the profile can hold several Procs
    rb_zjit_prepare_options();
    let num_profiles = get_option!(num_profiles);
    set_call_threshold(CallThreshold::from(num_profiles) + 2);

    assert_snapshot!(inspect("
        def profiled_proc_take = yield
        def profiled_proc_forward(&blk) = profiled_proc_take(&blk)

        PROFILED_PROC_OBJECTS = ObjectSpace::WeakMap.new
        def profiled_proc_make(i)
          obj = Object.new
          PROFILED_PROC_OBJECTS[i] = obj
          pr = proc { obj }
          profiled_proc_forward(&pr)
          nil
        end

        100.times { |i| profiled_proc_make(i) }
        4.times { GC.start(full_mark: true, immediate_sweep: true) }
        # Allow one object kept alive by conservative stack scanning
        PROFILED_PROC_OBJECTS.keys.size <= 1
    "), @"true");
}

#[test]
fn test_profiled_singleton_class_does_not_retain_young_object() {
    assert_snapshot!(inspect("
        def profiled_singleton_send(obj) = obj.profiled_singleton_method

        PROFILED_SINGLETON_OBJECTS = ObjectSpace::WeakMap.new
        def profiled_singleton_make(i)
          obj = Object.new
          obj.define_singleton_method(:profiled_singleton_method) { i }
          PROFILED_SINGLETON_OBJECTS[i] = obj
          profiled_singleton_send(obj)
          nil
        end

        100.times { |i| profiled_singleton_make(i) }
        4.times { GC.start(full_mark: true, immediate_sweep: true) }
        # Allow one object kept alive by conservative stack scanning
        PROFILED_SINGLETON_OBJECTS.keys.size <= 1
    "), @"true");
}

#[test]
fn test_profiled_block_param_proxy_in_ractor() {
    // rb_block_param_proxy is unshareable and belongs to the main Ractor, so
    // rb_class_attached_object() on its singleton class raises in other Ractors.
    // Profiling it must not raise while holding the VM lock.
    assert_snapshot!(inspect("
        def profiled_proxy_callee = yield
        def profiled_proxy_caller(&block) = profiled_proxy_callee(&block)
        Ractor.new { profiled_proxy_caller { 1 } }.value
    "), @"1");
}

#[test]
fn test_profile_under_nested_jit_call() {
    assert_snapshot!(inspect("
        def profile
          1 + 2
        end
        def jit_call(flag)
          if flag
            profile
          end
        end
        def entry(flag)
          jit_call(flag)
        end
        [entry(false), entry(false), entry(true)]
    "), @"[nil, nil, 3]");
}

#[test]
fn test_bop_redefined() {
    assert_snapshot!(inspect("
        def test
          1 + 2
        end
        test
        [test, Integer.class_eval { def +(_) = 100 }, test]
    "), @"[3, :+, 100]");
}

#[test]
fn test_bop_redefined_with_adjacent_patch_points() {
    assert_snapshot!(inspect("
        def test
          1 + 2 + 3 + 4 + 5
        end
        test
        [test, Integer.class_eval { def +(_) = 100 }, test]
    "), @"[15, :+, 100]");
}

#[test]
fn test_method_redefined_with_top_self() {
    assert_snapshot!(inspect(r#"
        def foo
          "original"
        end
        def test = foo
        test; test
        result1 = test
        def foo
          "redefined"
        end
        result2 = test
        [result1, result2]
    "#), @r#"["original", "redefined"]"#);
}

#[test]
fn test_method_redefined_with_module() {
    assert_snapshot!(inspect(r#"
        module Foo
          def self.foo = "original"
        end
        def test = Foo.foo
        test
        result1 = test
        def Foo.foo = "redefined"
        result2 = test
        [result1, result2]
    "#), @r#"["original", "redefined"]"#);
}

#[test]
fn test_module_alias_redefined() {
    assert_eq!(assert_compiles("
        module M
          def original = 1
          def another = 2
          alias via original
        end
        class Subject
          include M
        end
        def test(o) = o.via

        o = Subject.new
        i = 0
        while i < 10
          test(o)
          i += 1
        end
        before = test(o)
        module M
          alias via another
        end
        [before, test(o)]
    "), "[1, 2]");
}

#[test]
fn test_module_alias_redefined_with_super() {
    assert_eq!(assert_compiles("
        module M
          def original = 1
          def another = 2
          alias via original
        end
        class Subject
          include M
        end
        class SuperSubject < Subject
          def via = super
        end
        def test(o) = o.via

        o = SuperSubject.new
        i = 0
        while i < 10
          test(o)
          i += 1
        end
        before = test(o)
        module M
          alias via another
        end
        [before, test(o)]
    "), "[1, 2]");
}

#[test]
fn test_module_name_with_guard_passes() {
    assert_snapshot!(inspect(r#"
        def test(mod)
          mod.name
        end
        test(String)
        test(Integer)
    "#), @r#""Integer""#);
}

#[test]
fn test_module_name_with_guard_side_exit() {
    assert_snapshot!(inspect(r#"
        class MyClass
          def name = "Bar"
        end
        def test(mod)
          mod.name
        end
        results = []
        results << test(String)
        results << test(Integer)
        results << test(MyClass.new)
        results
    "#), @r#"["String", "Integer", "Bar"]"#);
}

#[test]
fn test_module_name_temporary_string_subclass() {
    assert_snapshot!(inspect(r#"
        class MyStr < String
          def bytesize = 999
          def empty? = :custom
          def upcase = "CUSTOM"
        end
        m = Module.new
        m.set_temporary_name(MyStr.new("hello").freeze)
        def test(mod)
          n = mod.name
          n ? [n.bytesize, n.empty?, n.upcase] : nil
        end
        test(Enumerable)
        test(Enumerable)
        test(m)
    "#), @r#"[999, :custom, "CUSTOM"]"#);
}

#[test]
fn test_objtostring_calls_to_s_on_non_strings() {
    assert_snapshot!(inspect(r##"
        results = []
        class Foo
          def to_s
            "foo"
          end
        end
        def test(str)
          "#{str}"
        end
        results << test(Foo.new)
        results << test(Foo.new)
        results
    "##), @r#"["foo", "foo"]"#);
}

#[test]
fn test_objtostring_integer_and_module_allocations() {
    // Like the interpreter, interpolate 0..9 and named modules without allocating a to_s string
    assert_snapshot!(inspect(r##"
        class ObjToStringFoo; end
        module ObjToStringMod; end
        def int_interp(i) = "t#{i}"
        def mod_interp(m) = "#{m} Update"
        def mod_interp2(m) = "#{m} Update"
        def allocations
          allocated = GC.stat(:total_allocated_objects)
          yield
          GC.stat(:total_allocated_objects) - allocated
        end
        def calls
          [
            [allocations { int_interp(3) }, allocations { mod_interp(ObjToStringFoo) }, allocations { mod_interp2(ObjToStringMod) }],
            int_interp(3), int_interp(-12), int_interp(1 << 40), mod_interp(ObjToStringFoo), mod_interp2(ObjToStringMod),
          ]
        end
        calls
        calls
    "##), @r#"[[1, 1, 1], "t3", "t-12", "t1099511627776", "ObjToStringFoo Update", "ObjToStringMod Update"]"#);
}

#[test]
fn test_objtostring_anonymous_and_singleton_module() {
    assert_snapshot!(inspect(r##"
        def test(m) = "#{m}"
        test(Class.new); test(Class.new)
        [
          test(Class.new).match?(/\A#<Class:0x\h+>\z/),
          test(Module.new).match?(/\A#<Module:0x\h+>\z/),
          test(Object.new.singleton_class).match?(/\A#<Class:#<Object:0x\h+>>\z/),
        ]
    "##), @"[true, true, true]");
}

#[test]
fn test_objtostring_integer_to_s_redefined_after_compile() {
    assert_snapshot!(inspect(r##"
        def test(i) = "#{i}"
        test(1); test(2)
        result = [test(3)]
        class Integer; def to_s = "x"; end
        result << test(3)
    "##), @r#"["3", "x"]"#);
}

#[test]
fn test_objtostring_module_to_s_redefined_after_compile() {
    assert_snapshot!(inspect(r##"
        class ObjToStringBar; end
        def test(m) = "#{m}"
        test(ObjToStringBar); test(ObjToStringBar)
        result = [test(ObjToStringBar)]
        class Module; def to_s = "mod!"; end
        result << test(ObjToStringBar)
    "##), @r#"["ObjToStringBar", "mod!"]"#);
}

#[test]
fn test_objtostring_refined_to_s() {
    // A refined Integer#to_s or Module#to_s is a different method, so interpolation calls it
    assert_snapshot!(inspect(r##"
        module ObjToStringRefine
          refine(Integer) { def to_s = "int!" }
          refine(Module) { def to_s = "mod!" }
        end
        module ObjToStringM; end
        def plain(x) = "#{x}"
        using ObjToStringRefine
        def refined(x) = "#{x}"
        calls = -> { [refined(7), refined(ObjToStringM), plain(7), plain(ObjToStringM)] }
        calls.()
        calls.()
    "##), @r#"["int!", "mod!", "7", "ObjToStringM"]"#);
}

#[test]
fn test_objtostring_rewrite_does_not_call_to_s_on_strings() {
    assert_snapshot!(inspect(r##"
        results = []
        class String
          def to_s
            "bad"
          end
        end
        def test(foo)
          "#{foo}"
        end
        results << test("foo")
        results << test("foo")
        results
    "##), @r#"["foo", "foo"]"#);
}

#[test]
fn test_objtostring_rewrite_does_not_call_to_s_on_string_subclasses() {
    assert_snapshot!(inspect(r##"
        results = []
        class StringSubclass < String
          def to_s
            "bad"
          end
        end
        foo = StringSubclass.new("foo")
        def test(str)
          "#{str}"
        end
        results << test(foo)
        results << test(foo)
        results
    "##), @r#"["foo", "foo"]"#);
}

#[test]
fn test_objtostring_profiled_string_fastpath() {
    assert_snapshot!(inspect(r##"
        def test(str)
          "#{str}"
        end
        test('foo'); test('foo')
    "##), @r#""foo""#);
}

#[test]
fn test_objtostring_profiled_string_subclass_fastpath() {
    assert_snapshot!(inspect(r##"
        class MyString < String; end
        def test(str)
          "#{str}"
        end
        foo = MyString.new("foo")
        test(foo); test(foo)
    "##), @r#""foo""#);
}

#[test]
fn test_objtostring_profiled_string_fastpath_exits_on_nonstring() {
    assert_snapshot!(inspect(r##"
        def test(str)
          "#{str}"
        end
        test('foo')
        test(1)
    "##), @r#""1""#);
}

#[test]
fn test_objtostring_profiled_nonstring_calls_to_s() {
    assert_snapshot!(inspect(r##"
        def test(str)
          "#{str}"
        end
        test([1,2,3]);
        test([1,2,3]);
    "##), @r#""[1, 2, 3]""#);
}

#[test]
fn test_objtostring_profiled_nonstring_guard_exits_when_string() {
    assert_snapshot!(inspect(r##"
        def test(str)
          "#{str}"
        end
        test([1,2,3]);
        test('foo');
    "##), @r#""foo""#);
}

#[test]
fn test_string_bytesize_with_guard() {
    assert_snapshot!(inspect("
        def test(str)
          str.bytesize
        end
        test('hello')
        test('world')
    "), @"5");
}

#[test]
fn test_string_bytesize_multibyte() {
    assert_snapshot!(inspect(r#"
        def test(s)
          s.bytesize
        end
        test("💎")
        test("💎")
    "#), @"4");
}

#[test]
fn test_nil_value_nil_opt_with_guard() {
    eval("
        def test(val) = val.nil?
        test(nil)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles("test(nil)"), @"true");
}

#[test]
fn test_nil_value_nil_opt_with_guard_side_exit() {
    eval("
        def test(val) = val.nil?
        test(nil)
        test(nil)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles_allowing_exits("test(1)"), @"false");
}

#[test]
fn test_true_nil_opt_with_guard() {
    eval("
        def test(val) = val.nil?
        test(true)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles("test(true)"), @"false");
}

#[test]
fn test_true_nil_opt_with_guard_side_exit() {
    eval("
        def test(val) = val.nil?
        test(true)
        test(true)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles_allowing_exits("test(nil)"), @"true");
}

#[test]
fn test_false_nil_opt_with_guard() {
    eval("
        def test(val) = val.nil?
        test(false)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles("test(false)"), @"false");
}

#[test]
fn test_false_nil_opt_with_guard_side_exit() {
    eval("
        def test(val) = val.nil?
        test(false)
        test(false)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles_allowing_exits("test(nil)"), @"true");
}

#[test]
fn test_integer_nil_opt_with_guard() {
    eval("
        def test(val) = val.nil?
        test(1)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles("test(2)"), @"false");
}

#[test]
fn test_integer_nil_opt_with_guard_side_exit() {
    eval("
        def test(val) = val.nil?
        test(1)
        test(2)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles_allowing_exits("test(nil)"), @"true");
}

#[test]
fn test_float_nil_opt_with_guard() {
    eval("
        def test(val) = val.nil?
        test(1.0)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles("test(2.0)"), @"false");
}

#[test]
fn test_float_nil_opt_with_guard_side_exit() {
    eval("
        def test(val) = val.nil?
        test(1.0)
        test(2.0)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles_allowing_exits("test(nil)"), @"true");
}

#[test]
fn test_symbol_nil_opt_with_guard() {
    eval("
        def test(val) = val.nil?
        test(:foo)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles("test(:bar)"), @"false");
}

#[test]
fn test_symbol_nil_opt_with_guard_side_exit() {
    eval("
        def test(val) = val.nil?
        test(:foo)
        test(:bar)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles_allowing_exits("test(nil)"), @"true");
}

#[test]
fn test_class_nil_opt_with_guard() {
    eval("
        def test(val) = val.nil?
        test(String)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles_allowing_exits("test(Integer)"), @"false");
}

#[test]
fn test_class_nil_opt_with_guard_side_exit() {
    eval("
        def test(val) = val.nil?
        test(String)
        test(Integer)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles_allowing_exits("test(nil)"), @"true");
}

#[test]
fn test_module_nil_opt_with_guard() {
    eval("
        def test(val) = val.nil?
        test(Enumerable)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles_allowing_exits("test(Kernel)"), @"false");
}

#[test]
fn test_module_nil_opt_with_guard_side_exit() {
    eval("
        def test(val) = val.nil?
        test(Enumerable)
        test(Kernel)
    ");
    assert_contains_opcode("test", YARVINSN_opt_nil_p);
    assert_snapshot!(assert_compiles_allowing_exits("test(nil)"), @"true");
}

#[test]
fn test_basic_object_guard_works_with_immediate() {
    assert_snapshot!(inspect("
        class Foo; end
        def test(val) = val.class
        test(Foo.new)
        test(Foo.new)
        test(nil)
    "), @"NilClass");
}

#[test]
fn test_basic_object_guard_works_with_false() {
    assert_snapshot!(inspect("
        class Foo; end
        def test(val) = val.class
        test(Foo.new)
        test(Foo.new)
        test(false)
    "), @"FalseClass");
}

#[test]
fn test_string_concat() {
    eval(r##"
        def test = "#{1}#{2}#{3}"
        test
    "##);
    assert_contains_opcode("test", YARVINSN_concatstrings);
    assert_snapshot!(assert_compiles(r##"test"##), @r#""123""#);
}

#[test]
fn test_string_concat_empty() {
    eval(r##"
        def test = "#{}"
        test
    "##);
    assert_contains_opcode("test", YARVINSN_concatstrings);
    assert_snapshot!(assert_compiles(r##"test"##), @r#""""#);
}

#[test]
fn test_regexp_interpolation() {
    eval(r##"
        def test = /#{1}#{2}#{3}/
        test
    "##);
    assert_contains_opcode("test", YARVINSN_toregexp);
    assert_snapshot!(assert_compiles(r##"test"##), @"/123/");
}

#[test]
fn test_new_range_non_leaf() {
    assert_snapshot!(inspect("
        def jit_entry(v) = make_range_then_exit(v)
        def make_range_then_exit(v)
          range = (v..1)
          super rescue range
        end
        jit_entry(0)
        jit_entry(0)
        jit_entry(0/1r)
    "), @"(0/1)..1");
}

#[test]
fn test_raise_in_second_argument() {
    assert_snapshot!(inspect("
        def write(hash, key)
          hash[key] = raise rescue true
          hash
        end
        write({}, :warmup)
        write({}, :ok)
    "), @"{ok: true}");
}

#[test]
fn test_struct_set() {
    assert_snapshot!(inspect("
        C = Struct.new(:foo).new(1)
        def test
          C.foo = Object.new
          42
        end
        r = [test, test]
        C.freeze
        r << begin
          test
        rescue FrozenError
          :frozen_error
        end
    "), @"[42, 42, :frozen_error]");
}

#[test]
fn test_struct_set_with_keyword_argument() {
    assert_snapshot!(inspect("
        C = Struct.new(:foo) { alias set_foo foo= }
        def test(c)
          c.set_foo(k: 5)
          c.foo
        end
        c = C.new
        [test(c), test(c)]
    "), @"[{k: 5}, {k: 5}]");
}

#[test]
fn test_struct_new() {
    assert_snapshot!(inspect("
        C = Struct.new(:a, :b, :c)
        def test(x) = [C.new(x, x, x).to_a, C.new(x).to_a, C.new.to_a]
        test 1
        test 2
    "), @"[[2, 2, 2], [2, nil, nil], [nil, nil, nil]]");
}

#[test]
fn test_struct_initialize_on_frozen_receiver() {
    assert_snapshot!(inspect("
        C = Struct.new(:a)
        def test(o)
          o.send(:initialize, 1)
          o.a
        rescue FrozenError
          :frozen_error
        end
        r = [test(C.new), test(C.new)]
        r << test(C.new.freeze)
    "), @"[1, 1, :frozen_error]");
}

#[test]
fn test_struct_initialize_on_receiver_with_singleton_class() {
    assert_snapshot!(inspect("
        S = Struct.new(:a, :b) do
          def reinit(x) = initialize(x)
        end

        C = S.new(1, 2)

        # Defining this method gives C a singleton class, which replaces S as C's exact class.
        def C.throw_away_singleton_method = 0

        def test(x) = C.reinit(x)
        test 3
        test 4
        C.to_a
    "), @"[4, nil]");
}

#[test]
fn test_struct_initialize_on_keyword_init_receiver_with_singleton_class() {
    assert_snapshot!(inspect("
        S = Struct.new(:a, :b, keyword_init: true) do
          def reinit(h) = initialize(h)
        end

        C = S.new(a: 1, b: 2)

        # Defining this method gives C a singleton class, which replaces S as C's exact class.
        def C.throw_away_singleton_method = 0

        # With keyword_init: true, the positional Hash is treated as keywords.
        def test(x) = C.reinit({a: x, b: x})
        test 3
        test 4
        C.to_a
    "), @"[4, 4]");
}

#[test]
fn test_opt_case_dispatch() {
    eval("
        def test(x)
          case x
          when :foo
            true
          else
            false
          end
        end
        test(:warmup)
    ");
    assert_contains_opcode("test", YARVINSN_opt_case_dispatch);
    assert_snapshot!(assert_compiles("[test(:foo), test(1)]"), @"[true, false]");
}

#[test]
fn test_checkmatch_case() {
    eval(r#"
        def test(o)
          case o
          in Integer
            1
          else
            2
          end
        end
    "#);
    assert_contains_opcode("test", YARVINSN_checkmatch);
    assert_snapshot!(assert_compiles(r#"[test(1), test(2), test("3")]"#), @"[1, 1, 2]");
}

#[test]
fn test_checkmatch_case_splat_array() {
    eval(r#"
        def test(o)
          case o
          when *[1, 2]
            1
          else
            2
          end
        end
    "#);
    assert_contains_opcode("test", YARVINSN_checkmatch);
    assert_snapshot!(assert_compiles("[test(1), test(2), test(3)]"), @"[1, 1, 2]");
}

#[test]
fn test_checkmatch_when_splat_array() {
    eval(r#"
        def test
          case
          when *[1, 2]
            1
          else
            2
          end
        end
    "#);
    assert_contains_opcode("test", YARVINSN_checkmatch);
    assert_snapshot!(assert_compiles("[test, test]"), @"[1, 1]");
}

#[test]
fn test_checkmatch_rescue() {
    // Rescue behavior is tested functionally here. It still side-exits because
    // JIT exception handling is not supported yet.
    eval(r#"
        def test
          begin
            raise TypeError
          rescue TypeError
            1
          end
        end
    "#);
    assert_snapshot!(assert_compiles_allowing_exits("[test, test]"), @"[1, 1]");
}

#[test]
fn test_checkmatch_rescue_splat_array() {
    eval(r#"
        def test
          begin
            raise TypeError
          rescue *[TypeError, ArgumentError]
            1
          end
        end
    "#);
    assert_snapshot!(assert_compiles_allowing_exits("[test, test]"), @"[1, 1]");
}

#[test]
fn test_stack_overflow() {
    assert_snapshot!(inspect("
        def recurse(n)
          return if n == 0
          recurse(n-1)
          nil
        end
        recurse(2)
        recurse(2)
        begin
          recurse(20_000)
        rescue SystemStackError
        end
    "), @"nil");
}

#[test]
fn test_stack_overflow_in_nested_inline_frames() {
    let result = with_inlining(|| assert_inlines_allowing_exits("
        def so_leaf(n) = n.zero? ? 0 : so_recurse(n - 1)
        def so_middle(n) = so_leaf(n)
        def so_recurse(n) = so_middle(n) + 1
        so_recurse(2); so_recurse(2); so_recurse(2)
        depth = 0
        begin
          depth = so_recurse(depth + 100) while true
        rescue SystemStackError
        end
        [so_recurse(depth) == depth + 1, depth > 1000]
    "));
    assert_snapshot!(result, @"[true, true]");
}

#[test]
fn test_stack_overflow_at_method_entry() {
    let result = with_rubyvm(|| {
        let before = crate::state::ZJITState::get_counters().exit_stackoverflow;
        let out = assert_compiles_allowing_exits(r#"
            eval "def so_big(x)\n#{(0...50).map { |i| "l#{i} = x\n" }.join}l0\nend"
            pad = (0...20).map { |i| "_l#{i} = 0\n" }.join

            def so_opt(n, a = 10, b = a + 20)
              extra = n if n > 0
              return [a, b, extra] if n == 0
              so_big(n)
            end
            eval "def so_opt_interp(n, *args)\n#{pad}n == 0 ? __send__(:so_opt, 0, *args) : so_opt_interp(n - 1, *args)\nend"
            eval "def so_opt_jit0(n)\n#{pad}n == 0 ? so_opt(0) : so_opt_jit0(n - 1)\nend"
            eval "def so_opt_jit1(n)\n#{pad}n == 0 ? so_opt(0, 7) : so_opt_jit1(n - 1)\nend"
            eval "def so_opt_jit2(n)\n#{pad}n == 0 ? so_opt(0, 7, 8) : so_opt_jit2(n - 1)\nend"

            def so_many(n, a1, a2, a3, a4, a5, a6, a7, a8, a9) = n == 0 ? [a1, a2, a3, a4, a5, a6, a7, a8, a9] : so_big(n)
            eval "def so_many_drv(n)\n#{pad}n == 0 ? so_many(0, 1, 2, 3, 4, 5, 6, 7, 8, 9) : so_many_drv(n - 1)\nend"

            def so_kw(n, a = 10, post, k1:, k2: 20, k3: k2 + 3) = n == 0 ? [a, post, k1, k2, k3] : so_big(n)
            eval "def so_kw_drv0(n)\n#{pad}n == 0 ? so_kw(0, 99, k1: 5) : so_kw_drv0(n - 1)\nend"
            eval "def so_kw_drv1(n)\n#{pad}n == 0 ? so_kw(0, 11, 99, k1: 5, k2: 30) : so_kw_drv1(n - 1)\nend"

            $so_fwd_big = false
            def so_fwd_sink(a, b, c: 3) = [a, b, c]
            def so_fwd_wrap(...)
              extra = nil
              return so_big(1) if $so_fwd_big
              [so_fwd_sink(...), extra]
            end
            eval "def so_fwd_drv(n)\n#{pad}n == 0 ? so_fwd_wrap(10, 20, c: 30) : so_fwd_drv(n - 1)\nend"

            def so_ep(n, a, b, do_escape)
              proc { [a, b] } if do_escape
              return [a, b] if n == 0
              so_big(n)
            end
            eval "def so_ep_drv(n)\n#{pad}n == 0 ? so_ep(0, 42, 99, false) : so_ep_drv(n - 1)\nend"

            def so_dead(n, dead1, dead2, live)
              dead1 = 777
              return [dead1, live] if n == 0
              so_big(n)
            end
            eval "def so_dead_drv(n)\n#{pad}n == 0 ? so_dead(0, :x, :y, 55) : so_dead_drv(n - 1)\nend"

            $so_fwd_big = true
            3.times { so_fwd_wrap(1, 2) }
            $so_fwd_big = false
            so_ep(1, 1, 2, true)
            3.times do
              so_opt(1); so_opt(0); so_opt(0, 7); so_opt(0, 7, 8)
              so_opt_interp(2); so_opt_interp(2, 7); so_opt_interp(2, 7, 8)
              so_opt_jit0(2); so_opt_jit1(2); so_opt_jit2(2)
              so_many(1, 1, 2, 3, 4, 5, 6, 7, 8, 9); so_many_drv(2)
              so_kw(1, 99, k1: 5); so_kw_drv0(2); so_kw_drv1(2)
              so_fwd_drv(2)
              so_ep(1, 1, 2, false); so_ep_drv(2)
              so_dead(1, :x, :y, 55); so_dead_drv(2)
            end

            def so_probe(expected)
              lo, hi = 0, 1
              loop do
                raise unless yield(hi) == expected
                lo, hi = hi, hi * 2
              rescue SystemStackError
                break
              end
              while hi - lo > 1
                mid = (lo + hi) / 2
                begin
                  raise unless yield(mid) == expected
                  lo = mid
                rescue SystemStackError
                  hi = mid
                end
              end
              d = lo - 5
              while d <= lo
                return false unless yield(d) == expected
                d += 1
              end
              true
            end

            [
              so_probe([10, 30, nil]) { |n| so_opt_interp(n) },
              so_probe([7, 27, nil]) { |n| so_opt_interp(n, 7) },
              so_probe([7, 8, nil]) { |n| so_opt_interp(n, 7, 8) },
              so_probe([10, 30, nil]) { |n| so_opt_jit0(n) },
              so_probe([7, 27, nil]) { |n| so_opt_jit1(n) },
              so_probe([7, 8, nil]) { |n| so_opt_jit2(n) },
              so_probe([1, 2, 3, 4, 5, 6, 7, 8, 9]) { |n| so_many_drv(n) },
              so_probe([10, 99, 5, 20, 23]) { |n| so_kw_drv0(n) },
              so_probe([11, 99, 5, 30, 33]) { |n| so_kw_drv1(n) },
              so_probe([[10, 20, 30], nil]) { |n| so_fwd_drv(n) },
              so_probe([42, 99]) { |n| so_ep_drv(n) },
              so_probe([777, 55]) { |n| so_dead_drv(n) },
            ].all?
        "#);
        assert!(crate::state::ZJITState::get_counters().exit_stackoverflow > before);
        out
    });
    assert_snapshot!(result, @"true");
}

#[test]
fn test_leaf_method_has_no_stack_overflow_check() {
    with_rubyvm(|| {
        eval("
            def so_leaf_only(x) = x + 1
            def so_non_leaf(x) = so_leaf_only(x)
            so_non_leaf(1); so_non_leaf(2)
        ");
        let leaf_iseq = get_method_iseq("self", "so_leaf_only");
        unsafe { crate::cruby::rb_zjit_profile_disable(leaf_iseq) };
        let mut leaf_fn = iseq_to_hir(leaf_iseq).unwrap();
        leaf_fn.optimize();
        assert_eq!(leaf_fn.max_stack_overflow_bytes(), 0);

        let caller_iseq = get_method_iseq("self", "so_non_leaf");
        unsafe { crate::cruby::rb_zjit_profile_disable(caller_iseq) };
        let mut caller_fn = iseq_to_hir(caller_iseq).unwrap();
        caller_fn.optimize();
        assert!(caller_fn.max_stack_overflow_bytes() > 0);
    });
}

#[test]
fn test_invokeblock() {
    eval("
        def test
          yield
        end
        def entry
          test { 42 }
        end
        entry
    ");
    assert_contains_opcode("test", YARVINSN_invokeblock);
    assert_snapshot!(assert_compiles("entry"), @"42");
}

#[test]
fn test_invokeblock_with_args() {
    eval("
        def test(x, y)
          yield x, y
        end
        def entry
          test(1, 2) { |a, b| a + b }
        end
        entry
    ");
    assert_contains_opcode("test", YARVINSN_invokeblock);
    assert_snapshot!(assert_compiles("entry"), @"3");
}

#[test]
fn test_invokeblock_no_block_given() {
    eval("
        def test
          yield rescue :error
        end
        test { }
    ");
    assert_contains_opcode("test", YARVINSN_invokeblock);
    // Compiled expecting an ISEQ block; calling with none misses the handler guard and
    // deopts, so the interpreter raises LocalJumpError (rescued to :error).
    assert_snapshot!(assert_compiles_allowing_exits("test"), @":error");
}

#[test]
fn test_invokeblock_multiple_yields() {
    eval("
        def test
          yield 1
          yield 2
          yield 3
        end
        def entry
          results = []
          test { |x| results << x }
          results
        end
        entry
    ");
    assert_contains_opcode("test", YARVINSN_invokeblock);
    assert_snapshot!(assert_compiles("entry"), @"[1, 2, 3]");
}

#[test]
fn test_invokeblock_ifunc_map() {
    eval("
        class MyList
          include Enumerable
          def each
            yield 1
            yield 2
            yield 3
          end
        end
        def test = MyList.new.map { |x| x * 2 }
        test
    ");
    assert_snapshot!(assert_compiles("test"), @"[2, 4, 6]");
}

#[test]
fn test_invokeblock_ifunc_kwarg() {
    eval("
        def foo
          yield 1, a: 2
        end
        def test = enum_for(:foo).to_a
        test
    ");
    assert_snapshot!(assert_compiles("test"), @"[[1, {a: 2}]]");
}

#[test]
fn test_ccall_variadic_with_multiple_args() {
    eval("
        def test
          a = []
          a.push(1, 2, 3)
          a
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_send_without_block);
    assert_snapshot!(assert_compiles("test"), @"[1, 2, 3]");
}

#[test]
fn test_ccall_variadic_with_no_args() {
    eval("
        def test
          a = [1]
          a.push
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_send_without_block);
    assert_snapshot!(assert_compiles("test"), @"[1]");
}

#[test]
fn test_ccall_variadic_with_no_args_causing_argument_error() {
    eval("
        def test
          format
        rescue ArgumentError
          :error
        end
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_send_without_block);
    assert_snapshot!(assert_compiles_allowing_exits("test"), @":error");
}

#[test]
fn test_allocating_in_hir_c_method_is() {
    eval("
        def a(f) = test(f)
        def test(f) = (f.new if f)
        def second = third
        def third = nil
        a(nil)
        a(nil)
        class Foo
        def self.new = :k
        end
        second
    ");
    assert_contains_opcode("test", YARVINSN_opt_new);
    assert_snapshot!(assert_compiles_allowing_exits("a(Foo)"), @":k");
}

#[test]
fn test_singleton_class_invalidation_annotated_ccall() {
    assert_snapshot!(inspect("
        def define_singleton(obj, define)
          if define
            [nil].reverse_each do
              class << obj
                def ==(_)
                  true
                end
              end
            end
          end
          false
        end
        def test(define)
          obj = BasicObject.new
          obj == define_singleton(obj, define)
        end
        result = []
        result << test(false)
        result << test(true)
        result
    "), @"[false, true]");
}

#[test]
fn test_singleton_class_invalidation_optimized_variadic_ccall() {
    assert_snapshot!(inspect("
        def define_singleton(arr, define)
          if define
            [nil].reverse_each do
              class << arr
                def push(x)
                  super(x * 1000)
                end
              end
            end
          end
          1
        end
        def test(define)
          arr = []
          val = define_singleton(arr, define)
          arr.push(val)
          arr[0]
        end
        result = []
        result << test(false)
        result << test(true)
        result
    "), @"[1, 1000]");
}

// After a singleton class invalidates call_foo's patch points, a second singleton class of the
// same class goes through the early return in rb_zjit_invalidate_no_singleton_class. It must still
// dispatch correctly, and recompiled call_foo must not assume no singleton classes again.
#[test]
fn test_singleton_class_invalidation_then_second_singleton() {
    assert_snapshot!(inspect("
        class NoSingletonTwice
          def foo = 1
        end
        def call_foo(obj) = obj.foo
        a = NoSingletonTwice.new
        b = NoSingletonTwice.new
        c = NoSingletonTwice.new
        result = []
        3.times { result << call_foo(a) }
        def a.foo = 2
        result << call_foo(a)
        def b.foo = 3
        result << call_foo(b)
        # c is made outside the block: NoSingletonTwice.new inside it would send #initialize, and
        # that never-invalidated block iseq would track NoSingletonTwice again.
        3.times { result << call_foo(c) }
        result
    "), @"[1, 1, 1, 2, 3, 1, 1, 1]");
    assert!(crate::invariants::has_singleton_class_of(eval("NoSingletonTwice")));
}

// Only iseqs that were themselves invalidated stop assuming no singleton classes. second()
// still makes the assumption after first() was invalidated, so tracking must turn
// jit_singleton_class_tracked back on or def b.foo never invalidates second().
#[test]
fn test_singleton_class_invalidation_retracks_for_other_iseq() {
    assert_snapshot!(inspect("
        class NoSingletonRetrack
          def foo = 1
        end
        def first(obj) = obj.foo
        def second(obj) = obj.foo
        result = []
        3.times { result << first(NoSingletonRetrack.new) }
        a = NoSingletonRetrack.new
        def a.foo = 2
        result << first(a)
        3.times { result << second(NoSingletonRetrack.new) }
        b = NoSingletonRetrack.new
        def b.foo = 3
        result << second(b)
        result
    "), @"[1, 1, 1, 2, 1, 1, 1, 3]");
}

#[test]
fn test_singleton_class_invalidation_extend() {
    // First, have ZJIT compile `test`.
    eval("
        module PushOverride
          def push(x) = super(x * 1000)
        end

        def maybe_extend(arr, extend)
          arr.extend(PushOverride) if extend
          1
        end

        def test(extend)
          arr = []
          val = maybe_extend(arr, extend)
          arr.push(val)
          arr[0]
        end

        test(false)
        test(false)
    ");

    // Extending one array creates its singleton class and changes method lookup for that
    // object only. Array#push itself is untouched, so its CME shouldn't be invalidated.
    let cme_invalidations_before = unsafe { *counter_ptr(Counter::invalidation_event_count_cme) };
    assert_snapshot!(inspect("test(true)"), @"1000");
    assert_eq!(cme_invalidations_before, unsafe { *counter_ptr(Counter::invalidation_event_count_cme) }, "extend should not invalidate CMEs");
}

#[test]
fn test_is_a_string_special_case() {
    assert_snapshot!(inspect(r#"
        def test(x)
          x.is_a?(String)
        end
        test("foo")
        [test("bar"), test(1), test(false), test(:foo), test([]), test({})]
    "#), @"[true, false, false, false, false, false]");
}

#[test]
fn test_is_a_array_special_case() {
    assert_snapshot!(inspect("
        def test(x)
          x.is_a?(Array)
        end
        test([])
        [test([1,2,3]), test([]), test(1), test(false), test(:foo), test('foo'), test({})]
    "), @"[true, true, false, false, false, false, false]");
}

#[test]
fn test_is_a_hash_special_case() {
    assert_snapshot!(inspect("
        def test(x)
          x.is_a?(Hash)
        end
        test({})
        [test({:a => 'b'}), test({}), test(1), test(false), test(:foo), test([]), test('foo')]
    "), @"[true, true, false, false, false, false, false]");
}

#[test]
fn test_is_a_hash_subclass() {
    assert_snapshot!(inspect("
        class MyHash < Hash
        end
        def test(x)
          x.is_a?(Hash)
        end
        test({})
        test(MyHash.new)
    "), @"true");
}

#[test]
fn test_is_a_integer_special_case() {
    assert_snapshot!(inspect("
        def test(x)
          Integer === x
        end
        test(1)
        [test(1), test(2**70), test(-(2**70)), test(1.5), test(nil), test(:a), test('1')]
    "), @"[true, true, true, false, false, false, false]");
}

#[test]
fn test_is_a_float_special_case() {
    assert_snapshot!(inspect("
        def test(x)
          Float === x
        end
        test(1.5)
        [test(1.5), test(3.0e-320), test(1e300), test(-0.0), test(0.0), test(Float::NAN), test(1), test(nil), test(:a), test([])]
    "), @"[true, true, true, true, true, true, false, false, false, false]");
}

#[test]
fn test_is_a_symbol_special_case() {
    assert_snapshot!(inspect(r#"
        def test(x)
          Symbol === x
        end
        test(:a)
        [test(:a), test("dyn#{1}".to_sym), test(1), test(1.5), test(nil), test("a")]
    "#), @"[true, true, false, false, false, false]");
}

#[test]
fn test_is_a_nil_true_false() {
    assert_snapshot!(inspect("
        def test(x)
          [NilClass === x, TrueClass === x, FalseClass === x]
        end
        test(nil)
        [test(nil), test(true), test(false), test(0), test(Object.new)]
    "), @"[[true, false, false], [false, true, false], [false, false, true], [false, false, false], [false, false, false]]");
}

#[test]
fn test_is_a_immediate_classes_other_receivers() {
    assert_snapshot!(inspect(r#"
        def test(x)
          [Integer === x, Float === x, Symbol === x, NilClass === x, TrueClass === x, FalseClass === x]
        end
        o = Object.new
        def o.foo = 1
        s = "str"
        s.singleton_class
        test(1)
        [test(o), test(s), test(BasicObject.new), test(Integer), test(1r), test(nil)]
    "#), @"[[false, false, false, false, false, false], [false, false, false, false, false, false], [false, false, false, false, false, false], [false, false, false, false, false, false], [false, false, false, false, false, false], [false, false, false, true, false, false]]");
}

#[test]
fn test_is_a_immediate_classes_refined() {
    assert_snapshot!(inspect("
        module IsARefine
          refine(Integer) { def is_a?(klass) = :refined }
          refine(Float.singleton_class) { def ===(other) = :refined }
        end
        using IsARefine
        def test(x) = [x.is_a?(Integer), Float === x]
        test(1)
        [test(1), test(1.5)]
    "), @"[[:refined, :refined], [false, :refined]]");
}

#[test]
fn test_is_a_immediate_classes_redefined() {
    assert_snapshot!(inspect("
        def test(x) = [Integer === x, x.is_a?(Symbol)]
        test(1)
        before = test(1)
        class << Integer
          def ===(other) = :redefined
        end
        class Integer
          def is_a?(klass) = :redefined
        end
        [before, test(1)]
    "), @"[[true, false], [:redefined, :redefined]]");
}

#[test]
fn test_is_a_normal_case() {
    assert_snapshot!(inspect(r#"
        class MyClass
        end
        def test(x)
          x.is_a?(MyClass)
        end
        test("a")
        [test(MyClass.new), test("a")]
    "#), @"[true, false]");
}

#[test]
fn test_fixnum_div_zero() {
    eval("
        def test(n)
          n / 0
        rescue ZeroDivisionError => e
          e.message
        end
        test(0)
    ");
    assert_contains_opcode("test", YARVINSN_opt_div);
    assert_snapshot!(assert_compiles_allowing_exits(r#"test(0)"#), @r#""divided by 0""#);
}

#[test]
fn test_invokesuper_with_local_written_by_blockiseq() {
    assert_snapshot!(inspect(r#"
        class A
          def foo = "A"
        end
        class B < A
          def foo
            x = nil
            [nil].each do |_|
              x = super
            end
            x
          end
        end
        def test = B.new.foo
        test
        test
    "#), @r#""A""#);
}

#[test]
fn test_max_iseq_versions() {
    let max_versions = max_iseq_versions();
    eval(&format!("
        TEST = -1
        def test = TEST

        # compile and invalidate MAX+1 times
        i = 0
        while i < {max_versions} + 1
          test; test # compile a version

          Object.send(:remove_const, :TEST)
          TEST = i

          i += 1
        end
    "));

    // It should not exceed MAX_ISEQ_VERSIONS
    let iseq = get_method_iseq("self", "test");
    let payload = get_or_create_iseq_payload(iseq);
    assert_eq!(payload.versions.len(), max_iseq_versions());

    // The last call should not discard the JIT code
    assert!(matches!(unsafe { payload.versions.last().unwrap().as_ref() }.status, IseqStatus::Compiled(_)));
}

#[test]
fn test_keep_version_invalidated_after_code_region_is_full() {
    set_inline_threshold(0);
    set_call_threshold(2);
    eval("
        TEST = 1
        def test = TEST
        test; test
    ");
    // Reach --zjit-mem-size, so that the next compile finds the code region full
    set_mem_bytes(crate::stats::total_mem_bytes());
    eval("
        def other = 1
        other; other

        Object.send(:remove_const, :TEST)
        TEST = 2
    ");
    assert!(crate::state::ZJITState::get_code_block().has_dropped_bytes());

    let payload = get_or_create_iseq_payload(get_method_iseq("self", "test"));
    assert_eq!(payload.versions.len(), 1);
    assert!(matches!(unsafe { payload.versions.last().unwrap().as_ref() }.status, IseqStatus::Compiled(_)));
    assert_snapshot!(inspect("[test, test]"), @"[2, 2]");
}

#[test]
fn test_patch_compiled_stub_when_code_region_is_full() {
    set_inline_threshold(0);
    set_call_threshold(2);
    eval("
        def callee(x) = x + 1
        def kaller(run, x) = run ? callee(x) : nil
        kaller(true, 1)
        callee(1)
        3.times { kaller(false, 0) }
    ");
    set_mem_bytes(crate::stats::total_mem_bytes());
    eval("
        def other = 1
        other; other
    ");
    assert!(crate::state::ZJITState::get_code_block().has_dropped_bytes());

    assert_snapshot!(inspect("[kaller(true, 1), kaller(true, 2)]"), @"[2, 3]");
    let payload = get_or_create_iseq_payload(get_method_iseq("self", "callee"));
    let version = unsafe { payload.versions.last().unwrap().as_ref() };
    assert_eq!(version.incoming.len(), 1);
}

#[test]
fn test_optional_arguments_side_exit() {
    assert_snapshot!(inspect("
        def test(a = (def foo = nil)) = a
        test
        [test, (undef :foo), test(1)]
    "), @"[:foo, nil, 1]");
}

#[test]
fn test_call_a_forwardable_method() {
    assert_snapshot!(inspect("
        def test_root = forwardable
        def forwardable(...) = Array.[](...)
        test_root
        test_root
    "), @"[]");
}

#[test]
fn test_send_on_heap_object_in_spilled_arg() {
    assert_snapshot!(inspect("
        def entry(a1, a2, a3, a4, a5, a6, a7, a8, a9)
          a9.itself.class
        end
        entry(1, 2, 3, 4, 5, 6, 7, 8, {})
        entry(1, 2, 3, 4, 5, 6, 7, 8, {})
    "), @"Hash");
}

#[test]
fn test_send_caller_splat_arguments() {
    eval("
        def test(a, b) = [a, b]
        def entry(args) = test(*args)
        entry([1, 2])
    ");
    assert_snapshot!(assert_compiles("entry([1, 2])"), @"[1, 2]");
}

#[test]
fn test_send_empty_caller_splat_arguments() {
    eval("
        def test(a = 1) = a
        def entry(args) = test(*args)
        entry([])
    ");
    assert_snapshot!(assert_compiles("entry([])"), @"1");
}

#[test]
fn test_send_caller_splat_arguments_with_positional_prefix() {
    eval("
        def test(a, b, c) = [a, b, c]
        def entry(args) = test(1, *args)
        entry([2, 3])
    ");
    assert_snapshot!(assert_compiles("entry([2, 3])"), @"[1, 2, 3]");
}

#[test]
fn test_send_many_caller_splat_arguments_to_rest_parameter() {
    eval("
        def test(*args) = args.length
        def entry(args) = test(*args)
        entry([1, 2, 3, 4, 5, 6, 7])
    ");
    assert_snapshot!(assert_compiles("entry([1, 2, 3, 4, 5, 6, 7])"), @"7");
}

#[test]
fn test_send_caller_splat_arguments_to_complex_parameters() {
    eval("
        def test(a, b = 2, *rest, z, k: 40) = [a, b, rest, z, k]
        def entry(args) = test(1, *args)
        entry([3, 4, 5])
    ");
    assert_snapshot!(assert_compiles("entry([3, 4, 5])"), @"[1, 3, [4], 5, 40]");
}

#[test]
fn test_send_caller_splat_arguments_with_required_keyword() {
    eval("
        def test(*args, k:) = [args, k]
        def entry(args) = test(*args, k: 40)
        entry([1, 2])
    ");
    assert_snapshot!(assert_compiles("entry([1, 2])"), @"[[1, 2], 40]");
}

#[test]
fn test_send_caller_splat_arguments_with_block_literal() {
    eval("
        def test(*args) = yield args.length
        def entry(args) = test(*args) { |n| n + 4 }
        entry([1, 2, 3])
    ");
    assert_snapshot!(assert_compiles("entry([1, 2, 3])"), @"7");
}

#[test]
fn test_send_polymorphic_caller_splat_arguments() {
    set_call_threshold(3);
    eval("
        def test(*args) = args
        def entry(args) = test(*args)
        entry([1])
        entry([2, 3])
    ");
    // Unprofiled lengths use the original Send without leaving compiled code.
    assert_snapshot!(assert_compiles("[entry([4]), entry([5, 6]), entry([]), entry([7, 8, 9])]"), @"[[4], [5, 6], [], [7, 8, 9]]");
}

#[test]
fn test_send_polymorphic_receiver_with_polymorphic_caller_splat() {
    set_call_threshold(5);
    eval("
        class CallerSplatA
          def target(*args) = args
        end
        class CallerSplatB
          def target(*args) = args
        end
        class CallerSplatC
          def target(*args) = args
        end
        def entry(recv, args) = recv.target(*args)
        entry(CallerSplatA.new, [1])
        entry(CallerSplatB.new, [2, 3])
        entry(CallerSplatA.new, [4, 5])
        entry(CallerSplatB.new, [6])
    ");
    // Both a new length and an unprofiled receiver use the shared original Send.
    assert_snapshot!(assert_compiles("
        [entry(CallerSplatA.new, [7]), entry(CallerSplatB.new, [8, 9]),
         entry(CallerSplatA.new, [1, 2, 3]), entry(CallerSplatC.new, [10, 11, 12])]
    "), @"[[7], [8, 9], [1, 2, 3], [10, 11, 12]]");
}

#[test]
fn test_send_polymorphic_caller_splat_with_cfunc_receiver() {
    set_call_threshold(5);
    eval("
        class CallerSplatFetch
          def fetch(*args) = args
        end
        def entry(recv, args) = recv.fetch(*args)
        entry(CallerSplatFetch.new, [1])
        entry([10], [0])
        entry(CallerSplatFetch.new, [2, 3])
        entry([], [0, 20])
    ");
    assert_snapshot!(assert_compiles("[entry(CallerSplatFetch.new, [4]), entry([10], [0]), entry([], [0, 20])]"), @"[[4], 10, 20]");
}

#[test]
fn test_send_caller_splat_length_mismatch_side_exits() {
    eval("
        def test(*args) = args
        def entry(args) = test(*args)
        entry([1, 2])
    ");
    assert_snapshot!(assert_compiles_allowing_exits("entry([1, 2, 3])"), @"[1, 2, 3]");
}

#[test]
fn test_send_caller_splat_with_ruby2_keywords_hash_side_exits() {
    eval("
        def capture(*args) = args
        ruby2_keywords(:capture)
        def test(arg = :default, k: nil) = [arg, k]
        def entry(args) = test(*args)
        entry(capture(k: 1))
    ");
    assert_snapshot!(assert_compiles_allowing_exits("entry(capture(k: 1))"), @"[:default, 1]");
}

#[test]
fn test_send_caller_splat_result_used_by_hash_aset() {
    eval("
        def test(value) = value
        def entry(args)
          hash = {}
          hash[:value] = test(*args)
        end
        entry([1])
    ");
    assert_snapshot!(assert_compiles("entry([2])"), @"2");
}

#[test]
fn test_send_kwarg() {
    assert_snapshot!(inspect("
        def test(a:, b:) = [a, b]
        def entry = test(b: 2, a: 1)
        entry
        entry
    "), @"[1, 2]");
}

#[test]
fn test_spilled_method_args() {
    assert_snapshot!(inspect("
        def foo(n1, n2, n3, n4, n5, n6, n7, n8, n9, n10)
          n1 + n2 + n3 + n4 + n5 + n6 + n7 + n8 + n9 + n10
        end
        def test
          foo(1, 2, 3, 4, 5, 6, 7, 8, 9, 10)
        end
        test
        test
    "), @"55");
}

#[test]
fn test_spilled_method_args_first_and_last() {
    assert_snapshot!(inspect("
        def a(n1,n2,n3,n4,n5,n6,n7,n8,n9) = n1+n9
        a(2,0,0,0,0,0,0,0,-1)
        a(2,0,0,0,0,0,0,0,-1)
    "), @"1");
}

#[test]
fn test_spilled_method_args_last() {
    assert_snapshot!(inspect("
        def a(n1,n2,n3,n4,n5,n6,n7,n8) = n8
        a(1,1,1,1,1,1,1,0)
        a(1,1,1,1,1,1,1,0)
    "), @"0");
}

#[test]
fn test_spilled_method_args_self() {
    assert_snapshot!(inspect("
        def a(n1,n2,n3,n4,n5,n6,n7,n8) = self
        a(1,0,0,0,0,0,0,0).to_s
        a(1,0,0,0,0,0,0,0).to_s
    "), @r#""main""#);
}

#[test]
fn test_spilled_param_new_array() {
    assert_snapshot!(inspect("
        def a(n1,n2,n3,n4,n5,n6,n7,n8) = [n8]
        a(0,0,0,0,0,0,0, :ok)
        a(0,0,0,0,0,0,0, :ok)
    "), @"[:ok]");
}

#[test]
fn test_forty_param_method() {
    assert_snapshot!(inspect("
        def foo(_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,n40) = n40
        foo(0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1)
        foo(0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1)
    "), @"1");
}

#[test]
fn test_toplevel_local_after_eval() {
    assert_snapshot!(inspect("
        a = 1
        b = 2
        eval('b = 3')
        c = 4
        [a, b, c]
    "), @"[1, 3, 4]");
}

#[test]
fn test_send_exit_with_uninitialized_locals() {
    assert_snapshot!(inspect("
        def entry(init)
          function_stub_exit(init)
        end

        def function_stub_exit(init)
          uninitialized_local = 1 if init
          uninitialized_local
        end

        entry(true)
        entry(false)
    "), @"nil");
}

#[test]
fn test_invokebuiltin_dir_glob() {
    assert_snapshot!(inspect(r#"
        def test = Dir.glob(".")
        test
        test
    "#), @r#"["."]"#);
}

#[test]
fn test_profiled_fact() {
    assert_snapshot!(inspect("
        def fact(n)
          if n == 0
            return 1
          end
          return n * fact(n-1)
        end
        fact(1)
        [fact(0), fact(3), fact(6)]
    "), @"[1, 6, 720]");
}

#[test]
fn test_profiled_fib() {
    assert_snapshot!(inspect("
        def fib(n)
          if n < 2
            return n
          end
          return fib(n-1) + fib(n-2)
        end
        fib(3)
        [fib(0), fib(3), fib(4)]
    "), @"[0, 2, 3]");
}

#[test]
fn test_single_ractor_mode_invalidation() {
    assert_snapshot!(inspect(r#"
        C = Object.new

        def test
          C
        rescue Ractor::IsolationError
          "errored but not crashed"
        end

        test
        test

        Ractor.new {
          test
        }.value
    "#), @r#""errored but not crashed""#);
}

#[test]
fn test_ivar_attr_reader_optimization_with_multi_ractor_mode() {
    assert_snapshot!(inspect("
        class Foo
          class << self
            attr_accessor :bar

            def get_bar
              bar
            rescue Ractor::IsolationError
              42
            end
          end
        end

        Foo.bar = []

        def test
          Foo.get_bar
        end

        test
        test

        Ractor.new { test }.value
    "), @"42");
}

#[test]
fn test_ivar_get_with_multi_ractor_mode() {
    assert_snapshot!(inspect("
        class Foo
          def self.set_bar
            @bar = []
          end

          def self.bar
            @bar
          rescue Ractor::IsolationError
            42
          end
        end

        Foo.set_bar

        def test
          Foo.bar
        end

        test
        test

        Ractor.new { test }.value
    "), @"42");
}

#[test]
fn test_ivar_get_with_already_multi_ractor_mode() {
    assert_snapshot!(inspect("
        class Foo
          def self.set_bar
            @bar = []
          end

          def self.bar
            @bar
          rescue Ractor::IsolationError
            42
          end
        end

        Foo.set_bar
        r = Ractor.new {
          Ractor.receive
          Foo.bar
        }

        Foo.bar
        Foo.bar

        r << :go
        r.value
    "), @"42");
}

#[test]
fn test_ivar_set_with_multi_ractor_mode() {
    assert_snapshot!(inspect("
        class Foo
          def self.bar
            _foo = 1
            _bar = 2
            begin
              @bar = _foo + _bar
            rescue Ractor::IsolationError
              42
            end
          end
        end

        def test
          Foo.bar
        end

        test
        test

        Ractor.new { test }.value
    "), @"42");
}

#[test]
fn test_global_tracepoint() {
    assert_snapshot!(inspect("
        def foo = 1

        foo
        foo

        called = false

        tp = TracePoint.new(:return) { |event|
          if event.method_id == :foo
            called = true
          end
        }
        tp.enable do
          foo
        end
        called
    "), @"true");
}

#[test]
fn test_local_tracepoint() {
    assert_snapshot!(inspect("
        def foo = 1

        foo
        foo

        called = false

        tp = TracePoint.new(:return) { |_| called = true }
        tp.enable(target: method(:foo)) do
          foo
        end
        called
    "), @"true");
}

// Regression test: TracePoint return value for methods with rescue that use `return`.
// ZJIT's send fallback uses rb_vm_opt_send_without_block which calls VM_EXEC,
// setting FLAG_FINISH on the callee frame. This changes how throw TAG_RETURN is
// handled, causing the return value to be nil instead of the actual value.
#[test]
fn test_tracepoint_return_value_with_rescue() {
    assert_snapshot!(inspect("
        def f_raise
          raise
        rescue
          return :f_raise_return
        end

        ary = []
        TracePoint.new(:return, :b_return){|tp|
          ary << [tp.event, tp.method_id, tp.return_value]
        }.enable{
          send :f_raise
        }
        ary.pop # last b_return event is not required
        ary
    "), @"[[:return, :f_raise, :f_raise_return]]");
}

// Regression test: polymorphic getivar must not return nil for too-complex shapes.
// Too-complex shapes use hash tables for ivar storage, and rb_shape_get_iv_index()
// doesn't work for them. The polymorphic path must fall through to GetIvar instead.
#[test]
fn test_polymorphic_getivar_complex_shape() {
    // Need threshold >= 3 so both shapes get profiled before compilation
    set_call_threshold(3);
    assert_snapshot!(inspect(r#"
        class C
          def initialize(foo)
            @foo = foo
          end
          def foo = @foo
        end

        # Create a normal object and a too-complex object of the same class
        normal = C.new(:normal)
        complex = C.new(:complex)
        1001.times { |i| complex.instance_variable_set(:"@v#{i}", i) }
        1001.times { |i| complex.remove_instance_variable(:"@v#{i}") }

        # Profile with both shapes before compilation triggers at call 3
        normal.foo  # call 1: profile normal shape
        complex.foo # call 2: profile too-complex shape

        # The too-complex object should still return :complex, not nil
        [normal.foo, complex.foo]
    "#), @"[:normal, :complex]");
}

/// Regression test:
/// When a method with keyword defaults contains a block that creates a lambda,
/// the lambda causes EP escape, which globally patches NoEPEscape PatchPoints.
/// On subsequent calls the PatchPoint side exit (which used without_locals())
/// must not leave stale keyword default values in the frame.
#[test]
fn test_ep_escape_preserves_keyword_default() {
    set_call_threshold(1);
    assert_snapshot!(inspect(r#"
        def target(dumped, additional_methods: [])
          dumped.class
          additional_methods.each { |m| ->{ m } }
          additional_methods
        end

        def forwarder(x, **kwargs)
          target(x, **kwargs)
        end

        5.times { forwarder("z") }
        forwarder("y", additional_methods: [:to_s])
        target("x")
    "#), @"[]");
}

#[test]
fn test_local_write_through_binding_in_branch_reaches_merge_point() {
    set_call_threshold(2);
    assert_snapshot!(inspect(r#"
        def test(s)
          y = 1
          binding.local_variable_set(:y, s) if s
          y
        end
        3.times { test(1) }
        test(2)
    "#), @"2");
}

#[test]
fn test_local_write_through_call_in_branch_reaches_merge_point() {
    set_call_threshold(2);
    assert_snapshot!(inspect(r#"
        def test(s) = (y = 1; eval(s) if s; y)
        3.times { test("1") }
        test("y = 2")
    "#), @"2");
}

#[test]
fn test_no_ep_escape_patch_point_resumes_after_call() {
    // Call eval via Method#call so warmup doesn't escape the EP and suppress the patch point.
    set_call_threshold(2);
    assert_snapshot!(inspect(r#"
        $n = 0
        def test(m, s)
          y = 1
          method(m).call(s)
          [y, $n]
        end
        test(:Integer, "1"); test(:Integer, "1")
        test(:eval, "$n += 1; y = 2")
    "#), @"[2, 1]");
}

#[test]
fn test_send_block_to_accepts_no_block() {
    // Methods with &nil should raise ArgumentError when called with a block
    assert_snapshot!(inspect("
        def m(a, &nil); a end

        def test
          m(1) {}
        rescue ArgumentError => e
          e.message
        end

        test
        test
    "), @r#""no block accepted""#);
}

#[test]
fn test_send_block_to_method_not_using_block() {
    // Passing a block to a method that doesn't use it should still work correctly.
    // ZJIT falls back to the interpreter for this case so that unused block
    // warnings are properly emitted.
    assert_snapshot!(inspect("
        def m_no_block = 42

        def test
          m_no_block {}
        end

        test
        test
    "), @"42");
}

#[test]
fn test_send_block_unused_warning_emitted_from_jit() {
    // When ZJIT compiles a send with a block as a dynamic dispatch fallback
    // (gen_send -> rb_vm_send), warn_unused_block uses cfp->pc for the dedup
    // key. We save cfp->pc before calling rb_vm_send so the key is stable
    // and won't spuriously collide with prior entries in the dedup table.
    assert_snapshot!(inspect(r#"
        $warnings = []
        module Warning
          def warn(message, category: nil)
            $warnings << message
          end
        end

        def m_unused_block_warn_test = 42

        def test
          $VERBOSE = true
          m_unused_block_warn_test {}
          $warnings.any? { |w| w.include?("may be ignored") }
        end

        test
        test
    "#), @"true");
}

#[test]
fn test_inlined_method_returns_correct_value() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def add_one(x) = x + 1
            def test(n) = add_one(n)

            test(2)
            test(2)
        "), @"3");
    });
}

#[test]
fn test_inlined_method_with_rest_parameter() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def add_rest(*rest) = rest[0] + rest[1]
            def test = add_rest(1, 2)

            test
            test
        "), @"3");
    });
}

#[test]
fn test_inlined_method_deoptimizes_on_redefinition() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def callee(x) = x + 1
            def test(n) = callee(n)

            test(1)
            test(1)

            def callee(x) = x * 100

            test(1)
        "), @"100");
    });
}

#[test]
fn test_inlined_method_survives_compact_between_calls() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def callee(x) = x + 1
            def test(n) = callee(n)

            test(1)
            test(1)

            GC.compact

            test(1)
        "), @"2");
    });
}

#[test]
fn test_inlined_method_survives_compact_during_call() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def trigger_compact = GC.compact
            def callee(x)
              trigger_compact
              x + 1
            end
            def test(n) = callee(n)

            test(1)
            test(1)
        "), @"2");
    });
}

#[test]
fn test_inlined_method_with_required_keyword() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def callee(x, y:) = x + y
            def test(n) = callee(n, y: 10)

            test(2)
            test(2)
        "), @"12");
    });
}

#[test]
fn test_inlined_method_with_optional_keyword_supplied() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def callee(x, y: 100) = x + y
            def test(n) = callee(n, y: 5)

            test(2)
            test(2)
        "), @"7");
    });
}

#[test]
fn test_inlined_method_with_optional_keyword_omitted() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def callee(x, y: 100) = x + y
            def test(n) = callee(n)

            test(2)
            test(2)
        "), @"102");
    });
}

#[test]
fn test_inlined_method_with_reordered_keywords() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def callee(a:, b:) = a - b
            def test = callee(b: 1, a: 10)

            test
            test
        "), @"9");
    });
}

#[test]
fn test_inlined_method_with_keyword_default_using_prior_param() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def callee(x, y: x * 100) = x + y
            def test(n) = callee(n)

            test(2)
            test(2)
        "), @"202");
    });
}

#[test]
fn test_inlined_method_with_invokeblock() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def callee(x)
              yield x
            end
            def test(n)
              callee(n) { |x| x + 2 }
            end

            test(10)
            test(10)
            test(10)
        "), @"12");
    });
}

#[test]
fn test_inlined_method_with_invokeblock_raise_materializes_stack() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits("
            def callee = [1, 2, yield]
            def test
              callee { raise }
            rescue
              :rescued
            end

            test
            test
        "), @":rescued");
    });
}

#[test]
fn test_stack_map_switches_frames_when_inner_env_escapes() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits("
            def leaf(escape)
              if escape
                proc { }
                raise 'boom'
              end
              1
            end

            def middle(n)
              keep = n + 41
              leaf(n > 0)
              keep
            rescue
              keep
            end

            def outer(n) = middle(n)

            outer(0)
            outer(0)
            [outer(1), outer(0)]
        "), @"[42, 41]");
    });
}

#[test]
fn test_stack_map_switches_frames_when_env_escape_status_flips_twice() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits("
            def leaf(x)
              raise 'boom' if x > 0
              x
            end

            def middle(n)
              keep = n + 41
              binding if n > 0
              leaf(n)
              keep
            rescue
              keep
            end

            def outer(n) = middle(n)

            outer(0)
            outer(0)
            [outer(1), outer(0)]
        "), @"[42, 41]");
    });
}

#[test]
fn test_inlined_method_with_block_param() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def callee(x, &block)
              block.call(x)
            end
            def test(n)
              callee(n) { |x| x + 2 }
            end

            test(10)
            test(10)
            test(10)
        "), @"12");
    });
}

#[test]
fn test_inlined_method_that_forwards_block_arg_raise_materializes_stack() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits("
            def inner = yield
            def callee(&block) = [1, 2, inner(&block)]
            def test
              callee { raise }
            rescue
              :rescued
            end

            test
            test
        "), @":rescued");
    });
}

#[test]
fn test_inlined_method_that_forwards_block_arg() {
    // The callee captures a literal block in `&block` and forwards it on to
    // `inner`. While `callee` is inlined, the forwarded call stays a dynamic send.
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            def inner(x)
              yield x
            end
            def callee(x, &block)
              inner(x, &block)
            end
            def test(n)
              callee(n) { |x| x + 2 }
            end

            test(10)
            test(10)
            test(10)
        "), @"12");
    });
}

#[test]
fn test_inlined_stack_map_materializes_before_rescue() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits(r#"
            def callee(left, receiver, other)
              left + (receiver << other rescue "b")
            end
            def test = callee("a", "x".freeze, "y")

            test
            test
        "#), @r#""ab""#);
    });
}

#[test]
fn test_inlined_method_with_rescue_caught_in_callee() {
    // The callee's begin/rescue catches an exception raised inside the same
    // callee. The runtime exception walker must find the rescue clause via the
    // inlined callee's CFP.
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits(r#"
            def callee(x)
              begin
                raise "boom" if x.negative?
                0
              rescue
                42
              end
            end
            def test(n) = callee(n)

            test(-1)
            test(-1)
        "#), @"42");
    });
}

#[test]
fn test_inlined_method_with_rescue_caught_in_caller() {
    // The callee re-raises and the caller catches the exception after unwinding
    // the inlined callee frame.
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits(r#"
            def callee(x)
              raise "boom" if x.negative?
              0
            end
            def test(n)
              begin
                callee(n)
              rescue
                99
              end
            end

            test(-1)
            test(-1)
        "#), @"99");
    });
}

#[test]
fn test_inlined_method_with_ensure_runs_on_propagation() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines_allowing_exits(r##"
            $log = []
            def callee(x)
              begin
                raise "boom" if x.negative?
                $log << "no_raise"
              ensure
                $log << "ensured"
              end
            end
            def test(n)
              begin
                callee(n)
                "no_rescue"
              rescue
                "caught"
              end
            end

            test(-1)
            result = test(-1)
            "#{$log.first}: #{result}"
        "##), @r#""ensured: caught""#);
    });
}

#[test]
fn test_inlined_method_with_retry_resumes_begin_block() {
    // The begin/rescue/retry callee is larger than the default test inline budget,
    // so raise the threshold enough for it to be inlined.
    with_inlining_threshold(100, || {
        assert_snapshot!(assert_inlines_allowing_exits(r#"
            def callee(counter)
              begin
                counter[0] += 1
                raise "boom" if counter[0] < 2
                counter[0]
              rescue
                retry
              end
            end
            def test(c) = callee(c)

            test([0])
            test([0])
        "#), @"2");
    });
}

#[test]
fn test_inlined_method_with_super_call() {
    with_inlining(|| {
        assert_snapshot!(assert_inlines("
            class Parent
              def greet = 'hi'
            end

            class Child < Parent
              def greet = super + '!'
            end

            def test(c) = c.greet

            child = Child.new
            test(child)
            test(child)
        "), @r#""hi!""#);
    });
}

#[test]
fn test_inlined_method_with_block_break_across_inlined_boundary() {
    // A `break` from the literal block unwinds to the inlined callee's CFP,
    // where the callee's CATCH_TYPE_BREAK entry must match.
    with_inlining(|| {
        assert_snapshot!(assert_inlines_throw("
            def callee(arr)
              arr.each do |x|
                break 7 if x > 5
              end
            end
            def test(a) = callee(a)

            test([1, 6, 99])
            test([1, 6, 99])
        ", "test([1, 6, 99])"), @"7");
    });
}

#[test]
fn test_load_immediates_into_registers_before_masking() {
    // See https://github.com/ruby/ruby/pull/16669 -- this is a reduced reproduction from a Ruby
    // spec.
    set_call_threshold(2);
    assert_snapshot!(inspect(r#"
        def test
          klass = Class.new do
            def ===(o)
              true
            end
          end

          case 1
          when klass.new
            :called
          end == :called
        end

        test
        test
    "#), @"true");
}

#[test]
fn test_loop_terminates() {
    set_call_threshold(3);
    // Previous worklist-based type inference only worked for maximal SSA. This is a regression
    // test for hanging.
    assert_snapshot!(inspect(r#"
        class TheClass
          def set_value_loop
            i = 0
            while i < 10
              @levar ||= i
              i += 1
            end
          end
        end

        3.times do |i|
          TheClass.new.set_value_loop
        end
    "#), @"3");
}

// Regression test: getlocal with level=0 after setlocal_WC_0 was loading stale EP
// memory, causing Array#pack with buffer: keyword to receive the wrong buffer VALUE.
// See https://github.com/ruby/ruby/pull/16736
#[test]
fn test_getlocal_level_zero_after_setlocal_wc_0() {
    assert_snapshot!(inspect(r#"
        def test
          b = +"x"
          v = 2
          [v].pack("C*", buffer: b)
          b.size
        end
        test
    "#), @"2");
}

#[test]
fn test_uncached_getconstant_path() {
    set_call_threshold(1);
    eval("
        def test = RUBY_COPYRIGHT
        test
    ");
    assert_contains_opcode("test", YARVINSN_opt_getconstant_path);
    // RUBY_COPYRIGHT is version-dependent, so compare against its runtime value
    // rather than a fixed snapshot.
    assert_eq!(assert_compiles_allowing_exits("test"), inspect("RUBY_COPYRIGHT"));
}

#[test]
fn test_trace_point_side_exit_materializes_locals() {
    set_call_threshold(1);
    eval("nil"); // boot the VM before assert_compiles_allowing_exits touches ZJITState
    assert_snapshot!(assert_compiles_allowing_exits(r#"
        tp = TracePoint.new(:line) { }
        out = []
        [1, 2, 3, 4].each do |x|
          out << x
          tp.enable if x == 2
        end
        tp.disable
        out
    "#), @"[1, 2, 3, 4]");
}

#[test]
fn test_line_tracepoint_on_c_method() {
    set_call_threshold(1);
    assert_snapshot!(assert_compiles_allowing_exits(r#"
        events = []
        events.instance_variable_set(
          :@tp,
          TracePoint.new(:line) { |tp| events << [tp.event, tp.lineno] if tp.path == __FILE__ }
        )
        def events.to_str
          @tp.enable; ''
        end

        # Stay in generated code while enabling tracing
        def events.compiled(obj)
          String(obj)
          @tp.disable; __LINE__
        end

        line = events.compiled(events)
        events[0][-1] = (events[0][-1] == line)

        events.to_s # can't dump events as it's a singleton object AND it has a TracePoint instance variable, which also can't be dumped
    "#), @r#""[[:line, true]]""#);
}

#[test]
fn test_targeted_line_tracepoint_in_c_method_call() {
    set_call_threshold(1);
    assert_snapshot!(assert_compiles_allowing_exits(r#"
        events = []
        events.instance_variable_set(:@tp, TracePoint.new(:line) { |tp| events << tp.lineno })
        def events.to_str
          @tp.enable(target: method(:compiled))
          ''
        end

        # Stay in generated code while enabling tracing
        def events.compiled(obj)
          String(obj)
          __LINE__
        end

        line = events.compiled(events)
        events[0] = (events[0] == line)

        events.to_s # can't dump events as it's a singleton object AND it has a TracePoint instance variable, which also can't be dumped
    "#), @r#""[true]""#);
}

#[test]
fn test_regression_cfp_sp_set_correctly_before_leaf_gc_call() {
    set_call_threshold(14);
    assert_snapshot!(assert_compiles_allowing_exits(r#"
        def check(l, r)
          return 1 unless l
          1 + check(*l) + check(*r)
        end

        def tree(depth)
          # This duparray is our leaf-gc target.
          return [nil, nil] unless depth > 0

          # Modify the local and pass it to the following calls.
          depth -= 1
          [tree(depth), tree(depth)]
        end

        def test
          GC.stress = true
          2.times do
            t = tree(11)
            check(*t)
          end
          :ok
        end

        test
    "#), @":ok");
}

#[test]
fn test_regression_gc_stress_with_lazy_block_code() {
    assert_snapshot!(assert_compiles_allowing_exits(r#"
        def allocate_array
          [1, 2, 3]
        end

        begin
          GC.stress = true
          allocate_array
          allocate_array
          :ok
        ensure
          GC.stress = false
        end
    "#), @":ok");
}

// Hash recursion uses catch/throw internally. The target frame remains in JIT
// code after the caught throw, so longjmp must not materialize and detach it
// before a callee side exit uses its updated PC and stack map.
#[test]
fn test_keep_jit_frame_for_caught_jump() {
    rb_zjit_prepare_options();
    let old_call_threshold = unsafe { crate::options::rb_zjit_call_threshold };
    let old_inline_threshold = get_option!(inline_threshold);
    let old_max_versions = get_option!(max_versions);
    set_call_threshold(1);
    set_inline_threshold(0);
    set_max_versions(2);
    let result = inspect(r#"
        module KeepJITFrameAssertions
          def assert_receiver(*)
            raise unless is_a?(KeepJITFrameBase)
          end
        end

        class KeepJITFrameBase
          include KeepJITFrameAssertions

          def hash_class = Hash

          def test
            hash = hash_class[]
            recursive = [hash]
            hash[:x] = recursive
            object = Object.new
            lookup = { hash => object }

            [recursive, [hash]].each do |key|
              key = { x: key }
              assert_receiver(object, lookup[key], -> { key.inspect })
            end
          end
        end

        class KeepJITFrameHash < Hash
        end

        class KeepJITFrameSubclass < KeepJITFrameBase
          def hash_class = KeepJITFrameHash
        end

        KeepJITFrameBase.new.test
        KeepJITFrameSubclass.new.test
        :ok
    "#);
    set_max_versions(old_max_versions);
    set_inline_threshold(old_inline_threshold);
    set_call_threshold(old_call_threshold);
    assert_snapshot!(result, @":ok");
}

// Regression test:
// A NoEPEscape patch point can be reached without the frame's locals ever being
// written to the stack: JIT-to-JIT calls don't write locals, and the code before
// the patch point may be leaf. When an EP escape fires while the version limit
// prevents invalidate_iseq_version() from running, every version containing a
// patched point must also stop receiving calls. At the time of writing, a fresh
// call would side-exit through the patched point's without_locals() frame state
// and the interpreter would read garbage locals.
#[test]
fn test_no_ep_escape_invalidation_at_max_versions() {
    rb_zjit_prepare_options();
    let old_call_threshold = unsafe { crate::options::rb_zjit_call_threshold };
    let old_max_versions = get_option!(max_versions);
    set_call_threshold(2);
    set_max_versions(1);
    let result = inspect(r#"
        def ep_escape_callee(a = "expected")
          binding if @ep_escape
          a
        end

        def ep_escape_caller = ep_escape_callee

        def ep_escape_dirty(x) = x
        def ep_escape_dirty_caller = ep_escape_dirty(:garbage)

        @ep_escape = nil
        ep_escape_callee; ep_escape_callee    # profile + compile callee
        ep_escape_caller; ep_escape_caller    # profile + compile caller
        @ep_escape = true
        ep_escape_caller                      # binding escapes callee's EP -> invalidation
        @ep_escape = nil
        ep_escape_dirty_caller                # dirty the stale local's stack slot
        ep_escape_caller
    "#);
    set_max_versions(old_max_versions);
    set_call_threshold(old_call_threshold);
    assert_snapshot!(result, @r#""expected""#);
}

#[test]
fn test_concurrent_ep_escape() {
    // Test to see if concurrent environment escapes
    // sharing one piece of JIT code produce one consistent result.
    rb_zjit_prepare_options();
    set_call_threshold(2);
    set_inline_threshold(0);
    let result = inspect(r#"
        def spill_escaper(gate)
          a = 1
          b = 2
          spill_captor(gate) { }  # empty block, no eager spill
        end

        # Returning `blk` materializes the Proc, which escapes spill_escaper's EP.
        def spill_captor(gate, &blk)
          gate.receive ? blk : nil
        end

        ready = Ractor::Port.new
        results = Ractor::Port.new
        ractors = 4.times.map do
          Ractor.new(ready, results) do |ready, results|
            port = Ractor.current.default_port
            2.times { port << false; spill_escaper(port) }  # compile spill_escaper, no escape
            ready << :parked                                # parks until the main Ractor releases
            bnd = spill_escaper(port).binding
            results << [bnd.local_variable_get(:a), bnd.local_variable_get(:b)]
          end
        end

        ractors.size.times { ready.receive }
        ractors.each { |r| r << true }  # have all ractor do EP escapes
        ractors.size.times.map { results.receive }.uniq
    "#);
    assert_snapshot!(result, @r#"[[1, 2]]"#);
}

#[test]
fn test_float_arithmetic() {
    set_call_threshold(1);
    assert_snapshot!(assert_compiles_allowing_exits("def test = 1.5 + 2.5; test"), @"4.0");
    assert_snapshot!(assert_compiles_allowing_exits("def test = 2.0 * 3.0; test"), @"6.0");
    assert_snapshot!(assert_compiles_allowing_exits("def test = 3.5 - 2.0; test"), @"1.5");
    assert_snapshot!(assert_compiles_allowing_exits("def test = 5.0 / 2.0; test"), @"2.5");
    assert_snapshot!(assert_compiles_allowing_exits("def test = 1.5 * 3; test"), @"4.5"); // Float * Fixnum
    assert_snapshot!(assert_compiles_allowing_exits("def test = (Float::NAN + 1.0).nan?; test"), @"true");
    assert_snapshot!(assert_compiles_allowing_exits("def test = Float::INFINITY * 2.0; test"), @"Infinity");
    assert_snapshot!(assert_compiles_allowing_exits("def test = 3.7.to_i; test"), @"3");
    assert_snapshot!(assert_compiles_allowing_exits("def test = (-2.9).to_i; test"), @"-2");
}

#[test]
fn test_send_backtrace() {
    assert_snapshot!(assert_compiles_allowing_exits(r#"
        def jit_frame2 = caller     # 1
        def jit_frame1 = jit_frame2 # 2
        def entry = jit_frame1      # 3
        entry # profile send        # 4
        entry                       # 5
    "#), @r#"["<compiled>:3:in 'Object#jit_frame1'", "<compiled>:4:in 'Object#entry'", "<compiled>:6:in '<compiled>'", "-e:in 'RubyVM::InstructionSequence#eval'"]"#);
}

// Regression test: when specialized_instruction is disabled (as power_assert does),
// eval'd code uses `send` instead of `opt_send_without_block`, producing SendNoProfiles.
// The `times` call with a literal block is the SendNoProfiles send whose exit profiling
// triggers recompilation of `run`. After recompilation, `make`'s eval("proc { }") crashes
// in vm_make_env_each because the caller frame's EP[-1] (specval) has a stale value.
#[test]
fn test_send_no_profiles_with_disabled_specialized_instruction() {
    set_call_threshold(1);
    assert_snapshot!(inspect(r#"
        RubyVM::InstructionSequence.compile_option = { specialized_instruction: false }
        eval <<~'INNERRUBY'
          def make = eval("proc { }")
          def run(n) = n.times { make }
        INNERRUBY
        run(6)
        :ok
    "#), @":ok");
}

#[test]
fn test_array_each_is_defined_in_ruby() {
    assert_snapshot!(inspect("Array.instance_method(:each).source_location&.first"), @r#""<internal:array>""#);
}

#[test]
fn test_forward_fallback_with_lightweight_frame_reads_cfp() {
    assert_snapshot!(inspect(r#"
      class Base
        def foo(...)
          "base"
        end
      end

      class Child < Base
        def foo(...)
          bar do
            super
          end
        end

        def bar
          yield
        end
      end

      c = Child.new
      100.times do
        Array.new(50) { |n| n * n }
        c.foo(1, 2, 3)
      end
      :done
    "#), @":done");
}

#[test]
fn test_regression_stub_frame_sp_published_for_gc() {
    rb_zjit_prepare_options();
    set_inline_threshold(0); // don't inline the callee; we need a function stub
    set_call_threshold(2000);

    assert_snapshot!(inspect(r#"
        class Integer
          def zjit_stub_gc_callee(x) = x + 1
        end

        def zjit_stub_gc_caller(run, x)
          1.zjit_stub_gc_callee(x) if run
        end

        def zjit_stub_gc_deep(n)
          if n > 0
            # Only reachable from this frame's VM stack slots
            victim = "victim number #{n}"
            tail = [n, n + 1, n + 2]
            got = zjit_stub_gc_deep(n - 1)
            got + victim.length + tail.sum
          else
            # Arm an incremental mark that can't finish in one step. Nothing
            # allocates between here and the function stub hit below, so the
            # pending mark is still in progress when the stub takes the VM lock.
            GC.start(full_mark: true, immediate_mark: false, immediate_sweep: false)
            $zjit_stub_gc_armed += 1 if GC.latest_gc_info(:state) == :marking
            zjit_stub_gc_caller(true, 0) # JIT-to-JIT call through the function stub
            0
          end
        end

        def zjit_stub_gc_expect(n)
          total = 0
          n.downto(1) { |k| total += "victim number #{k}".length + (3 * k + 3) }
          total
        end

        # Warm the caller past the call threshold so it compiles with a function
        # stub for the still-uncompiled callee.
        i = 0
        while i < 2100
          zjit_stub_gc_caller(false, nil)
          i += 1
        end

        # Give the incremental mark enough work that it can't finish in one step.
        $zjit_stub_gc_bloat = Array.new(300_000) { Object.new }
        $zjit_stub_gc_armed = 0

        bad = []
        depth = 12
        6.times do
          want = zjit_stub_gc_expect(depth)
          got = zjit_stub_gc_deep(depth)
          bad << [depth, want, got] if got != want
          depth += 12 # go deeper than any frame used so far
        end
        [bad, $zjit_stub_gc_armed > 0]
    "#), @"[[], true]");

    // Guard the shape of the repro: the caller must really call the callee
    // through a JIT-to-JIT function stub.
    let caller_iseq = get_method_iseq("self", "zjit_stub_gc_caller");
    let caller_payload = get_or_create_iseq_payload(caller_iseq);
    let caller_version = unsafe { caller_payload.versions.last().unwrap().as_ref() };
    assert_eq!(1, caller_version.outgoing.len(), "expected a JIT-to-JIT function stub");
}

#[test]
fn test_iseq_may_write_block_code() {
    eval(r#"
        def zjit_wbc_yield = yield
        def zjit_wbc_leaf(x) = x + 1
    "#);
    let yield_iseq = get_method_iseq("self", "zjit_wbc_yield");
    let leaf_iseq = get_method_iseq("self", "zjit_wbc_leaf");
    assert!(super::iseq_may_write_block_code(yield_iseq));
    assert!(!super::iseq_may_write_block_code(leaf_iseq));

    get_or_create_iseq_payload(yield_iseq);
    get_or_create_iseq_payload(leaf_iseq);
    assert!(super::iseq_may_write_block_code(yield_iseq));
    assert!(!super::iseq_may_write_block_code(leaf_iseq));
}

#[test]
fn test_regression_stub_frame_block_code_cleared_for_gc() {
    rb_zjit_prepare_options();
    set_inline_threshold(0); // don't inline the callee; we need a function stub
    set_call_threshold(2000);

    assert_snapshot!(inspect(r#"
        class Integer
          # No send/invokesuper/invokeblock, so iseq_may_write_block_code() is false
          # and gen_push_frame() leaves this frame's cfp->block_code alone.
          def zjit_bc_callee(x) = x + 1
        end

        def zjit_bc_caller(run, x)
          1.zjit_bc_callee(x) if run
        end

        def zjit_bc_deep(n)
          if n > 0
            zjit_bc_deep(n - 1)
          else
            # Arm an incremental mark that can't finish in one step. Nothing
            # allocates between here and the function stub hit below, so the
            # pending mark is still in progress when the stub takes the VM lock.
            GC.start(full_mark: true, immediate_mark: false, immediate_sweep: false)
            $zjit_bc_armed += 1 if GC.latest_gc_info(:state) == :marking
            zjit_bc_caller(true, 0) # JIT-to-JIT call through the function stub
          end
        end

        # Warm the caller past the call threshold so it compiles with a function
        # stub for the still-uncompiled callee.
        i = 0
        while i < 2100
          zjit_bc_caller(false, nil)
          i += 1
        end

        # Give the incremental mark enough work that it can't finish in one step.
        $zjit_bc_bloat = Array.new(300_000) { Object.new }
        $zjit_bc_armed = 0

        # Leave a pointer to this block ISEQ in 60 consecutive CFP slots.
        # The module is anonymous and the entry call lives inside the eval'd code,
        # so nothing outside keeps the module, the method or the block ISEQ alive.
        Module.new.module_eval(<<~PLANT)
          def self.plant(n)
            plant(n - 1) { } if n > 0
          end
          plant(60)
        PLANT

        # FREE: the block ISEQ is garbage now, so those slots dangle at a T_NONE slot.
        GC.start

        results = []
        depth = 20
        6.times do
          results << zjit_bc_deep(depth)
          depth += 1 # land on a planted slot no frame has pushed over since
        end
        [results.uniq, $zjit_bc_armed > 0]
    "#), @"[[1], true]");

    // Guard the shape of the repro: the caller must really call the callee
    // through a JIT-to-JIT function stub.
    let caller_iseq = get_method_iseq("self", "zjit_bc_caller");
    let caller_payload = get_or_create_iseq_payload(caller_iseq);
    let caller_version = unsafe { caller_payload.versions.last().unwrap().as_ref() };
    assert_eq!(1, caller_version.outgoing.len(), "expected a JIT-to-JIT function stub");
}

#[test]
fn test_string_setbyte_chilled_literal() {
    assert_snapshot!(inspect(r#"
        Warning[:deprecated] = true
        def Warning.warn(*, **) = ($labels = caller_locations(1, 2).map(&:label))
        def set_b(s) = s.setbyte(0, 66)
        def wrapper(s) = set_b(s)
        s = String.new("hello")
        wrapper(s)
        wrapper(s)
        Fiber.new { wrapper("hello") }.resume
        $labels
    "#), @r#"["String#setbyte", "Object#set_b"]"#);
}

#[test]
fn test_spilled_vreg_parallel_copy_cycle() {
    assert_snapshot!(assert_compiles(r#"
        def test(a, b, c, n)
          i = 0
          while i < n
            a, b, c = b, c, a
            i += 1
          end
          [a, b, c]
        end
        test(1, 2, 3, 4)
        test(1, 2, 3, 4)
        [test(1, 2, 3, 1), test(1, 2, 3, 2), test(1, 2, 3, 5)]
    "#), @"[[2, 3, 1], [3, 1, 2], [3, 1, 2]]");
}

#[test]
fn test_shared_class_eval_iseq_immediate_self() {
    assert_snapshot!(inspect(r#"
        class A; end
        [A, Integer].each do |klass|
          klass.class_eval do
            def foo = @x
          end
        end
        a = A.new
        a.instance_variable_set(:@x, 42)
        [a.foo, a.foo, a.foo, 1.foo]
    "#), @"[42, 42, 42, nil]");
}

#[test]
fn test_rebound_class_eval_iseq_after_compile_immediate_self() {
    assert_snapshot!(inspect(r#"
        class A; end
        define_foo = proc do |klass|
          klass.class_eval do
            def foo = @x
          end
        end
        define_foo.call(A)
        a = A.new
        a.instance_variable_set(:@x, 42)
        r = [a.foo, a.foo, a.foo]
        define_foo.call(Integer)
        r << 1.foo
    "#), @"[42, 42, 42, nil]");
}

#[test]
fn test_aliased_object_method_immediate_self() {
    assert_snapshot!(inspect(r#"
        class Object
          def foo_obj = @x
        end
        class A
          alias_method :bar_obj, :foo_obj
        end
        a = A.new
        a.instance_variable_set(:@x, 42)
        [a.bar_obj, a.bar_obj, a.bar_obj, 1.foo_obj]
    "#), @"[42, 42, 42, nil]");
}

#[test]
fn test_defined_module_method_immediate_self() {
    assert_snapshot!(inspect(r#"
        module M
          def foo_mod = @x
        end
        class A
          define_method(:bar_mod, M.instance_method(:foo_mod))
        end
        class Integer
          include M
        end
        a = A.new
        a.instance_variable_set(:@x, 42)
        [a.bar_mod, a.bar_mod, a.bar_mod, 1.foo_mod]
    "#), @"[42, 42, 42, nil]");
}

#[test]
fn test_rebound_class_body_iseq_immediate_self() {
    assert_snapshot!(inspect(r#"
        i = 0
        r = nil
        while i < 2
          Object.send(:remove_const, :ReboundClassBody) if Object.const_defined?(:ReboundClassBody)
          ReboundClassBody = i == 0 ? Class.new : Integer
          class ReboundClassBody
            def foo_rebound_body = @x
          end
          if i == 0
            a = ReboundClassBody.new
            a.instance_variable_set(:@x, 42)
            r = [a.foo_rebound_body, a.foo_rebound_body, a.foo_rebound_body]
          end
          i += 1
        end
        r << 1.foo_rebound_body
    "#), @"[42, 42, 42, nil]");
}

#[test]
fn test_rebound_iseq_eval_immediate_self() {
    assert_snapshot!(inspect(r#"
        iseq = RubyVM::InstructionSequence.compile("class ReboundIseqEval; def foo_iseq_eval = @x; end")
        ReboundIseqEval = Class.new
        iseq.eval
        a = ReboundIseqEval.new
        a.instance_variable_set(:@x, 42)
        r = [a.foo_iseq_eval, a.foo_iseq_eval, a.foo_iseq_eval]
        Object.send(:remove_const, :ReboundIseqEval)
        ReboundIseqEval = Integer
        iseq.eval
        r << 1.foo_iseq_eval
    "#), @"[42, 42, 42, nil]");
}

#[test]
fn test_method_throw_return_in_rescue() {
    with_inlining(|| {
        ensure_rubyvm();
        let counters = crate::state::ZJITState::get_counters();
        eval("
            def inner(x)
              return x + 1 if x
              0
            rescue StandardError
              :rescued
            end
            def caller_m(x) = inner(x) + 10
            def with_pending(prefix)
              [prefix, (begin; return yield(:a, :b); rescue; :fallback; end)]
            end
            def caller_pending(prefix)
              with_pending(prefix) { |a, b| [a, b] }
            end
            inner(1); inner(1)
            caller_m(1); caller_m(1)
            caller_pending(:p); caller_pending(:p)
        ");
        let throw_count_before = counters.throw_count;
        assert_snapshot!(assert_compiles("
            [inner(2), inner(nil), caller_m(2), caller_pending(:p)]
        "), @"[3, 0, 13, [:a, :b]]");
        assert_eq!(counters.throw_count, throw_count_before);
        assert_snapshot!(assert_compiles_allowing_exits("
            with_pending(:p) { raise }
        "), @"[:p, :fallback]");
    });
}

#[test]
fn test_method_throw_return_in_rescue_with_ensure() {
    with_inlining(|| {
        eval("
            def test(x, log)
              return x if x
              nil
            rescue StandardError
              :rescued
            ensure
              log << :ensured
            end
            test(1, []); test(1, [])
        ");
        assert_snapshot!(assert_compiles_allowing_exits("
            log = []; [test(42, log), log]
        "), @"[42, [:ensured]]");
    });
}

#[test]
fn test_method_throw_return_in_rescue_fires_tracepoint() {
    assert_snapshot!(inspect(r#"
        events = []
        tp = TracePoint.new(:return) { |t| events << [t.method_id, t.return_value] if t.method_id == :foo }
        def foo(p)
          return p.call
        rescue => e
          "caught:#{e.message}"
        end
        noop = proc { :ok }
        enabler = proc { tp.enable; :ok }
        foo(noop)
        foo(noop)
        r1 = foo(enabler)
        tp.disable
        r2 = tp.enable { foo(noop) }
        boom_tp = TracePoint.new(:return) { |t| if t.method_id == :foo; t.disable; raise "boom"; end }
        r3 = boom_tp.enable { begin; foo(noop); rescue => e; "outer:#{e.message}"; end }
        [r1, r2, r3, events]
    "#), @r#"[:ok, :ok, "outer:boom", [[:foo, :ok], [:foo, :ok]]]"#);
}
