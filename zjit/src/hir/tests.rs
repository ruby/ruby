#[cfg(test)]
use super::*;

#[cfg(test)]
mod size_tests {
    use super::*;

    #[test]
    fn test_size_of_insn() {
        assert_eq!(std::mem::size_of::<Insn>(), 72);
    }

    #[test]
    fn test_size_of_type() {
        assert_eq!(std::mem::size_of::<Type>(), 16);
    }

    #[test]
    fn test_size_of_send_fallback_reason() {
        assert_eq!(std::mem::size_of::<SendFallbackReason>(), 4);
    }
}

#[cfg(test)]
mod printer_tests {
    use super::*;

    fn print_same_cfunc_twice(make_insn: impl Fn() -> Insn) -> (String, String) {
        let mut ptr_map = PtrPrintMap::identity();
        ptr_map.map_ptrs = true;

        // Keep both printers alive so their cloned instructions cannot reuse storage.
        let first = make_insn().print(&ptr_map, None);
        let second = make_insn().print(&ptr_map, None);
        (format!("{first}"), format!("{second}"))
    }

    #[test]
    fn cfunc_pointer_printing_uses_the_pointer_value() {
        let printed = crate::cruby::with_rubyvm(|| {
            let cfunc = std::ptr::without_provenance::<u8>(0x1234);
            let name = ID!(to_s);
            let cme = unsafe { rb_callable_method_entry(rb_cInteger, name) };
            assert!(!cme.is_null());

            let ccall = print_same_cfunc_twice(|| Insn::CCall {
                cfunc,
                recv: InsnId(0),
                args: vec![],
                name,
                owner: Qnil,
                return_type: types::Any,
                elidable: false,
            });
            let ccall_with_frame = print_same_cfunc_twice(|| {
                Insn::CCallWithFrame(Box::new(CCallWithFrameData {
                    cd: std::ptr::null(),
                    cfunc,
                    recv: InsnId(0),
                    args: vec![],
                    cme,
                    name,
                    state: InsnId(0),
                    return_type: types::Any,
                    elidable: false,
                    block: None,
                }))
            });
            let ccall_variadic = print_same_cfunc_twice(|| {
                Insn::CCallVariadic(Box::new(CCallVariadicData {
                    cfunc,
                    recv: InsnId(0),
                    args: vec![],
                    cme,
                    name,
                    state: InsnId(0),
                    return_type: types::Any,
                    elidable: false,
                    block: None,
                }))
            });

            [ccall, ccall_with_frame, ccall_variadic]
        });

        for (first, second) in printed {
            assert_eq!(first, second);
        }
    }
}

#[cfg(test)]
mod snapshot_tests {
    use super::*;
    use insta::assert_snapshot;

    #[track_caller]
    fn hir_string(method: &str) -> String {
        let iseq = crate::cruby::with_rubyvm(|| get_method_iseq("self", method));
        unsafe { crate::cruby::rb_zjit_profile_disable(iseq) };
        let function = iseq_to_hir(iseq).unwrap();
        format!("{}", FunctionPrinter::with_snapshot(&function))
    }

    #[track_caller]
    fn optimized_hir_string(method: &str) -> String {
        let iseq = crate::cruby::with_rubyvm(|| get_proc_iseq(&format!("{}.method(:{})", "self", method)));
        unsafe { crate::cruby::rb_zjit_profile_disable(iseq) };
        let mut function = iseq_to_hir(iseq).unwrap();
        function.optimize();
        function.validate().unwrap();
        format!("{}", FunctionPrinter::with_snapshot(&function))
    }

    #[test]
    fn test_optimize_patch_points() {
        eval("
            def test = 1 + 2 + 3
            test
            test
        ");
        assert_snapshot!(optimized_hir_string("test"), @"
        fn test@<compiled>:2:
        bb0():
          Entries bb1, bb2
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v8:Any = Snapshot FrameState { pc: 0x1000, stack: [], locals: [] }
          PatchPoint NoTracePoint, v8
          PatchPoint MethodRedefined(Integer@0x1008, +@0x1010, cme:0x1018), v8
          v35:Fixnum[6] = Const Value(6)
          v21:Any = Snapshot FrameState { pc: 0x1040, stack: [v35], locals: [] }
          CheckInterrupts
          Return v35
        ");
    }

    #[test]
    fn test_keep_patch_point_after_allocation() {
        eval("
            def test(a) = [a.length, [a].length]
            test([1])
            test([1])
        ");
        assert_snapshot!(optimized_hir_string("test"), @"
        fn test@<compiled>:2:
        bb0():
          Entries bb1, bb2
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v12:Any = Snapshot FrameState { pc: 0x1008, stack: [], locals: [a=v10] }
          PatchPoint NoTracePoint, v12
          PatchPoint NoSingletonClass(Array@0x1010), v12
          PatchPoint MethodRedefined(Array@0x1010, length@0x1018, cme:0x1020), v12
          PatchPoint NoEPEscape(test), v12
          v14:Any = Snapshot FrameState { pc: 0x1048, stack: [v10], locals: [a=v10] }
          v37:ArrayExact = GuardType v10, ArrayExact recompile
          v38:CInt64 = ArrayLength v37
          v39:Fixnum = BoxFixnum v38
          v20:Any = Snapshot FrameState { pc: 0x1050, stack: [v39, v37], locals: [a=v37] }
          v21:ArrayExact = NewArray v37
          v22:Any = Snapshot FrameState { pc: 0x1058, stack: [v39, v21], locals: [a=v37] }
          PatchPoint NoTracePoint, v22
          PatchPoint NoSingletonClass(Array@0x1010), v22
          PatchPoint MethodRedefined(Array@0x1010, length@0x1018, cme:0x1020), v22
          PatchPoint NoEPEscape(test), v22
          v44:CInt64 = ArrayLength v21
          v45:Fixnum = BoxFixnum v44
          v27:Any = Snapshot FrameState { pc: 0x1060, stack: [v39, v45], locals: [a=v37] }
          v28:ArrayExact = NewArray v39, v45
          v29:Any = Snapshot FrameState { pc: 0x1068, stack: [v28], locals: [a=v37] }
          PatchPoint NoTracePoint, v29
          CheckInterrupts
          Return v28
        ");
    }

    #[test]
    fn test_new_array_with_elements() {
        eval("def test(a, b) = [a, b]");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb0():
          Entries bb1, bb2
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v14:Any = Snapshot FrameState { pc: 0x1008, stack: [], locals: [a=v12, b=v13] }
          v15:Any = Snapshot FrameState { pc: 0x1010, stack: [], locals: [a=v12, b=v13] }
          PatchPoint NoTracePoint, v15
          v17:Any = Snapshot FrameState { pc: 0x1018, stack: [v12], locals: [a=v12, b=v13] }
          v18:Any = Snapshot FrameState { pc: 0x1020, stack: [v12, v13], locals: [a=v12, b=v13] }
          v19:ArrayExact = NewArray v12, v13
          v20:Any = Snapshot FrameState { pc: 0x1028, stack: [v19], locals: [a=v12, b=v13] }
          PatchPoint NoTracePoint, v20
          CheckInterrupts
          Return v19
        ");
    }

    #[test]
    fn test_send_with_reordered_kwargs_has_snapshot() {
        eval("
            def foo(a:, b:, c:) = [a, b, c]
            def test = foo(c: 3, a: 1, b: 2)
            test
            test
        ");
        assert_snapshot!(optimized_hir_string("test"), @"
        fn test@<compiled>:3:
        bb0():
          Entries bb1, bb2
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v8:Any = Snapshot FrameState { pc: 0x1000, stack: [], locals: [] }
          PatchPoint NoTracePoint, v8
          PatchPoint MethodRedefined(#<Class:#<Object>>@0x1008, foo@0x1010, cme:0x1018), v8
          v11:Fixnum[3] = Const Value(3)
          v13:Fixnum[1] = Const Value(1)
          v15:Fixnum[2] = Const Value(2)
          v16:Any = Snapshot FrameState { pc: 0x1040, stack: [v6, v11, v13, v15], locals: [] }
          v24:ObjectSubclass[class_exact:#<Class:#<Object>>] = GuardType v6, ObjectSubclass[class_exact:#<Class:#<Object>>] recompile
          v25:Fixnum[0] = Const Value(0)
          v26:Any = Snapshot FrameState { pc: 0x1040, stack: [v24, v13, v15, v11, v25], locals: [] }
          v28:Any = Snapshot FrameState { pc: 0x1040, stack: [], locals: [] }
          PushInlineFrame :foo, v24 (0x1048), num_args=4
          v39:Any = Snapshot FrameState { pc: 0x1068, stack: [v13, v15, v11], locals: [a=v13, b=v15, c=v11, ID(0)=v25], caller: v28 }
          v40:ArrayExact = NewArray v13, v15, v11
          v41:Any = Snapshot FrameState { pc: 0x1070, stack: [v40], locals: [a=v13, b=v15, c=v11, ID(0)=v25], caller: v28 }
          PatchPoint NoTracePoint, v41
          PopInlineFrame
          v18:Any = Snapshot FrameState { pc: 0x1078, stack: [v40], locals: [] }
          CheckInterrupts
          Return v40
        ");
    }

    #[test]
    fn test_send_with_kwargs_in_order_has_snapshot() {
        eval("
            def foo(a:, b:) = [a, b]
            def test = foo(a: 1, b: 2)
            test
            test
        ");
        assert_snapshot!(optimized_hir_string("test"), @"
        fn test@<compiled>:3:
        bb0():
          Entries bb1, bb2
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v8:Any = Snapshot FrameState { pc: 0x1000, stack: [], locals: [] }
          PatchPoint NoTracePoint, v8
          PatchPoint MethodRedefined(#<Class:#<Object>>@0x1008, foo@0x1010, cme:0x1018), v8
          v11:Fixnum[1] = Const Value(1)
          v13:Fixnum[2] = Const Value(2)
          v14:Any = Snapshot FrameState { pc: 0x1040, stack: [v6, v11, v13], locals: [] }
          v22:ObjectSubclass[class_exact:#<Class:#<Object>>] = GuardType v6, ObjectSubclass[class_exact:#<Class:#<Object>>] recompile
          v23:Fixnum[0] = Const Value(0)
          v24:Any = Snapshot FrameState { pc: 0x1040, stack: [v22, v11, v13, v23], locals: [] }
          v26:Any = Snapshot FrameState { pc: 0x1040, stack: [], locals: [] }
          PushInlineFrame :foo, v22 (0x1048), num_args=3
          v35:Any = Snapshot FrameState { pc: 0x1068, stack: [v11, v13], locals: [a=v11, b=v13, ID(0)=v23], caller: v26 }
          v36:ArrayExact = NewArray v11, v13
          v37:Any = Snapshot FrameState { pc: 0x1070, stack: [v36], locals: [a=v11, b=v13, ID(0)=v23], caller: v26 }
          PatchPoint NoTracePoint, v37
          PopInlineFrame
          v16:Any = Snapshot FrameState { pc: 0x1078, stack: [v36], locals: [] }
          CheckInterrupts
          Return v36
        ");
    }

    #[test]
    fn test_send_direct_with_many_kwargs_no_reorder_snapshot() {
        eval("
            def foo(five, six, a:, b:, c:, d:, e:, f:) = [a, b, c, d, five, six, e, f]
            def test = foo(5, 6, d: 4, c: 3, a: 1, b: 2, e: 7, f: 8)
            test
            test
        ");
        assert_snapshot!(optimized_hir_string("test"), @"
        fn test@<compiled>:3:
        bb0():
          Entries bb1, bb2
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v8:Any = Snapshot FrameState { pc: 0x1000, stack: [], locals: [] }
          PatchPoint NoTracePoint, v8
          PatchPoint MethodRedefined(#<Class:#<Object>>@0x1008, foo@0x1010, cme:0x1018), v8
          v11:Fixnum[5] = Const Value(5)
          v13:Fixnum[6] = Const Value(6)
          v15:Fixnum[4] = Const Value(4)
          v17:Fixnum[3] = Const Value(3)
          v19:Fixnum[1] = Const Value(1)
          v21:Fixnum[2] = Const Value(2)
          v23:Fixnum[7] = Const Value(7)
          v25:Fixnum[8] = Const Value(8)
          v26:Any = Snapshot FrameState { pc: 0x1040, stack: [v6, v11, v13, v15, v17, v19, v21, v23, v25], locals: [] }
          v34:ObjectSubclass[class_exact:#<Class:#<Object>>] = GuardType v6, ObjectSubclass[class_exact:#<Class:#<Object>>] recompile
          v35:Fixnum[0] = Const Value(0)
          v36:Any = Snapshot FrameState { pc: 0x1040, stack: [v34, v11, v13, v19, v21, v17, v15, v23, v25, v35], locals: [] }
          v38:Any = Snapshot FrameState { pc: 0x1040, stack: [], locals: [] }
          PushInlineFrame :foo, v34 (0x1048), num_args=9
          v59:Any = Snapshot FrameState { pc: 0x1068, stack: [v19, v21, v17, v15, v11, v13, v23, v25], locals: [five=v11, six=v13, a=v19, b=v21, c=v17, d=v15, e=v23, f=v25, ID(0)=v35], caller: v38 }
          v60:ArrayExact = NewArray v19, v21, v17, v15, v11, v13, v23, v25
          v61:Any = Snapshot FrameState { pc: 0x1070, stack: [v60], locals: [five=v11, six=v13, a=v19, b=v21, c=v17, d=v15, e=v23, f=v25, ID(0)=v35], caller: v38 }
          PatchPoint NoTracePoint, v61
          PopInlineFrame
          v28:Any = Snapshot FrameState { pc: 0x1078, stack: [v60], locals: [] }
          CheckInterrupts
          Return v60
        ");
    }

    #[test]
    fn test_no_ep_escape_patch_point_snapshot_points_after_send() {
        // Send's snapshot is at pc 0x1028. The NoEPEscape snapshot must be at 0x1030,
        // the instruction after the send, with the send result on the stack.
        eval("
            def test(o)
              y = 1
              o.foo
              y
            end
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb0():
          Entries bb1, bb2
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :o@0x1000
          v4:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :o@1
          v9:NilClass = Const Value(nil)
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:NilClass):
          v14:Any = Snapshot FrameState { pc: 0x1008, stack: [], locals: [o=v12, y=v13] }
          v15:Any = Snapshot FrameState { pc: 0x1010, stack: [], locals: [o=v12, y=v13] }
          PatchPoint NoTracePoint, v15
          v17:Fixnum[1] = Const Value(1)
          v18:Any = Snapshot FrameState { pc: 0x1018, stack: [v17], locals: [o=v12, y=v13] }
          v19:Any = Snapshot FrameState { pc: 0x1020, stack: [], locals: [o=v12, y=v17] }
          PatchPoint NoTracePoint, v19
          v21:Any = Snapshot FrameState { pc: 0x1028, stack: [v12], locals: [o=v12, y=v17] }
          v22:BasicObject = Send v12, :foo # SendFallbackReason: Uncategorized(opt_send_without_block)
          v23:Any = Snapshot FrameState { pc: 0x1030, stack: [v22], locals: [o=v12, y=v17] }
          PatchPoint NoEPEscape(test), v23
          v25:Any = Snapshot FrameState { pc: 0x1030, stack: [v22], locals: [o=v12, y=v17] }
          v26:Any = Snapshot FrameState { pc: 0x1038, stack: [], locals: [o=v12, y=v17] }
          PatchPoint NoTracePoint, v26
          v28:Any = Snapshot FrameState { pc: 0x1040, stack: [v17], locals: [o=v12, y=v17] }
          PatchPoint NoTracePoint, v28
          CheckInterrupts
          Return v17
        ");
    }

    #[test]
    fn test_hoisted_patch_point_adopts_inline_frame_exit_state() {
        eval("
            def inner_reply(h) = h
            def leaf(h) = inner_reply(h)
            def test(x, y) = [:prefix, leaf(a: x, b: y)]
            test(1, 2); test(1, 2)
        ");
        // Building the keyword hash ends the PatchPoint span, so `leaf`'s PushInlineFrame starts
        // the next one. The PatchPoints hoisted out of the inlined frames adopt the inline frame's
        // `exit_state` (i.e., the Snapshot of the original inline caller). Any later Snapshot would
        // be wrong because the interpreter has to redo the send with its original arguments.
        assert_snapshot!(optimized_hir_string("test"), @"
        fn test@<compiled>:4:
        bb0():
          Entries bb1, bb2
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          v4:BasicObject = LoadField v2, :y@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :x@1
          v9:BasicObject = LoadArg :y@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v15:Any = Snapshot FrameState { pc: 0x1008, stack: [], locals: [x=v12, y=v13] }
          PatchPoint NoTracePoint, v15
          PatchPoint MethodRedefined(#<Class:#<Object>>@0x1010, leaf@0x1018, cme:0x1020), v15
          v17:StaticSymbol[:prefix] = Const Value(VALUE(0x1048))
          v21:Any = Snapshot FrameState { pc: 0x1050, stack: [v17, v11, v12, v13], locals: [x=v12, y=v13] }
          v33:ObjectSubclass[class_exact:#<Class:#<Object>>] = GuardType v11, ObjectSubclass[class_exact:#<Class:#<Object>>] recompile
          v34:StaticSymbol[:a] = Const Value(VALUE(0x1058))
          v35:StaticSymbol[:b] = Const Value(VALUE(0x1060))
          v36:HashExact = NewHash v34: v12, v35: v13
          PatchPoint NoTracePoint, v21
          PatchPoint MethodRedefined(#<Class:#<Object>>@0x1010, inner_reply@0x1068, cme:0x1070), v21
          PatchPoint NoEPEscape(leaf), v21
          PatchPoint NoEPEscape(test), v21
          v25:Any = Snapshot FrameState { pc: 0x1098, stack: [v17, v36], locals: [x=v12, y=v13] }
          v26:ArrayExact = NewArray v17, v36
          v27:Any = Snapshot FrameState { pc: 0x10a0, stack: [v26], locals: [x=v12, y=v13] }
          PatchPoint NoTracePoint, v27
          CheckInterrupts
          Return v26
        ");
    }

    #[test]
    fn test_hoisted_patch_point_moves_above_skipped_code() {
        eval("
            FLAG = :old
            @increments = 0

            def set_flag(value)
              Object.send(:remove_const, :FLAG)
              Object.const_set(:FLAG, value)
            end

            def test(value)
              set_flag(value)
              @increments += 1
              FLAG
            end

            test(:old); test(:old)
        ");
        // `set_flag` is inlined, and its call to `const_set` ends the PatchPoint span, so the next
        // one starts right after that call. `FLAG`'s PatchPoint is hoisted there from just before
        // the read of `FLAG`, which puts it ahead of the StoreField for `@increments += 1`. The
        // codegen test `test_hoisted_patch_point_exit_runs_skipped_code_once` runs a method of
        // this shape and only exercises an exit that skips over compiled code if the PatchPoint
        // is placed this way.
        assert_snapshot!(optimized_hir_string("test"), @"
        fn test@<compiled>:11:
        bb0():
          Entries bb1, bb2
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :value@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :value@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v12:Any = Snapshot FrameState { pc: 0x1008, stack: [], locals: [value=v10] }
          PatchPoint NoTracePoint, v12
          PatchPoint MethodRedefined(#<Class:#<Object>>@0x1010, set_flag@0x1018, cme:0x1020), v12
          PatchPoint StableConstantNames(0x1048, Object), v12
          PatchPoint NoEPEscape(set_flag), v12
          v15:Any = Snapshot FrameState { pc: 0x1050, stack: [v9, v10], locals: [value=v10] }
          v56:ObjectSubclass[class_exact:#<Class:#<Object>>] = GuardType v9, ObjectSubclass[class_exact:#<Class:#<Object>>] recompile
          v62:Any = Snapshot FrameState { pc: 0x1050, stack: [], locals: [value=v10] }
          PushInlineFrame :set_flag, v56 (0x1058), num_args=1
          v69:ClassSubclass[Object@0x1078] = Const Value(VALUE(0x1078))
          v73:StaticSymbol[:remove_const] = Const Value(VALUE(0x1080))
          v75:StaticSymbol[:FLAG] = Const Value(VALUE(0x1088))
          v76:Any = Snapshot FrameState { pc: 0x1090, stack: [v69, v73, v75], locals: [value=v10], caller: v62 }
          v77:BasicObject = Send v69, :send, v73, v75 # SendFallbackReason: Send: unsupported optimized method type Send
          v78:Any = Snapshot FrameState { pc: 0x1098, stack: [v77], locals: [value=v10], caller: v62 }
          PatchPoint NoEPEscape(set_flag), v78
          PatchPoint NoTracePoint, v78
          PatchPoint StableConstantNames(0x1048, Object), v78
          PatchPoint MethodRedefined(#<Class:Object>@0x10a0, const_set@0x10a8, cme:0x10b0), v78
          v84:ClassSubclass[Object@0x1078] = Const Value(VALUE(0x1078))
          v88:StaticSymbol[:FLAG] = Const Value(VALUE(0x1088))
          v90:Any = Snapshot FrameState { pc: 0x10d8, stack: [v84, v88, v10], locals: [value=v10], caller: v62 }
          v104:BasicObject = CCallWithFrame v84, :Module#const_set@0x10e0, v88, v10
          v92:Any = Snapshot FrameState { pc: 0x10e8, stack: [v104], locals: [value=v10], caller: v62 }
          PatchPoint NoEPEscape(set_flag), v92
          PatchPoint NoTracePoint, v92
          PatchPoint NoEPEscape(test), v92
          PatchPoint MethodRedefined(Integer@0x10f0, +@0x10f8, cme:0x1100), v92
          PatchPoint StableConstantNames(0x1128, FLAG), v92
          PopInlineFrame
          v20:Any = Snapshot FrameState { pc: 0x1130, stack: [], locals: [value=v10] }
          v23:CShape = LoadField v56, :shape_id@0x1138
          v24:CShape[0x1139] = GuardBitEquals v23, CShape(0x1139) recompile
          v25:BasicObject = LoadField v56, :@increments@0x113a
          v29:Fixnum[1] = Const Value(1)
          v30:Any = Snapshot FrameState { pc: 0x1140, stack: [v25, v29], locals: [value=v10] }
          v60:Fixnum = GuardType v25, Fixnum recompile
          v61:Fixnum = FixnumAdd v60, v29
          StoreField v56, :@increments@0x113a, v61
          v47:StaticSymbol[:old] = Const Value(VALUE(0x1148))
          v50:Any = Snapshot FrameState { pc: 0x1150, stack: [v47], locals: [value=v10] }
          CheckInterrupts
          Return v47
        ");
    }
}

#[cfg(test)]
pub(crate) mod hir_build_tests {
    use super::*;
    use crate::options::set_call_threshold;
    use insta::assert_snapshot;

    fn iseq_contains_opcode(iseq: IseqPtr, expected_opcode: u32) -> bool {
        let iseq_size = unsafe { get_iseq_encoded_size(iseq) };
        let mut insn_idx = 0;
        while insn_idx < iseq_size {
            // Get the current pc and opcode
            let pc = unsafe { rb_iseq_pc_at_idx(iseq, insn_idx) };

            // try_into() call below is unfortunate. Maybe pick i32 instead of usize for opcodes.
            let opcode: u32 = unsafe { rb_iseq_opcode_at_pc(iseq, pc) }
                .try_into()
                .unwrap();
            if opcode == expected_opcode {
                return true;
            }
            insn_idx += insn_len(opcode as usize);
        }
        false
    }

    #[track_caller]
    pub fn assert_contains_opcode(method: &str, opcode: u32) {
        let iseq = crate::cruby::with_rubyvm(|| get_method_iseq("self", method));
        unsafe { crate::cruby::rb_zjit_profile_disable(iseq) };
        assert!(iseq_contains_opcode(iseq, opcode), "iseq {method} does not contain {}", insn_name(opcode as usize));
    }

    #[track_caller]
    fn assert_contains_opcodes(method: &str, opcodes: &[u32]) {
        let iseq = crate::cruby::with_rubyvm(|| get_method_iseq("self", method));
        unsafe { crate::cruby::rb_zjit_profile_disable(iseq) };
        for &opcode in opcodes {
            assert!(iseq_contains_opcode(iseq, opcode), "iseq {method} does not contain {}", insn_name(opcode as usize));
        }
    }

    /// Combine multiple hir_string() results to match all of them at once, which allows
    /// us to avoid running the set of zjit-test -> zjit-test-update multiple times.
    #[macro_export]
    macro_rules! hir_strings {
        ($( $s:expr ),+ $(,)?) => {{
            vec![$( hir_string($s) ),+].join("\n")
        }};
    }

    #[track_caller]
    fn hir_string(method: &str) -> String {
        hir_string_proc(&format!("{}.method(:{})", "self", method))
    }

    #[track_caller]
    fn hir_string_proc(proc: &str) -> String {
        let iseq = crate::cruby::with_rubyvm(|| get_proc_iseq(proc));
        unsafe { crate::cruby::rb_zjit_profile_disable(iseq) };
        let function = iseq_to_hir(iseq).unwrap();
        hir_string_function(&function)
    }

    #[track_caller]
    fn hir_string_function(function: &Function) -> String {
        format!("{}", FunctionPrinter::without_snapshot(function))
    }

    #[track_caller]
    pub fn assert_compile_fails(method: &str, reason: ParseError) {
        let iseq = crate::cruby::with_rubyvm(|| get_method_iseq("self", method));
        unsafe { crate::cruby::rb_zjit_profile_disable(iseq) };
        let result = iseq_to_hir(iseq);
        assert!(result.is_err(), "Expected an error but successfully compiled to HIR: {}", FunctionPrinter::without_snapshot(&result.unwrap()));
        assert_eq!(result.unwrap_err(), reason);
    }

    #[test]
    fn test_compile_optional() {
        eval("def test(x=1) = 123");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          v4:CPtr = LoadPC
          v5:CPtr[CPtr(0x1001)] = Const CPtr(0x1001)
          v6:CBool = IsBitEqual v4, v5
          CondBranch v6, bb3(v1, v3), bb6()
        bb6():
          Jump bb5(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v10:BasicObject = LoadArg :self@0
          v11:NilClass = Const Value(nil)
          Jump bb3(v10, v11)
        bb3(v17:BasicObject, v18:BasicObject):
          v21:Fixnum[1] = Const Value(1)
          Jump bb5(v17, v21)
        bb4():
          EntryPoint JIT(1)
          v14:BasicObject = LoadArg :self@0
          v15:BasicObject = LoadArg :x@1
          Jump bb5(v14, v15)
        bb5(v24:BasicObject, v25:BasicObject):
          v29:Fixnum[123] = Const Value(123)
          CheckInterrupts
          Return v29
        ");
    }

    #[test]
    fn test_no_jit_entry_blocks_for_eval_iseqs() {
        let wrapped_iseq = eval("eval('RubyVM::InstructionSequence.of(caller_locations(0, 1).first)')");
        let eval_iseq = unsafe { rb_iseqw_to_iseq(wrapped_iseq) };
        assert_eq!(unsafe { get_iseq_body_type(eval_iseq) }, ISEQ_TYPE_EVAL);
        assert!(!iseq_supports_jit_entry(eval_iseq));
        unsafe { crate::cruby::rb_zjit_profile_disable(eval_iseq) };
        let eval_hir = hir_string_function(&iseq_to_hir(eval_iseq).unwrap());
        assert!(!eval_hir.contains("EntryPoint JIT("), "{eval_hir}");
    }

    #[test]
    fn test_putobject() {
        eval("def test = 123");
        assert_contains_opcode("test", YARVINSN_putobject);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:Fixnum[123] = Const Value(123)
          CheckInterrupts
          Return v10
        ");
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
            test(1)
        "#);
        assert_contains_opcode("test", YARVINSN_checkmatch);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :o@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :o@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v14:NilClass = Const Value(nil)
          PatchPoint StableConstantNames(0x1008, Integer)
          v19:ClassSubclass[Integer@0x1010] = Const Value(VALUE(0x1010))
          PatchPoint NoEPEscape(test)
          v23:BasicObject = CheckMatch v10, v19, CASE
          PatchPoint NoEPEscape(test)
          v27:Truthy = RefineType v23, Truthy
          CondBranchTest v23, bb4(v9, v10, v14, v10), bb5()
        bb4(v39:BasicObject, v40:BasicObject, v41:NilClass, v42:BasicObject):
          v47:Fixnum[1] = Const Value(1)
          CheckInterrupts
          Return v47
        bb5():
          v29:Falsy = RefineType v23, Falsy
          v34:Fixnum[2] = Const Value(2)
          CheckInterrupts
          Return v34
        ");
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
            test(1)
        "#);
        assert_contains_opcode("test", YARVINSN_checkmatch);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :o@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :o@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v16:ArrayExact[VALUE(0x1008)] = Const Value(VALUE(0x1008))
          v17:ArrayExact = ArrayDup v16
          v19:BasicObject = CheckMatch v10, v17, CASE|ARRAY
          PatchPoint NoEPEscape(test)
          v23:Truthy = RefineType v19, Truthy
          CondBranchTest v19, bb4(v9, v10, v10), bb5()
        bb4(v34:BasicObject, v35:BasicObject, v36:BasicObject):
          v41:Fixnum[1] = Const Value(1)
          CheckInterrupts
          Return v41
        bb5():
          v25:Falsy = RefineType v19, Falsy
          v29:Fixnum[2] = Const Value(2)
          CheckInterrupts
          Return v29
        ");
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
            test
        "#);
        assert_contains_opcode("test", YARVINSN_checkmatch);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:4:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:NilClass = Const Value(nil)
          v12:ArrayExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          v13:ArrayExact = ArrayDup v12
          v15:BasicObject = CheckMatch v10, v13, WHEN|ARRAY
          v17:Truthy = RefineType v15, Truthy
          CondBranchTest v15, bb4(v6), bb5()
        bb4(v27:BasicObject):
          v31:Fixnum[1] = Const Value(1)
          CheckInterrupts
          Return v31
        bb5():
          v19:Falsy = RefineType v15, Falsy
          v22:Fixnum[2] = Const Value(2)
          CheckInterrupts
          Return v22
        ");
    }

    #[test]
    fn test_new_array() {
        eval("def test = []");
        assert_contains_opcode("test", YARVINSN_newarray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:ArrayExact = NewArray
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_new_array_with_element() {
        eval("def test(a) = [a]");
        assert_contains_opcode("test", YARVINSN_newarray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:ArrayExact = NewArray v10
          CheckInterrupts
          Return v15
        ");
    }

    #[test]
    fn test_new_array_with_elements() {
        eval("def test(a, b) = [a, b]");
        assert_contains_opcode("test", YARVINSN_newarray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v19:ArrayExact = NewArray v12, v13
          CheckInterrupts
          Return v19
        ");
    }

    #[test]
    fn test_new_range_inclusive_with_one_element() {
        eval("def test(a) = (a..10)");
        assert_contains_opcode("test", YARVINSN_newrange);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:Fixnum[10] = Const Value(10)
          v17:RangeExact = NewRange v10 NewRangeInclusive v15
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v17
        ");
    }

    #[test]
    fn test_new_range_inclusive_with_two_elements() {
        eval("def test(a, b) = (a..b)");
        assert_contains_opcode("test", YARVINSN_newrange);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v19:RangeExact = NewRange v12 NewRangeInclusive v13
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v19
        ");
    }

    #[test]
    fn test_new_range_exclusive_with_one_element() {
        eval("def test(a) = (a...10)");
        assert_contains_opcode("test", YARVINSN_newrange);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:Fixnum[10] = Const Value(10)
          v17:RangeExact = NewRange v10 NewRangeExclusive v15
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v17
        ");
    }

    #[test]
    fn test_new_range_exclusive_with_two_elements() {
        eval("def test(a, b) = (a...b)");
        assert_contains_opcode("test", YARVINSN_newrange);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v19:RangeExact = NewRange v12 NewRangeExclusive v13
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v19
        ");
    }

    #[test]
    fn test_array_dup() {
        eval("def test = [1, 2, 3]");
        assert_contains_opcode("test", YARVINSN_duparray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:ArrayExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          v11:ArrayExact = ArrayDup v10
          CheckInterrupts
          Return v11
        ");
    }

    #[test]
    fn test_hash_dup() {
        eval("def test = {a: 1, b: 2}");
        assert_contains_opcode("test", YARVINSN_duphash);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:HashExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          v11:HashExact = HashDup v10
          CheckInterrupts
          Return v11
        ");
    }

    #[test]
    fn test_new_hash_empty() {
        eval("def test = {}");
        assert_contains_opcode("test", YARVINSN_newhash);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:HashExact = NewHash
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_new_hash_with_elements() {
        eval("def test(aval, bval) = {a: aval, b: bval}");
        assert_contains_opcode("test", YARVINSN_newhash);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :aval@0x1000
          v4:BasicObject = LoadField v2, :bval@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :aval@1
          v9:BasicObject = LoadArg :bval@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v17:StaticSymbol[:a] = Const Value(VALUE(0x1008))
          v20:StaticSymbol[:b] = Const Value(VALUE(0x1010))
          v23:HashExact = NewHash v17: v12, v20: v13
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v23
        ");
    }

    #[test]
    fn test_string_copy() {
        eval("def test = \"hello\"");
        assert_contains_opcode("test", YARVINSN_dupchilledstring);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:StringExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          v11:StringExact = StringCopy v10
          CheckInterrupts
          Return v11
        ");
    }

    #[test]
    fn test_bignum() {
        eval("def test = 999999999999999999999999999999999999");
        assert_contains_opcode("test", YARVINSN_putobject);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:Bignum[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_flonum() {
        eval("def test = 1.5");
        assert_contains_opcode("test", YARVINSN_putobject);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:Flonum[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_heap_float() {
        eval("def test = 1.7976931348623157e+308");
        assert_contains_opcode("test", YARVINSN_putobject);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:HeapFloat[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_static_sym() {
        eval("def test = :foo");
        assert_contains_opcode("test", YARVINSN_putobject);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:StaticSymbol[:foo] = Const Value(VALUE(0x1000))
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_opt_plus() {
        eval("def test = 1+2");
        assert_contains_opcode("test", YARVINSN_opt_plus);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:Fixnum[1] = Const Value(1)
          v12:Fixnum[2] = Const Value(2)
          v15:BasicObject = Send v10, :+, v12 # SendFallbackReason: Uncategorized(opt_plus)
          CheckInterrupts
          Return v15
        ");
    }

    #[test]
    fn test_opt_hash_freeze() {
        eval("
            def test = {}.freeze
        ");
        assert_contains_opcode("test", YARVINSN_opt_hash_freeze);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          PatchPoint BOPRedefined(HASH_REDEFINED_OP_FLAG, BOP_FREEZE)
          v11:HashExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          CheckInterrupts
          Return v11
        ");
    }

    #[test]
    fn test_opt_hash_freeze_rewritten() {
        eval("
            class Hash
              def freeze; 5; end
            end
            def test = {}.freeze
        ");
        assert_contains_opcode("test", YARVINSN_opt_hash_freeze);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:5:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          SideExit PatchPoint(BOPRedefined(HASH_REDEFINED_OP_FLAG, BOP_FREEZE))
        ");
    }

    #[test]
    fn test_opt_ary_freeze() {
        eval("
            def test = [].freeze
        ");
        assert_contains_opcode("test", YARVINSN_opt_ary_freeze);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          PatchPoint BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_FREEZE)
          v11:ArrayExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          CheckInterrupts
          Return v11
        ");
    }

    #[test]
    fn test_opt_ary_freeze_rewritten() {
        eval("
            class Array
              def freeze; 5; end
            end
            def test = [].freeze
        ");
        assert_contains_opcode("test", YARVINSN_opt_ary_freeze);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:5:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          SideExit PatchPoint(BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_FREEZE))
        ");
    }

    #[test]
    fn test_opt_str_freeze() {
        eval("
            def test = ''.freeze
        ");
        assert_contains_opcode("test", YARVINSN_opt_str_freeze);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          PatchPoint BOPRedefined(STRING_REDEFINED_OP_FLAG, BOP_FREEZE)
          v11:StringExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          CheckInterrupts
          Return v11
        ");
    }

    #[test]
    fn test_opt_str_freeze_rewritten() {
        eval("
            class String
              def freeze; 5; end
            end
            def test = ''.freeze
        ");
        assert_contains_opcode("test", YARVINSN_opt_str_freeze);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:5:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          SideExit PatchPoint(BOPRedefined(STRING_REDEFINED_OP_FLAG, BOP_FREEZE))
        ");
    }

    #[test]
    fn test_opt_str_uminus() {
        eval("
            def test = -''
        ");
        assert_contains_opcode("test", YARVINSN_opt_str_uminus);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          PatchPoint BOPRedefined(STRING_REDEFINED_OP_FLAG, BOP_UMINUS)
          v11:StringExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          CheckInterrupts
          Return v11
        ");
    }

    #[test]
    fn test_opt_str_uminus_rewritten() {
        eval("
            class String
              def -@; 5; end
            end
            def test = -''
        ");
        assert_contains_opcode("test", YARVINSN_opt_str_uminus);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:5:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          SideExit PatchPoint(BOPRedefined(STRING_REDEFINED_OP_FLAG, BOP_UMINUS))
        ");
    }

    #[test]
    fn test_setlocal_getlocal() {
        eval("
            def test
              a = 1
              a
            end
        ");
        assert_contains_opcodes("test", &[YARVINSN_getlocal_WC_0, YARVINSN_setlocal_WC_0]);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:NilClass = Const Value(nil)
          Jump bb3(v1, v2)
        bb2():
          EntryPoint JIT(0)
          v5:BasicObject = LoadArg :self@0
          v6:NilClass = Const Value(nil)
          Jump bb3(v5, v6)
        bb3(v8:BasicObject, v9:NilClass):
          v13:Fixnum[1] = Const Value(1)
          CheckInterrupts
          Return v13
        ");
    }

    #[test]
    fn test_setlocal_getlocal_no_operands_unification() {
        eval_with_options("
            def test(a)
              x = a
              x = 2
              x
            end
        ", "{ operands_unification: false }");
        assert_contains_opcodes("test", &[YARVINSN_getlocal, YARVINSN_setlocal]);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:NilClass = Const Value(nil)
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:NilClass):
          v20:Fixnum[2] = Const Value(2)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn test_nested_setlocal_getlocal() {
        eval("
          l3 = 3
          _unused = _unused1 = nil
          1.times do |l2|
            _ = nil
            l2 = 2
            1.times do |l1|
              l1 = 1
              define_method(:test) do
                l1 = l2
                l2 = l1 + l2
                l3 = l2 + l3
              end
            end
          end
        ");
        assert_contains_opcodes(
            "test",
            &[YARVINSN_getlocal_WC_1, YARVINSN_setlocal_WC_1,
              YARVINSN_getlocal, YARVINSN_setlocal]);
        assert_snapshot!(hir_string("test"), @"
        fn block (3 levels) in <compiled>@<compiled>:10:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:CPtr = GetEP 2
          v11:BasicObject = LoadField v10, :l2@0x1000
          SetLocal :l1, l1, EP@3, v11
          v16:CPtr = GetEP 1
          v17:BasicObject = LoadField v16, :l1@0x1001
          v19:CPtr = GetEP 2
          v20:BasicObject = LoadField v19, :l2@0x1000
          v23:BasicObject = Send v17, :+, v20 # SendFallbackReason: Uncategorized(opt_plus)
          SetLocal :l2, l2, EP@4, v23
          v28:CPtr = GetEP 2
          v29:BasicObject = LoadField v28, :l2@0x1000
          v31:CPtr = GetEP 3
          v32:BasicObject = LoadField v31, :l3@0x1002
          v35:BasicObject = Send v29, :+, v32 # SendFallbackReason: Uncategorized(opt_plus)
          SetLocal :l3, l3, EP@5, v35
          CheckInterrupts
          Return v35
        "
        );
    }

    #[test]
    fn test_setlocal_in_default_args() {
        eval("
            def test(a = (b = 1)) = [a, b]
        ");
        assert_contains_opcode("test", YARVINSN_setlocal_WC_0);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:NilClass = Const Value(nil)
          v5:CPtr = LoadPC
          v6:CPtr[CPtr(0x1001)] = Const CPtr(0x1001)
          v7:CBool = IsBitEqual v5, v6
          CondBranch v7, bb3(v1, v3, v4), bb6()
        bb6():
          Jump bb5(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v11:BasicObject = LoadArg :self@0
          v12:NilClass = Const Value(nil)
          v13:NilClass = Const Value(nil)
          Jump bb3(v11, v12, v13)
        bb3(v20:BasicObject, v21:BasicObject, v22:NilClass):
          v26:Fixnum[1] = Const Value(1)
          Jump bb5(v20, v26, v26)
        bb4():
          EntryPoint JIT(1)
          v16:BasicObject = LoadArg :self@0
          v17:BasicObject = LoadArg :a@1
          v18:NilClass = Const Value(nil)
          Jump bb5(v16, v17, v18)
        bb5(v31:BasicObject, v32:BasicObject, v33:NilClass|Fixnum):
          v39:ArrayExact = NewArray v32, v33
          CheckInterrupts
          Return v39
        ");
    }

    #[test]
    fn test_setlocal_in_default_args_with_tracepoint() {
        eval("
            def test(a = (b = 1)) = [a, b]
            TracePoint.new(:line) {}.enable
            test
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:NilClass = Const Value(nil)
          v5:CPtr = LoadPC
          v6:CPtr[CPtr(0x1001)] = Const CPtr(0x1001)
          v7:CBool = IsBitEqual v5, v6
          CondBranch v7, bb3(v1, v3, v4), bb6()
        bb6():
          Jump bb5(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v11:BasicObject = LoadArg :self@0
          v12:NilClass = Const Value(nil)
          v13:NilClass = Const Value(nil)
          Jump bb3(v11, v12, v13)
        bb3(v20:BasicObject, v21:BasicObject, v22:NilClass):
          SideExit UnhandledYARVInsn(trace_putobject_INT2FIX_1_)
        bb4():
          EntryPoint JIT(1)
          v16:BasicObject = LoadArg :self@0
          v17:BasicObject = LoadArg :a@1
          v18:NilClass = Const Value(nil)
          Jump bb5(v16, v17, v18)
        bb5(v27:BasicObject, v28:BasicObject, v29:NilClass):
          v35:ArrayExact = NewArray v28, v29
          CheckInterrupts
          Return v35
        ");
    }

    #[test]
    fn test_setlocal_in_default_args_with_side_exit() {
        eval("
            def test(a = (def foo = nil)) = a
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:CPtr = LoadPC
          v5:CPtr[CPtr(0x1001)] = Const CPtr(0x1001)
          v6:CBool = IsBitEqual v4, v5
          CondBranch v6, bb3(v1, v3), bb6()
        bb6():
          Jump bb5(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v10:BasicObject = LoadArg :self@0
          v11:NilClass = Const Value(nil)
          Jump bb3(v10, v11)
        bb3(v17:BasicObject, v18:BasicObject):
          SideExit UnhandledYARVInsn(definemethod)
        bb4():
          EntryPoint JIT(1)
          v14:BasicObject = LoadArg :self@0
          v15:BasicObject = LoadArg :a@1
          Jump bb5(v14, v15)
        bb5(v23:BasicObject, v24:BasicObject):
          CheckInterrupts
          Return v24
        ");
    }

    #[test]
    fn test_setlocal_cyclic_default_args() {
        eval("
            def test = proc { |a=a| a }
        ");
        assert_snapshot!(hir_string_proc("test"), @"
        fn block in test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:NilClass = Const Value(nil)
          Jump bb3(v6, v7)
        bb4():
          EntryPoint JIT(1)
          v10:BasicObject = LoadArg :self@0
          v11:BasicObject = LoadArg :a@1
          Jump bb3(v10, v11)
        bb3(v13:BasicObject, v14:BasicObject):
          CheckInterrupts
          Return v14
        ");
    }

    #[test]
    fn defined_ivar() {
        eval("
            def test = defined?(@foo)
        ");
        assert_contains_opcode("test", YARVINSN_definedivar);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:StringExact|NilClass = DefinedIvar v6, :@foo
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn if_defined_ivar() {
        eval("
            def test
              if defined?(@foo)
                3
              else
                4
              end
            end
        ");
        assert_contains_opcode("test", YARVINSN_definedivar);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:TrueClass|NilClass = DefinedIvar v6, :@foo
          v12:NilClass = RefineType v10, Falsy
          CondBranchTest v10, bb5(), bb4(v6)
        bb5():
          v14:TrueClass = RefineType v10, Truthy
          v17:Fixnum[3] = Const Value(3)
          CheckInterrupts
          Return v17
        bb4(v22:BasicObject):
          v26:Fixnum[4] = Const Value(4)
          CheckInterrupts
          Return v26
        ");
    }

    #[test]
    fn defined() {
        eval("
            def test = return defined?(SeaChange), defined?(favourite), defined?($ruby)
        ");
        assert_contains_opcode("test", YARVINSN_defined);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:NilClass = Const Value(nil)
          v12:StringExact|NilClass = Defined constant, v10
          v15:StringExact|NilClass = Defined func, v6
          v17:NilClass = Const Value(nil)
          v19:StringExact|NilClass = Defined global-variable, v17
          v21:ArrayExact = NewArray v12, v15, v19
          CheckInterrupts
          Return v21
        ");
    }

    #[test]
    fn defined_yield_in_method_local_iseq_returns_defined() {
        eval("
            def test = defined?(yield)
        ");
        assert_contains_opcode("test", YARVINSN_defined);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:NilClass = Const Value(nil)
          v12:StringExact|NilClass = Defined yield, v10
          CheckInterrupts
          Return v12
        ");
    }

    #[test]
    fn defined_yield_in_non_method_local_iseq_returns_nil() {
        eval("
            define_method(:test) { defined?(yield) }
        ");
        assert_contains_opcode("test", YARVINSN_defined);
        assert_snapshot!(hir_string("test"), @"
        fn block in <compiled>@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:NilClass = Const Value(nil)
          v12:NilClass = Const Value(nil)
          CheckInterrupts
          Return v12
        ");
    }

    #[test]
    fn test_return_const() {
        eval("
            def test(cond)
              if cond
                3
              else
                4
              end
            end
        ");
        assert_contains_opcode("test", YARVINSN_leave);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :cond@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :cond@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:Falsy = RefineType v10, Falsy
          CondBranchTest v10, bb5(), bb4(v9, v15)
        bb5():
          v17:Truthy = RefineType v10, Truthy
          v20:Fixnum[3] = Const Value(3)
          CheckInterrupts
          Return v20
        bb4(v25:BasicObject, v26:Falsy):
          v30:Fixnum[4] = Const Value(4)
          CheckInterrupts
          Return v30
        ");
    }

    #[test]
    fn test_merge_const() {
        eval("
            def test(cond)
              if cond
                result = 3
              else
                result = 4
              end
              result
            end
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :cond@0x1000
          v4:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :cond@1
          v9:NilClass = Const Value(nil)
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:NilClass):
          v18:Falsy = RefineType v12, Falsy
          CondBranchTest v12, bb6(), bb4(v11, v18, v13)
        bb6():
          v20:Truthy = RefineType v12, Truthy
          v23:Fixnum[3] = Const Value(3)
          Jump bb5(v11, v20, v23)
        bb4(v27:BasicObject, v28:Falsy, v29:NilClass):
          v33:Fixnum[4] = Const Value(4)
          Jump bb5(v27, v28, v33)
        bb5(v36:BasicObject, v37:BasicObject, v38:Fixnum):
          CheckInterrupts
          Return v38
        ");
    }

    #[test]
    fn test_opt_plus_fixnum() {
        eval("
            def test(a, b) = a + b
            test(1, 2); test(1, 2)
        ");
        assert_contains_opcode("test", YARVINSN_opt_plus);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :+, v13 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn test_opt_minus_fixnum() {
        eval("
            def test(a, b) = a - b
            test(1, 2); test(1, 2)
        ");
        assert_contains_opcode("test", YARVINSN_opt_minus);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :-, v13 # SendFallbackReason: Uncategorized(opt_minus)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn test_opt_mult_fixnum() {
        eval("
            def test(a, b) = a * b
            test(1, 2); test(1, 2)
        ");
        assert_contains_opcode("test", YARVINSN_opt_mult);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :*, v13 # SendFallbackReason: Uncategorized(opt_mult)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn test_opt_div_fixnum() {
        eval("
            def test(a, b) = a / b
            test(1, 2); test(1, 2)
        ");
        assert_contains_opcode("test", YARVINSN_opt_div);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :/, v13 # SendFallbackReason: Uncategorized(opt_div)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn test_opt_mod_fixnum() {
        eval("
            def test(a, b) = a % b
            test(1, 2); test(1, 2)
        ");
        assert_contains_opcode("test", YARVINSN_opt_mod);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :%, v13 # SendFallbackReason: Uncategorized(opt_mod)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn test_opt_eq_fixnum() {
        eval("
            def test(a, b) = a == b
            test(1, 2); test(1, 2)
        ");
        assert_contains_opcode("test", YARVINSN_opt_eq);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :==, v13 # SendFallbackReason: Uncategorized(opt_eq)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn test_opt_neq_fixnum() {
        eval("
            def test(a, b) = a != b
            test(1, 2); test(1, 2)
        ");
        assert_contains_opcode("test", YARVINSN_opt_neq);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :!=, v13 # SendFallbackReason: Uncategorized(opt_neq)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn test_opt_lt_fixnum() {
        eval("
            def test(a, b) = a < b
            test(1, 2); test(1, 2)
        ");
        assert_contains_opcode("test", YARVINSN_opt_lt);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :<, v13 # SendFallbackReason: Uncategorized(opt_lt)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn test_opt_le_fixnum() {
        eval("
            def test(a, b) = a <= b
            test(1, 2); test(1, 2)
        ");
        assert_contains_opcode("test", YARVINSN_opt_le);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :<=, v13 # SendFallbackReason: Uncategorized(opt_le)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn test_opt_gt_fixnum() {
        eval("
            def test(a, b) = a > b
            test(1, 2); test(1, 2)
        ");
        assert_contains_opcode("test", YARVINSN_opt_gt);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :>, v13 # SendFallbackReason: Uncategorized(opt_gt)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn test_local_read_at_merge_point_after_non_leaf_call_in_one_branch() {
        eval("
            def test(s)
              y = 1
              binding.local_variable_set(:y, s) if s
              y
            end
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :s@0x1000
          v4:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :s@1
          v9:NilClass = Const Value(nil)
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:NilClass):
          v17:Fixnum[1] = Const Value(1)
          v22:Falsy = RefineType v12, Falsy
          CondBranchTest v12, bb5(), bb4(v11, v22, v17)
        bb5():
          v24:Truthy = RefineType v12, Truthy
          v27:BasicObject = Send v11, :binding # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          v31:StaticSymbol[:y] = Const Value(VALUE(0x1008))
          v34:BasicObject = Send v27, :local_variable_set, v31, v24 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          Jump bb4(v11, v24, v17)
        bb4(v39:BasicObject, v40:BasicObject, v41:Fixnum[1]):
          CheckInterrupts
          Return v41
        ");
    }

    #[test]
    fn test_local_read_at_merge_point_after_eval_in_one_branch() {
        eval("
            def test(s)
              y = 1
              eval(s) if s
              y
            end
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :s@0x1000
          v4:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :s@1
          v9:NilClass = Const Value(nil)
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:NilClass):
          v17:Fixnum[1] = Const Value(1)
          v22:Falsy = RefineType v12, Falsy
          CondBranchTest v12, bb5(), bb4(v11, v22, v17)
        bb5():
          v24:Truthy = RefineType v12, Truthy
          v28:BasicObject = Send v11, :eval, v24 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          Jump bb4(v11, v24, v17)
        bb4(v33:BasicObject, v34:BasicObject, v35:Fixnum[1]):
          CheckInterrupts
          Return v35
        ");
    }

    #[test]
    fn test_one_patch_point_per_send_when_both_branches_call_before_merge_point() {
        eval("
            def test(s)
              y = 1
              if s
                eval(s)
              else
                eval('1')
              end
              y
            end
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :s@0x1000
          v4:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :s@1
          v9:NilClass = Const Value(nil)
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:NilClass):
          v17:Fixnum[1] = Const Value(1)
          v22:Falsy = RefineType v12, Falsy
          CondBranchTest v12, bb6(), bb4(v11, v22, v17)
        bb6():
          v24:Truthy = RefineType v12, Truthy
          v29:BasicObject = Send v11, :eval, v24 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          Jump bb5(v11, v24, v17)
        bb4(v35:BasicObject, v36:Falsy, v37:Fixnum[1]):
          v42:StringExact[VALUE(0x1008)] = Const Value(VALUE(0x1008))
          v43:StringExact = StringCopy v42
          v45:BasicObject = Send v35, :eval, v43 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          Jump bb5(v35, v36, v37)
        bb5(v50:BasicObject, v51:BasicObject, v52:Fixnum[1]):
          CheckInterrupts
          Return v52
        ");
    }

    #[test]
    fn test_loop() {
        eval("
            def test
              result = 0
              times = 10
              while times > 0
                result = result + 1
                times = times - 1
              end
              result
            end
            test
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:NilClass = Const Value(nil)
          v3:NilClass = Const Value(nil)
          Jump bb3(v1, v2, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:NilClass = Const Value(nil)
          v8:NilClass = Const Value(nil)
          Jump bb3(v6, v7, v8)
        bb3(v10:BasicObject, v11:NilClass, v12:NilClass):
          v16:Fixnum[0] = Const Value(0)
          v20:Fixnum[10] = Const Value(10)
          Jump bb5(v10, v16, v20)
        bb5(v25:BasicObject, v26:BasicObject, v27:BasicObject):
          v31:Fixnum[0] = Const Value(0)
          v34:BasicObject = Send v27, :>, v31 # SendFallbackReason: Uncategorized(opt_gt)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          v39:Truthy = RefineType v34, Truthy
          CondBranchTest v34, bb4(v25, v26, v27), bb6()
        bb4(v51:BasicObject, v52:BasicObject, v53:BasicObject):
          v58:Fixnum[1] = Const Value(1)
          v61:BasicObject = Send v52, :+, v58 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          v68:Fixnum[1] = Const Value(1)
          v71:BasicObject = Send v53, :-, v68 # SendFallbackReason: Uncategorized(opt_minus)
          PatchPoint NoEPEscape(test)
          Jump bb5(v51, v61, v71)
        bb6():
          v41:Falsy = RefineType v34, Falsy
          v43:NilClass = Const Value(nil)
          CheckInterrupts
          Return v26
        ");
    }

    #[test]
    fn test_opt_ge_fixnum() {
        eval("
            def test(a, b) = a >= b
            test(1, 2); test(1, 2)
        ");
        assert_contains_opcode("test", YARVINSN_opt_ge);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :>=, v13 # SendFallbackReason: Uncategorized(opt_ge)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn test_display_types() {
        eval("
            def test
              cond = true
              if cond
                3
              else
                4
              end
            end
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:NilClass = Const Value(nil)
          Jump bb3(v1, v2)
        bb2():
          EntryPoint JIT(0)
          v5:BasicObject = LoadArg :self@0
          v6:NilClass = Const Value(nil)
          Jump bb3(v5, v6)
        bb3(v8:BasicObject, v9:NilClass):
          v13:TrueClass = Const Value(true)
          v18 = RefineType v13, Falsy
          CondBranchTest v13, bb5(), bb4(v8, v18)
        bb5():
          v20:TrueClass = RefineType v13, Truthy
          v23:Fixnum[3] = Const Value(3)
          CheckInterrupts
          Return v23
        bb4(v28, v29):
          v33 = Const Value(4)
          CheckInterrupts
          Return v33
        ");
    }

    #[test]
    fn test_send_without_block() {
        eval("
            def bar(a, b)
              a+b
            end
            def test
              bar(2, 3)
            end
        ");
        assert_contains_opcode("test", YARVINSN_opt_send_without_block);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:6:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v11:Fixnum[2] = Const Value(2)
          v13:Fixnum[3] = Const Value(3)
          v15:BasicObject = Send v6, :bar, v11, v13 # SendFallbackReason: Uncategorized(opt_send_without_block)
          CheckInterrupts
          Return v15
        ");
    }

    #[test]
    fn test_send_with_block() {
        eval("
            def test(a)
              a.each {|item|
                item
              }
            end
            test([1,2,3])
        ");
        assert_contains_opcode("test", YARVINSN_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:BasicObject = Send v10, 0x1008, :each # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v15
        ");
    }

    #[test]
    fn test_send_with_block_reloads_only_written_locals() {
        eval("
            def foo = yield
            def test
              a = 1
              b = 2
              foo { a = 3 }
              a + b
            end
            test
        ");
        // Only `a` is reloaded after the call; `b` is never written by the block,
        // so it keeps its SSA value (the Fixnum constant) and is not reloaded.
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:4:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:NilClass = Const Value(nil)
          v3:NilClass = Const Value(nil)
          Jump bb3(v1, v2, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:NilClass = Const Value(nil)
          v8:NilClass = Const Value(nil)
          Jump bb3(v6, v7, v8)
        bb3(v10:BasicObject, v11:NilClass, v12:NilClass):
          v16:Fixnum[1] = Const Value(1)
          v20:Fixnum[2] = Const Value(2)
          v25:CPtr = LoadSP
          StoreField v25, :a@0x1000, v16
          v28:BasicObject = Send v10, 0x1008, :foo # SendFallbackReason: Uncategorized(send)
          v29:CPtr = LoadSP
          v30:BasicObject = LoadField v29, :a@0x1000
          PatchPoint NoEPEscape(test)
          v39:BasicObject = Send v30, :+, v20 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v39
        ");
    }

    #[test]
    fn test_send_with_block_does_not_reload_read_only_local() {
        eval("
            def foo = yield
            def test
              a = 1
              foo { a }
              a
            end
            test
        ");
        // The block only reads `a`; it never assigns it, so `a` keeps its SSA value
        // and is not reloaded after the call.
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:4:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:NilClass = Const Value(nil)
          Jump bb3(v1, v2)
        bb2():
          EntryPoint JIT(0)
          v5:BasicObject = LoadArg :self@0
          v6:NilClass = Const Value(nil)
          Jump bb3(v5, v6)
        bb3(v8:BasicObject, v9:NilClass):
          v13:Fixnum[1] = Const Value(1)
          v18:CPtr = LoadSP
          StoreField v18, :a@0x1000, v13
          v21:BasicObject = Send v8, 0x1008, :foo # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v13
        ");
    }

    #[test]
    fn test_send_reloads_referenced_block_param() {
        eval("
            def take(x) = x
            def consume = yield
            def test(&block)
              consume { take(block) }
              ::RubyVM::ZJIT.induce_side_exit!
            end
            test { 1 }
        ");
        // The block reads `block` (passed as a regular argument), so it references the
        // block param. `getblockparam` is recorded as a read, but reading the block param
        // materializes the captured block into its slot, so the block param must be
        // reloaded after the call (this is the lazy_load_hooks miscompile scenario).
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:5:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :block@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :block@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:CPtr = LoadSP
          StoreField v15, :block@0x1000, v10
          v18:BasicObject = Send v9, 0x1008, :consume # SendFallbackReason: Uncategorized(send)
          v19:CPtr = LoadSP
          v20:BasicObject = LoadField v19, :block@0x1000
          PatchPoint NoEPEscape(test)
          PatchPoint StableConstantNames(0x1028, ::RubyVM::ZJIT)
          v27:ModuleSubclass[RubyVM::ZJIT@0x1030] = Const Value(VALUE(0x1030))
          PatchPoint NoEPEscape(test)
          SideExit DirectiveInduced
        ");
    }

    #[test]
    fn test_send_does_not_reload_unreferenced_block_param() {
        eval("
            def consume = yield
            def test(&block)
              a = 1
              consume { a }
              ::RubyVM::ZJIT.induce_side_exit!
            end
            test { 1 }
        ");
        // The block only references `a`, never the block param, so the block param
        // cannot have been materialized by the call and is not reloaded. (Before the
        // reload filter was refined, the block param was reloaded after every
        // send-with-block, even when the block could not have touched it.)
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:4:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :block@0x1000
          v4:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :block@1
          v9:NilClass = Const Value(nil)
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:NilClass):
          v17:Fixnum[1] = Const Value(1)
          v22:CPtr = LoadSP
          StoreField v22, :a@0x1001, v17
          v25:BasicObject = Send v11, 0x1008, :consume # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(test)
          PatchPoint StableConstantNames(0x1028, ::RubyVM::ZJIT)
          v32:ModuleSubclass[RubyVM::ZJIT@0x1030] = Const Value(VALUE(0x1030))
          PatchPoint NoEPEscape(test)
          SideExit DirectiveInduced
        ");
    }

    #[test]
    fn test_send_with_anonymous_block_param() {
        eval("
            def consume = yield
            def test(&)
              consume { consume(&) }
              consume(&)
            end
            test { 1 }
        ");
        assert_contains_opcode("test", YARVINSN_send);
        // An anonymous `&` block param can only be forwarded with `&`, which compiles to
        // `getblockparamproxy` and reads the block from the EP. It never materializes the
        // param into its slot, so the block param is read directly from the EP after the
        // call and is not reloaded -- there is nothing a reload could recover.
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:4:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :&@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :&@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:BasicObject = Send v9, 0x1008, :consume # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(test)
          v24:CPtr = GetEP 0
          v25:CUInt64 = LoadField v24, :VM_ENV_DATA_INDEX_FLAGS@0x1028
          v26:CBool = IsBlockParamModified v25
          CondBranch v26, bb4(), bb5()
        bb4():
          v28:BasicObject = LoadField v24, :&@0x1029
          Jump bb6(v28, v28)
        bb5():
          v30:CInt64 = LoadField v24, :VM_ENV_DATA_INDEX_SPECVAL@0x102a
          v31:CInt64[1] = Const CInt64(1)
          v32:CInt64 = IntAnd v30, v31
          v33:CBool = IsBitEqual v32, v31
          CondBranch v33, bb7(), bb8()
        bb7():
          v35:ObjectSubclass[BlockParamProxy] = Const Value(VALUE(0x1030))
          Jump bb6(v35, v10)
        bb8():
          v37:CInt64[0] = Const CInt64(0)
          v38:CBool = IsBitEqual v30, v37
          CondBranch v38, bb9(), bb10()
        bb9():
          v40:NilClass = Const Value(nil)
          Jump bb6(v40, v10)
        bb10():
          v42:CInt64[255] = Const CInt64(255)
          v43:CInt64 = IntAnd v30, v42
          v44:CInt64[12] = Const CInt64(12)
          v45:CBool = IsBitEqual v43, v44
          CondBranch v45, bb11(), bb12()
        bb12():
          v47:CUInt64 = LoadField v30, :RBASIC_FLAGS@0x1028
          v48:CUInt64[31] = Const CUInt64(31)
          v49:CInt64 = IntAnd v47, v48
          v50:CUInt64[20] = Const CUInt64(20)
          v51:CBool = IsBitEqual v49, v50
          CondBranch v51, bb11(), bb13()
        bb11():
          v53:BasicObject = SymToProc :&, l0, EP@3
          Jump bb6(v53, v53)
        bb13():
          v55:BasicObject = LoadField v24, :VM_ENV_DATA_INDEX_SPECVAL@0x102a
          Jump bb6(v55, v10)
        bb6(v22:BasicObject, v23:BasicObject):
          v58:BasicObject = Send v9, &block, :consume, v22 # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v58
        ");
    }

    #[test]
    fn test_send_reloads_local_written_by_nested_block() {
        eval("
            def foo = yield
            def test
              a = 1
              b = 2
              foo { foo { a = 3 } }
              a + b
            end
            test
        ");
        assert_contains_opcode("test", YARVINSN_send);
        // `a` is assigned only from a block nested inside the block argument, but the
        // outer block's outer variables still include that write (the scan
        // looks into nested blocks), so `a` is reloaded while the
        // untouched `b` keeps its SSA value.
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:4:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:NilClass = Const Value(nil)
          v3:NilClass = Const Value(nil)
          Jump bb3(v1, v2, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:NilClass = Const Value(nil)
          v8:NilClass = Const Value(nil)
          Jump bb3(v6, v7, v8)
        bb3(v10:BasicObject, v11:NilClass, v12:NilClass):
          v16:Fixnum[1] = Const Value(1)
          v20:Fixnum[2] = Const Value(2)
          v25:CPtr = LoadSP
          StoreField v25, :a@0x1000, v16
          v28:BasicObject = Send v10, 0x1008, :foo # SendFallbackReason: Uncategorized(send)
          v29:CPtr = LoadSP
          v30:BasicObject = LoadField v29, :a@0x1000
          PatchPoint NoEPEscape(test)
          v39:BasicObject = Send v30, :+, v20 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v39
        ");
    }

    #[test]
    fn test_intern_interpolated_symbol() {
        eval(r#"
            def test
              :"foo#{123}"
            end
        "#);
        assert_contains_opcode("test", YARVINSN_intern);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:StringExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          v12:Fixnum[123] = Const Value(123)
          CondBranchHasType v12, String, bb4(), bb5()
        bb4():
          v16 = RefineType v12, String
          Jump bb6(v16)
        bb5():
          v18:Fixnum[123] = RefineType v12, NotString
          v19:BasicObject = Send v18, :to_s # SendFallbackReason: ObjToString: result is not a string
          Jump bb6(v19)
        bb6(v21:BasicObject):
          CondBranchHasType v21, String, bb7(), bb8()
        bb7():
          v24:String = RefineType v21, String
          Jump bb9(v24)
        bb8():
          v26:StringExact = AnyToString v12
          Jump bb9(v26)
        bb9(v28:String):
          v30:StringExact = StringConcat v10, v28
          v32:Symbol = StringIntern v30
          CheckInterrupts
          Return v32
        ");
    }

    #[test]
    fn different_objects_get_addresses() {
        eval("def test = unknown_method([0], [1], '2', '2')");

        // The 2 string literals have the same address because they're deduped.
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v11:ArrayExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          v12:ArrayExact = ArrayDup v11
          v14:ArrayExact[VALUE(0x1008)] = Const Value(VALUE(0x1008))
          v15:ArrayExact = ArrayDup v14
          v17:StringExact[VALUE(0x1010)] = Const Value(VALUE(0x1010))
          v18:StringExact = StringCopy v17
          v20:StringExact[VALUE(0x1010)] = Const Value(VALUE(0x1010))
          v21:StringExact = StringCopy v20
          v23:BasicObject = Send v6, :unknown_method, v12, v15, v18, v21 # SendFallbackReason: Uncategorized(opt_send_without_block)
          CheckInterrupts
          Return v23
        ");
    }

    #[test]
    fn test_cant_compile_splat() {
        eval("
            def test(a) = foo(*a)
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v16:ArrayExact = ToArray v10
          PatchPoint NoEPEscape(test)
          v20:BasicObject = Send v9, :foo, v16 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn test_compile_block_arg() {
        eval("
            def test(a) = foo(&a)
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v16:BasicObject = Send v9, &block, :foo, v10 # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v16
        ");
    }

    #[test]
    fn test_cant_compile_kwarg() {
        eval("
            def test(a) = foo(a: 1)
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:Fixnum[1] = Const Value(1)
          v17:BasicObject = Send v9, :foo, v15 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v17
        ");
    }

    #[test]
    fn test_cant_compile_kw_splat() {
        eval("
            def test(a) = foo(**a)
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v16:BasicObject = Send v9, :foo, v10 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v16
        ");
    }

    // TODO(max): Figure out how to generate a call with TAILCALL flag

    #[test]
    fn test_compile_super() {
        eval("
            def test = super()
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v11:BasicObject = InvokeSuper v6, 0x1000 # SendFallbackReason: Uncategorized(invokesuper)
          CheckInterrupts
          Return v11
        ");
    }

    #[test]
    fn test_compile_zsuper() {
        eval("
            def test = super
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v11:BasicObject = InvokeSuper v6, 0x1000 # SendFallbackReason: Uncategorized(invokesuper)
          CheckInterrupts
          Return v11
        ");
    }

    #[test]
    fn test_cant_compile_super_in_basic_object_method() {
        // BasicObject has no superclass to search.
        eval("
            class BasicObject
              def no_super = super()
            end

            def test
              Object.new.no_super
            rescue NoMethodError
              nil
            end

            test # profile invokesuper
        ");
        assert_snapshot!(hir_string("no_super"), @"
        fn no_super@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v11:BasicObject = InvokeSuper v6, 0x1000 # SendFallbackReason: Uncategorized(invokesuper)
          CheckInterrupts
          Return v11
        ");
    }

    #[test]
    fn test_cant_compile_super_nil_blockarg() {
        eval("
            def test = super(&nil)
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v11:NilClass = Const Value(nil)
          v13:BasicObject = InvokeSuper v6, 0x1000, v11 # SendFallbackReason: Uncategorized(invokesuper)
          CheckInterrupts
          Return v13
        ");
    }

    #[test]
    fn test_compile_super_forward() {
        eval("
            def test(...) = super(...)
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :...@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :...@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v16:BasicObject = InvokeSuperForward v9, 0x1008, v10 # SendFallbackReason: InvokeSuperForward: not yet specialized
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v16
        ");
    }

    #[test]
    fn test_compile_super_forward_with_block() {
        eval("
            def test(...) = super { |x| x }
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :...@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :...@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v16:BasicObject = InvokeSuperForward v9, 0x1008, v10 # SendFallbackReason: InvokeSuperForward: not yet specialized
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v16
        ");
    }

    #[test]
    fn test_compile_super_forward_with_use() {
        eval("
            def test(...) = super(...) + 1
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :...@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :...@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v16:BasicObject = InvokeSuperForward v9, 0x1008, v10 # SendFallbackReason: InvokeSuperForward: not yet specialized
          PatchPoint NoEPEscape(test)
          v20:Fixnum[1] = Const Value(1)
          v23:BasicObject = Send v16, :+, v20 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v23
        ");
    }

    #[test]
    fn test_compile_super_forward_with_arg() {
        eval("
            def test(...) = super(1, ...)
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :...@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :...@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:Fixnum[1] = Const Value(1)
          v18:BasicObject = InvokeSuperForward v9, 0x1008, v15, v10 # SendFallbackReason: InvokeSuperForward: not yet specialized
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v18
        ");
    }

    #[test]
    fn test_compile_forwardable() {
        eval("def forwardable(...) = nil");
        assert_snapshot!(hir_string("forwardable"), @"
        fn forwardable@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :...@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :...@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v14:NilClass = Const Value(nil)
          CheckInterrupts
          Return v14
        ");
    }

    // TODO(max): Figure out how to generate a call with OPT_SEND flag

    #[test]
    fn test_cant_compile_kw_splat_mut() {
        eval("
            def test(a) = foo **a, b: 1
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:ClassSubclass[VMFrozenCore] = Const Value(VALUE(0x1008))
          v17:HashExact = NewHash
          PatchPoint NoEPEscape(test)
          v22:BasicObject = Send v15, :core#hash_merge_bang_kwd, v17, v10 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          v26:ClassSubclass[VMFrozenCore] = Const Value(VALUE(0x1008))
          v29:StaticSymbol[:b] = Const Value(VALUE(0x1010))
          v31:Fixnum[1] = Const Value(1)
          v33:BasicObject = Send v26, :core#hash_merge_bang_ptr, v22, v29, v31 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          v37:BasicObject = Send v9, :foo, v33 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v37
        ");
    }

    #[test]
    fn test_cant_compile_splat_mut() {
        eval("
            def test(*) = foo *, 1
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:ArrayExact = LoadField v2, :*@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :*@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v16:ArrayExact = ToNewArray v10
          PatchPoint NoEPEscape(test)
          v20:Fixnum[1] = Const Value(1)
          v22:CUInt64 = LoadField v16, :RBASIC_FLAGS@0x1001
          v23:CUInt64 = GuardNoBitsSet v22, RUBY_FL_FREEZE=CUInt64(2048)
          ArrayPush v16, v20
          v26:BasicObject = Send v9, :foo, v16 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v26
        ");
    }

    #[test]
    fn test_compile_forwarding() {
        eval("
            def test(...) = foo(...)
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :...@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :...@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v16:BasicObject = SendForward v9, 0x1008, :foo, v10 # SendFallbackReason: SendForward: not yet specialized
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v16
        ");
    }

    #[test]
    fn test_compile_triple_dots_with_positional_args() {
        eval("
            def test(a, ...) = foo(a, ...)
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:ArrayExact = LoadField v2, :*@0x1001
          v5:BasicObject = LoadField v2, :**@0x1002
          v6:BasicObject = LoadField v2, :&@0x1003
          v7:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5, v6, v7)
        bb2():
          EntryPoint JIT(0)
          v10:BasicObject = LoadArg :self@0
          v11:BasicObject = LoadArg :a@1
          v12:BasicObject = LoadArg :*@2
          v13:BasicObject = LoadArg :**@3
          v14:BasicObject = LoadArg :&@4
          v15:NilClass = Const Value(nil)
          Jump bb3(v10, v11, v12, v13, v14, v15)
        bb3(v17:BasicObject, v18:BasicObject, v19:BasicObject, v20:BasicObject, v21:BasicObject, v22:NilClass):
          v29:ArrayExact = ToArray v19
          PatchPoint NoEPEscape(test)
          v36:CPtr = GetEP 0
          v37:CUInt64 = LoadField v36, :VM_ENV_DATA_INDEX_FLAGS@0x1004
          v38:CBool = IsBlockParamModified v37
          CondBranch v38, bb4(), bb5()
        bb4():
          v40:BasicObject = LoadField v36, :&@0x1005
          Jump bb6(v40, v40)
        bb5():
          v42:CInt64 = LoadField v36, :VM_ENV_DATA_INDEX_SPECVAL@0x1006
          v43:CInt64[1] = Const CInt64(1)
          v44:CInt64 = IntAnd v42, v43
          v45:CBool = IsBitEqual v44, v43
          CondBranch v45, bb7(), bb8()
        bb7():
          v47:ObjectSubclass[BlockParamProxy] = Const Value(VALUE(0x1008))
          Jump bb6(v47, v21)
        bb8():
          v49:CInt64[0] = Const CInt64(0)
          v50:CBool = IsBitEqual v42, v49
          CondBranch v50, bb9(), bb10()
        bb9():
          v52:NilClass = Const Value(nil)
          Jump bb6(v52, v21)
        bb10():
          v54:CInt64[255] = Const CInt64(255)
          v55:CInt64 = IntAnd v42, v54
          v56:CInt64[12] = Const CInt64(12)
          v57:CBool = IsBitEqual v55, v56
          CondBranch v57, bb11(), bb12()
        bb12():
          v59:CUInt64 = LoadField v42, :RBASIC_FLAGS@0x1004
          v60:CUInt64[31] = Const CUInt64(31)
          v61:CInt64 = IntAnd v59, v60
          v62:CUInt64[20] = Const CUInt64(20)
          v63:CBool = IsBitEqual v61, v62
          CondBranch v63, bb11(), bb13()
        bb11():
          v65:BasicObject = SymToProc :&, l0, EP@4
          Jump bb6(v65, v65)
        bb13():
          v67:BasicObject = LoadField v36, :VM_ENV_DATA_INDEX_SPECVAL@0x1006
          Jump bb6(v67, v21)
        bb6(v34:BasicObject, v35:BasicObject):
          CondBranchHasType v20, NilClass, bb14(), bb15()
        bb14():
          v72:NilClass = RefineType v20, NilClass
          Jump bb16(v72)
        bb15():
          v74:Hash = GuardType v20, Hash
          Jump bb16(v74)
        bb16(v70:NilClass|Hash):
          PatchPoint NoEPEscape(test)
          v79:BasicObject = Send v17, &block, :foo, v18, v29, v70, v34 # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v79
        ");
    }

    #[test]
    fn test_opt_new() {
        eval("
            class C; end
            def test = C.new
        ");
        assert_contains_opcode("test", YARVINSN_opt_new);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:NilClass = Const Value(nil)
          v12:BasicObject = GetConstantPath 0x1000
          v14:CBool = IsMethodCFunc v12, :new
          CondBranch v14, bb6(), bb4(v6, v10, v12)
        bb6():
          v16:HeapBasicObject = ObjectAlloc v12
          v18:BasicObject = Send v16, :initialize # SendFallbackReason: Uncategorized(opt_send_without_block)
          Jump bb5(v6, v16, v18)
        bb4(v21:BasicObject, v22:NilClass, v23:BasicObject):
          v26:BasicObject = Send v23, :new # SendFallbackReason: Uncategorized(opt_send_without_block)
          Jump bb5(v21, v26, v22)
        bb5(v29:BasicObject, v30:BasicObject, v31:BasicObject):
          CheckInterrupts
          Return v30
        ");
    }

    #[test]
    fn test_opt_newarray_send_max_no_elements() {
        eval("
            def test = [].max
        ");
        // TODO(max): Rewrite to nil
        assert_contains_opcode("test", YARVINSN_opt_newarray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          PatchPoint BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_MAX)
          v11:BasicObject = ArrayMax
          CheckInterrupts
          Return v11
        ");
    }

    #[test]
    fn test_opt_newarray_send_max() {
        eval("
            def test(a,b) = [a,b].max
        ");
        assert_contains_opcode("test", YARVINSN_opt_newarray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          PatchPoint BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_MAX)
          v20:BasicObject = ArrayMax v12, v13
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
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
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:9:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          SideExit PatchPoint(BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_MAX))
        ");
    }

    #[test]
    fn test_opt_newarray_send_min_no_elements() {
        eval("
            def test = [].min
        ");
        // TODO(max): Rewrite to nil
        assert_contains_opcode("test", YARVINSN_opt_newarray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          PatchPoint BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_MIN)
          v11:BasicObject = ArrayMin
          CheckInterrupts
          Return v11
        ");
    }

    #[test]
    fn test_opt_newarray_send_min() {
        eval("
            def test(a,b) = [a,b].min
        ");
        assert_contains_opcode("test", YARVINSN_opt_newarray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          PatchPoint BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_MIN)
          v20:BasicObject = ArrayMin v12, v13
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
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
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:9:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          SideExit PatchPoint(BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_MIN))
        ");
    }

    #[test]
    fn test_opt_newarray_send_hash() {
        eval("
            def test(a,b)
              sum = a+b
              result = [a,b].hash
              puts [1,2,3]
              result
            end
        ");
        assert_contains_opcode("test", YARVINSN_opt_newarray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          v5:NilClass = Const Value(nil)
          v6:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5, v6)
        bb2():
          EntryPoint JIT(0)
          v9:BasicObject = LoadArg :self@0
          v10:BasicObject = LoadArg :a@1
          v11:BasicObject = LoadArg :b@2
          v12:NilClass = Const Value(nil)
          v13:NilClass = Const Value(nil)
          Jump bb3(v9, v10, v11, v12, v13)
        bb3(v15:BasicObject, v16:BasicObject, v17:BasicObject, v18:NilClass, v19:NilClass):
          v26:BasicObject = Send v16, :+, v17 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          PatchPoint BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_HASH)
          v35:Fixnum = ArrayHash v16, v17
          PatchPoint NoEPEscape(test)
          v42:ArrayExact[VALUE(0x1008)] = Const Value(VALUE(0x1008))
          v43:ArrayExact = ArrayDup v42
          v45:BasicObject = Send v15, :puts, v43 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v35
        ");
    }

    #[test]
    fn test_opt_newarray_send_hash_redefined() {
        eval("
            Array.class_eval { def hash = 42 }

            def test(a,b)
              sum = a+b
              result = [a,b].hash
              puts [1,2,3]
              result
            end
        ");
        assert_contains_opcode("test", YARVINSN_opt_newarray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:5:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          v5:NilClass = Const Value(nil)
          v6:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5, v6)
        bb2():
          EntryPoint JIT(0)
          v9:BasicObject = LoadArg :self@0
          v10:BasicObject = LoadArg :a@1
          v11:BasicObject = LoadArg :b@2
          v12:NilClass = Const Value(nil)
          v13:NilClass = Const Value(nil)
          Jump bb3(v9, v10, v11, v12, v13)
        bb3(v15:BasicObject, v16:BasicObject, v17:BasicObject, v18:NilClass, v19:NilClass):
          v26:BasicObject = Send v16, :+, v17 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          SideExit PatchPoint(BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_HASH))
        ");
    }

    #[test]
    fn test_opt_newarray_send_pack() {
        eval("
            def test(a,b)
              sum = a+b
              result = [a,b].pack 'C'
              puts [1,2,3]
              result
            end
        ");
        assert_contains_opcode("test", YARVINSN_opt_newarray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          v5:NilClass = Const Value(nil)
          v6:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5, v6)
        bb2():
          EntryPoint JIT(0)
          v9:BasicObject = LoadArg :self@0
          v10:BasicObject = LoadArg :a@1
          v11:BasicObject = LoadArg :b@2
          v12:NilClass = Const Value(nil)
          v13:NilClass = Const Value(nil)
          Jump bb3(v9, v10, v11, v12, v13)
        bb3(v15:BasicObject, v16:BasicObject, v17:BasicObject, v18:NilClass, v19:NilClass):
          v26:BasicObject = Send v16, :+, v17 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          v34:StringExact[VALUE(0x1008)] = Const Value(VALUE(0x1008))
          v35:StringExact = StringCopy v34
          PatchPoint BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_PACK)
          v38:String = ArrayPackBuffer v16, v17, fmt: v35
          PatchPoint NoEPEscape(test)
          v45:ArrayExact[VALUE(0x1010)] = Const Value(VALUE(0x1010))
          v46:ArrayExact = ArrayDup v45
          v48:BasicObject = Send v15, :puts, v46 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v38
        ");
    }

    #[test]
    fn test_opt_newarray_send_pack_redefined() {
        eval(r#"
            class Array
              def pack(fmt, buffer: nil) = 5
            end
            def test(a,b)
              sum = a+b
              result = [a,b].pack 'C'
              puts [1,2,3]
              result
            end
        "#);
        assert_contains_opcode("test", YARVINSN_opt_newarray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:6:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          v5:NilClass = Const Value(nil)
          v6:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5, v6)
        bb2():
          EntryPoint JIT(0)
          v9:BasicObject = LoadArg :self@0
          v10:BasicObject = LoadArg :a@1
          v11:BasicObject = LoadArg :b@2
          v12:NilClass = Const Value(nil)
          v13:NilClass = Const Value(nil)
          Jump bb3(v9, v10, v11, v12, v13)
        bb3(v15:BasicObject, v16:BasicObject, v17:BasicObject, v18:NilClass, v19:NilClass):
          v26:BasicObject = Send v16, :+, v17 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          v34:StringExact[VALUE(0x1008)] = Const Value(VALUE(0x1008))
          v35:StringExact = StringCopy v34
          SideExit PatchPoint(BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_PACK))
        ");
    }

    #[test]
    fn test_opt_newarray_send_pack_buffer() {
        eval(r#"
            def test(a,b)
              sum = a+b
              buf = ""
              [a,b].pack 'C', buffer: buf
              buf
            end
        "#);
        assert_contains_opcode("test", YARVINSN_opt_newarray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          v5:NilClass = Const Value(nil)
          v6:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5, v6)
        bb2():
          EntryPoint JIT(0)
          v9:BasicObject = LoadArg :self@0
          v10:BasicObject = LoadArg :a@1
          v11:BasicObject = LoadArg :b@2
          v12:NilClass = Const Value(nil)
          v13:NilClass = Const Value(nil)
          Jump bb3(v9, v10, v11, v12, v13)
        bb3(v15:BasicObject, v16:BasicObject, v17:BasicObject, v18:NilClass, v19:NilClass):
          v26:BasicObject = Send v16, :+, v17 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          v32:StringExact[VALUE(0x1008)] = Const Value(VALUE(0x1008))
          v33:StringExact = StringCopy v32
          v39:StringExact[VALUE(0x1010)] = Const Value(VALUE(0x1010))
          v40:StringExact = StringCopy v39
          PatchPoint BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_PACK)
          v44:String = ArrayPackBuffer v16, v17, fmt: v40, buf: v33
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v33
        ");
    }

    #[test]
    fn test_opt_newarray_send_pack_buffer_redefined() {
        eval(r#"
            class Array
              def pack(fmt, buffer: nil) = 5
            end
            def test(a,b)
              sum = a+b
              buf = ""
              [a,b].pack 'C', buffer: buf
              buf
            end
        "#);
        assert_contains_opcode("test", YARVINSN_opt_newarray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:6:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          v5:NilClass = Const Value(nil)
          v6:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5, v6)
        bb2():
          EntryPoint JIT(0)
          v9:BasicObject = LoadArg :self@0
          v10:BasicObject = LoadArg :a@1
          v11:BasicObject = LoadArg :b@2
          v12:NilClass = Const Value(nil)
          v13:NilClass = Const Value(nil)
          Jump bb3(v9, v10, v11, v12, v13)
        bb3(v15:BasicObject, v16:BasicObject, v17:BasicObject, v18:NilClass, v19:NilClass):
          v26:BasicObject = Send v16, :+, v17 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          v32:StringExact[VALUE(0x1008)] = Const Value(VALUE(0x1008))
          v33:StringExact = StringCopy v32
          v39:StringExact[VALUE(0x1010)] = Const Value(VALUE(0x1010))
          v40:StringExact = StringCopy v39
          SideExit PatchPoint(BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_PACK))
        ");
    }

    #[test]
    fn test_opt_newarray_send_include_p() {
        eval("
            def test(a,b)
              sum = a+b
              result = [a,b].include? b
              puts [1,2,3]
              result
            end
        ");
        assert_contains_opcode("test", YARVINSN_opt_newarray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          v5:NilClass = Const Value(nil)
          v6:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5, v6)
        bb2():
          EntryPoint JIT(0)
          v9:BasicObject = LoadArg :self@0
          v10:BasicObject = LoadArg :a@1
          v11:BasicObject = LoadArg :b@2
          v12:NilClass = Const Value(nil)
          v13:NilClass = Const Value(nil)
          Jump bb3(v9, v10, v11, v12, v13)
        bb3(v15:BasicObject, v16:BasicObject, v17:BasicObject, v18:NilClass, v19:NilClass):
          v26:BasicObject = Send v16, :+, v17 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          PatchPoint BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_INCLUDE_P)
          v36:BoolExact = ArrayInclude v16, v17 | v17
          PatchPoint NoEPEscape(test)
          v43:ArrayExact[VALUE(0x1008)] = Const Value(VALUE(0x1008))
          v44:ArrayExact = ArrayDup v43
          v46:BasicObject = Send v15, :puts, v44 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v36
        ");
    }

    #[test]
    fn test_opt_newarray_send_include_p_redefined() {
        eval("
            class Array
              alias_method :old_include?, :include?
              def include?(x)
                old_include?(x)
              end
            end

            def test(a,b)
              sum = a+b
              result = [a,b].include? b
              puts [1,2,3]
              result
            end
        ");
        assert_contains_opcode("test", YARVINSN_opt_newarray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:10:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          v5:NilClass = Const Value(nil)
          v6:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5, v6)
        bb2():
          EntryPoint JIT(0)
          v9:BasicObject = LoadArg :self@0
          v10:BasicObject = LoadArg :a@1
          v11:BasicObject = LoadArg :b@2
          v12:NilClass = Const Value(nil)
          v13:NilClass = Const Value(nil)
          Jump bb3(v9, v10, v11, v12, v13)
        bb3(v15:BasicObject, v16:BasicObject, v17:BasicObject, v18:NilClass, v19:NilClass):
          v26:BasicObject = Send v16, :+, v17 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          SideExit PatchPoint(BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_INCLUDE_P))
        ");
    }

    #[test]
    fn test_opt_duparray_send_include_p() {
        eval("
            def test(x)
              [:a, :b].include?(x)
            end
        ");
        assert_contains_opcode("test", YARVINSN_opt_duparray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :x@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          PatchPoint BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_INCLUDE_P)
          v16:BoolExact = DupArrayInclude VALUE(0x1008) | v10
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v16
        ");
    }

    #[test]
    fn test_opt_duparray_send_include_p_redefined() {
        eval("
            class Array
              alias_method :old_include?, :include?
              def include?(x)
                old_include?(x)
              end
            end
            def test(x)
              [:a, :b].include?(x)
            end
        ");
        assert_contains_opcode("test", YARVINSN_opt_duparray_send);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:9:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :x@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          SideExit PatchPoint(BOPRedefined(ARRAY_REDEFINED_OP_FLAG, BOP_INCLUDE_P))
        ");
    }

    #[test]
    fn test_opt_length() {
        eval("
            def test(a,b) = [a,b].length
        ");
        assert_contains_opcode("test", YARVINSN_opt_length);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v19:ArrayExact = NewArray v12, v13
          v22:BasicObject = Send v19, :length # SendFallbackReason: Uncategorized(opt_length)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v22
        ");
    }

    #[test]
    fn test_opt_size() {
        eval("
            def test(a,b) = [a,b].size
        ");
        assert_contains_opcode("test", YARVINSN_opt_size);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v19:ArrayExact = NewArray v12, v13
          v22:BasicObject = Send v19, :size # SendFallbackReason: Uncategorized(opt_size)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v22
        ");
    }

    #[test]
    fn test_getconstant() {
        eval("
            def test(klass)
              klass::ARGV
            end
        ");
        assert_contains_opcode("test", YARVINSN_getconstant);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :klass@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :klass@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:FalseClass = Const Value(false)
          v17:BasicObject = GetConstant v10, :ARGV, v15
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v17
        ");
    }

    #[test]
    fn test_getinstancevariable() {
        eval("
            def test = @foo
            test
        ");
        assert_contains_opcode("test", YARVINSN_getinstancevariable);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:HeapBasicObject = GuardType v6, HeapBasicObject
          v11:CShape = LoadField v10, :shape_id@0x1000
          v12:CShape[0x1001] = GuardBitEquals v11, CShape(0x1001) recompile
          v13:NilClass = Const Value(nil)
          CheckInterrupts
          Return v13
        ");
    }

    #[test]
    fn test_setinstancevariable() {
        eval("
            def test = @foo = 1
            test
        ");
        assert_contains_opcode("test", YARVINSN_setinstancevariable);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:Fixnum[1] = Const Value(1)
          v13:HeapBasicObject = GuardType v6, HeapBasicObject
          v14:CShape = LoadField v13, :shape_id@0x1000
          v15:CShape[0x1001] = GuardBitEquals v14, CShape(0x1001) recompile
          StoreField v13, :@foo@0x1002, v10
          WriteBarrier v13, v10
          v18:CShape[0x1003] = Const CShape(0x1003)
          StoreField v13, :shape_id@0x1000, v18
          v20:HeapBasicObject = RefineType v6, HeapBasicObject
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_set_ivar_rescue_frozen() {
        let result = eval("
            class Foo
              attr_accessor :bar
              def initialize
                @bar = 1
                freeze
              end
            end

            def test(foo)
              begin
                foo.bar = 2
              rescue FrozenError
              end
            end

            foo = Foo.new
            test(foo)
            test(foo)

            foo.bar
        ");
        assert_eq!(VALUE::fixnum_from_usize(1), result);
    }

    #[test]
    fn test_getclassvariable() {
        eval("
            class Foo
              def self.test = @@foo
            end
        ");
        let iseq = crate::cruby::with_rubyvm(|| get_method_iseq("Foo", "test"));
        assert!(iseq_contains_opcode(iseq, YARVINSN_getclassvariable), "iseq Foo.test does not contain getclassvariable");
        let function = iseq_to_hir(iseq).unwrap();
        assert_snapshot!(hir_string_function(&function), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:BasicObject = GetClassVar :@@foo
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_setclassvariable() {
        eval("
            class Foo
              def self.test = @@foo = 42
            end
        ");
        let iseq = crate::cruby::with_rubyvm(|| get_method_iseq("Foo", "test"));
        assert!(iseq_contains_opcode(iseq, YARVINSN_setclassvariable), "iseq Foo.test does not contain setclassvariable");
        let function = iseq_to_hir(iseq).unwrap();
        assert_snapshot!(hir_string_function(&function), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:Fixnum[42] = Const Value(42)
          SetClassVar :@@foo, v10
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_setglobal() {
        eval("
            def test = $foo = 1
            test
        ");
        assert_contains_opcode("test", YARVINSN_setglobal);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:Fixnum[1] = Const Value(1)
          SetGlobal :$foo, v10
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_getglobal() {
        eval("
            def test = $foo
            test
        ");
        assert_contains_opcode("test", YARVINSN_getglobal);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:BasicObject = GetGlobal :$foo
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_getblockparam() {
        eval("
            def test(&block) = block
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :block@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :block@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:CPtr = GetEP 0
          v16:CUInt64 = LoadField v15, :VM_ENV_DATA_INDEX_FLAGS@0x1001
          v17:CBool = IsBlockParamModified v16
          CondBranch v17, bb4(), bb5()
        bb4():
          v19:BasicObject = LoadField v15, :block@0x1002
          Jump bb6(v19)
        bb5():
          v21:BasicObject = GetBlockParam :block, l0, EP@3
          Jump bb6(v21)
        bb6(v14:BasicObject):
          CheckInterrupts
          Return v14
        ");
    }

    #[test]
    fn test_getblockparamproxy() {
        eval("
            def test(&block) = tap(&block)
        ");
        assert_contains_opcode("test", YARVINSN_getblockparamproxy);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :block@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :block@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v17:CPtr = GetEP 0
          v18:CUInt64 = LoadField v17, :VM_ENV_DATA_INDEX_FLAGS@0x1001
          v19:CBool = IsBlockParamModified v18
          CondBranch v19, bb4(), bb5()
        bb4():
          v21:BasicObject = LoadField v17, :block@0x1002
          Jump bb6(v21, v21)
        bb5():
          v23:CInt64 = LoadField v17, :VM_ENV_DATA_INDEX_SPECVAL@0x1003
          v24:CInt64[1] = Const CInt64(1)
          v25:CInt64 = IntAnd v23, v24
          v26:CBool = IsBitEqual v25, v24
          CondBranch v26, bb7(), bb8()
        bb7():
          v28:ObjectSubclass[BlockParamProxy] = Const Value(VALUE(0x1008))
          Jump bb6(v28, v10)
        bb8():
          v30:CInt64[0] = Const CInt64(0)
          v31:CBool = IsBitEqual v23, v30
          CondBranch v31, bb9(), bb10()
        bb9():
          v33:NilClass = Const Value(nil)
          Jump bb6(v33, v10)
        bb10():
          v35:CInt64[255] = Const CInt64(255)
          v36:CInt64 = IntAnd v23, v35
          v37:CInt64[12] = Const CInt64(12)
          v38:CBool = IsBitEqual v36, v37
          CondBranch v38, bb11(), bb12()
        bb12():
          v40:CUInt64 = LoadField v23, :RBASIC_FLAGS@0x1001
          v41:CUInt64[31] = Const CUInt64(31)
          v42:CInt64 = IntAnd v40, v41
          v43:CUInt64[20] = Const CUInt64(20)
          v44:CBool = IsBitEqual v42, v43
          CondBranch v44, bb11(), bb13()
        bb11():
          v46:BasicObject = SymToProc :block, l0, EP@3
          Jump bb6(v46, v46)
        bb13():
          v48:BasicObject = LoadField v17, :VM_ENV_DATA_INDEX_SPECVAL@0x1003
          Jump bb6(v48, v10)
        bb6(v15:BasicObject, v16:BasicObject):
          v51:BasicObject = Send v9, &block, :tap, v15 # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v51
        ");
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
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:4:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :block@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :block@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v14:Fixnum[0] = Const Value(0)
          v18:CPtr = GetEP 0
          v19:CUInt64 = LoadField v18, :VM_ENV_DATA_INDEX_FLAGS@0x1001
          v20:CBool = IsBlockParamModified v19
          CondBranch v20, bb4(), bb5()
        bb4():
          v22:BasicObject = LoadField v18, :block@0x1002
          Jump bb6(v22, v22)
        bb5():
          v24:CInt64 = LoadField v18, :VM_ENV_DATA_INDEX_SPECVAL@0x1003
          v25:CInt64[1] = Const CInt64(1)
          v26:CInt64 = IntAnd v24, v25
          v27:CBool = IsBitEqual v26, v25
          CondBranch v27, bb7(), bb8()
        bb7():
          v29:ObjectSubclass[BlockParamProxy] = Const Value(VALUE(0x1008))
          Jump bb6(v29, v10)
        bb8():
          v31:CInt64[0] = Const CInt64(0)
          v32:CBool = IsBitEqual v24, v31
          CondBranch v32, bb9(), bb10()
        bb9():
          v34:NilClass = Const Value(nil)
          Jump bb6(v34, v10)
        bb10():
          v36:CInt64[255] = Const CInt64(255)
          v37:CInt64 = IntAnd v24, v36
          v38:CInt64[12] = Const CInt64(12)
          v39:CBool = IsBitEqual v37, v38
          CondBranch v39, bb11(), bb12()
        bb12():
          v41:CUInt64 = LoadField v24, :RBASIC_FLAGS@0x1001
          v42:CUInt64[31] = Const CUInt64(31)
          v43:CInt64 = IntAnd v41, v42
          v44:CUInt64[20] = Const CUInt64(20)
          v45:CBool = IsBitEqual v43, v44
          CondBranch v45, bb11(), bb13()
        bb11():
          v47:BasicObject = SymToProc :block, l0, EP@3
          Jump bb6(v47, v47)
        bb13():
          v49:BasicObject = LoadField v18, :VM_ENV_DATA_INDEX_SPECVAL@0x1003
          Jump bb6(v49, v10)
        bb6(v16:BasicObject, v17:BasicObject):
          v52:BasicObject = Send v14, &block, :then, v16 # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v52
        ");
    }

    #[test]
    fn test_getblockparamproxy_modified() {
        eval("
            def test(&block)
              b = block
              tap(&block)
            end
        ");
        assert_contains_opcode("test", YARVINSN_getblockparamproxy);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :block@0x1000
          v4:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :block@1
          v9:NilClass = Const Value(nil)
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:NilClass):
          v18:CPtr = GetEP 0
          v19:CUInt64 = LoadField v18, :VM_ENV_DATA_INDEX_FLAGS@0x1001
          v20:CBool = IsBlockParamModified v19
          CondBranch v20, bb4(), bb5()
        bb4():
          v22:BasicObject = LoadField v18, :block@0x1002
          Jump bb6(v22)
        bb5():
          v24:BasicObject = GetBlockParam :block, l0, EP@4
          Jump bb6(v24)
        bb6(v17:BasicObject):
          v32:CPtr = GetEP 0
          v33:CUInt64 = LoadField v32, :VM_ENV_DATA_INDEX_FLAGS@0x1001
          v34:CBool = IsBlockParamModified v33
          CondBranch v34, bb7(), bb8()
        bb7():
          v36:BasicObject = LoadField v32, :block@0x1002
          Jump bb9(v36, v36)
        bb8():
          v38:CInt64 = LoadField v32, :VM_ENV_DATA_INDEX_SPECVAL@0x1003
          v39:CInt64[1] = Const CInt64(1)
          v40:CInt64 = IntAnd v38, v39
          v41:CBool = IsBitEqual v40, v39
          CondBranch v41, bb10(), bb11()
        bb10():
          v43:ObjectSubclass[BlockParamProxy] = Const Value(VALUE(0x1008))
          Jump bb9(v43, v17)
        bb11():
          v45:CInt64[0] = Const CInt64(0)
          v46:CBool = IsBitEqual v38, v45
          CondBranch v46, bb12(), bb13()
        bb12():
          v48:NilClass = Const Value(nil)
          Jump bb9(v48, v17)
        bb13():
          v50:CInt64[255] = Const CInt64(255)
          v51:CInt64 = IntAnd v38, v50
          v52:CInt64[12] = Const CInt64(12)
          v53:CBool = IsBitEqual v51, v52
          CondBranch v53, bb14(), bb15()
        bb15():
          v55:CUInt64 = LoadField v38, :RBASIC_FLAGS@0x1001
          v56:CUInt64[31] = Const CUInt64(31)
          v57:CInt64 = IntAnd v55, v56
          v58:CUInt64[20] = Const CUInt64(20)
          v59:CBool = IsBitEqual v57, v58
          CondBranch v59, bb14(), bb16()
        bb14():
          v61:BasicObject = SymToProc :block, l0, EP@4
          Jump bb9(v61, v61)
        bb16():
          v63:BasicObject = LoadField v32, :VM_ENV_DATA_INDEX_SPECVAL@0x1003
          Jump bb9(v63, v17)
        bb9(v30:BasicObject, v31:BasicObject):
          v66:BasicObject = Send v11, &block, :tap, v30 # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v66
        ");
    }

    #[test]
    fn test_getblockparamproxy_modified_nested_block() {
        eval("
            def test(&block)
              proc do
                b = block
                tap(&block)
              end
            end
        ");
        assert_snapshot!(hir_string_proc("test"), @"
        fn block in test@<compiled>:4:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:NilClass = Const Value(nil)
          Jump bb3(v1, v2)
        bb2():
          EntryPoint JIT(0)
          v5:BasicObject = LoadArg :self@0
          v6:NilClass = Const Value(nil)
          Jump bb3(v5, v6)
        bb3(v8:BasicObject, v9:NilClass):
          v14:CPtr = GetEP 1
          v15:CUInt64 = LoadField v14, :VM_ENV_DATA_INDEX_FLAGS@0x1000
          v16:CBool = IsBlockParamModified v15
          CondBranch v16, bb4(), bb5()
        bb4():
          v18:BasicObject = LoadField v14, :block@0x1001
          Jump bb6(v18)
        bb5():
          v20:BasicObject = GetBlockParam :block, l1, EP@3
          Jump bb6(v20)
        bb6(v13:BasicObject):
          v27:CPtr = GetEP 1
          v28:CUInt64 = LoadField v27, :VM_ENV_DATA_INDEX_FLAGS@0x1000
          v29:CBool = IsBlockParamModified v28
          CondBranch v29, bb7(), bb8()
        bb7():
          v31:BasicObject = LoadField v27, :block@0x1001
          Jump bb9(v31)
        bb8():
          v33:CInt64 = LoadField v27, :VM_ENV_DATA_INDEX_SPECVAL@0x1002
          v34:CInt64[1] = Const CInt64(1)
          v35:CInt64 = IntAnd v33, v34
          v36:CBool = IsBitEqual v35, v34
          CondBranch v36, bb10(), bb11()
        bb10():
          v38:ObjectSubclass[BlockParamProxy] = Const Value(VALUE(0x1008))
          Jump bb9(v38)
        bb11():
          v40:CInt64[0] = Const CInt64(0)
          v41:CBool = IsBitEqual v33, v40
          CondBranch v41, bb12(), bb13()
        bb12():
          v43:NilClass = Const Value(nil)
          Jump bb9(v43)
        bb13():
          v45:CInt64[255] = Const CInt64(255)
          v46:CInt64 = IntAnd v33, v45
          v47:CInt64[12] = Const CInt64(12)
          v48:CBool = IsBitEqual v46, v47
          CondBranch v48, bb14(), bb15()
        bb15():
          v50:CUInt64 = LoadField v33, :RBASIC_FLAGS@0x1000
          v51:CUInt64[31] = Const CUInt64(31)
          v52:CInt64 = IntAnd v50, v51
          v53:CUInt64[20] = Const CUInt64(20)
          v54:CBool = IsBitEqual v52, v53
          CondBranch v54, bb14(), bb16()
        bb14():
          v56:BasicObject = SymToProc :block, l1, EP@3
          Jump bb9(v56)
        bb16():
          v58:BasicObject = LoadField v27, :VM_ENV_DATA_INDEX_SPECVAL@0x1002
          Jump bb9(v58)
        bb9(v26:BasicObject):
          v61:BasicObject = Send v8, &block, :tap, v26 # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(block in test)
          CheckInterrupts
          Return v61
        ");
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
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :block@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :block@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v14:Fixnum[0] = Const Value(0)
          v18:CPtr = GetEP 0
          v19:CUInt64 = LoadField v18, :VM_ENV_DATA_INDEX_FLAGS@0x1001
          v20:CBool = IsBlockParamModified v19
          CondBranch v20, bb4(), bb5()
        bb4():
          v22:BasicObject = LoadField v18, :block@0x1002
          Jump bb6(v22, v22)
        bb5():
          v24:CInt64 = LoadField v18, :VM_ENV_DATA_INDEX_SPECVAL@0x1003
          v25:CInt64[1] = Const CInt64(1)
          v26:CInt64 = IntAnd v24, v25
          v27:CBool = IsBitEqual v26, v25
          CondBranch v27, bb7(), bb8()
        bb7():
          v29:ObjectSubclass[BlockParamProxy] = Const Value(VALUE(0x1008))
          Jump bb6(v29, v10)
        bb8():
          v31:CInt64[0] = Const CInt64(0)
          v32:CBool = IsBitEqual v24, v31
          CondBranch v32, bb9(), bb10()
        bb9():
          v34:NilClass = Const Value(nil)
          Jump bb6(v34, v10)
        bb10():
          v36:CInt64[255] = Const CInt64(255)
          v37:CInt64 = IntAnd v24, v36
          v38:CInt64[12] = Const CInt64(12)
          v39:CBool = IsBitEqual v37, v38
          CondBranch v39, bb11(), bb12()
        bb12():
          v41:CUInt64 = LoadField v24, :RBASIC_FLAGS@0x1001
          v42:CUInt64[31] = Const CUInt64(31)
          v43:CInt64 = IntAnd v41, v42
          v44:CUInt64[20] = Const CUInt64(20)
          v45:CBool = IsBitEqual v43, v44
          CondBranch v45, bb11(), bb13()
        bb11():
          v47:BasicObject = SymToProc :block, l0, EP@3
          Jump bb6(v47, v47)
        bb13():
          v49:BasicObject = LoadField v18, :VM_ENV_DATA_INDEX_SPECVAL@0x1003
          Jump bb6(v49, v10)
        bb6(v16:BasicObject, v17:BasicObject):
          v52:BasicObject = Send v14, &block, :then, v16 # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v52
        ");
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
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:4:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :block@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :block@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v14:Fixnum[0] = Const Value(0)
          v18:CPtr = GetEP 0
          v19:CUInt64 = LoadField v18, :VM_ENV_DATA_INDEX_FLAGS@0x1001
          v20:CBool = IsBlockParamModified v19
          CondBranch v20, bb4(), bb5()
        bb4():
          v22:BasicObject = LoadField v18, :block@0x1002
          Jump bb6(v22, v22)
        bb5():
          v24:CInt64 = LoadField v18, :VM_ENV_DATA_INDEX_SPECVAL@0x1003
          v25:CInt64[1] = Const CInt64(1)
          v26:CInt64 = IntAnd v24, v25
          v27:CBool = IsBitEqual v26, v25
          CondBranch v27, bb7(), bb8()
        bb7():
          v29:ObjectSubclass[BlockParamProxy] = Const Value(VALUE(0x1008))
          Jump bb6(v29, v10)
        bb8():
          v31:CInt64[0] = Const CInt64(0)
          v32:CBool = IsBitEqual v24, v31
          CondBranch v32, bb9(), bb10()
        bb9():
          v34:NilClass = Const Value(nil)
          Jump bb6(v34, v10)
        bb10():
          v36:CInt64[255] = Const CInt64(255)
          v37:CInt64 = IntAnd v24, v36
          v38:CInt64[12] = Const CInt64(12)
          v39:CBool = IsBitEqual v37, v38
          CondBranch v39, bb11(), bb12()
        bb12():
          v41:CUInt64 = LoadField v24, :RBASIC_FLAGS@0x1001
          v42:CUInt64[31] = Const CUInt64(31)
          v43:CInt64 = IntAnd v41, v42
          v44:CUInt64[20] = Const CUInt64(20)
          v45:CBool = IsBitEqual v43, v44
          CondBranch v45, bb11(), bb13()
        bb11():
          v47:BasicObject = SymToProc :block, l0, EP@3
          Jump bb6(v47, v47)
        bb13():
          v49:BasicObject = LoadField v18, :VM_ENV_DATA_INDEX_SPECVAL@0x1003
          Jump bb6(v49, v10)
        bb6(v16:BasicObject, v17:BasicObject):
          v52:BasicObject = Send v14, &block, :then, v16 # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v52
        ");
    }

    #[test]
    fn test_getblockparam_nested_block() {
        eval("
            def test(&block)
              proc do
                block
              end
            end
        ");
        assert_snapshot!(hir_string_proc("test"), @"
        fn block in test@<compiled>:4:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v11:CPtr = GetEP 1
          v12:CUInt64 = LoadField v11, :VM_ENV_DATA_INDEX_FLAGS@0x1000
          v13:CBool = IsBlockParamModified v12
          CondBranch v13, bb4(), bb5()
        bb4():
          v15:BasicObject = LoadField v11, :block@0x1001
          Jump bb6(v15)
        bb5():
          v17:BasicObject = GetBlockParam :block, l1, EP@3
          Jump bb6(v17)
        bb6(v10:BasicObject):
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_setblockparam() {
        eval("
            def test(&block)
              block = nil
            end
        ");
        assert_contains_opcode("test", YARVINSN_setblockparam);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :block@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :block@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v14:NilClass = Const Value(nil)
          SetLocal :block, l0, EP@3, v14
          v18:CPtr = GetEP 0
          v19:CInt64 = LoadField v18, :VM_ENV_DATA_INDEX_FLAGS@0x1001
          v20:CInt64[512] = Const CInt64(512)
          v21:CInt64 = IntOr v19, v20
          StoreField v18, :VM_ENV_DATA_INDEX_FLAGS@0x1001, v21
          CheckInterrupts
          Return v14
        ");
    }

    #[test]
    fn test_setblockparam_nested_block() {
        eval("
            def test(&block)
              proc do
                block = nil
              end
            end
        ");
        assert_snapshot!(hir_string_proc("test"), @"
        fn block in test@<compiled>:4:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:NilClass = Const Value(nil)
          SetLocal :block, l1, EP@3, v10
          v14:CPtr = GetEP 1
          v15:CInt64 = LoadField v14, :VM_ENV_DATA_INDEX_FLAGS@0x1000
          v16:CInt64[512] = Const CInt64(512)
          v17:CInt64 = IntOr v15, v16
          StoreField v14, :VM_ENV_DATA_INDEX_FLAGS@0x1000, v17
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_splatkw_emits_nil_check_and_hash_guard() {
        eval("
            def foo(**kw, &b) = kw
            def test(**kw, &b) = foo(**kw, &b)
        ");
        assert_contains_opcode("test", YARVINSN_splatkw);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :kw@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :kw@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v21:CPtr = GetEP 0
          v22:CUInt64 = LoadField v21, :VM_ENV_DATA_INDEX_FLAGS@0x1002
          v23:CBool = IsBlockParamModified v22
          CondBranch v23, bb4(), bb5()
        bb4():
          v25:BasicObject = LoadField v21, :b@0x1003
          Jump bb6(v25, v25)
        bb5():
          v27:CInt64 = LoadField v21, :VM_ENV_DATA_INDEX_SPECVAL@0x1004
          v28:CInt64[1] = Const CInt64(1)
          v29:CInt64 = IntAnd v27, v28
          v30:CBool = IsBitEqual v29, v28
          CondBranch v30, bb7(), bb8()
        bb7():
          v32:ObjectSubclass[BlockParamProxy] = Const Value(VALUE(0x1008))
          Jump bb6(v32, v13)
        bb8():
          v34:CInt64[0] = Const CInt64(0)
          v35:CBool = IsBitEqual v27, v34
          CondBranch v35, bb9(), bb10()
        bb9():
          v37:NilClass = Const Value(nil)
          Jump bb6(v37, v13)
        bb10():
          v39:CInt64[255] = Const CInt64(255)
          v40:CInt64 = IntAnd v27, v39
          v41:CInt64[12] = Const CInt64(12)
          v42:CBool = IsBitEqual v40, v41
          CondBranch v42, bb11(), bb12()
        bb12():
          v44:CUInt64 = LoadField v27, :RBASIC_FLAGS@0x1002
          v45:CUInt64[31] = Const CUInt64(31)
          v46:CInt64 = IntAnd v44, v45
          v47:CUInt64[20] = Const CUInt64(20)
          v48:CBool = IsBitEqual v46, v47
          CondBranch v48, bb11(), bb13()
        bb11():
          v50:BasicObject = SymToProc :b, l0, EP@3
          Jump bb6(v50, v50)
        bb13():
          v52:BasicObject = LoadField v21, :VM_ENV_DATA_INDEX_SPECVAL@0x1004
          Jump bb6(v52, v13)
        bb6(v19:BasicObject, v20:BasicObject):
          CondBranchHasType v12, NilClass, bb14(), bb15()
        bb14():
          v57:NilClass = RefineType v12, NilClass
          Jump bb16(v57)
        bb15():
          v59:Hash = GuardType v12, Hash
          Jump bb16(v59)
        bb16(v55:NilClass|Hash):
          PatchPoint NoEPEscape(test)
          v64:BasicObject = Send v11, &block, :foo, v55, v19 # SendFallbackReason: Uncategorized(send)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v64
        ");
    }

    #[test]
    fn test_splatarray_mut() {
        eval("
            def test(a) = [*a]
        ");
        assert_contains_opcode("test", YARVINSN_splatarray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:ArrayExact = ToNewArray v10
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v15
        ");
    }

    #[test]
    fn test_concattoarray() {
        eval("
            def test(a) = [1, *a]
        ");
        assert_contains_opcode("test", YARVINSN_concattoarray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v14:Fixnum[1] = Const Value(1)
          v16:ArrayExact = NewArray v14
          v19:ArrayExact = ToArray v10
          ArrayExtend v16, v19
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v16
        ");
    }

    #[test]
    fn test_pushtoarray_one_element() {
        eval("
            def test(a) = [*a, 1]
        ");
        assert_contains_opcode("test", YARVINSN_pushtoarray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:ArrayExact = ToNewArray v10
          PatchPoint NoEPEscape(test)
          v19:Fixnum[1] = Const Value(1)
          v21:CUInt64 = LoadField v15, :RBASIC_FLAGS@0x1001
          v22:CUInt64 = GuardNoBitsSet v21, RUBY_FL_FREEZE=CUInt64(2048)
          ArrayPush v15, v19
          CheckInterrupts
          Return v15
        ");
    }

    #[test]
    fn test_pushtoarray_multiple_elements() {
        eval("
            def test(a) = [*a, 1, 2, 3]
        ");
        assert_contains_opcode("test", YARVINSN_pushtoarray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :a@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:ArrayExact = ToNewArray v10
          PatchPoint NoEPEscape(test)
          v19:Fixnum[1] = Const Value(1)
          v21:Fixnum[2] = Const Value(2)
          v23:Fixnum[3] = Const Value(3)
          v25:CUInt64 = LoadField v15, :RBASIC_FLAGS@0x1001
          v26:CUInt64 = GuardNoBitsSet v25, RUBY_FL_FREEZE=CUInt64(2048)
          ArrayPush v15, v19
          ArrayPush v15, v21
          ArrayPush v15, v23
          CheckInterrupts
          Return v15
        ");
    }

    #[test]
    fn test_aset() {
        eval("
            def test(a, b) = a[b] = 1
        ");
        assert_contains_opcode("test", YARVINSN_opt_aset);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v17:NilClass = Const Value(nil)
          v21:Fixnum[1] = Const Value(1)
          v25:BasicObject = Send v12, :[]=, v13, v21 # SendFallbackReason: Uncategorized(opt_aset)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v21
        ");
    }

    #[test]
    fn test_aref() {
        eval("
            def test(a, b) = a[b]
        ");
        assert_contains_opcode("test", YARVINSN_opt_aref);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :a@0x1000
          v4:BasicObject = LoadField v2, :b@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :a@1
          v9:BasicObject = LoadArg :b@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :[], v13 # SendFallbackReason: Uncategorized(opt_aref)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn opt_empty_p() {
        eval("
            def test(x) = x.empty?
        ");
        assert_contains_opcode("test", YARVINSN_opt_empty_p);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :x@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v16:BasicObject = Send v10, :empty? # SendFallbackReason: Uncategorized(opt_empty_p)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v16
        ");
    }

    #[test]
    fn opt_succ() {
        eval("
            def test(x) = x.succ
        ");
        assert_contains_opcode("test", YARVINSN_opt_succ);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :x@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v16:BasicObject = Send v10, :succ # SendFallbackReason: Uncategorized(opt_succ)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v16
        ");
    }

    #[test]
    fn opt_and() {
        eval("
            def test(x, y) = x & y
        ");
        assert_contains_opcode("test", YARVINSN_opt_and);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          v4:BasicObject = LoadField v2, :y@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :x@1
          v9:BasicObject = LoadArg :y@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :&, v13 # SendFallbackReason: Uncategorized(opt_and)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn opt_or() {
        eval("
            def test(x, y) = x | y
        ");
        assert_contains_opcode("test", YARVINSN_opt_or);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          v4:BasicObject = LoadField v2, :y@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :x@1
          v9:BasicObject = LoadArg :y@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :|, v13 # SendFallbackReason: Uncategorized(opt_or)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    fn opt_not() {
        eval("
            def test(x) = !x
        ");
        assert_contains_opcode("test", YARVINSN_opt_not);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :x@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v16:BasicObject = Send v10, :! # SendFallbackReason: Uncategorized(opt_not)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v16
        ");
    }

    #[test]
    fn opt_regexpmatch2() {
        eval("
            def test(regexp, matchee) = regexp =~ matchee
        ");
        assert_contains_opcode("test", YARVINSN_opt_regexpmatch2);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :regexp@0x1000
          v4:BasicObject = LoadField v2, :matchee@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :regexp@1
          v9:BasicObject = LoadArg :matchee@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v20:BasicObject = Send v12, :=~, v13 # SendFallbackReason: Uncategorized(opt_regexpmatch2)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v20
        ");
    }

    #[test]
    // Tests for ConstBase requires either constant or class definition, both
    // of which can't be performed inside a method.
    fn test_putspecialobject_vm_core_and_cbase() {
        eval("
            def test
              alias aliased __callee__
            end
        ");
        assert_contains_opcode("test", YARVINSN_putspecialobject);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:ClassSubclass[VMFrozenCore] = Const Value(VALUE(0x1000))
          v12:BasicObject = PutSpecialObject CBase
          v14:StaticSymbol[:aliased] = Const Value(VALUE(0x1008))
          v16:StaticSymbol[:__callee__] = Const Value(VALUE(0x1010))
          v18:BasicObject = Send v10, :core#set_method_alias, v12, v14, v16 # SendFallbackReason: Uncategorized(opt_send_without_block)
          CheckInterrupts
          Return v18
        ");
    }

    #[test]
    fn opt_reverse() {
        eval("
            def reverse_odd
              a, b, c = @a, @b, @c
              [a, b, c]
            end

            def reverse_even
              a, b, c, d = @a, @b, @c, @d
              [a, b, c, d]
            end
        ");
        assert_contains_opcode("reverse_odd", YARVINSN_opt_reverse);
        assert_contains_opcode("reverse_even", YARVINSN_opt_reverse);
        assert_snapshot!(hir_strings!("reverse_odd", "reverse_even"), @"
        fn reverse_odd@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:NilClass = Const Value(nil)
          v3:NilClass = Const Value(nil)
          v4:NilClass = Const Value(nil)
          Jump bb3(v1, v2, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:NilClass = Const Value(nil)
          v9:NilClass = Const Value(nil)
          v10:NilClass = Const Value(nil)
          Jump bb3(v7, v8, v9, v10)
        bb3(v12:BasicObject, v13:NilClass, v14:NilClass, v15:NilClass):
          v19:HeapBasicObject = GuardType v12, HeapBasicObject
          SideExit NoProfileGetIvar recompile

        fn reverse_even@<compiled>:8:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:NilClass = Const Value(nil)
          v3:NilClass = Const Value(nil)
          v4:NilClass = Const Value(nil)
          v5:NilClass = Const Value(nil)
          Jump bb3(v1, v2, v3, v4, v5)
        bb2():
          EntryPoint JIT(0)
          v8:BasicObject = LoadArg :self@0
          v9:NilClass = Const Value(nil)
          v10:NilClass = Const Value(nil)
          v11:NilClass = Const Value(nil)
          v12:NilClass = Const Value(nil)
          Jump bb3(v8, v9, v10, v11, v12)
        bb3(v14:BasicObject, v15:NilClass, v16:NilClass, v17:NilClass, v18:NilClass):
          v22:HeapBasicObject = GuardType v14, HeapBasicObject
          SideExit NoProfileGetIvar recompile
        ");
    }

    #[test]
    fn test_branchnil() {
        eval("
        def test(x) = x&.itself
        ");
        assert_contains_opcode("test", YARVINSN_branchnil);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :x@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v16:NilClass = Const Value(nil)
          CondBranchHasType v10, NilClass, bb4(v9, v16, v16), bb5()
        bb5():
          v18:NotNil = RefineType v10, NotNil
          v20:BasicObject = Send v18, :itself # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          Jump bb4(v9, v18, v20)
        bb4(v24:BasicObject, v25:BasicObject, v26:BasicObject):
          CheckInterrupts
          Return v26
        ");
    }

    #[test]
    fn test_infer_nilability_from_branchif() {
        eval("
        def test(x)
          if x
            x&.itself
          else
            4
          end
        end
        ");
        assert_contains_opcode("test", YARVINSN_branchnil);
        // Note that IsNil has as its operand a value that we know statically *cannot* be nil
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :x@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:Falsy = RefineType v10, Falsy
          CondBranchTest v10, bb6(), bb4(v9, v15)
        bb6():
          v17:Truthy = RefineType v10, Truthy
          v22:NilClass = Const Value(nil)
          CondBranchHasType v17, NilClass, bb5(v9, v22, v22), bb7()
        bb7():
          v24:Truthy = RefineType v17, NotNil
          v26:BasicObject = Send v24, :itself # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v26
        bb4(v33:BasicObject, v34:Falsy):
          v38:Fixnum[4] = Const Value(4)
          Jump bb5(v33, v34, v38)
        bb5(v40:BasicObject, v41:Falsy, v42:Fixnum[4]):
          CheckInterrupts
          Return v42
        ");
    }

    #[test]
    fn test_infer_truthiness_from_branch() {
        eval("
        def test(x)
          if x
            if x
              if x
                3
              else
                4
              end
            else
              5
            end
          else
            6
          end
        end
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :x@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v15:Falsy = RefineType v10, Falsy
          CondBranchTest v10, bb7(), bb6(v9, v15)
        bb7():
          v17:Truthy = RefineType v10, Truthy
          v21 = RefineType v17, Falsy
          CondBranchTest v17, bb8(), bb5(v9, v21)
        bb8():
          v23:Truthy = RefineType v17, Truthy
          v27 = RefineType v23, Falsy
          CondBranchTest v23, bb9(), bb4(v9, v27)
        bb9():
          v29:Truthy = RefineType v23, Truthy
          v32:Fixnum[3] = Const Value(3)
          CheckInterrupts
          Return v32
        bb4(v57, v58):
          v62 = Const Value(4)
          CheckInterrupts
          Return v62
        bb5(v47, v48):
          v52 = Const Value(5)
          CheckInterrupts
          Return v52
        bb6(v37:BasicObject, v38:Falsy):
          v42:Fixnum[6] = Const Value(6)
          CheckInterrupts
          Return v42
        ");
    }

    #[test]
    fn test_invokebuiltin_delegate_annotated_float() {
        assert_contains_opcode("Float", YARVINSN_opt_invokebuiltin_delegate_leave);
        assert_snapshot!(hir_string("Float"), @"
        fn Float@<internal:kernel>:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :arg@0x1000
          v4:BasicObject = LoadField v2, :exception@0x1001
          v5:BasicObject = LoadField v2, :<empty>@0x1002
          Jump bb3(v1, v3, v4, v5)
        bb2():
          EntryPoint JIT(0)
          v8:BasicObject = LoadArg :self@0
          v9:BasicObject = LoadArg :arg@1
          v10:BasicObject = LoadArg :exception@2
          v11:BasicObject = LoadArg :<empty>@3
          Jump bb3(v8, v9, v10, v11)
        bb3(v13:BasicObject, v14:BasicObject, v15:BasicObject, v16:BasicObject):
          v20:CPtr = LoadSP
          StoreField v20, :arg@0x1000, v14
          StoreField v20, :exception@0x1001, v15
          StoreField v20, :<empty>@0x1002, v16
          v25:NilClass|Float = InvokeBuiltin rb_f_float, v13, v14, v15
          PatchPoint NoEPEscape(Float)
          Jump bb4(v13, v14, v15, v16, v25)
        bb4(v29:BasicObject, v30:BasicObject, v31:BasicObject, v32:BasicObject, v33:NilClass|Float):
          CheckInterrupts
          Return v33
        ");
    }

    #[test]
    fn test_invokebuiltin_delegate_annotated_integer() {
        assert_contains_opcode("Integer", YARVINSN_opt_invokebuiltin_delegate_leave);
        assert_snapshot!(hir_string("Integer"), @"
        fn Integer@<internal:kernel>:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :arg@0x1000
          v4:BasicObject = LoadField v2, :base@0x1001
          v5:BasicObject = LoadField v2, :exception@0x1002
          v6:BasicObject = LoadField v2, :<empty>@0x1003
          v7:CPtr = LoadPC
          v8:CPtr[CPtr(0x1004)] = Const CPtr(0x1004)
          v9:CBool = IsBitEqual v7, v8
          CondBranch v9, bb3(v1, v3, v4, v5, v6), bb7()
        bb7():
          Jump bb5(v1, v3, v4, v5, v6)
        bb2():
          EntryPoint JIT(0)
          v13:BasicObject = LoadArg :self@0
          v14:BasicObject = LoadArg :arg@1
          v15:NilClass = Const Value(nil)
          v16:BasicObject = LoadArg :exception@2
          v17:BasicObject = LoadArg :<empty>@3
          Jump bb3(v13, v14, v15, v16, v17)
        bb3(v26:BasicObject, v27:BasicObject, v28:BasicObject, v29:BasicObject, v30:BasicObject):
          v33:Fixnum[0] = Const Value(0)
          Jump bb5(v26, v27, v33, v29, v30)
        bb4():
          EntryPoint JIT(1)
          v20:BasicObject = LoadArg :self@0
          v21:BasicObject = LoadArg :arg@1
          v22:BasicObject = LoadArg :base@2
          v23:BasicObject = LoadArg :exception@3
          v24:BasicObject = LoadArg :<empty>@4
          Jump bb5(v20, v21, v22, v23, v24)
        bb5(v36:BasicObject, v37:BasicObject, v38:BasicObject, v39:BasicObject, v40:BasicObject):
          v44:CPtr = LoadSP
          StoreField v44, :arg@0x1000, v37
          StoreField v44, :base@0x1001, v38
          StoreField v44, :exception@0x1002, v39
          StoreField v44, :<empty>@0x1003, v40
          v50:NilClass|Integer = InvokeBuiltin rb_f_integer, v36, v37, v38, v39
          PatchPoint NoEPEscape(Integer)
          Jump bb6(v36, v37, v38, v39, v40, v50)
        bb6(v54:BasicObject, v55:BasicObject, v56:BasicObject, v57:BasicObject, v58:BasicObject, v59:NilClass|Integer):
          CheckInterrupts
          Return v59
        ");
    }

    #[test]
    fn test_invokebuiltin_cexpr_annotated() {
        assert_contains_opcode("class", YARVINSN_opt_invokebuiltin_delegate_leave);
        assert_snapshot!(hir_string("class"), @"
        fn class@<internal:kernel>:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:Class = InvokeBuiltin leaf <inline_expr>, v6
          Jump bb4(v6, v10)
        bb4(v12:BasicObject, v13:Class):
          CheckInterrupts
          Return v13
        ");
    }

    #[test]
    fn test_invokebuiltin_delegate_with_args() {
        // Using an unannotated builtin to test InvokeBuiltin generation
        let iseq = crate::cruby::with_rubyvm(|| get_method_iseq("Dir", "open"));
        assert!(iseq_contains_opcode(iseq, YARVINSN_opt_invokebuiltin_delegate), "iseq Dir.open does not contain invokebuiltin");
        let function = iseq_to_hir(iseq).unwrap();
        assert_snapshot!(hir_string_function(&function), @"
        fn open@<internal:dir>:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :name@0x1000
          v4:BasicObject = LoadField v2, :encoding@0x1001
          v5:BasicObject = LoadField v2, :<empty>@0x1002
          v6:BasicObject = LoadField v2, :block@0x1003
          v7:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5, v6, v7)
        bb2():
          EntryPoint JIT(0)
          v10:BasicObject = LoadArg :self@0
          v11:BasicObject = LoadArg :name@1
          v12:BasicObject = LoadArg :encoding@2
          v13:BasicObject = LoadArg :<empty>@3
          v14:BasicObject = LoadArg :block@4
          v15:NilClass = Const Value(nil)
          Jump bb3(v10, v11, v12, v13, v14, v15)
        bb3(v17:BasicObject, v18:BasicObject, v19:BasicObject, v20:BasicObject, v21:BasicObject, v22:NilClass):
          v29:CPtr = GetEP 0
          v30:CUInt64 = LoadField v29, :VM_ENV_DATA_INDEX_FLAGS@0x1004
          v31:CBool = IsBlockParamModified v30
          CondBranch v31, bb5(), bb6()
        bb5():
          v33:BasicObject = LoadField v29, :block@0x1005
          Jump bb7(v33)
        bb6():
          v35:BasicObject = GetBlockParam :block, l0, EP@4
          Jump bb7(v35)
        bb7(v28:BasicObject):
          v38:CPtr = LoadSP
          StoreField v38, :name@0x1000, v18
          StoreField v38, :encoding@0x1001, v19
          StoreField v38, :<empty>@0x1002, v20
          StoreField v38, :block@0x1003, v28
          StoreField v38, :dir@0x1005, v22
          v45:BasicObject = InvokeBuiltin dir_s_open, v17, v18, v19, v28
          PatchPoint NoEPEscape(open)
          v53:CPtr = GetEP 0
          v54:CUInt64 = LoadField v53, :VM_ENV_DATA_INDEX_FLAGS@0x1004
          v55:CBool = IsBlockParamModified v54
          CondBranch v55, bb9(), bb10()
        bb9():
          v57:BasicObject = LoadField v53, :block@0x1005
          Jump bb11(v57, v57)
        bb10():
          v59:CInt64 = LoadField v53, :VM_ENV_DATA_INDEX_SPECVAL@0x1006
          v60:CInt64[1] = Const CInt64(1)
          v61:CInt64 = IntAnd v59, v60
          v62:CBool = IsBitEqual v61, v60
          CondBranch v62, bb12(), bb13()
        bb12():
          v64:ObjectSubclass[BlockParamProxy] = Const Value(VALUE(0x1008))
          Jump bb11(v64, v28)
        bb13():
          v66:CInt64[0] = Const CInt64(0)
          v67:CBool = IsBitEqual v59, v66
          CondBranch v67, bb14(), bb15()
        bb14():
          v69:NilClass = Const Value(nil)
          Jump bb11(v69, v28)
        bb15():
          v71:CInt64[255] = Const CInt64(255)
          v72:CInt64 = IntAnd v59, v71
          v73:CInt64[12] = Const CInt64(12)
          v74:CBool = IsBitEqual v72, v73
          CondBranch v74, bb16(), bb17()
        bb17():
          v76:CUInt64 = LoadField v59, :RBASIC_FLAGS@0x1004
          v77:CUInt64[31] = Const CUInt64(31)
          v78:CInt64 = IntAnd v76, v77
          v79:CUInt64[20] = Const CUInt64(20)
          v80:CBool = IsBitEqual v78, v79
          CondBranch v80, bb16(), bb18()
        bb16():
          v82:BasicObject = SymToProc :block, l0, EP@4
          Jump bb11(v82, v82)
        bb18():
          v84:BasicObject = LoadField v53, :VM_ENV_DATA_INDEX_SPECVAL@0x1006
          Jump bb11(v84, v28)
        bb11(v51:BasicObject, v52:BasicObject):
          v87:Falsy = RefineType v51, Falsy
          CondBranchTest v51, bb19(), bb4(v17, v18, v19, v20, v52, v45)
        bb19():
          v89:Truthy = RefineType v51, Truthy
          v93:CPtr = GetEP 0
          v94:CInt64 = LoadField v93, :VM_ENV_DATA_INDEX_SPECVAL@0x1006
          v95:CInt64[3] = Const CInt64(3)
          v96:CInt64 = IntAnd v94, v95
          v97:CInt64[3] = Const CInt64(3)
          v98:CBool = IsBitEqual v96, v97
          CondBranch v98, bb21(), bb22()
        bb21():
          v101:BasicObject = InvokeBlockIfunc v94, v45
          Jump bb20(v101)
        bb22():
          v103:BasicObject = InvokeBlock v45 # SendFallbackReason: InvokeBlock: not yet specialized
          Jump bb20(v103)
        bb20(v99:BasicObject):
          PatchPoint NoEPEscape(open)
          v109:CPtr = LoadSP
          StoreField v109, :name@0x1000, v18
          StoreField v109, :encoding@0x1001, v19
          StoreField v109, :<empty>@0x1002, v20
          StoreField v109, :block@0x1003, v52
          StoreField v109, :dir@0x1005, v45
          v116:BasicObject = InvokeBuiltin dir_s_close, v17, v45
          PatchPoint NoEPEscape(open)
          CheckInterrupts
          Return v99
        bb4(v124:BasicObject, v125:BasicObject, v126:BasicObject, v127:BasicObject, v128:BasicObject, v129:BasicObject):
          CheckInterrupts
          Return v129
        ");
    }

    #[test]
    fn test_invokebuiltin_delegate_without_args() {
        let iseq = crate::cruby::with_rubyvm(|| get_method_iseq("GC", "enable"));
        assert!(iseq_contains_opcode(iseq, YARVINSN_opt_invokebuiltin_delegate_leave), "iseq GC.enable does not contain invokebuiltin");
        let function = iseq_to_hir(iseq).unwrap();
        assert_snapshot!(hir_string_function(&function), @"
        fn enable@<internal:gc>:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:BasicObject = InvokeBuiltin gc_enable, v6
          Jump bb4(v6, v10)
        bb4(v12:BasicObject, v13:BasicObject):
          CheckInterrupts
          Return v13
        ");
    }

    #[test]
    fn test_invokebuiltin_with_args() {
        let iseq = crate::cruby::with_rubyvm(|| get_method_iseq("GC", "start"));
        assert!(iseq_contains_opcode(iseq, YARVINSN_invokebuiltin), "iseq GC.start does not contain invokebuiltin");
        let function = iseq_to_hir(iseq).unwrap();
        assert_snapshot!(hir_string_function(&function), @"
        fn start@<internal:gc>:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :full_mark@0x1000
          v4:BasicObject = LoadField v2, :immediate_mark@0x1001
          v5:BasicObject = LoadField v2, :immediate_sweep@0x1002
          v6:BasicObject = LoadField v2, :global@0x1003
          v7:BasicObject = LoadField v2, :<empty>@0x1004
          Jump bb3(v1, v3, v4, v5, v6, v7)
        bb2():
          EntryPoint JIT(0)
          v10:BasicObject = LoadArg :self@0
          v11:BasicObject = LoadArg :full_mark@1
          v12:BasicObject = LoadArg :immediate_mark@2
          v13:BasicObject = LoadArg :immediate_sweep@3
          v14:BasicObject = LoadArg :global@4
          v15:BasicObject = LoadArg :<empty>@5
          Jump bb3(v10, v11, v12, v13, v14, v15)
        bb3(v17:BasicObject, v18:BasicObject, v19:BasicObject, v20:BasicObject, v21:BasicObject, v22:BasicObject):
          v29:FalseClass = Const Value(false)
          v32:CPtr = LoadSP
          StoreField v32, :full_mark@0x1000, v18
          StoreField v32, :immediate_mark@0x1001, v19
          StoreField v32, :immediate_sweep@0x1002, v20
          StoreField v32, :global@0x1003, v21
          StoreField v32, :<empty>@0x1004, v22
          v39:BasicObject = InvokeBuiltin gc_start_internal, v17, v18, v19, v20, v29, v21
          PatchPoint NoEPEscape(start)
          CheckInterrupts
          Return v39
        ");
    }

    #[test]
    fn test_invoke_leaf_builtin_symbol_name() {
        let iseq = crate::cruby::with_rubyvm(|| get_instance_method_iseq("Symbol", "name"));
        let function = iseq_to_hir(iseq).unwrap();
        assert_snapshot!(hir_string_function(&function), @"
        fn to_s@<internal:symbol>:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:StringExact = InvokeBuiltin leaf <inline_expr>, v6
          Jump bb4(v6, v10)
        bb4(v12:BasicObject, v13:StringExact):
          CheckInterrupts
          Return v13
        ");
    }

    #[test]
    fn test_invoke_leaf_builtin_symbol_to_s() {
        let iseq = crate::cruby::with_rubyvm(|| get_instance_method_iseq("Symbol", "to_s"));
        let function = iseq_to_hir(iseq).unwrap();
        assert_snapshot!(hir_string_function(&function), @"
        fn to_s@<internal:symbol>:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:StringExact = InvokeBuiltin leaf <inline_expr>, v6
          Jump bb4(v6, v10)
        bb4(v12:BasicObject, v13:StringExact):
          CheckInterrupts
          Return v13
        ");
    }

    #[test]
    fn dupn() {
        eval("
            def test(x) = (x[0, 1] ||= 2)
        ");
        assert_contains_opcode("test", YARVINSN_dupn);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :x@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v14:NilClass = Const Value(nil)
          v17:Fixnum[0] = Const Value(0)
          v19:Fixnum[1] = Const Value(1)
          v22:BasicObject = Send v10, :[], v17, v19 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          v27:Truthy = RefineType v22, Truthy
          CondBranchTest v22, bb4(v9, v10, v14, v10, v17, v19, v27), bb5()
        bb4(v43:BasicObject, v44:BasicObject, v45:NilClass, v46:BasicObject, v47:Fixnum[0], v48:Fixnum[1], v49:Truthy):
          CheckInterrupts
          Return v49
        bb5():
          v29:Falsy = RefineType v22, Falsy
          v32:Fixnum[2] = Const Value(2)
          v35:BasicObject = Send v10, :[]=, v17, v19, v32 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v32
        ");
    }

    #[test]
    fn test_objtostring_anytostring() {
        eval("
            def test = \"#{1}\"
        ");
        assert_contains_opcode("test", YARVINSN_objtostring);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:StringExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          v12:Fixnum[1] = Const Value(1)
          CondBranchHasType v12, String, bb4(), bb5()
        bb4():
          v16 = RefineType v12, String
          Jump bb6(v16)
        bb5():
          v18:Fixnum[1] = RefineType v12, NotString
          v19:BasicObject = Send v18, :to_s # SendFallbackReason: ObjToString: result is not a string
          Jump bb6(v19)
        bb6(v21:BasicObject):
          CondBranchHasType v21, String, bb7(), bb8()
        bb7():
          v24:String = RefineType v21, String
          Jump bb9(v24)
        bb8():
          v26:StringExact = AnyToString v12
          Jump bb9(v26)
        bb9(v28:String):
          v30:StringExact = StringConcat v10, v28
          CheckInterrupts
          Return v30
        ");
    }

    #[test]
    fn test_string_concat() {
        eval(r##"
            def test = "#{1}#{2}#{3}"
        "##);
        assert_contains_opcode("test", YARVINSN_concatstrings);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:StringExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          v12:Fixnum[1] = Const Value(1)
          CondBranchHasType v12, String, bb4(), bb5()
        bb4():
          v16 = RefineType v12, String
          Jump bb6(v16)
        bb5():
          v18:Fixnum[1] = RefineType v12, NotString
          v19:BasicObject = Send v18, :to_s # SendFallbackReason: ObjToString: result is not a string
          Jump bb6(v19)
        bb6(v21:BasicObject):
          CondBranchHasType v21, String, bb7(), bb8()
        bb7():
          v24:String = RefineType v21, String
          Jump bb9(v24)
        bb8():
          v26:StringExact = AnyToString v12
          Jump bb9(v26)
        bb9(v28:String):
          v30:Fixnum[2] = Const Value(2)
          CondBranchHasType v30, String, bb10(), bb11()
        bb10():
          v34 = RefineType v30, String
          Jump bb12(v34)
        bb11():
          v36:Fixnum[2] = RefineType v30, NotString
          v37:BasicObject = Send v36, :to_s # SendFallbackReason: ObjToString: result is not a string
          Jump bb12(v37)
        bb12(v39:BasicObject):
          CondBranchHasType v39, String, bb13(), bb14()
        bb13():
          v42:String = RefineType v39, String
          Jump bb15(v42)
        bb14():
          v44:StringExact = AnyToString v30
          Jump bb15(v44)
        bb15(v46:String):
          v48:Fixnum[3] = Const Value(3)
          CondBranchHasType v48, String, bb16(), bb17()
        bb16():
          v52 = RefineType v48, String
          Jump bb18(v52)
        bb17():
          v54:Fixnum[3] = RefineType v48, NotString
          v55:BasicObject = Send v54, :to_s # SendFallbackReason: ObjToString: result is not a string
          Jump bb18(v55)
        bb18(v57:BasicObject):
          CondBranchHasType v57, String, bb19(), bb20()
        bb19():
          v60:String = RefineType v57, String
          Jump bb21(v60)
        bb20():
          v62:StringExact = AnyToString v48
          Jump bb21(v62)
        bb21(v64:String):
          v66:StringExact = StringConcat v10, v28, v46, v64
          CheckInterrupts
          Return v66
        ");
    }

    #[test]
    fn test_string_concat_empty() {
        eval(r##"
            def test = "#{}"
        "##);
        assert_contains_opcode("test", YARVINSN_concatstrings);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:StringExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          v12:NilClass = Const Value(nil)
          CondBranchHasType v12, String, bb4(), bb5()
        bb4():
          v16 = RefineType v12, String
          Jump bb6(v16)
        bb5():
          v18:NilClass = RefineType v12, NotString
          v19:BasicObject = Send v18, :to_s # SendFallbackReason: ObjToString: result is not a string
          Jump bb6(v19)
        bb6(v21:BasicObject):
          CondBranchHasType v21, String, bb7(), bb8()
        bb7():
          v24:String = RefineType v21, String
          Jump bb9(v24)
        bb8():
          v26:StringExact = AnyToString v12
          Jump bb9(v26)
        bb9(v28:String):
          v30:StringExact = StringConcat v10, v28
          CheckInterrupts
          Return v30
        ");
    }

    #[test]
    fn test_toregexp() {
        eval(r##"
            def test = /#{1}#{2}#{3}/
        "##);
        assert_contains_opcode("test", YARVINSN_toregexp);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:Fixnum[1] = Const Value(1)
          CondBranchHasType v10, String, bb4(), bb5()
        bb4():
          v14 = RefineType v10, String
          Jump bb6(v14)
        bb5():
          v16:Fixnum[1] = RefineType v10, NotString
          v17:BasicObject = Send v16, :to_s # SendFallbackReason: ObjToString: result is not a string
          Jump bb6(v17)
        bb6(v19:BasicObject):
          CondBranchHasType v19, String, bb7(), bb8()
        bb7():
          v22:String = RefineType v19, String
          Jump bb9(v22)
        bb8():
          v24:StringExact = AnyToString v10
          Jump bb9(v24)
        bb9(v26:String):
          v28:Fixnum[2] = Const Value(2)
          CondBranchHasType v28, String, bb10(), bb11()
        bb10():
          v32 = RefineType v28, String
          Jump bb12(v32)
        bb11():
          v34:Fixnum[2] = RefineType v28, NotString
          v35:BasicObject = Send v34, :to_s # SendFallbackReason: ObjToString: result is not a string
          Jump bb12(v35)
        bb12(v37:BasicObject):
          CondBranchHasType v37, String, bb13(), bb14()
        bb13():
          v40:String = RefineType v37, String
          Jump bb15(v40)
        bb14():
          v42:StringExact = AnyToString v28
          Jump bb15(v42)
        bb15(v44:String):
          v46:Fixnum[3] = Const Value(3)
          CondBranchHasType v46, String, bb16(), bb17()
        bb16():
          v50 = RefineType v46, String
          Jump bb18(v50)
        bb17():
          v52:Fixnum[3] = RefineType v46, NotString
          v53:BasicObject = Send v52, :to_s # SendFallbackReason: ObjToString: result is not a string
          Jump bb18(v53)
        bb18(v55:BasicObject):
          CondBranchHasType v55, String, bb19(), bb20()
        bb19():
          v58:String = RefineType v55, String
          Jump bb21(v58)
        bb20():
          v60:StringExact = AnyToString v46
          Jump bb21(v60)
        bb21(v62:String):
          v64:RegexpExact = ToRegexp v26, v44, v62
          CheckInterrupts
          Return v64
        ");
    }

    #[test]
    fn test_toregexp_with_options() {
        eval(r##"
            def test = /#{1}#{2}/mixn
        "##);
        assert_contains_opcode("test", YARVINSN_toregexp);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:Fixnum[1] = Const Value(1)
          CondBranchHasType v10, String, bb4(), bb5()
        bb4():
          v14 = RefineType v10, String
          Jump bb6(v14)
        bb5():
          v16:Fixnum[1] = RefineType v10, NotString
          v17:BasicObject = Send v16, :to_s # SendFallbackReason: ObjToString: result is not a string
          Jump bb6(v17)
        bb6(v19:BasicObject):
          CondBranchHasType v19, String, bb7(), bb8()
        bb7():
          v22:String = RefineType v19, String
          Jump bb9(v22)
        bb8():
          v24:StringExact = AnyToString v10
          Jump bb9(v24)
        bb9(v26:String):
          v28:Fixnum[2] = Const Value(2)
          CondBranchHasType v28, String, bb10(), bb11()
        bb10():
          v32 = RefineType v28, String
          Jump bb12(v32)
        bb11():
          v34:Fixnum[2] = RefineType v28, NotString
          v35:BasicObject = Send v34, :to_s # SendFallbackReason: ObjToString: result is not a string
          Jump bb12(v35)
        bb12(v37:BasicObject):
          CondBranchHasType v37, String, bb13(), bb14()
        bb13():
          v40:String = RefineType v37, String
          Jump bb15(v40)
        bb14():
          v42:StringExact = AnyToString v28
          Jump bb15(v42)
        bb15(v44:String):
          v46:RegexpExact = ToRegexp v26, v44, MULTILINE|IGNORECASE|EXTENDED|NOENCODING
          CheckInterrupts
          Return v46
        ");
    }

    #[test]
    fn throw() {
        eval("
            define_method(:throw_return) { return 1 }
            define_method(:throw_break) { break 2 }
        ");
        assert_contains_opcode("throw_return", YARVINSN_throw);
        assert_contains_opcode("throw_break", YARVINSN_throw);
        assert_snapshot!(hir_strings!("throw_return", "throw_break"), @"
        fn block in <compiled>@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v12:Fixnum[1] = Const Value(1)
          Throw TAG_RETURN, v12

        fn block in <compiled>@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v12:Fixnum[2] = Const Value(2)
          Throw TAG_BREAK, v12
        ");
    }

    #[test]
    fn throw_return_in_method_rescue() {
        eval("
            def test(x)
              return x
            rescue StandardError
              :rescued
            end
        ");
        assert_contains_opcode("test", YARVINSN_throw);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :x@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_invokeblock() {
        eval(r#"
            def test
              yield
            end
        "#);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:CPtr = GetEP 0
          v11:CInt64 = LoadField v10, :VM_ENV_DATA_INDEX_SPECVAL@0x1000
          v12:CInt64[3] = Const CInt64(3)
          v13:CInt64 = IntAnd v11, v12
          v14:CInt64[3] = Const CInt64(3)
          v15:CBool = IsBitEqual v13, v14
          CondBranch v15, bb5(), bb6()
        bb5():
          v18:BasicObject = InvokeBlockIfunc v11
          Jump bb4(v18)
        bb6():
          v20:BasicObject = InvokeBlock # SendFallbackReason: InvokeBlock: not yet specialized
          Jump bb4(v20)
        bb4(v16:BasicObject):
          CheckInterrupts
          Return v16
        ");
    }

    #[test]
    fn test_invokeblock_with_args() {
        eval(r#"
            def test(x, y)
              yield x, y
            end
        "#);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          v4:BasicObject = LoadField v2, :y@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :x@1
          v9:BasicObject = LoadArg :y@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v19:CPtr = GetEP 0
          v20:CInt64 = LoadField v19, :VM_ENV_DATA_INDEX_SPECVAL@0x1002
          v21:CInt64[3] = Const CInt64(3)
          v22:CInt64 = IntAnd v20, v21
          v23:CInt64[3] = Const CInt64(3)
          v24:CBool = IsBitEqual v22, v23
          CondBranch v24, bb5(), bb6()
        bb5():
          v27:BasicObject = InvokeBlockIfunc v20, v12, v13
          Jump bb4(v27)
        bb6():
          v29:BasicObject = InvokeBlock v12, v13 # SendFallbackReason: InvokeBlock: not yet specialized
          Jump bb4(v29)
        bb4(v25:BasicObject):
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v25
        ");
    }

    #[test]
    fn test_expandarray_no_splat() {
        eval(r#"
            def test(o)
              a, b = o
            end
        "#);
        assert_contains_opcode("test", YARVINSN_expandarray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :o@0x1000
          v4:NilClass = Const Value(nil)
          v5:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5)
        bb2():
          EntryPoint JIT(0)
          v8:BasicObject = LoadArg :self@0
          v9:BasicObject = LoadArg :o@1
          v10:NilClass = Const Value(nil)
          v11:NilClass = Const Value(nil)
          Jump bb3(v8, v9, v10, v11)
        bb3(v13:BasicObject, v14:BasicObject, v15:NilClass, v16:NilClass):
          v22:ArrayExact = GuardType v14, ArrayExact
          v23:CInt64 = ArrayLength v22
          v24:CInt64[1] = Const CInt64(1)
          v25:BasicObject = ArrayArefChecked v22, v24, v23
          v26:CInt64[0] = Const CInt64(0)
          v27:BasicObject = ArrayArefChecked v22, v26, v23
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v14
        ");
    }

    #[test]
    fn test_expandarray_splat() {
        eval(r#"
            def test(o)
              a, *b = o
            end
        "#);
        assert_contains_opcode("test", YARVINSN_expandarray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :o@0x1000
          v4:NilClass = Const Value(nil)
          v5:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5)
        bb2():
          EntryPoint JIT(0)
          v8:BasicObject = LoadArg :self@0
          v9:BasicObject = LoadArg :o@1
          v10:NilClass = Const Value(nil)
          v11:NilClass = Const Value(nil)
          Jump bb3(v8, v9, v10, v11)
        bb3(v13:BasicObject, v14:BasicObject, v15:NilClass, v16:NilClass):
          v22:ArrayExact = GuardType v14, ArrayExact
          v23:CInt64 = ArrayLength v22
          v24:ArrayExact = NewArray
          v25:CInt64[1] = Const CInt64(1)
          v26:CInt64[1] = Const CInt64(1)
          Jump bb4(v25)
        bb4(v28:CInt64):
          v29:CBool = IntLt v28, v23
          CondBranch v29, bb5(), bb6()
        bb5():
          v31:BasicObject = ArrayAref v22, v28
          ArrayPush v24, v31
          v33:CInt64 = IntAdd v28, v26
          Jump bb4(v33)
        bb6():
          v35:CInt64[0] = Const CInt64(0)
          v36:BasicObject = ArrayArefChecked v22, v35, v23
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v14
        ");
    }

    #[test]
    fn test_expandarray_splat_post() {
        eval(r#"
            def test(o)
              a, *b, c = o
            end
        "#);
        assert_contains_opcode("test", YARVINSN_expandarray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :o@0x1000
          v4:NilClass = Const Value(nil)
          v5:NilClass = Const Value(nil)
          v6:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5, v6)
        bb2():
          EntryPoint JIT(0)
          v9:BasicObject = LoadArg :self@0
          v10:BasicObject = LoadArg :o@1
          v11:NilClass = Const Value(nil)
          v12:NilClass = Const Value(nil)
          v13:NilClass = Const Value(nil)
          Jump bb3(v9, v10, v11, v12, v13)
        bb3(v15:BasicObject, v16:BasicObject, v17:NilClass, v18:NilClass, v19:NilClass):
          v25:ArrayExact = GuardType v16, ArrayExact
          v26:CInt64 = ArrayLength v25
          v27:ArrayExact = NewArray
          v28:CInt64[1] = Const CInt64(1)
          v29:CInt64[1] = Const CInt64(1)
          Jump bb4(v28)
        bb4(v31:CInt64):
          v32:CBool = IntLt v31, v26
          CondBranch v32, bb5(), bb6()
        bb5():
          v34:BasicObject = ArrayAref v25, v31
          ArrayPush v27, v34
          v36:CInt64 = IntAdd v31, v29
          Jump bb4(v36)
        bb6():
          v38:CInt64[0] = Const CInt64(0)
          v39:BasicObject = ArrayArefChecked v25, v38, v26
          PatchPoint NoEPEscape(test)
          SideExit UnhandledYARVInsn(expandarray)
        ");
    }

    #[test]
    fn test_expandarray_nil() {
        eval(r#"
            def test(x)
              a, b = x
            end
            test(nil)
        "#);
        assert_contains_opcode("test", YARVINSN_expandarray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          v4:NilClass = Const Value(nil)
          v5:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5)
        bb2():
          EntryPoint JIT(0)
          v8:BasicObject = LoadArg :self@0
          v9:BasicObject = LoadArg :x@1
          v10:NilClass = Const Value(nil)
          v11:NilClass = Const Value(nil)
          Jump bb3(v8, v9, v10, v11)
        bb3(v13:BasicObject, v14:BasicObject, v15:NilClass, v16:NilClass):
          PatchPoint MethodRedefined(NilClass@0x1008, to_ary@0x1010, cme:0x1018)
          PatchPoint MethodRedefined(NilClass@0x1008, respond_to?@0x1040, cme:0x1048)
          PatchPoint MethodRedefined(NilClass@0x1008, respond_to_missing?@0x1070, cme:0x1078)
          PatchPoint MethodRedefined(NilClass@0x1008, method_missing@0x10a0, cme:0x10a8)
          v26:NilClass = GuardType v14, NilClass recompile
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v14
        ");
    }

    #[test]
    fn test_expandarray_nil_splat() {
        eval(r#"
            def test(x)
              a, *b = x
            end
            test(nil)
        "#);
        assert_contains_opcode("test", YARVINSN_expandarray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          v4:NilClass = Const Value(nil)
          v5:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5)
        bb2():
          EntryPoint JIT(0)
          v8:BasicObject = LoadArg :self@0
          v9:BasicObject = LoadArg :x@1
          v10:NilClass = Const Value(nil)
          v11:NilClass = Const Value(nil)
          Jump bb3(v8, v9, v10, v11)
        bb3(v13:BasicObject, v14:BasicObject, v15:NilClass, v16:NilClass):
          PatchPoint MethodRedefined(NilClass@0x1008, to_ary@0x1010, cme:0x1018)
          PatchPoint MethodRedefined(NilClass@0x1008, respond_to?@0x1040, cme:0x1048)
          PatchPoint MethodRedefined(NilClass@0x1008, respond_to_missing?@0x1070, cme:0x1078)
          PatchPoint MethodRedefined(NilClass@0x1008, method_missing@0x10a0, cme:0x10a8)
          v26:NilClass = GuardType v14, NilClass recompile
          v27:ArrayExact = NewArray
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v14
        ");
    }

    #[test]
    fn test_expandarray_profiled_array() {
        eval(r#"
            def test(x)
              a, b = x
            end
            test([1, 2])
        "#);
        assert_contains_opcode("test", YARVINSN_expandarray);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :x@0x1000
          v4:NilClass = Const Value(nil)
          v5:NilClass = Const Value(nil)
          Jump bb3(v1, v3, v4, v5)
        bb2():
          EntryPoint JIT(0)
          v8:BasicObject = LoadArg :self@0
          v9:BasicObject = LoadArg :x@1
          v10:NilClass = Const Value(nil)
          v11:NilClass = Const Value(nil)
          Jump bb3(v8, v9, v10, v11)
        bb3(v13:BasicObject, v14:BasicObject, v15:NilClass, v16:NilClass):
          v22:ArrayExact = GuardType v14, ArrayExact
          v23:CInt64 = ArrayLength v22
          v24:CInt64[1] = Const CInt64(1)
          v25:BasicObject = ArrayArefChecked v22, v24, v23
          v26:CInt64[0] = Const CInt64(0)
          v27:BasicObject = ArrayArefChecked v22, v26, v23
          PatchPoint NoEPEscape(test)
          CheckInterrupts
          Return v14
        ");
    }

    #[test]
    fn test_checkkeyword_tests_fixnum_bit() {
        eval(r#"
            def test(kw: 1 + 1) = kw
        "#);
        assert_contains_opcode("test", YARVINSN_checkkeyword);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :kw@0x1000
          v4:BasicObject = LoadField v2, :<empty>@0x1001
          Jump bb3(v1, v3, v4)
        bb2():
          EntryPoint JIT(0)
          v7:BasicObject = LoadArg :self@0
          v8:BasicObject = LoadArg :kw@1
          v9:BasicObject = LoadArg :<empty>@2
          Jump bb3(v7, v8, v9)
        bb3(v11:BasicObject, v12:BasicObject, v13:BasicObject):
          v16:BoolExact = FixnumBitCheck v13, 0
          v18:TrueClass = RefineType v16, Truthy
          CondBranchTest v16, bb4(v11, v12, v13), bb5()
        bb5():
          v20:FalseClass = RefineType v16, Falsy
          v22:Fixnum[1] = Const Value(1)
          v24:Fixnum[1] = Const Value(1)
          v27:BasicObject = Send v22, :+, v24 # SendFallbackReason: Uncategorized(opt_plus)
          PatchPoint NoEPEscape(test)
          Jump bb4(v11, v27, v13)
        bb4(v32:BasicObject, v33:BasicObject, v34:BasicObject):
          CheckInterrupts
          Return v33
        ");
    }

    #[test]
    fn test_checkkeyword_too_many_keywords_causes_side_exit() {
        eval(r#"
            def test(k1: k1, k2: k2, k3: k3, k4: k4, k5: k5,
            k6: k6, k7: k7, k8: k8, k9: k9, k10: k10, k11: k11,
            k12: k12, k13: k13, k14: k14, k15: k15, k16: k16,
            k17: k17, k18: k18, k19: k19, k20: k20, k21: k21,
            k22: k22, k23: k23, k24: k24, k25: k25, k26: k26,
            k27: k27, k28: k28, k29: k29, k30: k30, k31: k31,
            k32: k32, k33: k33) = k1
        "#);
        assert_contains_opcode("test", YARVINSN_checkkeyword);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :k1@0x1000
          v4:BasicObject = LoadField v2, :k2@0x1001
          v5:BasicObject = LoadField v2, :k3@0x1002
          v6:BasicObject = LoadField v2, :k4@0x1003
          v7:BasicObject = LoadField v2, :k5@0x1004
          v8:BasicObject = LoadField v2, :k6@0x1005
          v9:BasicObject = LoadField v2, :k7@0x1006
          v10:BasicObject = LoadField v2, :k8@0x1007
          v11:BasicObject = LoadField v2, :k9@0x1008
          v12:BasicObject = LoadField v2, :k10@0x1009
          v13:BasicObject = LoadField v2, :k11@0x100a
          v14:BasicObject = LoadField v2, :k12@0x100b
          v15:BasicObject = LoadField v2, :k13@0x100c
          v16:BasicObject = LoadField v2, :k14@0x100d
          v17:BasicObject = LoadField v2, :k15@0x100e
          v18:BasicObject = LoadField v2, :k16@0x100f
          v19:BasicObject = LoadField v2, :k17@0x1010
          v20:BasicObject = LoadField v2, :k18@0x1011
          v21:BasicObject = LoadField v2, :k19@0x1012
          v22:BasicObject = LoadField v2, :k20@0x1013
          v23:BasicObject = LoadField v2, :k21@0x1014
          v24:BasicObject = LoadField v2, :k22@0x1015
          v25:BasicObject = LoadField v2, :k23@0x1016
          v26:BasicObject = LoadField v2, :k24@0x1017
          v27:BasicObject = LoadField v2, :k25@0x1018
          v28:BasicObject = LoadField v2, :k26@0x1019
          v29:BasicObject = LoadField v2, :k27@0x101a
          v30:BasicObject = LoadField v2, :k28@0x101b
          v31:BasicObject = LoadField v2, :k29@0x101c
          v32:BasicObject = LoadField v2, :k30@0x101d
          v33:BasicObject = LoadField v2, :k31@0x101e
          v34:BasicObject = LoadField v2, :k32@0x101f
          v35:BasicObject = LoadField v2, :k33@0x1020
          v36:BasicObject = LoadField v2, :<empty>@0x1021
          Jump bb3(v1, v3, v4, v5, v6, v7, v8, v9, v10, v11, v12, v13, v14, v15, v16, v17, v18, v19, v20, v21, v22, v23, v24, v25, v26, v27, v28, v29, v30, v31, v32, v33, v34, v35, v36)
        bb2():
          EntryPoint JIT(0)
          v39:BasicObject = LoadArg :self@0
          v40:BasicObject = LoadArg :k1@1
          v41:BasicObject = LoadArg :k2@2
          v42:BasicObject = LoadArg :k3@3
          v43:BasicObject = LoadArg :k4@4
          v44:BasicObject = LoadArg :k5@5
          v45:BasicObject = LoadArg :k6@6
          v46:BasicObject = LoadArg :k7@7
          v47:BasicObject = LoadArg :k8@8
          v48:BasicObject = LoadArg :k9@9
          v49:BasicObject = LoadArg :k10@10
          v50:BasicObject = LoadArg :k11@11
          v51:BasicObject = LoadArg :k12@12
          v52:BasicObject = LoadArg :k13@13
          v53:BasicObject = LoadArg :k14@14
          v54:BasicObject = LoadArg :k15@15
          v55:BasicObject = LoadArg :k16@16
          v56:BasicObject = LoadArg :k17@17
          v57:BasicObject = LoadArg :k18@18
          v58:BasicObject = LoadArg :k19@19
          v59:BasicObject = LoadArg :k20@20
          v60:BasicObject = LoadArg :k21@21
          v61:BasicObject = LoadArg :k22@22
          v62:BasicObject = LoadArg :k23@23
          v63:BasicObject = LoadArg :k24@24
          v64:BasicObject = LoadArg :k25@25
          v65:BasicObject = LoadArg :k26@26
          v66:BasicObject = LoadArg :k27@27
          v67:BasicObject = LoadArg :k28@28
          v68:BasicObject = LoadArg :k29@29
          v69:BasicObject = LoadArg :k30@30
          v70:BasicObject = LoadArg :k31@31
          v71:BasicObject = LoadArg :k32@32
          v72:BasicObject = LoadArg :k33@33
          v73:BasicObject = LoadArg :<empty>@34
          Jump bb3(v39, v40, v41, v42, v43, v44, v45, v46, v47, v48, v49, v50, v51, v52, v53, v54, v55, v56, v57, v58, v59, v60, v61, v62, v63, v64, v65, v66, v67, v68, v69, v70, v71, v72, v73)
        bb3(v75:BasicObject, v76:BasicObject, v77:BasicObject, v78:BasicObject, v79:BasicObject, v80:BasicObject, v81:BasicObject, v82:BasicObject, v83:BasicObject, v84:BasicObject, v85:BasicObject, v86:BasicObject, v87:BasicObject, v88:BasicObject, v89:BasicObject, v90:BasicObject, v91:BasicObject, v92:BasicObject, v93:BasicObject, v94:BasicObject, v95:BasicObject, v96:BasicObject, v97:BasicObject, v98:BasicObject, v99:BasicObject, v100:BasicObject, v101:BasicObject, v102:BasicObject, v103:BasicObject, v104:BasicObject, v105:BasicObject, v106:BasicObject, v107:BasicObject, v108:BasicObject, v109:BasicObject):
          SideExit TooManyKeywordParameters
        ");
    }

    #[test]
    fn test_array_each() {
        assert_snapshot!(hir_string_proc("Array.instance_method(:each)"), @"
        fn each@<internal:array>:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:NilClass = Const Value(nil)
          Jump bb3(v1, v2)
        bb2():
          EntryPoint JIT(0)
          v5:BasicObject = LoadArg :self@0
          v6:NilClass = Const Value(nil)
          Jump bb3(v5, v6)
        bb3(v8:BasicObject, v9:NilClass):
          v13:NilClass = Const Value(nil)
          v15:TrueClass|NilClass = Defined yield, v13
          v17:NilClass = RefineType v15, Falsy
          CondBranchTest v15, bb9(), bb4(v8, v9)
        bb9():
          v19:TrueClass = RefineType v15, Truthy
          Jump bb6(v8, v9)
        bb6(v34:BasicObject, v35:NilClass):
          v39:Fixnum[0] = Const Value(0)
          Jump bb8(v34, v39)
        bb8(v52:BasicObject, v53:Fixnum):
          v56:Array = RefineType v52, Array
          v57:CInt64 = ArrayLength v56
          v58:Fixnum = BoxFixnum v57
          v59:BoolExact = FixnumGe v53, v58
          PatchPoint NoEPEscape(each)
          v63:FalseClass = RefineType v59, Falsy
          CondBranchTest v59, bb11(), bb7(v52, v53)
        bb11():
          v65:TrueClass = RefineType v59, Truthy
          v67:NilClass = Const Value(nil)
          CheckInterrupts
          Return v52
        bb7(v75:BasicObject, v76:Fixnum):
          v80:Array = RefineType v75, Array
          v81:CInt64 = UnboxFixnum v76
          v82:BasicObject = ArrayAref v80, v81
          PatchPoint NoEPEscape(each)
          v86:CPtr = GetEP 0
          v87:CInt64 = LoadField v86, :VM_ENV_DATA_INDEX_SPECVAL@0x1000
          v88:CInt64[3] = Const CInt64(3)
          v89:CInt64 = IntAnd v87, v88
          v90:CInt64[3] = Const CInt64(3)
          v91:CBool = IsBitEqual v89, v90
          CondBranch v91, bb13(), bb14()
        bb13():
          v94:BasicObject = InvokeBlockIfunc v87, v82
          Jump bb12(v94)
        bb14():
          v96:BasicObject = InvokeBlock v82 # SendFallbackReason: InvokeBlock: not yet specialized
          Jump bb12(v96)
        bb12(v92:BasicObject):
          PatchPoint NoEPEscape(each)
          v103:Fixnum[1] = Const Value(1)
          v104:Fixnum = FixnumAdd v76, v103
          PatchPoint NoEPEscape(each)
          Jump bb8(v75, v104)
        bb4(v22:BasicObject, v23:NilClass):
          v27:CPtr = LoadSP
          StoreField v27, :i@0x1001, v23
          v30:BasicObject = InvokeBuiltin <inline_expr>, v22
          PatchPoint NoEPEscape(each)
          Jump bb5(v22, v23, v30)
        bb5(v44:BasicObject, v45:NilClass, v46:BasicObject):
          CheckInterrupts
          Return v46
        ");
    }

    #[test]
    fn test_induce_side_exit() {
        eval("
          class NonTopLexicalScope
            RubyVM = 0
            def test
              RubyVM::ZJIT.induce_side_exit! # lexical scope dependant -- should not recognize
              ::RubyVM::ZJIT.induce_side_exit!
            end
          end
        ");
        assert_snapshot!(hir_string_proc("NonTopLexicalScope.instance_method(:test)"), @"
        fn test@<compiled>:5:
        bb1():
          EntryPoint interpreter
          v1:HeapBasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:HeapBasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:HeapBasicObject):
          v10:BasicObject = GetConstantPath 0x1000
          v12:BasicObject = Send v10, :induce_side_exit! # SendFallbackReason: Uncategorized(opt_send_without_block)
          v16:BasicObject = GetConstantPath 0x1010
          SideExit DirectiveInduced
        ");
    }

    #[test]
    fn test_induce_side_exit_sensitive_to_constant_state() {
        eval("
          def test = ::RubyVM::ZJIT.induce_side_exit!
        ");
        assert!(hir_string("test").contains("SideExit DirectiveInduced"));
        eval("
          class RubyVM
            remove_const(:ZJIT)
          end
        ");
        let hir_after_removal = hir_string("test");
        assert_eq!(false, hir_string("test").contains("SideExit DirectiveInduced"), "should not work when the constant lookup would fail");
        assert_snapshot!(hir_after_removal, @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:BasicObject = GetConstantPath 0x1000
          v12:BasicObject = Send v10, :induce_side_exit! # SendFallbackReason: Uncategorized(opt_send_without_block)
          CheckInterrupts
          Return v12
        ");
    }

    #[test]
    fn test_induce_side_exit_doesnt_work_when_method_after_undef() {
        eval("
          class << RubyVM::ZJIT
            undef :induce_side_exit!
          end
          def test = ::RubyVM::ZJIT.induce_side_exit!
        ");
        assert_eq!(false, hir_string("test").contains("SideExit DirectiveInduced"), "should not work after undef");
    }

    #[test]
    fn test_induce_compile_failure_does_not_trigger_autoload() {
        eval("
          class RubyVM
            remove_const(:ZJIT)
            autoload :ZJIT, 'a-file-that-does-not-exist-as-a-trap'
          end
          def test = ::RubyVM::ZJIT.induce_compile_failure!
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:6:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:BasicObject = GetConstantPath 0x1000
          v12:BasicObject = Send v10, :induce_compile_failure! # SendFallbackReason: Uncategorized(opt_send_without_block)
          CheckInterrupts
          Return v12
        ");
    }

    #[test]
    fn test_induce_compile_failure_checks_full_const_path() {
        eval("def test = ::RubyVM::ZJIT::TooDeep.induce_compile_failure!");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:1:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:BasicObject = GetConstantPath 0x1000
          v12:BasicObject = Send v10, :induce_compile_failure! # SendFallbackReason: Uncategorized(opt_send_without_block)
          CheckInterrupts
          Return v12
        ");
    }

    #[test]
    fn test_induce_compile_failure() {
        eval("def test = ::RubyVM::ZJIT.induce_compile_failure!");
        assert_compile_fails("test", ParseError::DirectiveInduced);
    }

    #[test]
    fn test_induce_breakpoint() {
        eval("def test = ::RubyVM::ZJIT.induce_breakpoint!");
        assert!(hir_string("test").contains("BreakPoint"));
    }

    #[test]
    fn test_induce_breakpoint_returns_nil() {
        eval("
          def test
            x = ::RubyVM::ZJIT.induce_breakpoint!
            x
          end
        ");
        let hir = hir_string("test");
        assert!(hir.contains("BreakPoint"));
        assert!(hir.contains("Return v"));
    }

    #[test]
    fn test_getspecialnumber() {
      eval("
        def test(a)
          a =~/(hello)/
          $1
        end
      ");
      assert_snapshot!(hir_string("test"), @"
      fn test@<compiled>:3:
      bb1():
        EntryPoint interpreter
        v1:BasicObject = LoadSelf
        v2:CPtr = LoadSP
        v3:BasicObject = LoadField v2, :a@0x1000
        Jump bb3(v1, v3)
      bb2():
        EntryPoint JIT(0)
        v6:BasicObject = LoadArg :self@0
        v7:BasicObject = LoadArg :a@1
        Jump bb3(v6, v7)
      bb3(v9:BasicObject, v10:BasicObject):
        v15:RegexpExact[VALUE(0x1008)] = Const Value(VALUE(0x1008))
        v18:BasicObject = Send v10, :=~, v15 # SendFallbackReason: Uncategorized(opt_regexpmatch2)
        PatchPoint NoEPEscape(test)
        v24:StringExact|NilClass = GetSpecialNumber 2
        PatchPoint NoEPEscape(test)
        CheckInterrupts
        Return v24
      ");
    }

    #[test]
    fn test_getspecialsymbol() {
      eval("
        def test(a)
          a =~/(hello)/
          $&
        end
      ");
      assert_snapshot!(hir_string("test"), @"
      fn test@<compiled>:3:
      bb1():
        EntryPoint interpreter
        v1:BasicObject = LoadSelf
        v2:CPtr = LoadSP
        v3:BasicObject = LoadField v2, :a@0x1000
        Jump bb3(v1, v3)
      bb2():
        EntryPoint JIT(0)
        v6:BasicObject = LoadArg :self@0
        v7:BasicObject = LoadArg :a@1
        Jump bb3(v6, v7)
      bb3(v9:BasicObject, v10:BasicObject):
        v15:RegexpExact[VALUE(0x1008)] = Const Value(VALUE(0x1008))
        v18:BasicObject = Send v10, :=~, v15 # SendFallbackReason: Uncategorized(opt_regexpmatch2)
        PatchPoint NoEPEscape(test)
        v24:StringExact|NilClass = GetSpecialSymbol LastMatch
        PatchPoint NoEPEscape(test)
        CheckInterrupts
        Return v24
      ");
    }

    #[test]
    fn test_once_not_done_side_exits() {
        eval("
            def test = /#{'a'.upcase}/o
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          SideExit OnceNotDone recompile
        ");
        // Running the method fills in the once cache, so a recompile sees the
        // cached value instead of side-exiting.
        eval("test");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:RegexpExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_once_done_returns_value() {
        eval("
            def test = /#{'a'.upcase}/o
            test
        ");
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:2:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          Jump bb3(v1)
        bb2():
          EntryPoint JIT(0)
          v4:BasicObject = LoadArg :self@0
          Jump bb3(v4)
        bb3(v6:BasicObject):
          v10:RegexpExact[VALUE(0x1000)] = Const Value(VALUE(0x1000))
          CheckInterrupts
          Return v10
        ");
    }

    #[test]
    fn test_opt_case_dispatch() {
        eval("
            def test(o)
              case o
              when 1 then :one
              when 2 then :two
              else :other
              end
            end
        ");
        assert_contains_opcode("test", YARVINSN_opt_case_dispatch);
        assert_snapshot!(hir_string("test"), @"
        fn test@<compiled>:3:
        bb1():
          EntryPoint interpreter
          v1:BasicObject = LoadSelf
          v2:CPtr = LoadSP
          v3:BasicObject = LoadField v2, :o@0x1000
          Jump bb3(v1, v3)
        bb2():
          EntryPoint JIT(0)
          v6:BasicObject = LoadArg :self@0
          v7:BasicObject = LoadArg :o@1
          Jump bb3(v6, v7)
        bb3(v9:BasicObject, v10:BasicObject):
          v17:Fixnum[1] = Const Value(1)
          v20:BasicObject = Send v17, :===, v10 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          v24:Truthy = RefineType v20, Truthy
          CondBranchTest v20, bb4(v9, v10, v10), bb6()
        bb4(v46:BasicObject, v47:BasicObject, v48:BasicObject):
          v53:StaticSymbol[:one] = Const Value(VALUE(0x1008))
          CheckInterrupts
          Return v53
        bb6():
          v26:Falsy = RefineType v20, Falsy
          v28:Fixnum[2] = Const Value(2)
          v31:BasicObject = Send v28, :===, v10 # SendFallbackReason: Uncategorized(opt_send_without_block)
          PatchPoint NoEPEscape(test)
          v35:Truthy = RefineType v31, Truthy
          CondBranchTest v31, bb5(v9, v10, v10), bb7()
        bb5(v58:BasicObject, v59:BasicObject, v60:BasicObject):
          v65:StaticSymbol[:two] = Const Value(VALUE(0x1010))
          CheckInterrupts
          Return v65
        bb7():
          v37:Falsy = RefineType v31, Falsy
          v41:StaticSymbol[:other] = Const Value(VALUE(0x1018))
          CheckInterrupts
          Return v41
        ");
    }
}

 /// Test successor and predecessor set computations.
 #[cfg(test)]
 mod control_flow_info_tests {
     use super::*;

     fn edge(target: BlockId) -> BranchEdge {
         BranchEdge { target, args: vec![] }
     }

     #[test]
     fn test_linked_list() {
        let mut function = Function::new(std::ptr::null());

        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        let bb2 = function.new_block(0);
        let bb3 = function.new_block(0);

        function.push_insn(bb0, Insn::Jump(edge(bb1)));
        function.push_insn(bb1, Insn::Jump(edge(bb2)));
        function.push_insn(bb2, Insn::Jump(edge(bb3)));

        let retval = function.push_insn(bb3, Insn::Const { val: Const::CBool(true) });
        function.push_insn(bb3, Insn::Return { val: retval });

        function.seal_entries();
        let cfi = ControlFlowInfo::new(&function);

        assert!(cfi.is_preceded_by(bb1, bb2));
        assert!(cfi.is_succeeded_by(bb2, bb1));
        assert!(cfi.predecessors(bb3).eq(&[bb2]));
     }

     #[test]
     fn test_diamond() {
        let mut function = Function::new(std::ptr::null());

        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        let bb2 = function.new_block(0);
        let bb3 = function.new_block(0);

        let v1 = function.push_insn(bb0, Insn::Const { val: Const::Value(Qfalse) });
        let _ = function.push_insn(bb0, Insn::CondBranch { val: v1, if_true: edge(bb2), if_false: edge(bb1) });
        function.push_insn(bb1, Insn::Jump(edge(bb3)));
        function.push_insn(bb2, Insn::Jump(edge(bb3)));

        let retval = function.push_insn(bb3, Insn::Const { val: Const::CBool(true) });
        function.push_insn(bb3, Insn::Return { val: retval });

        function.seal_entries();
        let cfi = ControlFlowInfo::new(&function);

        assert!(cfi.is_preceded_by(bb2, bb3));
        assert!(cfi.is_preceded_by(bb1, bb3));
        assert!(!cfi.is_preceded_by(bb0, bb3));
        assert!(cfi.is_succeeded_by(bb1, bb0));
        assert!(cfi.is_succeeded_by(bb3, bb1));
     }

     #[test]
     fn test_cfi_deduplicated_successors_and_predecessors() {
         let mut function = Function::new(std::ptr::null());

         let bb0 = function.entry_block;
         let bb1 = function.new_block(0);

         // Construct two separate jump instructions.
         let v1 = function.push_insn(bb0, Insn::Const { val: Const::Value(Qfalse) });
         let _ = function.push_insn(bb0, Insn::CondBranch { val: v1, if_true: edge(bb1), if_false: edge(bb1)});

         let retval = function.push_insn(bb1, Insn::Const { val: Const::CBool(true) });
         function.push_insn(bb1, Insn::Return { val: retval });

         function.seal_entries();
         let cfi = ControlFlowInfo::new(&function);

         assert_eq!(cfi.predecessors(bb1).len(), 1);
         assert_eq!(cfi.successors(bb0).len(), 1);
     }
 }

 /// Test dominator set computations.
 #[cfg(test)]
 mod dom_tests {
     use super::*;
     use insta::assert_snapshot;

     fn edge(target: BlockId) -> BranchEdge {
         BranchEdge { target, args: vec![] }
     }

     fn assert_dominators_contains_self(function: &Function, dominators: &Dominators) {
         for (i, _) in function.blocks.iter().enumerate() {
             // Ensure that each dominating set contains the block itself.
             assert!(dominators.is_dominated_by(BlockId::from(i), BlockId::from(i)));
         }
     }

     #[test]
     fn test_linked_list() {
         let mut function = Function::new(std::ptr::null());

         let entries = function.entries_block;
         let bb0 = function.entry_block;
         let bb1 = function.new_block(0);
         let bb2 = function.new_block(0);
         let bb3 = function.new_block(0);

         function.push_insn(bb0, Insn::Jump(edge(bb1)));
         function.push_insn(bb1, Insn::Jump(edge(bb2)));
         function.push_insn(bb2, Insn::Jump(edge(bb3)));

         let retval = function.push_insn(bb3, Insn::Const { val: Const::CBool(true) });
         function.push_insn(bb3, Insn::Return { val: retval });

         function.seal_entries();
         assert_snapshot!(format!("{}", FunctionPrinter::without_snapshot(&function)), @"
         fn <manual>:
         bb1():
           Jump bb2()
         bb2():
           Jump bb3()
         bb3():
           Jump bb4()
         bb4():
           v3:Any = Const CBool(true)
           Return v3
         ");

         let dominators = Dominators::new(&function);
         assert_dominators_contains_self(&function, &dominators);
         assert_eq!(dominators.dominators(bb0), vec![entries, bb0]);
         assert_eq!(dominators.dominators(bb1), vec![entries, bb0, bb1]);
         assert_eq!(dominators.dominators(bb2), vec![entries, bb0, bb1, bb2]);
         assert_eq!(dominators.dominators(bb3), vec![entries, bb0, bb1, bb2, bb3]);
     }

     #[test]
     fn test_diamond() {
        let mut function = Function::new(std::ptr::null());

        let entries = function.entries_block;
        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        let bb2 = function.new_block(0);
        let bb3 = function.new_block(0);

        let val = function.push_insn(bb0, Insn::Const { val: Const::Value(Qfalse) });
        let _ = function.push_insn(bb0, Insn::CondBranch { val, if_true: edge(bb1), if_false: edge(bb2) });

        function.push_insn(bb2, Insn::Jump(edge(bb3)));
        function.push_insn(bb1, Insn::Jump(edge(bb3)));

        let retval = function.push_insn(bb3, Insn::Const { val: Const::CBool(true) });
        function.push_insn(bb3, Insn::Return { val: retval });

        function.seal_entries();
        assert_snapshot!(format!("{}", FunctionPrinter::without_snapshot(&function)), @"
        fn <manual>:
        bb1():
          v0:Any = Const Value(false)
          CondBranch v0, bb2(), bb3()
        bb2():
          Jump bb4()
        bb3():
          Jump bb4()
        bb4():
          v4:Any = Const CBool(true)
          Return v4
        ");

        let dominators = Dominators::new(&function);
        assert_dominators_contains_self(&function, &dominators);
        assert_eq!(dominators.dominators(bb0), vec![entries, bb0]);
        assert_eq!(dominators.dominators(bb1), vec![entries, bb0, bb1]);
        assert_eq!(dominators.dominators(bb2), vec![entries, bb0, bb2]);
        assert_eq!(dominators.dominators(bb3), vec![entries, bb0, bb3]);
     }

    #[test]
    fn test_complex_cfg() {
        let mut function = Function::new(std::ptr::null());

        let entries = function.entries_block;
        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        let bb2 = function.new_block(0);
        let bb3 = function.new_block(0);
        let bb4 = function.new_block(0);
        let bb5 = function.new_block(0);
        let bb6 = function.new_block(0);
        let bb7 = function.new_block(0);

        function.push_insn(bb0, Insn::Jump(edge(bb1)));

        let v0 = function.push_insn(bb1, Insn::Const { val: Const::Value(Qfalse) });
        let _ = function.push_insn(bb1, Insn::CondBranch { val: v0, if_true: edge(bb2), if_false: edge(bb4) });

        function.push_insn(bb2, Insn::Jump(edge(bb3)));

        let v1 = function.push_insn(bb3, Insn::Const { val: Const::Value(Qfalse) });
        let _ = function.push_insn(bb3, Insn::CondBranch { val: v1, if_true: edge(bb5), if_false: edge(bb7) });

        function.push_insn(bb4, Insn::Jump(edge(bb5)));

        function.push_insn(bb5, Insn::Jump(edge(bb6)));

        function.push_insn(bb6, Insn::Jump(edge(bb7)));

        let retval = function.push_insn(bb7, Insn::Const { val: Const::CBool(true) });
        function.push_insn(bb7, Insn::Return { val: retval });

        function.seal_entries();
        assert_snapshot!(format!("{}", FunctionPrinter::without_snapshot(&function)), @"
        fn <manual>:
        bb1():
          Jump bb2()
        bb2():
          v1:Any = Const Value(false)
          CondBranch v1, bb3(), bb5()
        bb3():
          Jump bb4()
        bb4():
          v4:Any = Const Value(false)
          CondBranch v4, bb6(), bb8()
        bb5():
          Jump bb6()
        bb6():
          Jump bb7()
        bb7():
          Jump bb8()
        bb8():
          v9:Any = Const CBool(true)
          Return v9
        ");

        let dominators = Dominators::new(&function);
        assert_dominators_contains_self(&function, &dominators);
        assert_eq!(dominators.dominators(bb0), vec![entries, bb0]);
        assert_eq!(dominators.dominators(bb1), vec![entries, bb0, bb1]);
        assert_eq!(dominators.dominators(bb2), vec![entries, bb0, bb1, bb2]);
        assert_eq!(dominators.dominators(bb3), vec![entries, bb0, bb1, bb2, bb3]);
        assert_eq!(dominators.dominators(bb4), vec![entries, bb0, bb1, bb4]);
        assert_eq!(dominators.dominators(bb5), vec![entries, bb0, bb1, bb5]);
        assert_eq!(dominators.dominators(bb6), vec![entries, bb0, bb1, bb5, bb6]);
        assert_eq!(dominators.dominators(bb7), vec![entries, bb0, bb1, bb7]);
    }

    #[test]
    fn test_back_edges() {
        let mut function = Function::new(std::ptr::null());

        let entries = function.entries_block;
        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        let bb2 = function.new_block(0);
        let bb3 = function.new_block(0);
        let bb4 = function.new_block(0);
        let bb5 = function.new_block(0);

        let v0 = function.push_insn(bb0, Insn::Const { val: Const::Value(Qfalse) });
        let _ = function.push_insn(bb0, Insn::CondBranch { val: v0, if_true: edge(bb1), if_false: edge(bb4) });

        let v1 = function.push_insn(bb1, Insn::Const { val: Const::Value(Qfalse) });
        let _ = function.push_insn(bb1, Insn::CondBranch { val: v1, if_true: edge(bb2), if_false: edge(bb3) });

        function.push_insn(bb2, Insn::Jump(edge(bb3)));

        function.push_insn(bb4, Insn::Jump(edge(bb5)));

        let v2 = function.push_insn(bb5, Insn::Const { val: Const::Value(Qfalse) });
        let _ = function.push_insn(bb5, Insn::CondBranch { val: v2, if_true: edge(bb3), if_false: edge(bb4) });

        let retval = function.push_insn(bb3, Insn::Const { val: Const::CBool(true) });
        function.push_insn(bb3, Insn::Return { val: retval });

        function.seal_entries();
        assert_snapshot!(format!("{}", FunctionPrinter::without_snapshot(&function)), @"
        fn <manual>:
        bb1():
          v0:Any = Const Value(false)
          CondBranch v0, bb2(), bb5()
        bb2():
          v2:Any = Const Value(false)
          CondBranch v2, bb3(), bb4()
        bb3():
          Jump bb4()
        bb5():
          Jump bb6()
        bb6():
          v6:Any = Const Value(false)
          CondBranch v6, bb4(), bb5()
        bb4():
          v8:Any = Const CBool(true)
          Return v8
        ");

        let dominators = Dominators::new(&function);
        assert_dominators_contains_self(&function, &dominators);
        assert_eq!(dominators.dominators(bb0), vec![entries, bb0]);
        assert_eq!(dominators.dominators(bb1), vec![entries, bb0, bb1]);
        assert_eq!(dominators.dominators(bb2), vec![entries, bb0, bb1, bb2]);
        assert_eq!(dominators.dominators(bb3), vec![entries, bb0, bb3]);
        assert_eq!(dominators.dominators(bb4), vec![entries, bb0, bb4]);
        assert_eq!(dominators.dominators(bb5), vec![entries, bb0, bb4, bb5]);
    }

    #[test]
    fn test_multiple_entry_blocks() {
        let mut function = Function::new(std::ptr::null());

        let entries = function.entries_block;
        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        function.jit_entry_blocks.push(bb1);
        let bb2 = function.new_block(0);

        function.push_insn(bb0, Insn::Jump(edge(bb2)));

        function.push_insn(bb1, Insn::Jump(edge(bb2)));

        let retval = function.push_insn(bb2, Insn::Const { val: Const::CBool(true) });
        function.push_insn(bb2, Insn::Return { val: retval });

        function.seal_entries();
        assert_snapshot!(format!("{}", FunctionPrinter::without_snapshot(&function)), @"
        fn <manual>:
        bb1():
          Jump bb3()
        bb2():
          Jump bb3()
        bb3():
          v2:Any = Const CBool(true)
          Return v2
        ");

        let dominators = Dominators::new(&function);
        assert_dominators_contains_self(&function, &dominators);

        assert_eq!(dominators.dominators(bb0), vec![entries, bb0]);
        assert_eq!(dominators.dominators(bb1), vec![entries, bb1]);
        assert_eq!(dominators.dominators(bb2), vec![entries, bb2]);

        assert!(!dominators.is_dominated_by(bb1, bb2));
    }
 }

 /// Test loop information computation.
#[cfg(test)]
mod loop_info_tests {
    use super::*;
    use insta::assert_snapshot;

    fn edge(target: BlockId) -> BranchEdge {
        BranchEdge { target, args: vec![] }
    }

    #[test]
    fn test_loop_depth() {
        //    ┌─────┐
        //    │ bb0 │
        //    └──┬──┘
        //       │
        //    ┌──▼──┐      ┌─────┐
        //  ┌►│ bb2 ├─────►│ bb1 │
        //  │ └──┬──┘  T   └──┬──┘
        //  │   F│            │
        //  │ ┌──▼──┐         │
        //  │ │ bb3 │         │
        //  │ └─────┘         │
        //  └─────────────────┘
        let mut function = Function::new(std::ptr::null());

        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        let bb2 = function.new_block(0);
        let bb3 = function.new_block(0);

        function.push_insn(bb0, Insn::Jump(edge(bb2)));

        let val = function.push_insn(bb2, Insn::Const { val: Const::Value(Qfalse) });
        let _ = function.push_insn(bb2, Insn::CondBranch { val, if_true: edge(bb1), if_false: edge(bb3) });
        let retval = function.push_insn(bb3, Insn::Const { val: Const::CBool(true) });
        let _ = function.push_insn(bb3, Insn::Return { val: retval });

        function.push_insn(bb1, Insn::Jump(edge(bb2)));

        function.seal_entries();
        let dominators = Dominators::new(&function);
        let loop_info = LoopInfo::new(&dominators);

        assert_snapshot!(format!("{}", FunctionPrinter::without_snapshot(&function)), @"
        fn <manual>:
        bb1():
          Jump bb3()
        bb3():
          v1:Any = Const Value(false)
          CondBranch v1, bb2(), bb4()
        bb2():
          Jump bb3()
        bb4():
          v3:Any = Const CBool(true)
          Return v3
        ");

        assert!(loop_info.is_loop_header(bb2));
        assert!(loop_info.is_back_edge_source(bb1));
        assert_eq!(loop_info.loop_depth(bb1), 1);
    }

    #[test]
    fn test_nested_loops() {
        // ┌─────┐
        // │ bb0 ◄─────┐
        // └──┬──┘     │
        //    │        │
        // ┌──▼──┐     │
        // │ bb1 ◄───┐ │
        // └──┬──┘   │ │
        //    │      │ │
        // ┌──▼──┐   │ │
        // │ bb2 ┼───┘ │
        // └──┬──┘     │
        //    │        │
        // ┌──▼──┐     │
        // │ bb3 ┼─────┘
        // └──┬──┘
        //    │
        // ┌──▼──┐
        // │ bb4 │
        // └─────┘
        let mut function = Function::new(std::ptr::null());

        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        let bb2 = function.new_block(0);
        let bb3 = function.new_block(0);
        let bb4 = function.new_block(0);

        function.push_insn(bb0, Insn::Jump(edge(bb1)));

        function.push_insn(bb1, Insn::Jump(edge(bb2)));

        let cond = function.push_insn(bb2, Insn::Const { val: Const::Value(Qfalse) });
        let _ = function.push_insn(bb2, Insn::CondBranch { val: cond, if_true: edge(bb1), if_false: edge(bb3) });

        let cond = function.push_insn(bb3, Insn::Const { val: Const::Value(Qtrue) });
        let _ = function.push_insn(bb3, Insn::CondBranch { val: cond, if_true: edge(bb0), if_false: edge(bb4) });

        let retval = function.push_insn(bb4, Insn::Const { val: Const::CBool(true) });
        let _ = function.push_insn(bb4, Insn::Return { val: retval });

        function.seal_entries();
        let dominators = Dominators::new(&function);
        let loop_info = LoopInfo::new(&dominators);

        assert_snapshot!(format!("{}", FunctionPrinter::without_snapshot(&function)), @"
        fn <manual>:
        bb1():
          Jump bb2()
        bb2():
          Jump bb3()
        bb3():
          v2:Any = Const Value(false)
          CondBranch v2, bb2(), bb4()
        bb4():
          v4:Any = Const Value(true)
          CondBranch v4, bb1(), bb5()
        bb5():
          v6:Any = Const CBool(true)
          Return v6
        ");

        assert!(loop_info.is_loop_header(bb0));
        assert!(loop_info.is_loop_header(bb1));

        assert_eq!(loop_info.loop_depth(bb0), 1);
        assert_eq!(loop_info.loop_depth(bb1), 2);
        assert_eq!(loop_info.loop_depth(bb2), 2);
        assert_eq!(loop_info.loop_depth(bb3), 1);
        assert_eq!(loop_info.loop_depth(bb4), 0);

        assert!(loop_info.is_back_edge_source(bb2));
        assert!(loop_info.is_back_edge_source(bb3));
    }

    #[test]
    fn test_complex_loops() {
        //        ┌─────┐
        // ┌──────► bb0 │
        // │      └──┬──┘
        // │    ┌────┴────┐
        // │ ┌──▼──┐   ┌──▼──┐
        // │ │ bb1 ◄─┐ │ bb3 ◄─┐
        // │ └──┬──┘ │ └──┬──┘ │
        // │    │    │    │    │
        // │ ┌──▼──┐ │ ┌──▼──┐ │
        // │ │ bb2 ┼─┘ │ bb4 ┼─┘
        // │ └──┬──┘   └──┬──┘
        // │    └────┬────┘
        // │      ┌──▼──┐
        // └──────┼ bb5 │
        //        └──┬──┘
        //           │
        //        ┌──▼──┐
        //        │ bb6 │
        //        └─────┘
        let mut function = Function::new(std::ptr::null());

        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        let bb2 = function.new_block(0);
        let bb3 = function.new_block(0);
        let bb4 = function.new_block(0);
        let bb5 = function.new_block(0);
        let bb6 = function.new_block(0);

        let cond = function.push_insn(bb0, Insn::Const { val: Const::Value(Qfalse) });
        let _ = function.push_insn(bb0, Insn::CondBranch { val: cond, if_true: edge(bb1), if_false: edge(bb3) });

        function.push_insn(bb1, Insn::Jump(edge(bb2)));

        let _ = function.push_insn(bb2, Insn::CondBranch { val: cond, if_true: edge(bb1), if_false: edge(bb5) });

        function.push_insn(bb3, Insn::Jump(edge(bb4)));

        let _ = function.push_insn(bb4, Insn::CondBranch { val: cond, if_true: edge(bb3), if_false: edge(bb5) });

        let _ = function.push_insn(bb5, Insn::CondBranch { val: cond, if_true: edge(bb0), if_false: edge(bb6) });

        let retval = function.push_insn(bb6, Insn::Const { val: Const::CBool(true) });
        let _ = function.push_insn(bb6, Insn::Return { val: retval });

        function.seal_entries();
        let dominators = Dominators::new(&function);
        let loop_info = LoopInfo::new(&dominators);

        assert_snapshot!(format!("{}", FunctionPrinter::without_snapshot(&function)), @"
        fn <manual>:
        bb1():
          v0:Any = Const Value(false)
          CondBranch v0, bb2(), bb4()
        bb2():
          Jump bb3()
        bb3():
          CondBranch v0, bb2(), bb6()
        bb4():
          Jump bb5()
        bb5():
          CondBranch v0, bb4(), bb6()
        bb6():
          CondBranch v0, bb1(), bb7()
        bb7():
          v7:Any = Const CBool(true)
          Return v7
        ");

        assert!(loop_info.is_loop_header(bb0));
        assert!(loop_info.is_loop_header(bb1));
        assert!(!loop_info.is_loop_header(bb2));
        assert!(loop_info.is_loop_header(bb3));
        assert!(!loop_info.is_loop_header(bb5));
        assert!(!loop_info.is_loop_header(bb4));
        assert!(!loop_info.is_loop_header(bb6));

        assert_eq!(loop_info.loop_depth(bb0), 1);
        assert_eq!(loop_info.loop_depth(bb1), 2);
        assert_eq!(loop_info.loop_depth(bb2), 2);
        assert_eq!(loop_info.loop_depth(bb3), 2);
        assert_eq!(loop_info.loop_depth(bb4), 2);
        assert_eq!(loop_info.loop_depth(bb5), 1);
        assert_eq!(loop_info.loop_depth(bb6), 0);

        assert!(loop_info.is_back_edge_source(bb2));
        assert!(loop_info.is_back_edge_source(bb4));
        assert!(loop_info.is_back_edge_source(bb5));
    }

    #[test]
    fn linked_list_non_loop() {
        // ┌─────┐
        // │ bb0 │
        // └──┬──┘
        //    │
        // ┌──▼──┐
        // │ bb1 │
        // └──┬──┘
        //    │
        // ┌──▼──┐
        // │ bb2 │
        // └─────┘
        let mut function = Function::new(std::ptr::null());

        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        let bb2 = function.new_block(0);

        let _ = function.push_insn(bb0, Insn::Jump(edge(bb1)));
        let _ = function.push_insn(bb1, Insn::Jump(edge(bb2)));

        let retval = function.push_insn(bb2, Insn::Const { val: Const::CBool(true) });
        let _ = function.push_insn(bb2, Insn::Return { val: retval });

        function.seal_entries();
        let dominators = Dominators::new(&function);
        let loop_info = LoopInfo::new(&dominators);

        assert_snapshot!(format!("{}", FunctionPrinter::without_snapshot(&function)), @"
        fn <manual>:
        bb1():
          Jump bb2()
        bb2():
          Jump bb3()
        bb3():
          v2:Any = Const CBool(true)
          Return v2
        ");

        assert!(!loop_info.is_loop_header(bb0));
        assert!(!loop_info.is_loop_header(bb1));
        assert!(!loop_info.is_loop_header(bb2));

        assert!(!loop_info.is_back_edge_source(bb0));
        assert!(!loop_info.is_back_edge_source(bb1));
        assert!(!loop_info.is_back_edge_source(bb2));

        assert_eq!(loop_info.loop_depth(bb0), 0);
        assert_eq!(loop_info.loop_depth(bb1), 0);
        assert_eq!(loop_info.loop_depth(bb2), 0);
    }

    #[test]
    fn triple_nested_loop() {
        // ┌─────┐
        // │ bb0 ◄──┐
        // └──┬──┘  │
        //    │     │
        // ┌──▼──┐  │
        // │ bb1 ◄─┐│
        // └──┬──┘ ││
        //    │    ││
        // ┌──▼──┐ ││
        // │ bb2 ◄┐││
        // └──┬──┘│││
        //    │   │││
        // ┌──▼──┐│││
        // │ bb3 ┼┘││
        // └──┬──┘ ││
        //    │    ││
        // ┌──▼──┐ ││
        // │ bb4 ┼─┘│
        // └──┬──┘  │
        //    │     │
        // ┌──▼──┐  │
        // │ bb5 ┼──┘
        // └─────┘
        let mut function = Function::new(std::ptr::null());

        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        let bb2 = function.new_block(0);
        let bb3 = function.new_block(0);
        let bb4 = function.new_block(0);
        let bb5 = function.new_block(0);
        let bb6 = function.new_block(0);

        let cond = function.push_insn(bb0, Insn::Const { val: Const::Value(Qfalse) });
        let _ = function.push_insn(bb0, Insn::Jump(edge(bb1)));
        let _ = function.push_insn(bb1, Insn::Jump(edge(bb2)));
        let _ = function.push_insn(bb2, Insn::Jump(edge(bb3)));
        let _ = function.push_insn(bb3, Insn::CondBranch {val: cond, if_true: edge(bb2), if_false: edge(bb4) });
        let _ = function.push_insn(bb4, Insn::CondBranch {val: cond, if_true: edge(bb1), if_false: edge(bb5) });
        let _ = function.push_insn(bb5, Insn::CondBranch {val: cond, if_true: edge(bb0), if_false: edge(bb6) });
        function.push_insn(bb6, Insn::Unreachable);

        function.seal_entries();
        assert_snapshot!(format!("{}", FunctionPrinter::without_snapshot(&function)), @"
        fn <manual>:
        bb1():
          v0:Any = Const Value(false)
          Jump bb2()
        bb2():
          Jump bb3()
        bb3():
          Jump bb4()
        bb4():
          CondBranch v0, bb3(), bb5()
        bb5():
          CondBranch v0, bb2(), bb6()
        bb6():
          CondBranch v0, bb1(), bb7()
        bb7():
          Unreachable
        ");

        let dominators = Dominators::new(&function);
        let loop_info = LoopInfo::new(&dominators);

        assert!(!loop_info.is_back_edge_source(bb0));
        assert!(!loop_info.is_back_edge_source(bb1));
        assert!(!loop_info.is_back_edge_source(bb2));
        assert!(loop_info.is_back_edge_source(bb3));
        assert!(loop_info.is_back_edge_source(bb4));
        assert!(loop_info.is_back_edge_source(bb5));

        assert_eq!(loop_info.loop_depth(bb0), 1);
        assert_eq!(loop_info.loop_depth(bb1), 2);
        assert_eq!(loop_info.loop_depth(bb2), 3);
        assert_eq!(loop_info.loop_depth(bb3), 3);
        assert_eq!(loop_info.loop_depth(bb4), 2);
        assert_eq!(loop_info.loop_depth(bb5), 1);

        assert!(loop_info.is_loop_header(bb0));
        assert!(loop_info.is_loop_header(bb1));
        assert!(loop_info.is_loop_header(bb2));
        assert!(!loop_info.is_loop_header(bb3));
        assert!(!loop_info.is_loop_header(bb4));
        assert!(!loop_info.is_loop_header(bb5));
    }
 }

/// Test dumping to iongraph format.
#[cfg(test)]
mod iongraph_tests {
    use super::*;
    use insta::assert_snapshot;

    fn edge(target: BlockId) -> BranchEdge {
        BranchEdge { target, args: vec![] }
    }

    #[test]
    fn test_simple_function() {
        let mut function = Function::new(std::ptr::null());
        let bb0 = function.entry_block;

        let retval = function.push_insn(bb0, Insn::Const { val: Const::CBool(true) });
        function.push_insn(bb0, Insn::Return { val: retval });
        function.seal_entries();

        let json = function.to_iongraph_pass("simple");
        assert_snapshot!(json.to_string(), @r#"{"name":"simple", "mir":{"blocks":[{"ptr":4096, "id":0, "loopDepth":0, "attributes":[], "predecessors":[], "successors":[1], "instructions":[{"ptr":4098, "id":2, "opcode":"Entries bb1", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4097, "id":1, "loopDepth":0, "attributes":[], "predecessors":[0], "successors":[], "instructions":[{"ptr":4096, "id":0, "opcode":"Const CBool(true)", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":"Any"}, {"ptr":4097, "id":1, "opcode":"Return v0", "attributes":[], "inputs":[0], "uses":[], "memInputs":[], "type":""}]}]}, "lir":{"blocks":[]}}"#);
    }

    #[test]
    fn test_two_blocks() {
        let mut function = Function::new(std::ptr::null());
        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);

        function.push_insn(bb0, Insn::Jump(edge(bb1)));

        let retval = function.push_insn(bb1, Insn::Const { val: Const::CBool(false) });
        function.push_insn(bb1, Insn::Return { val: retval });

        function.seal_entries();
        let json = function.to_iongraph_pass("two_blocks");
        assert_snapshot!(json.to_string(), @r#"{"name":"two_blocks", "mir":{"blocks":[{"ptr":4096, "id":0, "loopDepth":0, "attributes":[], "predecessors":[], "successors":[1], "instructions":[{"ptr":4099, "id":3, "opcode":"Entries bb1", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4097, "id":1, "loopDepth":0, "attributes":[], "predecessors":[0], "successors":[2], "instructions":[{"ptr":4096, "id":0, "opcode":"Jump bb2()", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4098, "id":2, "loopDepth":0, "attributes":[], "predecessors":[1], "successors":[], "instructions":[{"ptr":4097, "id":1, "opcode":"Const CBool(false)", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":"Any"}, {"ptr":4098, "id":2, "opcode":"Return v1", "attributes":[], "inputs":[1], "uses":[], "memInputs":[], "type":""}]}]}, "lir":{"blocks":[]}}"#);
    }

    #[test]
    fn test_multiple_instructions() {
        let mut function = Function::new(std::ptr::null());
        let bb0 = function.entry_block;

        let val1 = function.push_insn(bb0, Insn::Const { val: Const::CBool(true) });
        function.push_insn(bb0, Insn::Return { val: val1 });

        function.seal_entries();
        let json = function.to_iongraph_pass("multiple_instructions");
        assert_snapshot!(json.to_string(), @r#"{"name":"multiple_instructions", "mir":{"blocks":[{"ptr":4096, "id":0, "loopDepth":0, "attributes":[], "predecessors":[], "successors":[1], "instructions":[{"ptr":4098, "id":2, "opcode":"Entries bb1", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4097, "id":1, "loopDepth":0, "attributes":[], "predecessors":[0], "successors":[], "instructions":[{"ptr":4096, "id":0, "opcode":"Const CBool(true)", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":"Any"}, {"ptr":4097, "id":1, "opcode":"Return v0", "attributes":[], "inputs":[0], "uses":[], "memInputs":[], "type":""}]}]}, "lir":{"blocks":[]}}"#);
    }

    #[test]
    fn test_conditional_branch() {
        let mut function = Function::new(std::ptr::null());
        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        let bb2 = function.new_block(0);

        let cond = function.push_insn(bb0, Insn::Const { val: Const::CBool(true) });
        function.push_insn(bb0, Insn::CondBranch { val: cond, if_true: edge(bb1), if_false: edge(bb2) });

        let retval1 = function.push_insn(bb2, Insn::Const { val: Const::CBool(false) });
        function.push_insn(bb2, Insn::Return { val: retval1 });

        let retval2 = function.push_insn(bb1, Insn::Const { val: Const::CBool(true) });
        function.push_insn(bb1, Insn::Return { val: retval2 });

        function.seal_entries();
        let json = function.to_iongraph_pass("conditional_branch");
        assert_snapshot!(json.to_string(), @r#"{"name":"conditional_branch", "mir":{"blocks":[{"ptr":4096, "id":0, "loopDepth":0, "attributes":[], "predecessors":[], "successors":[1], "instructions":[{"ptr":4102, "id":6, "opcode":"Entries bb1", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4097, "id":1, "loopDepth":0, "attributes":[], "predecessors":[0], "successors":[2, 3], "instructions":[{"ptr":4096, "id":0, "opcode":"Const CBool(true)", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":"Any"}, {"ptr":4097, "id":1, "opcode":"CondBranch v0, bb2(), bb3()", "attributes":[], "inputs":[0], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4098, "id":2, "loopDepth":0, "attributes":[], "predecessors":[1], "successors":[], "instructions":[{"ptr":4100, "id":4, "opcode":"Const CBool(true)", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":"Any"}, {"ptr":4101, "id":5, "opcode":"Return v4", "attributes":[], "inputs":[4], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4099, "id":3, "loopDepth":0, "attributes":[], "predecessors":[1], "successors":[], "instructions":[{"ptr":4098, "id":2, "opcode":"Const CBool(false)", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":"Any"}, {"ptr":4099, "id":3, "opcode":"Return v2", "attributes":[], "inputs":[2], "uses":[], "memInputs":[], "type":""}]}]}, "lir":{"blocks":[]}}"#);
    }

    #[test]
    fn test_loop_structure() {
        let mut function = Function::new(std::ptr::null());

        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        let bb2 = function.new_block(0);
        let bb3 = function.new_block(0);

        function.push_insn(bb0, Insn::Jump(edge(bb2)));

        let val = function.push_insn(bb2, Insn::Const { val: Const::Value(Qfalse) });
        let _ = function.push_insn(bb2, Insn::CondBranch { val, if_true: edge(bb1), if_false: edge(bb3) });
        let retval = function.push_insn(bb3, Insn::Const { val: Const::CBool(true) });
        let _ = function.push_insn(bb3, Insn::Return { val: retval });

        function.push_insn(bb1, Insn::Jump(edge(bb2)));

        function.seal_entries();
        let json = function.to_iongraph_pass("loop_structure");
        assert_snapshot!(json.to_string(), @r#"{"name":"loop_structure", "mir":{"blocks":[{"ptr":4096, "id":0, "loopDepth":0, "attributes":[], "predecessors":[], "successors":[1], "instructions":[{"ptr":4102, "id":6, "opcode":"Entries bb1", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4097, "id":1, "loopDepth":0, "attributes":[], "predecessors":[0], "successors":[3], "instructions":[{"ptr":4096, "id":0, "opcode":"Jump bb3()", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4099, "id":3, "loopDepth":1, "attributes":["loopheader"], "predecessors":[1, 2], "successors":[2, 4], "instructions":[{"ptr":4097, "id":1, "opcode":"Const Value(false)", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":"Any"}, {"ptr":4098, "id":2, "opcode":"CondBranch v1, bb2(), bb4()", "attributes":[], "inputs":[1], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4098, "id":2, "loopDepth":1, "attributes":["backedge"], "predecessors":[3], "successors":[3], "instructions":[{"ptr":4101, "id":5, "opcode":"Jump bb3()", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4100, "id":4, "loopDepth":0, "attributes":[], "predecessors":[3], "successors":[], "instructions":[{"ptr":4099, "id":3, "opcode":"Const CBool(true)", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":"Any"}, {"ptr":4100, "id":4, "opcode":"Return v3", "attributes":[], "inputs":[3], "uses":[], "memInputs":[], "type":""}]}]}, "lir":{"blocks":[]}}"#);
    }

    #[test]
    fn test_multiple_successors() {
        let mut function = Function::new(std::ptr::null());
        let bb0 = function.entry_block;
        let bb1 = function.new_block(0);
        let bb2 = function.new_block(0);

        let cond = function.push_insn(bb0, Insn::Const { val: Const::CBool(true) });
        function.push_insn(bb0, Insn::CondBranch { val: cond, if_true: edge(bb1), if_false: edge(bb2) });

        let retval1 = function.push_insn(bb1, Insn::Const { val: Const::CBool(true) });
        function.push_insn(bb1, Insn::Return { val: retval1 });

        let retval2 = function.push_insn(bb2, Insn::Const { val: Const::CBool(false) });
        function.push_insn(bb2, Insn::Return { val: retval2 });

        function.seal_entries();
        let json = function.to_iongraph_pass("multiple_successors");
        assert_snapshot!(json.to_string(), @r#"{"name":"multiple_successors", "mir":{"blocks":[{"ptr":4096, "id":0, "loopDepth":0, "attributes":[], "predecessors":[], "successors":[1], "instructions":[{"ptr":4102, "id":6, "opcode":"Entries bb1", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4097, "id":1, "loopDepth":0, "attributes":[], "predecessors":[0], "successors":[2, 3], "instructions":[{"ptr":4096, "id":0, "opcode":"Const CBool(true)", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":"Any"}, {"ptr":4097, "id":1, "opcode":"CondBranch v0, bb2(), bb3()", "attributes":[], "inputs":[0], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4098, "id":2, "loopDepth":0, "attributes":[], "predecessors":[1], "successors":[], "instructions":[{"ptr":4098, "id":2, "opcode":"Const CBool(true)", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":"Any"}, {"ptr":4099, "id":3, "opcode":"Return v2", "attributes":[], "inputs":[2], "uses":[], "memInputs":[], "type":""}]}, {"ptr":4099, "id":3, "loopDepth":0, "attributes":[], "predecessors":[1], "successors":[], "instructions":[{"ptr":4100, "id":4, "opcode":"Const CBool(false)", "attributes":[], "inputs":[], "uses":[], "memInputs":[], "type":"Any"}, {"ptr":4101, "id":5, "opcode":"Return v4", "attributes":[], "inputs":[4], "uses":[], "memInputs":[], "type":""}]}]}, "lir":{"blocks":[]}}"#);
    }
 }
