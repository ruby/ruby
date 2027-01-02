# frozen_string_literal: false
require 'test/unit'

class TestRactor < Test::Unit::TestCase
  # Spawning from a Ractor must not block on the main Ractor's $stdout
  def test_spawn_does_not_contend_on_main_ractors_stdout
    assert_separately([], <<~'RUBY', timeout: 60)
      $stdout = File.open(File::NULL, "w")
      writer = Thread.new { loop { $stdout.write("x" * 100 + "\n"); $stdout.flush } }
      r = Ractor.new { 20.times { system(EnvUtil.rubybin, "-e", "") }; :done }
      assert_equal :done, r.value
      writer.kill.join
    RUBY
  end

  # Resolving an aliased, complemented method entry used to run unserialized.
  # The alias definition is shared between the module's own entry and the
  # complemented entry created for the includer, so every Ractor read
  # reference_count != 1 and called rb_method_definition_set(), which releases
  # me->def.  That released the shared definition once per Ractor instead of
  # once: it was freed while the module's own entry still pointed at it, giving
  # a use-after-free on `def`.
  def test_concurrent_aliased_method_entry_resolution
    assert_ractor(<<~'RUBY', timeout: 120)
      ROUNDS = 1000
      N_RACT = 8

      src = +""
      ROUNDS.times do |i|
        src << "module M#{i}; def foo#{i}; #{i}; end; alias bar#{i} foo#{i}; end\n"
        src << "class C#{i}; include M#{i}; end\n"
      end
      eval(src)

      targets = Ractor.make_shareable(ROUNDS.times.map { |i| [Object.const_get(:"C#{i}"), :"bar#{i}"] })

      rs = N_RACT.times.map do
        Ractor.new(targets) do |targets|
          targets.each { |klass, mid| klass.new.__send__(mid) }
          :ok
        end
      end
      assert_equal [:ok] * N_RACT, rs.map(&:value)
    RUBY
  end

  def test_alive_p
    assert_ractor(<<~'RUBY')
      r = Ractor.new { Ractor.receive }
      assert_predicate r, :alive?
      r << :done
      r.join
      assert_not_predicate r, :alive?

      r = Ractor.new do
        Thread.current.report_on_exception = false
        raise "boom"
      end
      assert_raise(Ractor::RemoteError) { r.join }
      assert_not_predicate r, :alive?
    RUBY
  end

  def test_alive_p_after_fork
    omit "fork not supported" unless Process.respond_to?(:fork)
    assert_ractor(<<~'RUBY')
      r = Ractor.new { Ractor.receive }
      assert_predicate r, :alive?
      pid = fork { exit!(r.alive? ? 1 : 0) }
      _, st = Process.wait2(pid)
      assert_predicate st, :success?
      assert_predicate r, :alive?
    RUBY
  end

  def test_monitor_non_port
    assert_ractor(<<~'RUBY')
      r = Ractor.current
      [Object.new, nil, 1, r].each do |obj|
        assert_raise(TypeError) { r.monitor(obj) }
        assert_raise(TypeError) { r.unmonitor(obj) }
      end
    RUBY
  end

  def test_interrupted_join_does_not_keep_ractor_alive
    assert_ractor(<<~'RUBY')
      target = Ractor.new { Ractor.receive }
      50.times do
        Ractor.new(target) do |target|
          th = Thread.new { target.join }
          Thread.pass until th.stop?
          th.kill.join
        end.join
      end
      3.times { GC.start }
      assert_operator ObjectSpace.each_object(Ractor).count, :<, 25
      target << nil
      target.join
    RUBY
  end

  def test_shareability_of_iseq_proc
    assert_raise Ractor::IsolationError do
      foo = []
      Ractor.shareable_proc{ foo }
    end
  end

  def test_shareability_of_method_proc
    # TODO: fix with Ractor.shareable_proc/lambda
=begin
    str = +""

    x = str.instance_exec { proc { to_s } }
    assert_unshareable(x, /Proc\'s self is not shareable/)

    x = str.instance_exec { method(:to_s) }
    assert_unshareable(x, "can not make shareable object for #<Method: String#to_s()>", exception: Ractor::Error)

    x = str.instance_exec { method(:to_s).to_proc }
    assert_unshareable(x, "can not make shareable object for #<Method: String#to_s()>", exception: Ractor::Error)

    x = str.instance_exec { method(:itself).to_proc }
    assert_unshareable(x, "can not make shareable object for #<Method: String(Kernel)#itself()>", exception: Ractor::Error)

    str.freeze

    x = str.instance_exec { proc { to_s } }
    assert_make_shareable(x)

    x = str.instance_exec { method(:to_s) }
    assert_unshareable(x, "can not make shareable object for #<Method: String#to_s()>", exception: Ractor::Error)

    x = str.instance_exec { method(:to_s).to_proc }
    assert_unshareable(x, "can not make shareable object for #<Method: String#to_s()>", exception: Ractor::Error)

    x = str.instance_exec { method(:itself).to_proc }
    assert_unshareable(x, "can not make shareable object for #<Method: String(Kernel)#itself()>", exception: Ractor::Error)
=end
  end

  def test_const_path_tree_grown_in_non_main_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      r = Ractor.new do
        5.times do |round|
          iseqs = 1500.times.map { |i| RubyVM::InstructionSequence.compile("A#{round}::B::C#{i}") }
          GC.start
          50_000.times { Object.new }
          iseqs.each_with_index do |iseq, i|
            loaded = RubyVM::InstructionSequence.load_from_binary(iseq.to_binary)
            insn = loaded.to_a.last.find { |insn| insn.is_a?(Array) && insn[0] == :opt_getconstant_path }
            raise "round #{round}, path #{i}: #{insn.inspect}" unless insn[1] == [:"A#{round}", :B, :"C#{i}"]
          end
        end
        :ok
      end
      assert_equal :ok, r.value
    RUBY
  end

  def test_shareable_proc_define_method_super_method_missing
    assert_ractor(<<~'RUBY', timeout: 30)
      iterations = 1_000_000

      class SuperFromShareableProcMethodMissingBase
        def method_missing(mid, *) = mid
      end

      class SuperFromShareableProcMethodMissingChild < SuperFromShareableProcMethodMissingBase
        BODY = Ractor.shareable_proc { super() }
        define_method(:foo, &BODY)
        define_method(:bar, &BODY)
      end

      [:foo, :bar].map do |mid|
        Ractor.new(mid, iterations) do |mid, iterations|
          obj = SuperFromShareableProcMethodMissingChild.new
          iterations.times do
            got = obj.__send__(mid)
            raise "#{mid} returned #{got.inspect}" unless got == mid
          end
        end
      end.each(&:value)
    RUBY
  end

  def test_shareable_proc_define_method_super_method_entry
    assert_ractor(<<~'RUBY', timeout: 30)
      iterations = 1_000_000

      class SuperFromShareableProcBase
        def foo = :foo
        def bar = :bar
      end

      class SuperFromShareableProcChild < SuperFromShareableProcBase
        BODY = Ractor.shareable_proc { super() }
        define_method(:foo, &BODY)
        define_method(:bar, &BODY)
      end

      [:foo, :bar].map do |mid|
        Ractor.new(mid, iterations) do |mid, iterations|
          obj = SuperFromShareableProcChild.new
          iterations.times do
            got = obj.__send__(mid)
            raise "#{mid} returned #{got.inspect}" unless got == mid
          end
        end
      end.each(&:value)
    RUBY
  end

  def test_super_to_attr_methods_from_ractors
    assert_ractor(<<~'RUBY', timeout: 30)
      iterations = 200_000

      module SuperToAttrMethods
        attr_reader :foo
        attr_writer :bar
      end

      class SuperToAttrMethodsChild
        include SuperToAttrMethods
        def initialize = @foo = 1
        def foo = super
        def bar=(v)
          super
        end
      end

      4.times.map do
        Ractor.new(iterations) do |iterations|
          obj = SuperToAttrMethodsChild.new
          iterations.times do |i|
            obj.bar = i
            raise "foo returned #{obj.foo.inspect}" unless obj.foo == 1
          end
        end
      end.each(&:value)
    RUBY
  end

  def test_shareable_proc_argument_forward
    assert_ractor(<<~'RUBY')
      def foo(*a) = a
      def bar(...) = Ractor.shareable_proc { foo(...) }

      pr = bar(1, 2)
      assert_equal([1, 2], pr.call)
    RUBY
  end

  def test_shareable_proc_unshareable_outer_variable_message
    assert_ractor(<<~'RUBY')
      obj = Object.new
      def obj.inspect = raise("must not be called")
      e = assert_raise(Ractor::IsolationError) do
        Ractor.shareable_proc { obj }
      end
      assert_equal("cannot make a shareable Proc because it can refer to" \
                   " an unshareable instance of Object from variable 'obj'",
                   e.message)
    RUBY
  end

  def test_shareable_proc_outer_variable_access_messages
    a = b = 1
    obj = Object.new
    def obj.yield_in_block = Ractor.shareable_proc { proc { yield } }
    def obj.write_and_yield(x) = Ractor.shareable_proc { [1].each { x = yield } }
    accesses = "can not make a Proc shareable because it accesses outer variables"

    assert_raise_with_message(Ractor::IsolationError, "#{accesses} (a).") { Ractor.shareable_proc { proc { a = 2 } } }
    assert_raise_with_message(Ractor::IsolationError, "#{accesses} (a).") { Ractor.shareable_proc { b; proc { proc { a += 1 } } } }
    assert_raise_with_message(Ractor::IsolationError, "#{accesses} (a).") { Ractor.shareable_proc { begin; raise; rescue; a = 2; end } }
    assert_raise_with_message(Ractor::IsolationError, "#{accesses} (a).") { Ractor.shareable_proc { begin; ensure; a = 2; end } }
    assert_raise_with_message(Ractor::IsolationError, "can not make a Proc shareable because it uses 'yield'.") { obj.yield_in_block {} }
    assert_raise_with_message(Ractor::IsolationError, "#{accesses} (x) and uses 'yield'.") { obj.write_and_yield(1) {} }
  end

  def test_shareable_proc_nested_outer_variable_read
    a = b = 1
    assert_equal(2, Ractor.shareable_proc { proc { a + b }.call }.call)
  end

  # A cref created by instance_exec on an unshareable receiver is published to other
  # Ractors through a method defined under it.  Another Ractor's cref may point at it
  # after the method is gone, so the owner's local GC must not free it.
  def test_cref_published_by_method_outlives_method
    assert_ractor(<<~'RUBY', timeout: 60)
      eval <<~'SETUP'
        CrefPublishedByMethod = Class.new
        Object.new.instance_exec do
          CrefPublishedByMethod.class_eval do
            def foo
              x = Object.new
              x.instance_exec { def self.bar = Module.nesting }
              x
            end
          end
        end
        $inst = Ractor.make_shareable(CrefPublishedByMethod.new.freeze)
      SETUP

      port = Ractor::Port.new
      r = Ractor.new(port) do |pt|
        obj = eval('Ractor.receive.__send__(:foo)')
        pt << :ready
        Ractor.receive
        2000.times.map { obj.bar }.last
      end
      r << $inst
      $inst = nil
      port.receive

      eval('CrefPublishedByMethod.remove_method(:foo)')
      3.times { GC.start }
      keep = []
      400.times { keep << Array.new(20_000) { "aaaaaaaa".dup }; keep.shift if keep.size > 40 }
      r << :go
      assert_equal [], r.value
    RUBY
  end

  # Same as above, with the cref published through an isolated Proc's env.
  def test_cref_published_by_shareable_proc_outlives_proc
    assert_ractor(<<~'RUBY', timeout: 60)
      $pr = eval(<<~'SETUP')
        Object.new.instance_exec do
          Ractor.shareable_proc(self: nil) do
            x = Object.new
            x.instance_exec { def self.bar = Module.nesting }
            x
          end
        end
      SETUP

      port = Ractor::Port.new
      r = Ractor.new(port) do |pt|
        obj = eval('Ractor.receive.call')
        pt << :ready
        Ractor.receive
        2000.times.map { obj.bar }.last
      end
      r << $pr
      $pr = nil
      port.receive

      3.times { GC.start }
      keep = []
      400.times { keep << Array.new(20_000) { "aaaaaaaa".dup }; keep.shift if keep.size > 40 }
      r << :go
      assert_equal [], r.value
    RUBY
  end

  # Proc#refined memoizes its recipe, which holds the crefs, in a VM-wide map.  When the
  # map lives in another objspace, only the recipe keeps the crefs alive.
  def test_cref_held_by_proc_refined_recipe_outlives_local_gc
    assert_ractor(<<~'RUBY', timeout: 60)
      module RefinedInRactor
        refine(String) { def hi = :hi }
      end
      Ractor.make_shareable(RefinedInRactor)

      assert_equal :hi, Object.new.instance_exec { proc { "y".hi } }.refined(RefinedInRactor).call

      r = Ractor.new do
        once = eval('-> { Object.new.instance_exec { proc { "x".hi } }.refined(RefinedInRactor).call }')
        first = once.()
        keep = []
        200.times { keep << Array.new(20_000) { "aaaaaaaa".dup }; keep.shift if keep.size > 20 }
        keep = nil
        Ractor.receive
        3.times { GC.start }
        [first, once.()]
      end
      r << :go
      assert_equal [:hi, :hi], r.value
    RUBY
  end

  # A class's overwritten unshareable ivar values are freed by a local GC: no other
  # Ractor holds them.
  def test_class_ivar_overwritten_value_freed_by_local_gc
    omit 'per-Ractor objspace semantics of the default GC' unless GC.config[:implementation] == 'default'
    assert_ractor(<<~'RUBY', timeout: 60)
      class C; end
      r = Ractor.new { Ractor.receive }
      C.instance_variable_get(:@a) # make sure another Ractor exists while writing
      wm = ObjectSpace::WeakMap.new
      global = GC.stat(:global_gc_count)
      [false, true].each do |full|
        GC.disable
        200.times do |i|
          v = [Object.new]
          wm[v] = i
          C.instance_variable_set(:@a, v)
          C.instance_variable_set(:"@b#{i}", i) if full # also replaces C's fields now and then
        end
        C.instance_variable_set(:@a, nil)
        GC.enable
        GC.start(full_mark: full, global: false)
        # not 0: marking is conservative, and a stale pointer on the machine stack keeps
        # a value alive. Retained as shrefs, all 200 would be.
        assert_not_equal 200, wm.size, "full_mark: #{full}"
      end
      assert_equal global, GC.stat(:global_gc_count)
      r << :done
      r.join
    RUBY
  end

  # The tests below overwrite @a while C has a public copy, which another Ractor's read
  # created. The owner then also writes the copy, and must store a placeholder there: the
  # value itself would become a shref and be kept until a global GC. overwrite_a returns
  # a WeakMap of the n values written. Marking is conservative, so some may stay alive,
  # but as shrefs all n would.
  CLASS_WITH_PUBLIC_FIELDS_OBJ = <<~'RUBY'
    class C
      @a = nil
      def self.set_a(v) = (@a = v)
    end
    port = Ractor::Port.new
    reader = Ractor.new(port) do |pt|
      loop { Ractor.receive; pt << (C.instance_variable_get(:@a) rescue $!.class) }
    end
    read = -> { reader << :read; port.receive }
    assert_nil read.()

    def overwrite_a(n)
      wm = ObjectSpace::WeakMap.new
      n.times do |i|
        v = [Object.new]
        wm[v] = i
        yield v, i
      end
      wm
    end
    global = GC.stat(:global_gc_count)
    GC.disable
  RUBY

  def test_class_ivar_overwritten_with_public_copy_freed_by_local_minor_gc
    omit 'per-Ractor objspace semantics of the default GC' unless GC.config[:implementation] == 'default'
    assert_ractor(CLASS_WITH_PUBLIC_FIELDS_OBJ + <<~'RUBY', timeout: 60)
      n = 200
      wm = overwrite_a(n) { |v| C.instance_variable_set(:@a, v) }
      C.instance_variable_set(:@a, nil)
      GC.enable
      GC.start(full_mark: false, global: false)
      assert_not_equal n, wm.size
      assert_equal global, GC.stat(:global_gc_count)
    RUBY
  end

  def test_class_ivar_overwritten_with_public_copy_freed_by_local_major_gc
    omit 'per-Ractor objspace semantics of the default GC' unless GC.config[:implementation] == 'default'
    assert_ractor(CLASS_WITH_PUBLIC_FIELDS_OBJ + <<~'RUBY', timeout: 60)
      n = 200
      wm = overwrite_a(n) { |v| C.instance_variable_set(:@a, v) }
      C.instance_variable_set(:@a, nil)
      GC.enable
      GC.start(full_mark: true, global: false)
      assert_not_equal n, wm.size
      assert_equal global, GC.stat(:global_gc_count)
    RUBY
  end

  # The setivar inline cache writes the copy through another function.
  def test_class_ivar_overwritten_through_inline_cache_with_public_copy_freed_by_local_gc
    omit 'per-Ractor objspace semantics of the default GC' unless GC.config[:implementation] == 'default'
    assert_ractor(CLASS_WITH_PUBLIC_FIELDS_OBJ + <<~'RUBY', timeout: 60)
      n = 200
      wm = overwrite_a(n) { |v| C.set_a(v) }
      C.set_a(nil)
      GC.enable
      GC.start(full_mark: false, global: false)
      assert_not_equal n, wm.size
      assert_equal global, GC.stat(:global_gc_count)
    RUBY
  end

  # A new ivar drops the copy, and the next read by the other Ractor has it built again.
  def test_class_ivar_overwritten_while_public_copy_is_rebuilt_freed_by_local_gc
    omit 'per-Ractor objspace semantics of the default GC' unless GC.config[:implementation] == 'default'
    assert_ractor(CLASS_WITH_PUBLIC_FIELDS_OBJ + <<~'RUBY', timeout: 60)
      n = 200
      wm = overwrite_a(n) do |v, i|
        C.instance_variable_set(:@a, v)
        C.instance_variable_set(:"@b#{i}", i)
        assert_equal Ractor::IsolationError, read.() if i % 20 == 0
      end
      C.instance_variable_set(:@a, nil)
      GC.enable
      GC.start(full_mark: true, global: false)
      assert_not_equal n, wm.size
      assert_equal global, GC.stat(:global_gc_count)
    RUBY
  end

  # Another Ractor reads a class's ivars from a copy its owner keeps current, also
  # when the owner writes through the setivar inline cache.
  def test_class_ivar_write_seen_by_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      class C
        @x = 0
        @frozen_later = [1]
        def self.set_x(v) = (@x = v)
      end
      r = Ractor.new do
        loop do
          klass, ivar, port = Ractor.receive
          port.send(klass.instance_variable_get(ivar)) rescue port.send($!.class)
        end
      end
      port = Ractor::Port.new
      ask = ->(klass, ivar) { r.send([klass, ivar, port]); port.receive }

      assert_equal (0...30).to_a, 30.times.map { |i| C.set_x(i); ask.(C, :@x) }

      added = 20.times.map do |i|
        k = Class.new { @a = 0; def self.add(v) = (@later = v) }
        ask.(k, :@a)
        k.add(i)
        ask.(k, :@later)
      end
      assert_equal (0...20).to_a, added

      assert_equal Ractor::IsolationError, ask.(C, :@frozen_later)
      C.instance_variable_get(:@frozen_later).freeze
      assert_equal [1], ask.(C, :@frozen_later)
    RUBY
  end

  def test_class_ivar_removed_in_place_seen_by_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      module M; refine(String) {}; end
      M.instance_variable_set(:@a, 1)
      M.instance_variable_set(:@b, 2)
      M.remove_instance_variable(:@a)
      got = Ractor.new { [M.instance_variable_get(:@a), M.instance_variables] }.value
      assert_equal [nil, [:@b]], got
    RUBY
  end

  # A field without an @ name (set from C) is stored with the class's ivars, which only its
  # owner may write: another Ractor used to write the owner's fields in place.
  def test_class_internal_field_write_by_another_ractor_raises
    assert_ractor(<<~'RUBY', require: 'socket', timeout: 60)
      Socket.tcp_fast_fallback = true
      got = Ractor.new { (Socket.tcp_fast_fallback = false) rescue $!.class }.value
      assert_equal Ractor::IsolationError, got
      assert_equal true, Socket.tcp_fast_fallback
    RUBY
  end

  def test_class_internal_field_written_by_owner_seen_by_another_ractor
    assert_ractor(<<~'RUBY', require: 'socket', timeout: 60)
      Socket.tcp_fast_fallback = true
      assert_equal true, Ractor.new { Socket.tcp_fast_fallback }.value
      Socket.tcp_fast_fallback = false
      assert_equal false, Ractor.new { Socket.tcp_fast_fallback }.value
    RUBY
  end

  # Another Ractor skips an ancestor that does not hold the class variable by the shape in
  # the class. It does so without asking the ancestor's owner (no round-trip).
  def test_inherited_cvar_read_by_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      class Base; @@x = 1; end
      class Mid < Base; @mid = 1; end
      class Leaf < Mid; end
      assert_equal 1, Ractor.new { Leaf.class_variable_get(:@@x) }.value
    RUBY
  end

  def test_cvar_from_included_module_read_by_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      module M; @@x = 1; end
      class Base; end
      class Leaf < Base; include M; end
      assert_equal 1, Ractor.new { Leaf.class_variable_get(:@@x) }.value
    RUBY
  end

  # An ancestor skipped once must be found once its owner sets the variable there.
  def test_cvar_set_on_ancestor_after_another_ractor_read_through_it
    assert_ractor(<<~'RUBY', timeout: 60)
      class Base; end
      class Leaf < Base; end
      assert_equal false, Ractor.new { Leaf.class_variable_defined?(:@@x) }.value
      Base.class_variable_set(:@@x, 2)
      assert_equal 2, Ractor.new { Leaf.class_variable_get(:@@x) }.value
    RUBY
  end

  # A too-complex ancestor's shape does not name its fields: its owner is asked.
  def test_inherited_cvar_read_through_too_complex_ancestor_by_another_ractor
    omit "needs RubyVM::Shape" unless defined?(RubyVM::Shape)
    assert_ractor(<<~'RUBY', timeout: 60)
      class Base; @@x = 1; end
      class Mid < Base; end
      (RubyVM::Shape::SHAPE_MAX_FIELDS + 1).times { |i| Mid.instance_variable_set(:"@a#{i}", i) }
      assert_predicate RubyVM::Shape.of(Mid), :complex?
      class Leaf < Mid; end
      assert_equal 1, Ractor.new { Leaf.class_variable_get(:@@x) }.value
    RUBY
  end

  # A class's shape is that of its fields_obj, which only the owner may read: it frees a
  # replaced one in a local GC. Another Ractor reads the copy of the shape in the class.
  def test_shape_of_class_by_another_ractor
    omit "needs RubyVM::Shape" unless defined?(RubyVM::Shape)
    assert_ractor(<<~'RUBY', timeout: 60)
      class C
        @a = 1
      end
      assert_equal RubyVM::Shape.of(C).id, Ractor.new { RubyVM::Shape.of(C).id }.value
    RUBY
  end

  def test_shape_of_class_by_another_ractor_follows_owner_writes
    omit "needs RubyVM::Shape" unless defined?(RubyVM::Shape)
    assert_ractor(<<~'RUBY', timeout: 60)
      class C
        @a = 1
      end
      before = Ractor.new { RubyVM::Shape.of(C).id }.value
      20.times { |i| C.instance_variable_set(:"@b#{i}", i) } # replaces C's fields_obj
      after = Ractor.new { RubyVM::Shape.of(C).id }.value
      assert_not_equal before, after
      assert_equal RubyVM::Shape.of(C).id, after
    RUBY
  end

  def test_shape_of_class_without_ivars_by_another_ractor
    omit "needs RubyVM::Shape" unless defined?(RubyVM::Shape)
    assert_ractor(<<~'RUBY', timeout: 60)
      class C; end
      assert_equal RubyVM::Shape.of(C).id, Ractor.new { RubyVM::Shape.of(C).id }.value
    RUBY
  end

  # Kernel#inspect walks the ivar values. Another Ractor walks the class's public copy,
  # where an unshareable value is a placeholder that used to reach rb_class_of.
  def test_kernel_inspect_of_class_with_unshareable_ivar_by_another_ractor_raises
    assert_ractor(<<~'RUBY', timeout: 60)
      class C
        @ok = 1
        @bad = [+"x"]
      end
      got = Ractor.new { Kernel.instance_method(:inspect).bind_call(C) rescue $!.class }.value
      assert_equal Ractor::IsolationError, got
    RUBY
  end

  def test_kernel_inspect_of_class_with_shareable_ivars_by_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      class C
        @a = 1
        @b = :sym
      end
      got = Ractor.new { Kernel.instance_method(:inspect).bind_call(C) }.value
      assert_match(/ @a=1, @b=:sym>\z/, got)
    RUBY
  end

  # A frozen value not yet flagged shareable is a placeholder too, until the owner is asked.
  def test_kernel_inspect_of_class_with_frozen_ivar_by_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      class C
        @frozen = [1, 2].freeze
      end
      got = Ractor.new { Kernel.instance_method(:inspect).bind_call(C) }.value
      assert_match(/ @frozen=\[1, 2\]>\z/, got)
    RUBY
  end

  # rb_ivar_foreach, the C API, hands each value to its callback as it walks. Kernel#inspect
  # above goes through the buffered variant.
  def test_rb_ivar_foreach_of_class_with_shareable_ivars_by_another_ractor
    assert_ractor(<<~'RUBY', require: '-test-/class', timeout: 60)
      class C
        @a = 1
        @b = :sym
      end
      assert_equal [[:@a, 1], [:@b, :sym]], Ractor.new { Bug::Class.ivar_foreach(C) }.value
    RUBY
  end

  def test_rb_ivar_foreach_of_class_with_unshareable_ivar_by_another_ractor_raises
    assert_ractor(<<~'RUBY', require: '-test-/class', timeout: 60)
      class C
        @ok = 1
        @bad = [+"x"]
      end
      got = Ractor.new { Bug::Class.ivar_foreach(C) rescue $!.class }.value
      assert_equal Ractor::IsolationError, got
    RUBY
  end

  def test_rb_ivar_foreach_of_class_with_frozen_ivar_by_another_ractor
    assert_ractor(<<~'RUBY', require: '-test-/class', timeout: 60)
      class C
        @frozen = [1, 2].freeze
      end
      assert_equal [[:@frozen, [1, 2]]], Ractor.new { Bug::Class.ivar_foreach(C) }.value
    RUBY
  end

  # The names need no value, so listing them neither asks the owner nor raises.
  def test_instance_variables_of_class_with_unshareable_ivar_by_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      class C
        @ok = 1
        @bad = [+"x"]
      end
      assert_equal [:@ok, :@bad], Ractor.new { C.instance_variables }.value
    RUBY
  end

  def test_class_variables_of_class_with_unshareable_cvar_by_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      class C
        @@ok = 1
        @@bad = [+"x"]
      end
      assert_equal [:@@ok, :@@bad], Ractor.new { C.class_variables }.value
    RUBY
  end

  # The write after the removal used the new shape's index on the old-shaped public copy.
  def test_class_ivar_written_after_in_place_removal_seen_by_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      module M; refine(String) {}; end
      M.instance_variable_set(:@a, 1)
      M.instance_variable_set(:@b, 2)
      M.remove_instance_variable(:@a)
      M.instance_variable_set(:@b, 3)
      assert_equal 3, Ractor.new { M.instance_variable_get(:@b) }.value
    RUBY
  end

  # remove_class_variable takes the same in-place path.
  def test_class_cvar_removed_in_place_seen_by_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      module M; refine(String) {}; end
      M.class_variable_set(:@@c, 4)
      M.class_variable_set(:@@d, 5)
      M.remove_class_variable(:@@c)
      M.class_variable_set(:@@d, 6)
      got = Ractor.new { [M.class_variable_defined?(:@@c), M.class_variable_get(:@@d)] }.value
      assert_equal [false, 6], got
    RUBY
  end

  # A Proc#refined made by one Ractor and called by another runs under the recipe's
  # crefs, so they must have been made shareable.
  def test_proc_refined_from_another_ractor_uses_shareable_crefs
    assert_ractor(<<~'RUBY', timeout: 60)
      module RefinedAcrossRactors
        refine(String) { def hi = :hi }
      end
      Ractor.make_shareable(RefinedAcrossRactors)
      RefinedProc = Ractor.make_shareable(
        Object.new.instance_exec { Ractor.shareable_proc { ["x".hi, Module.nesting] } }.refined(RefinedAcrossRactors))
      3.times { GC.start }
      r = Ractor.new { 100.times.map { RefinedProc.call }.last }
      assert_equal [:hi, []], r.value
    RUBY
  end

  # `using` inside a shareable Proc replaces the cref in its shared env.  Another Ractor's
  # cref may point at the replaced one, so its owner's local GC must not free it.
  def test_cref_replaced_by_using_in_shareable_proc_outlives_local_gc
    assert_ractor(<<~'RUBY', timeout: 60)
      module UsingInRactor
        refine(String) { def hi = :hi }
      end
      Ractor.make_shareable(UsingInRactor)
      module UsingHolder; end

      PR = eval(<<~'SETUP')
        Object.new.instance_exec do
          Ractor.shareable_proc(self: UsingHolder) do |u|
            using UsingInRactor if u
            Object.new.instance_exec { proc { Module.nesting } }
          end
        end
      SETUP

      eval('PR.(true)')
      port = Ractor::Port.new
      r = Ractor.new(port) do |pt|
        q = eval('PR.(false)')
        pt << :ready
        Ractor.receive
        2000.times.map { q.call }.last
      end
      port.receive
      eval('PR.(true)')
      3.times { GC.start }
      keep = []
      400.times { keep << Array.new(20_000) { "aaaaaaaa".dup }; keep.shift if keep.size > 40 }
      r << :go
      assert_equal [], r.value
    RUBY
  end

  # A cref inherits its parent's refinements table, so a Ractor running under a
  # published cref puts the owner's table in its own crefs, and publishes it again
  # if it defines a method there.
  def test_refinements_of_published_cref_used_from_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      module RefinedAcrossCrefs
        refine(String) { def r = :refined }
      end
      module RefinedAcrossCrefs2
        refine(String) { def r2 = :r2 }
      end
      Ractor.make_shareable(RefinedAcrossCrefs)
      Ractor.make_shareable(RefinedAcrossCrefs2)

      using RefinedAcrossCrefs
      module CrefRefinementsHolder
        def self.run = Object.new.instance_eval { "x".r }
        def self.publish = Class.new.class_eval { def z = "x".r; new.z }
      end
      def cref_refinements_toplevel = "x".r
      using RefinedAcrossCrefs2
      def cref_refinements_toplevel2 = ["x".r, "x".r2]

      r = Ractor.new do
        [CrefRefinementsHolder.run, CrefRefinementsHolder.publish,
         cref_refinements_toplevel, cref_refinements_toplevel2]
      end
      assert_equal [:refined, :refined, :refined, [:refined, :r2]], r.value
      GC.start
    RUBY
  end

  # A refine block's cref uses its module's activated refinements table, which later
  # refine calls add to after methods under it have been published.
  def test_refine_block_refinements_from_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      module RefineBlockAcrossRactors
        refine(String) { def a = b; def c = Object.new.instance_eval { "z".b } }
        refine(String) { def b = :b }
      end
      Ractor.make_shareable(RefineBlockAcrossRactors)
      using RefineBlockAcrossRactors
      r = Ractor.new { ["x".a, "x".c, Class.new { def m = "y".a; self }.new.m] }
      assert_equal [:b, :b, :b], r.value
    RUBY
  end

  def test_shareability_error_uses_inspect
    x = (+"").instance_exec { method(:to_s) }
    def x.to_s
      raise "this should not be called"
    end
    assert_unshareable(x, "can not make shareable object for #<Method: String#to_s()> because it refers unshareable objects", exception: Ractor::Error)
  end

  def test_sending_exception_with_backtrace
    assert_ractor(<<~'RUBY')
      def build_error
        raise "Test"
      rescue => error
        error
      end

      error = build_error
      refute_empty error.backtrace
      refute_empty error.backtrace_locations

      backtrace, backtrace_locations = Ractor.new(error) do |error2|
        [error2.backtrace, error2.backtrace_locations]
      end.value

      assert_equal error.backtrace, backtrace
      refute_empty backtrace_locations
    RUBY
  end

  def test_sending_exception_with_array_backtrace
    assert_ractor(<<~'RUBY')
      error = StandardError.new
      error.set_backtrace(["foo", "bar"])
      refute_empty error.backtrace
      assert_nil error.backtrace_locations

      backtrace, backtrace_locations = Ractor.new(error) do |error2|
        [error2.backtrace, error2.backtrace_locations]
      end.value

      assert_equal error.backtrace, backtrace
      assert_nil backtrace_locations
    RUBY
  end

  def test_sending_object_with_broken_clone
    # Ractor copy used to call the user-visible #clone, and one returning self handed
    # the receiver the sender's object. #clone is no longer called at all; the
    # singleton class that defining it creates is dropped, as #dup would.
    assert_ractor(<<~'RUBY')
      o = Object.new
      def o.clone
        raise "clone called"
      end
      copy = Ractor.new(o) { |x| x }.value
      refute_same o, copy
      assert_instance_of Object, copy
      assert_empty copy.singleton_methods
    RUBY
  end

  def test_default_thread_group
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      Warning[:experimental] = false

      main_ractor_id = Thread.current.group.object_id
      ractor_id = Ractor.new { Thread.current.group.object_id }.value
      refute_equal main_ractor_id, ractor_id
    end;
  end
  def test_ractor_with_live_threads_terminates_without_waiting
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      # A Ractor that ends while a thread of its own is still running used to sit out
      # the one second poll in rb_thread_terminate_all(), once per Ractor.  Measure
      # against the same Ractors without a live thread, so that a busy machine, which
      # makes both of them slow, does not decide this.
      n = 5
      elapsed = ->(&blk) {
        t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
        n.times { blk.call }
        Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0
      }

      base = elapsed.call { assert_equal :done, Ractor.new { :done }.value }
      live = elapsed.call { assert_equal :done, Ractor.new { Thread.new { sleep 10 }; :done }.value }

      # the bug costs a second per Ractor, so #{n} seconds here
      assert_operator live, :<, base + 2.0,
                      "#{n} Ractors with a live thread took #{live}s, without one #{base}s"
    RUBY
  end


  def test_new_port_during_teardown
    assert_in_out_err(%w[-W0], <<~'RUBY', %w[closed done], [], success: true)
      worker = Ractor.new do
        ready = Thread::Queue.new
        Thread.new do
          begin
            ready << true
            sleep
          ensure
            begin
              Ractor::Port.new
            rescue Ractor::ClosedError
              puts "closed"
            end
          end
        end
        ready.pop
        :done
      end
      puts worker.value
    RUBY
  end

  def test_class_instance_variables
    assert_ractor(<<~'RUBY')
      # Once we're in multi-ractor mode, the codepaths
      # for class instance variables are a bit different.
      Ractor.new {}.value

      class TestClass
        @a = 1
        @b = 2
        @c = 3
        @d = 4
      end

      assert_equal 4, TestClass.remove_instance_variable(:@d)
      assert_nil TestClass.instance_variable_get(:@d)
      assert_equal 4, TestClass.instance_variable_set(:@d, 4)
      assert_equal 4, TestClass.instance_variable_get(:@d)
    RUBY
  end


  def test_class_variables
    # [Bug #22072]
    assert_ractor(<<~'RUBY')
      module Foo
        def self.foo = @@foo
      end

      Foo.class_variable_set(:@@foo, 1)

      10.times { |i| Foo.class_variable_set(:"@@bar#{i}", i) }

      assert_equal(Foo.foo, 1)
    RUBY
  end

  def test_class_variable_set_on_included_module_then_compact
    # Under multi-Ractor, rb_cvar_set replaces the module's cvc_tbl with a dup.
    # ICLASSes used to keep an unmarked alias to the old table, which compaction
    # then dereferenced after the table was freed.
    assert_ractor(<<~'RUBY')
      modules = Array.new(1000) { Module.new }
      modules.each { |m| m.class_variable_set(:@@a, 1) }
      classes = modules.map { |m| Class.new { include m } }
      modules.each { |m| m.class_variable_set(:@@b, 2) }

      GC.start
      Process.warmup
      Process.warmup

      assert_equal([1, 2], [classes.last.class_variable_get(:@@a), classes.last.class_variable_get(:@@b)])
    RUBY
  end

  # [Bug #22419] a deep-frozen class field is made shareable by its owner Ractor
  def test_read_frozen_class_fields_of_main
    assert_ractor(<<~'RUBY')
      class C
        @iv = Set[1, 2].freeze
        CONST = ["c".dup.freeze].freeze
        SET = Set[:a].freeze
        @@cv = ["v".dup.freeze].freeze
        def self.cv = @@cv
      end
      r = Ractor.new { [C.instance_variable_get(:@iv).include?(1), C::CONST, C::SET.include?(:a), C.cv] }.value
      assert_equal [true, ["c"], true, ["v"]], r
      assert_predicate C::CONST, :frozen?
      assert Ractor.shareable?(C::CONST)
    RUBY
  end

  def test_stream_closed_special_exception_in_non_main_ractor
    assert_ractor(<<~'RUBY')
      r = Ractor.new do
        IO.pipe do |r, w|
          th = Thread.new do
            r.gets
          rescue IOError => e
            e
          end
          Thread.pass until th.stop?
          r.close
          e = th.value
          [e.class, e.message, Ractor.shareable?(e.message)]
        end
      end
      assert_equal [IOError, "stream closed in another thread", true], r.value
    RUBY
  end

  def test_kept_reply_port_passes_verify
    assert_ractor(<<~'RUBY')
      owner = Ractor.new { c = Class.new; c.const_set(:V, ["x".dup.freeze].freeze); Ractor.main << c; Ractor.receive }
      c = Ractor.receive
      sleep 0.1 # let the owner block in Ractor.receive, so main waits on its kept reply port
      assert_equal ["x"], c::V
      GC.verify_internal_consistency # the Ractor object (shareable) refers to that port
      owner << :done
      owner.join
    RUBY
  end

  def test_join_on_kept_reply_port
    assert_ractor(<<~'RUBY')
      # many joins reuse one port; a Ractor that terminated before the join answers at once
      rs = 50.times.map { Ractor.new { 1 } }
      rs.each(&:join)
      rs.each(&:join)
      GC.verify_internal_consistency # the Ractor object (shareable) refers to the kept port

      # a join given up while the token may still come: the next join must not see that token
      r = Ractor.new { Ractor.receive }
      th = Thread.new { r.join }
      Thread.pass until th.status == "sleep"
      th.kill.join
      r << :go
      assert_same r, r.join
      Ractor.new { Ractor.receive }.tap { |r2| r2 << :go }.join
      assert_equal 1, Ractor.new { 1 }.value

      # two threads joining at once: one has the kept port, the other makes its own
      r1, r2 = Ractor.new { Ractor.receive }, Ractor.new { Ractor.receive }
      t1 = Thread.new { r1.join }
      t2 = Thread.new { r2.join }
      Thread.pass until t1.status == "sleep" && t2.status == "sleep"
      r2 << :go; t2.join
      r1 << :go; t1.join
      assert_raise(Ractor::RemoteError) { Ractor.new { Thread.current.report_on_exception = false; raise "boom" }.join }
    RUBY
  end

  def test_require_on_kept_reply_port
    assert_ractor(<<~'RUBY')
      # require asks main and waits on the kept port of the requesting Ractor, many times
      r = Ractor.new do
        20.times.map { require "set"; require "English" }
        begin
          require "no_such_feature_#{$$}"
        rescue LoadError => e
          e.class
        end
      end
      assert_equal LoadError, r.value
    RUBY
  end

  def test_port_cannot_be_reinitialized
    assert_ractor(<<~'RUBY')
      port = Ractor::Port.new
      assert_raise(TypeError) { Ractor::Port.allocate }
      assert_raise(TypeError) { port.dup }
      assert_raise(TypeError) { port.clone }
      assert_raise(FrozenError) { port.__send__(:initialize_copy, Ractor::Port.new) }

      # another Ractor must not be able to take the port over
      r = Ractor.new(port) do |pt|
        pt.__send__(:initialize)
        pt.receive(timeout: 0)
      rescue Ractor::Error
        :not_owner
      end
      assert_equal :not_owner, r.value

      port << :ok
      assert_equal :ok, port.receive
    RUBY
  end

  def test_read_frozen_class_fields_of_non_main
    assert_ractor(<<~'RUBY')
      port = Ractor::Port.new
      owner = Ractor.new(port) do |pt|
        c = Class.new
        c.instance_variable_set(:@iv, ["i".dup.freeze].freeze)
        c.const_set(:CONST, ["c".dup.freeze].freeze)
        c.class_variable_set(:@@cv, ["v".dup.freeze].freeze)
        pt << c
        Ractor.receive
      end
      c = port.receive
      read = ->(k) { [k.instance_variable_get(:@iv), k::CONST, k.class_variable_get(:@@cv)] }
      assert_equal [["i"], ["c"], ["v"]], read.(c)
      assert_equal [["i"], ["c"], ["v"]], Ractor.new(c) { |k| [k.instance_variable_get(:@iv), k::CONST, k.class_variable_get(:@@cv)] }.value
      owner << :done
      owner.join
    RUBY
  end

  # The owner could be asleep when another Ractor needs it to make a frozen value
  # shareable: the request has to wake it.
  def test_read_frozen_class_ivar_of_sleeping_owner
    assert_ractor(<<~'RUBY', timeout: 30)
      port = Ractor::Port.new
      Ractor.new(port) do |pt|
        c = Class.new
        c.instance_variable_set(:@ok, ["i".dup.freeze].freeze)
        pt << c
        sleep
      end
      c = port.receive
      assert_equal ["i"], c.instance_variable_get(:@ok)
    RUBY
  end

  def test_read_frozen_class_fields_of_terminated_owner
    assert_ractor(<<~'RUBY')
      port = Ractor::Port.new
      owner = Ractor.new(port) do |pt|
        c = Class.new
        c.instance_variable_set(:@iv, [Set[1].freeze, "i".dup.freeze].freeze)
        c.const_set(:CONST, ["c".dup.freeze].freeze)
        # a Set's elements are reached through its T_DATA mark function
        c.const_set(:SET, Set[["s".dup.freeze].freeze].freeze)
        c.const_set(:BAD_SET, Set[[+"b"]].freeze)
        pt << c
        :done
      end
      c = port.receive
      Thread.pass until owner.inspect.include?("terminated")
      # nobody has absorbed the owner's objspace yet
      r = Ractor.new(c) { |k| [k.instance_variable_get(:@iv)[0].include?(1), k::CONST] }.value
      assert_equal [true, ["c"]], r
      r = Ractor.new(c) { |k| [Ractor.shareable?(k::SET.first), (k::BAD_SET rescue $!.class)] }.value
      assert_equal [true, Ractor::IsolationError], r
      assert_equal :done, owner.value
      GC.start
      assert_equal ["c"], c::CONST
    RUBY
  end

  # A terminated owner's class keeps its owner id, so every Ractor reads its ivars as a
  # non-owner. Each test below starts from this: c is such a class, and its owner's
  # objspace has not been absorbed yet.
  TERMINATED_OWNER_CLASS = <<~'RUBY'
    def read(k)
      [k.instance_variable_get(:@n), k.instance_variable_get(:@ok), k.instance_variable_get(:@none)]
    end
    def read_bad(k) = (k.instance_variable_get(:@bad) rescue $!.class)

    port = Ractor::Port.new
    owner = Ractor.new(port) do |pt|
      c = Class.new
      c.instance_variable_set(:@n, 1)
      c.instance_variable_set(:@ok, ["i".dup.freeze].freeze)
      c.instance_variable_set(:@bad, [+"b"])
      pt << c
      :done
    end
    c = port.receive
    Thread.pass until owner.inspect.include?("terminated") # owner becomes orphan
  RUBY

  # Nobody has absorbed the owner's objspace: the reader answers for the owner itself.
  def test_read_class_ivars_of_unabsorbed_terminated_owner
    assert_ractor(TERMINATED_OWNER_CLASS + <<~'RUBY', timeout: 60)
      2.times { assert_equal [1, ["i"], nil], Ractor.new(c) { |k| read(k) }.value }
    RUBY
  end

  def test_read_unshareable_class_ivar_of_unabsorbed_terminated_owner
    assert_ractor(TERMINATED_OWNER_CLASS + <<~'RUBY', timeout: 60)
      2.times { assert_equal Ractor::IsolationError, Ractor.new(c) { |k| read_bad(k) }.value }
    RUBY
  end

  def test_class_instance_variables_of_unabsorbed_terminated_owner
    assert_ractor(TERMINATED_OWNER_CLASS + <<~'RUBY', timeout: 60)
      assert_equal [:@n, :@ok, :@bad], Ractor.new(c) { |k| k.instance_variables }.value
    RUBY
  end

  # in_child runs its block in a forked child and returns the block's value. Only the
  # forking Ractor exists in the child.
  IN_FORKED_CHILD = <<~'RUBY'
    def in_child
      rd, wr = IO.pipe
      pid = fork do
        rd.close
        wr.write(Marshal.dump(yield))
        wr.close
        exit!(0)
      end
      wr.close
      result = rd.read
      _, status = Process.waitpid2(pid)
      assert_predicate status, :success?
      Marshal.load(result)
    end
  RUBY

  # The child inherits the class's public copy, which must follow the removal there too.
  def test_fork_child_removes_class_ivar_seen_by_new_ractor
    omit "fork not supported" unless Process.respond_to?(:fork)
    assert_ractor(IN_FORKED_CHILD + <<~'RUBY', timeout: 60)
      class C; @x = 1; @y = 2; end
      assert_equal 1, Ractor.new { C.instance_variable_get(:@x) }.value
      got = in_child do
        C.remove_instance_variable(:@x)
        C.instance_variable_set(:@y, 3)
        Ractor.new { [C.instance_variable_get(:@x), C.instance_variable_get(:@y), C.instance_variables] }.value
      end
      assert_equal [nil, 3, [:@y]], got
    RUBY
  end

  # The class's owner is alive at the fork, so in the child it is gone, with its objects
  # in an objspace nobody holds. The child's main Ractor makes the frozen value shareable
  # there itself, under the VM lock: a child left in single-Ractor mode did not take that
  # lock and raised Ractor::IsolationError.
  def test_fork_child_main_reads_frozen_class_ivar_of_owner_lost_in_fork
    omit "fork not supported" unless Process.respond_to?(:fork)
    assert_ractor(IN_FORKED_CHILD + <<~'RUBY', timeout: 60)
      port = Ractor::Port.new
      owner = Ractor.new(port) do |pt|
        c = Class.new
        c.instance_variable_set(:@ok, ["i".dup.freeze].freeze)
        pt << c
        Ractor.receive
      end
      c = port.receive
      assert_equal ["i"], in_child { c.instance_variable_get(:@ok) }
      owner << :done
      owner.join
    RUBY
  end

  # A module with refinements keeps an unshareable internal value in its public copy.
  # Freezing the module changes the shape of its fields but not of the copy, so recording
  # that @later became shareable builds a new copy. With the owner terminated and not
  # joined, the reader builds it, copying a value that lives in the dead owner's objspace:
  # the write barrier used to reject that.
  def test_read_class_ivar_rebuilds_public_copy_of_unabsorbed_terminated_owner
    assert_ractor(<<~'RUBY', timeout: 60)
      port = Ractor::Port.new
      owner = Ractor.new(port) do |pt|
        refined = Class.new
        m = Module.new
        m.module_eval { refine(refined) {} }
        m.instance_variable_set(:@later, ["x".dup.freeze].freeze)
        m.freeze
        pt << m
        :done
      end
      m = port.receive
      Thread.pass until owner.inspect.include?("terminated")
      assert_equal ["x"], Ractor.new(m) { |k| k.instance_variable_get(:@later) }.value
    RUBY
  end

  # The joiner has absorbed the owner's objspace but does not own the class: it answers
  # its own first read of the class rather than asking itself.
  def test_joiner_reads_class_ivars_of_absorbed_owner
    assert_ractor(TERMINATED_OWNER_CLASS + <<~'RUBY', timeout: 60)
      owner.value
      GC.start
      2.times { assert_equal [1, ["i"], nil], read(c) }
    RUBY
  end

  # The value now lives in the joiner's objspace, and still only its dead owner may read it.
  def test_joiner_reads_unshareable_class_ivar_of_absorbed_owner
    assert_ractor(TERMINATED_OWNER_CLASS + <<~'RUBY', timeout: 60)
      owner.value
      GC.start
      2.times { assert_equal Ractor::IsolationError, read_bad(c) }
    RUBY
  end

  def test_joiner_class_instance_variables_of_absorbed_owner
    assert_ractor(TERMINATED_OWNER_CLASS + <<~'RUBY', timeout: 60)
      owner.value
      GC.start
      assert_equal [:@n, :@ok, :@bad], c.instance_variables
    RUBY
  end

  # Another Ractor asks the joiner, which holds the dead owner's objspace.
  def test_other_ractor_reads_class_ivars_of_absorbed_owner
    assert_ractor(TERMINATED_OWNER_CLASS + <<~'RUBY', timeout: 60)
      owner.value
      GC.start
      2.times { assert_equal [1, ["i"], nil], Ractor.new(c) { |k| read(k) }.value }
    RUBY
  end

  def test_other_ractor_reads_unshareable_class_ivar_of_absorbed_owner
    assert_ractor(TERMINATED_OWNER_CLASS + <<~'RUBY', timeout: 60)
      owner.value
      GC.start
      2.times { assert_equal Ractor::IsolationError, Ractor.new(c) { |k| read_bad(k) }.value }
    RUBY
  end

  # Kernel#clone copies the singleton class, and with it the fields of a class that belongs
  # to another Ractor. It copies them from the public copy, never from the owner's fields.
  def test_clone_of_shareable_object_with_unshareable_singleton_class_ivar_by_another_ractor_raises
    assert_ractor(<<~'RUBY', timeout: 60)
      obj = Object.new
      secret = []
      obj.singleton_class.instance_variable_set(:@secret, secret)
      Ractor.make_shareable(obj)
      got = Ractor.new(obj) { |o| o.clone.singleton_class.instance_variable_get(:@secret) << 1 rescue $!.class }.value
      assert_equal Ractor::IsolationError, got
      assert_equal [], secret
    RUBY
  end

  def test_clone_of_shareable_object_with_shareable_singleton_class_ivars_by_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      obj = Object.new
      obj.singleton_class.instance_variable_set(:@a, 1)
      obj.singleton_class.instance_variable_set(:@b, :sym)
      Ractor.make_shareable(obj)
      got = Ractor.new(obj) do |o|
        sc = o.clone.singleton_class
        sc.instance_variables.to_h { |name| [name, sc.instance_variable_get(name)] }
      end.value
      assert_equal({ :@a => 1, :@b => :sym }, got)
    RUBY
  end

  # A frozen value not yet flagged shareable is a placeholder in the public copy: the owner
  # is asked for it.
  def test_clone_of_shareable_object_with_frozen_singleton_class_ivar_by_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      obj = Object.new
      obj.singleton_class.instance_variable_set(:@frozen, [1, 2].freeze)
      Ractor.make_shareable(obj)
      got = Ractor.new(obj) { |o| o.clone.singleton_class.instance_variable_get(:@frozen) }.value
      assert_equal [1, 2], got
    RUBY
  end

  # The shape in the class says it has no fields, so there is nothing to ask the owner for.
  def test_clone_of_shareable_object_with_singleton_class_without_ivars_by_another_ractor
    assert_ractor(<<~'RUBY', timeout: 60)
      obj = Object.new
      def obj.hello = :hello
      Ractor.make_shareable(obj)
      got = Ractor.new(obj) { |o| c = o.clone; [c.hello, c.singleton_class.instance_variables] }.value
      assert_equal [:hello, []], got
    RUBY
  end

  # The owner makes a frozen class field shareable while other Ractors may be reading it.
  # It must flag the root last or else  a reader taking the FL_SHAREABLE fast path sees a
  # shareable root with unshareable children.
  def test_read_frozen_class_field_while_owner_makes_it_shareable
    assert_ractor(<<~'RUBY', timeout: 60)
      class Box
        def self.data = @data
      end
      graph = -> { Array.new(50_000) { |i| "s#{i}".freeze }.freeze }
      Box.instance_variable_set(:@data, graph.())

      duration = 0.5
      readers = 4.times.map do |i|
        Ractor.new(duration, i.zero?) do |duration, trigger|
          torn = 0
          deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + duration
          while Process.clock_gettime(Process::CLOCK_MONOTONIC) < deadline
            v = Box.data
            torn += 1 if Ractor.shareable?(v) && !Ractor.shareable?(v.last)
            sleep(rand * 0.05) unless trigger
          end
          torn
        end
      end

      deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + duration
      while Process.clock_gettime(Process::CLOCK_MONOTONIC) < deadline
        Box.instance_variable_set(:@data, graph.())
      end

      assert_equal [0] * readers.size, readers.map(&:value)
    RUBY
  end

  # Like the above, but the torn node is an interior node of one class field's graph that is
  # also another class field's root. Every node, not just the root, must be flagged after
  # its children.
  def test_read_frozen_class_field_interior_while_owner_makes_it_shareable
    assert_ractor(<<~'RUBY', timeout: 60)
      class Box
        def self.outer = @outer
        def self.inner = @inner
      end
      publish = -> {
        inner = Array.new(50_000) { |i| "s#{i}".freeze }.freeze
        Box.instance_variable_set(:@inner, inner)
        Box.instance_variable_set(:@outer, [inner].freeze)
      }
      publish.()

      duration = 0.5
      triggers = 2.times.map do
        Ractor.new(duration) do |duration|
          deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + duration
          Box.outer while Process.clock_gettime(Process::CLOCK_MONOTONIC) < deadline
          0
        end
      end
      readers = 4.times.map do
        Ractor.new(duration) do |duration|
          torn = 0
          deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + duration
          while Process.clock_gettime(Process::CLOCK_MONOTONIC) < deadline
            v = Box.inner
            torn += 1 if Ractor.shareable?(v) && !Ractor.shareable?(v.last)
            sleep(rand * 0.05)
          end
          torn
        end
      end

      deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + duration
      publish.() while Process.clock_gettime(Process::CLOCK_MONOTONIC) < deadline

      assert_equal [0] * readers.size, readers.map(&:value)
      triggers.each(&:join)
    RUBY
  end

  def test_struct_instance_variables
    assert_ractor(<<~'RUBY')
      StructIvar = Struct.new(:member) do
        def initialize(*)
          super
          @ivar = "ivar"
        end
        attr_reader :ivar
      end
      obj = StructIvar.new("member")
      obj_copy = Ractor.new { Ractor.receive }.send(obj).value
      assert_equal obj.ivar, obj_copy.ivar
      refute_same obj.ivar, obj_copy.ivar
      assert_equal obj.member, obj_copy.member
      refute_same obj.member, obj_copy.member
    RUBY
  end

  def test_sending_objects
    assert_ractor(<<~'RUBY')
      def echo(obj)
        Ractor.new { Ractor.receive }.send(obj).value
      end

      # An unshareable object arrives as an equal copy.
      def assert_copy(obj)
        copy = echo(obj)
        refute_same obj, copy
        assert_instance_of obj.class, copy
        assert_equal obj, copy
      end

      # A shareable object arrives as itself.
      def assert_shared(obj)
        assert_same obj, echo(obj)
      end

      assert_copy Time.at(0)
      assert_copy Time.now
      assert_copy [Time.now]
      assert_shared Ractor::Port.new
      assert_copy [Ractor::Port.new]
      assert_copy [Time.now, Ractor::Port.new]
      # Dump hooks run after the courier is sized, so enough of them make it grow.
      assert_copy Array.new(2000) { |i| Time.at(i) }
      # Set has no dump hook of its own; it goes through its rb_marshal_define_compat entry.
      assert_copy Set.new
      assert_copy Set[1,2,3]
      assert_copy Set[+"a", [+"b"], {+"c" => Set[+"d"]}]
      assert_copy Set[1].compare_by_identity
      assert_copy Class.new(Set)[1, 2]
      # A copy drops the singleton class, like #dup, but must still find Set's entry.
      assert_copy Set[1, 2].tap(&:singleton_class)
      assert_copy Set[1, 2].extend(Comparable)
      assert_equal true, echo(Set[1].compare_by_identity).compare_by_identity?
      set = Set[Ractor::Port.new, Ractor::Port.new]   # Marshal cannot carry a Port
      assert_equal set.to_a, echo(set).to_a

      # Time#_dump keeps these as ivars on the dumped string; Time#== ignores the last two.
      time = Time.at(0, 123456789, :nsec, in: "+09:00")
      copy = echo(time)
      assert_equal time.nsec, copy.nsec
      assert_equal time.utc_offset, copy.utc_offset
      assert_equal time.zone, copy.zone

      # Ivars on the object itself land on what _load returned.
      time.instance_variable_set(:@ivar, +"ivar")
      assert_equal "ivar", echo(time).instance_variable_get(:@ivar)

      # Every reference to a _load'ed object resolves to the one copy.
      copy_time, copy_hash = echo([time, { time => time }])
      assert_same copy_time, copy_hash.keys[0]
      assert_same copy_time, copy_hash[time]
    RUBY
  end

  def test_sending_regexps
    assert_ractor(<<~'RUBY')
      def echo(obj)
        Ractor.new { Ractor.receive }.send(obj).value
      end

      # A Regexp is frozen from birth, so shareable: only a subclass instance is copied.
      re = /a/
      assert_same re, echo(re)
      assert_same re, echo([re])[0]
      class MyRegexp < Regexp; end
      re = MyRegexp.new("a", "i")
      re.instance_variable_set(:@ivar, +"ivar")
      copy = echo(re)
      refute_same re, copy
      assert_instance_of MyRegexp, copy
      assert_equal re, copy
      assert_equal Regexp::IGNORECASE, copy.options
      assert_equal "ivar", copy.instance_variable_get(:@ivar)
      refute_same re.instance_variable_get(:@ivar), copy.instance_variable_get(:@ivar)
      copy = echo([re, re])
      assert_same copy[0], copy[1]

      re = MyRegexp.new("\u3042")
      copy = echo(re)
      assert_equal Encoding::UTF_8, copy.encoding
      assert_predicate copy, :fixed_encoding?
      assert_equal "\u3042".b, copy.source.b

      re = MyRegexp.new("a", timeout: 1.5)
      assert_in_delta 1.5, echo(re).timeout, 0.001

      # A plain Regexp with an unshareable ivar is frozen but not shareable.
      re = Regexp.allocate
      re.instance_variable_set(:@ivar, [+"x"])
      re.send(:initialize, "a+", timeout: 2.5)
      refute Ractor.shareable?(re)
      copy = echo(re)
      assert_instance_of Regexp, copy
      assert_predicate copy, :frozen?
      assert_equal ["x"], copy.instance_variable_get(:@ivar)
      assert_in_delta 2.5, copy.timeout, 0.001
      m, h = echo([re.match("aa"), {re => 1}])
      assert_equal "aa", m[0]
      assert_equal 1, h[m.regexp]

      # A frozen one is shareable again, however its class.
      re = MyRegexp.new("a").freeze
      assert_same re, echo(re)
    RUBY
  end

  def test_regexp_match_encodings
    assert_ractor(<<~'RUBY')
      re = Regexp.new('(?<letter>.)a', Regexp::IGNORECASE)
      ractors = Array.new(4) do
        Ractor.new(re) do |re|
          strings = ["\u3042A", "\u3042A".encode("EUC-JP")]
          Ractor.receive
          20.times do
            strings.each do |str|
              raise "incorrect capture" unless re.match(str)[:letter] == str[0]
            end
          end
        end
      end
      ractors.each {|r| r.send(true)}
      ractors.each(&:value)
    RUBY
  end

  def test_sending_hash_with_shared_key
    # A key that was already reached elsewhere in the graph must be complete before the
    # hash inserts it, or it is inserted under the wrong #hash.
    assert_ractor(<<~'RUBY')
      def echo(obj)
        Ractor.new { Ractor.receive }.send(obj).value
      end

      key = { 1 => 2 }
      copy_key, copy_hash = echo([key, { key => 1 }])
      assert_equal key, copy_key
      assert_equal 1, copy_hash[key]
      assert_same copy_key, copy_hash.keys[0]

      # The same for a key hashed by an ivar that is itself copied.
      class ByValue
        attr_reader :v
        def initialize(v) = @v = v
        def hash = @v.hash
        def eql?(other) = other.is_a?(ByValue) && @v == other.v
      end
      key = ByValue.new(+"abc")
      copy_key, copy_hash = echo([key, { key => 1 }])
      assert_equal 1, copy_hash[key]
      assert_same copy_key, copy_hash.keys[0]
    RUBY
  end

  def test_failed_send_leaves_receiver_usable
    # The courier built so far is freed once, not again with the basket.
    assert_ractor(<<~'RUBY')
      ractor = Ractor.new { Ractor.receive }
      assert_raise(Ractor::Error) { ractor.send([proc {}]) }
      ractor.send(42)
      assert_equal 42, ractor.value
    RUBY
  end

  def test_sending_hook_payloads_under_gc_stress
    # A dump hook's payload is garbage once captured. A later payload allocated into
    # its slot must not be taken for the one already seen.
    assert_ractor(<<~'RUBY', timeout: 60)
      GC.stress = true
      times = Array.new(200) { |i| Time.at(i) }
      assert_equal (0...200).to_a, Ractor.new(times) { |x| x.map(&:to_i) }.value
    RUBY
  end

  def test_copying_io_inside_hook_payload_raises
    # A dump hook's payload is not walked by the copy preflight, so an IO in it is
    # only found while capturing. It must raise, not take the source's fptr.
    assert_ractor(<<~'RUBY')
      r, w = IO.pipe
      err = assert_raise(Ractor::Error) { Ractor.current.send(Set.new([r])) }
      assert_match(/can not copy a IO object/, err.message)
      assert_not_predicate r, :closed?
      w.write "x"
      w.close
      assert_equal "x", r.read
    RUBY
  end

  def test_copying_uninitialized_io_inside_hook_payload_raises
    # An IO without an fptr is refused as a copy, not with the move-only message.
    assert_ractor(<<~'RUBY')
      err = assert_raise(Ractor::Error) { Ractor.current.send(Set.new([IO.allocate])) }
      assert_match(/can not copy a IO object/, err.message)
    RUBY
  end

  def test_copying_uninitialized_io_with_dump_hook
    # An IO subclass that dumps itself is copied through its hook, which never
    # needs the fptr.
    assert_ractor(<<~'RUBY')
      class DumpableIO < IO
        attr_reader :loaded
        def marshal_dump = 42
        def marshal_load(v) = @loaded = v
      end
      Ractor.current.send(DumpableIO.allocate)
      copy = Ractor.receive
      assert_instance_of DumpableIO, copy
      assert_equal 42, copy.loaded
    RUBY
  end

  def test_copying_open_io_with_dump_hook
    # An open IO subclass that dumps itself is copied through its hook too, and the
    # source keeps its fptr.
    assert_ractor(<<~'RUBY')
      class DumpableIO < IO
        attr_reader :loaded
        def marshal_dump = fileno
        def marshal_load(v) = @loaded = v
      end
      r, w = IO.pipe
      io = DumpableIO.new(r.fileno, autoclose: false)
      Ractor.current.send(io)
      copy = Ractor.receive
      assert_instance_of DumpableIO, copy
      assert_equal r.fileno, copy.loaded
      w.write "x"
      w.close
      assert_equal "x", io.read
    RUBY
  end

  def test_copying_hash_modified_by_dump_hook
    # [Bug #22845]
    assert_ractor(<<~'RUBY')
      class ModifyingRandom < Random
        def marshal_dump = $modify.call
      end

      $hash = { random: ModifyingRandom.new }
      100.times { |i| $hash[i] = i }

      $modify = -> { 100.times { |i| $hash["new#{i}"] = i } }
      assert_raise(RuntimeError) { Ractor.current.send($hash) }

      $modify = -> { $hash.clear }
      assert_raise(RuntimeError) { Ractor.current.send($hash) }
    RUBY
  end

  def test_copying_array_modified_by_dump_hook
    assert_ractor(<<~'RUBY')
      class ModifyingRandom < Random
        def marshal_dump = $array.clear
      end

      $array = [ModifyingRandom.new, *1..100_000]
      assert_raise(RuntimeError) { Ractor.current.send($array) }
    RUBY
  end

  def test_sending_object_compacted_during_build
    # A source captured before a dump hook compacts the heap is still found when the
    # message references it again after.
    assert_ractor(<<~'RUBY')
      class CompactingTime < Time
        def _dump(limit)
          begin
            GC.compact
          rescue NotImplementedError
          end
          super
        end
      end
      junk = Array.new(50_000) { +"j" }
      str = +"x" * 1000
      msg = [str, CompactingTime.now, str]
      junk.clear
      GC.start(full_mark: false, immediate_sweep: true)
      port = Ractor::Port.new
      port.send(msg)
      copy = port.receive
      assert_same copy[0], copy[2]
    RUBY
  end

  def test_move_nested_hash_during_gc_with_yjit
    assert_ractor(<<~'RUBY', timeout: 20, args: [{ "RUBY_YJIT_ENABLE" => "1" }])
      GC.stress = true
      hash = { foo: { bar: "hello" }, baz: { qux: "there" } }
      result = Ractor.new { Ractor.receive }.send(hash, move: true).value
      assert_equal "hello", result[:foo][:bar]
      assert_equal "there", result[:baz][:qux]
    RUBY
  end

  def test_create_many_ports_with_gc_stress
    # Rebuilding the ports table on insertion can run GC under the ractor lock.
    # It is a prohibited lock ordering, asserted in vm_lock_enter() on RUBY_DEBUG builds.
    assert_ractor(<<~'RUBY')
      r = Ractor.new { Ractor.receive } # enter multi-ractor mode and keep it
      begin
        GC.stress = true
        ports = 40.times.map { Ractor::Port.new }
      ensure
        GC.stress = false
      end
      assert_equal 40, ports.count
      ports.each(&:close)
      r.send(nil)
      r.join
    RUBY
  end

  def test_fork_child_gc_pins_shareable_objects
    # A forked child re-enters single-Ractor mode while the Ractors it had before the
    # fork leave their objspaces behind, so its local GC still has to pin shareable
    # objects instead of collecting them.
    assert_ractor(<<~'RUBY')
      port = Ractor::Port.new
      Ractor.new(port) { |p| p << Ractor::Port.new; Ractor.receive }
      foreign_port = port.receive # a Port owned by, and allocated in, the other Ractor
      pid = fork { 100_000.times { +"x" }; exit!(0) }
      _, status = Process.waitpid2(pid)
      assert_predicate status, :success?
      assert_instance_of Ractor::Port, foreign_port
    RUBY
  end if Process.respond_to?(:fork)

  def test_concurrent_binwrite_shareable_string
    # [Bug #22382]
    assert_ractor(<<~'RUBY', timeout: 30)
      require "tmpdir"

      Dir.mktmpdir do |dir|
        50.times do
          str = Ractor.make_shareable(Random.bytes(512 * 1024))

          go = Process.clock_gettime(Process::CLOCK_MONOTONIC) + 0.02
          12.times.map do |n|
            Ractor.new(str, File.join(dir, "w#{n}"), go) do |s, path, at|
              Thread.pass until Process.clock_gettime(Process::CLOCK_MONOTONIC) >= at
              File.binwrite(path, s)
            end
          end.each(&:join)

          GC.start
        end

        assert_equal 512 * 1024, File.size(File.join(dir, "w0"))
      end
    RUBY
  end

  def test_fork_raise_isolation_error
    assert_ractor(<<~'RUBY')
      ractor = Ractor.new do
        Process.fork
      rescue Ractor::IsolationError => e
        e
      end
      assert_equal Ractor::IsolationError, ractor.value.class
    RUBY
  end if Process.respond_to?(:fork)

  def test_at_exit_raise_isolation_error
    assert_ractor(<<~'RUBY')
      ractor = Ractor.new do
        at_exit { }
      rescue Ractor::IsolationError => e
        e
      end
      assert_equal Ractor::IsolationError, ractor.value.class
    RUBY
  end

  def test_END_raise_isolation_error
    assert_ractor(<<~'RUBY', ignore_stderr: true)
      ractor = Ractor.new do
        END { nil }
      rescue Ractor::IsolationError => e
        e
      end
      assert_equal Ractor::IsolationError, ractor.value.class
    RUBY
  end

  def test_require_raises_and_no_ractor_belonging_issue
    assert_ractor(<<~'RUBY')
      require "tempfile"
      f = Tempfile.new(["file_to_require_from_ractor", ".rb"])
      f.write("raise 'uh oh'")
      f.flush
      err_msg = Ractor.new(f.path) do |path|
        begin
          require path
        rescue RuntimeError => e
          e.message # had confirm belonging issue here
        else
          nil
        end
      end.value
      assert_equal "uh oh", err_msg
    RUBY
  end

  # The main Ractor can't copy the exception back, so it must send that error instead
  def test_require_raises_uncopyable_exception
    assert_ractor(<<~'RUBY', timeout: 30)
      require "tempfile"
      f = Tempfile.new(["file_to_require_from_ractor", ".rb"])
      f.write("e = RuntimeError.new('uh oh'); e.instance_variable_set(:@m, Mutex.new); raise e")
      f.flush
      err = Ractor.new(f.path) do |path|
        require path
      rescue Exception => e
        e.class
      end.value
      assert_equal Ractor::Error, err
    RUBY
  end

  def test_require_already_loaded_with_extension
    assert_ractor(<<~'RUBY')
      require "tmpdir"
      results = Ractor.new do
        [require("tmpdir"), require("tmpdir.rb")]
      end.value
      assert_equal [false, false], results
    RUBY
  end

  # Init_pathname() does rb_provide("pathname.so"), so the features index has a
  # match for "pathname" while lib/pathname.rb is still unloaded. A non-.rb match
  # is not "already loaded": search_required() goes on to find the shadowing .rb
  # and load it, so the fast path must decline rather than answer false.
  def test_require_provided_so_with_shadowing_rb_still_loads
    assert_ractor(<<~'RUBY')
      refute Pathname.instance_methods.include?(:find), "lib/pathname.rb preloaded"
      assert_equal true, Ractor.new { require "pathname" }.value
      assert_include Pathname.instance_methods, :find
    RUBY
  end

  def test_require_not_loaded_still_loads_from_ractor
    assert_ractor(<<~'RUBY')
      require "tempfile"
      f = Tempfile.new(["fast_path_miss", ".rb"])
      f.write("FAST_PATH_MISS = 42")
      f.flush
      result = Ractor.new(f.path) do |path|
        [require(path), require(path)]
      end.value
      assert_equal [true, false], result
      assert_equal 42, FAST_PATH_MISS
    RUBY
  end

  # Makes a require that reached the main Ractor observable.  The hand-off calls
  # Kernel#require there (require_body() in ractor.c), while a require the fast path
  # answers never leaves the requiring Ractor -- so with the answer alone being the
  # same either way, an entry here is what shows the fast path declined.  Recording
  # into Ractor-local storage keeps each Ractor's list to itself and shareable.
  MAIN_RACTOR_REQUIRE_RECORDER = <<~'RUBY'
    old = $-w; $-w = nil
    module Kernel
      alias __require_without_recording require
      def require(feature)
        (Ractor.current[:required] ||= []) << feature.to_s
        __require_without_recording(feature)
      end
    end
    $-w = old

    def requires_served_by_main_ractor
      Ractor.current[:required] = []
      result = yield
      [result, Ractor.current[:required]]
    end
  RUBY

  # [Bug #22622]
  def test_autoload_queries_while_main_ractor_requires
    assert_ractor(<<~'RUBY')
      require "tmpdir"
      Dir.mktmpdir do |dir|
        File.write("#{dir}/loaded.rb", "")
        require "#{dir}/loaded.rb"
        mod = Module.new
        Object.const_set(:AutoloadQueries, mod)
        mod.autoload(:Loaded, "#{dir}/loaded.rb")
        50.times { |i| mod.autoload(:"Pending#{i}", "#{dir}/pending_#{i}.rb") }

        ractors = 4.times.map do
          Ractor.new do
            m = AutoloadQueries
            200.times do
              m.constants(false).each do |c|
                m.autoload?(c, false)
                m.const_defined?(c, false)
              end
            end
            [m.autoload?(:Loaded), m.const_defined?(:Loaded),
             m.autoload?(:Pending0).nil?, m.const_defined?(:Pending0)]
          end
        end

        200.times do |i|
          path = "#{dir}/extra_#{i}.rb"
          File.write(path, "")
          require path
        end

        ractors.each do |r|
          assert_equal [nil, false, false, true], r.value
        end
      end
    RUBY
  end

  # The next three make one of the fast path's guards decline. require must still
  # give the right answer, by falling back to the main Ractor as before.
  def test_require_fast_path_declines_on_relative_load_path
    # A relative $LOAD_PATH entry leaves load_path_check_cache set, so
    # expanded_load_path_current_p() stays false and the probe gets no expanded load
    # path -- which a short name needs to match the absolute path in
    # $LOADED_FEATURES.
    assert_ractor(MAIN_RACTOR_REQUIRE_RECORDER + <<~'RUBY')
      require "tmpdir"
      $LOAD_PATH.unshift(".")
      result, served = requires_served_by_main_ractor do
        Ractor.new { require "tmpdir" }.value
      end
      assert_equal false, result
      assert_include served, "tmpdir"
    RUBY
  end

  def test_require_fast_path_declines_on_mutated_loaded_features
    # Pushing to $LOADED_FEATURES breaks its sharing with the snapshot, which is
    # how the probe detects that the features index is stale.
    assert_ractor(MAIN_RACTOR_REQUIRE_RECORDER + <<~'RUBY')
      require "tmpdir"
      $LOADED_FEATURES << "not_a_real_feature_xyz.rb"
      result, served = requires_served_by_main_ractor do
        Ractor.new { require "tmpdir" }.value
      end
      assert_equal false, result
      assert_include served, "tmpdir"
    RUBY
  end

  def test_require_fast_path_declines_on_dot_relative_feature
    # "./foo" is expanded against Dir.pwd by feature_provided(), which the probe
    # does not do, so it must hand these to the main Ractor.
    assert_ractor(<<~'RUBY')
      require "tempfile"
      f = Tempfile.new(["fast_path_dot_rel", ".rb"])
      f.write("DOT_REL_LOADED = 1")
      f.flush
      dir, base = File.split(f.path)
      Dir.chdir(dir) do
        assert_equal true, Ractor.new(base) { |b| require("./#{b}") }.value
      end
      assert_equal 1, DOT_REL_LOADED
    RUBY
  end

  def test_require_fast_path_declines_when_only_the_so_is_loaded
    # An already-loaded "foo.so" does not make `require "foo"` a no-op: after
    # that 's' match search_required() keeps going, resolves a foo.rb on
    # $LOAD_PATH and loads it.  The probe short-circuits only on an 'r' match,
    # so a Ractor must reach the same answer.
    assert_ractor(<<~'RUBY')
      require "tmpdir"
      Dir.mktmpdir do |dir|
        # $LOAD_PATH entries are realpath-expanded, so the fake feature below
        # has to be rooted at the realpath to match through loaded_feature_path.
        dir = File.realpath(dir)
        File.write(File.join(dir, "so_shadowed_feature.rb"), "SO_SHADOWED = 42")
        $LOAD_PATH.unshift(dir)
        # Stand in for a C extension required by explicit extension, with the
        # same-named .rb not loaded yet.
        $LOADED_FEATURES << File.join(dir, "so_shadowed_feature.so")
        # Rebuild the features index and expanded load path that the probe
        # requires to be current, so the fast path is live for the Ractor.
        require "tmpdir"

        assert_equal true, Ractor.new { require "so_shadowed_feature" }.value
        assert_equal 42, SO_SHADOWED
      end
    RUBY
  end

  def test_require_fast_path_declines_on_unrecognized_extension
    # search_required() makes no already-provided probe at all for an extension
    # it does not recognize, so neither may the fast path.
    assert_ractor(<<~'RUBY')
      require "tmpdir"
      Dir.mktmpdir do |dir|
        dir = File.realpath(dir)
        File.write(File.join(dir, "weird.json.rb"), "WEIRD_JSON = 7")
        $LOAD_PATH.unshift(dir)
        $LOADED_FEATURES << File.join(dir, "weird.json")
        require "tmpdir"

        assert_equal true, Ractor.new { require "weird.json" }.value
        assert_equal 7, WEIRD_JSON
      end
    RUBY
  end

  def test_require_concurrent_while_load_path_churns
    # Exercises the probe against a main Ractor that is repeatedly invalidating
    # and rebuilding the expanded load path underneath it.
    assert_ractor(<<~'RUBY', timeout: 30)
      require "tmpdir"
      stop = false
      churn = Thread.new do
        until stop
          $LOAD_PATH.unshift("/nonexistent_xyz")
          $LOAD_PATH.delete("/nonexistent_xyz")
          sleep 0.001
        end
      end
      begin
        rs = 4.times.map do
          Ractor.new { 100.times.map { require "tmpdir" }.uniq }
        end
        assert_equal [[false]] * 4, rs.map(&:value)
      ensure
        stop = true
        churn.join
      end
    RUBY
  end

  def test_require_non_string
    assert_ractor(<<~'RUBY')
      require "tempfile"
      require "pathname"
      f = Tempfile.new(["file_to_require_from_ractor", ".rb"])
      f.write("")
      f.flush
      result = Ractor.new(f.path) do |path|
        require Pathname.new(path)
        "success"
      end.value
      assert_equal "success", result
    RUBY
  end

  def test_load_from_ractor
    assert_ractor(<<~'RUBY')
      require "tmpdir"
      require "pathname"
      $load_count = 0
      Dir.mktmpdir do |dir|
        path = File.join(dir, "loaded.rb")
        File.write(path, "$load_count = $load_count + 1; $load_on_main = (Ractor.current == Ractor.main)")
        shareable_path = Ractor.make_shareable(path.dup)

        res = Ractor.new(shareable_path) do |p|
          [load(p), load(Pathname.new(p))]
        end.value
        assert_equal [true, true], res
        assert_equal 2, $load_count
        assert_equal true, $load_on_main

        base = "test_load\u{3042 3044}".encode(Encoding::Windows_31J)
        ospath = File.join(dir, base + ".rb")
        File.open(ospath, "w+b") { |f| f.puts "$ospath_loaded = true" }
        assert_equal true, Ractor.new(dir) { |d|
          b = "test_load\u{3042 3044}".encode(Encoding::Windows_31J)
          load(File.join(d, b + ".rb"))
        }.value
        assert_equal true, $ospath_loaded
      end
    RUBY
  end

  def test_load_wrap_from_ractor
    assert_ractor(<<~'RUBY')
      require "tempfile"
      Tempfile.create(["load_wrap_from_ractor", ".rb"]) do |f|
        f.write("def b; 1; end\nclass Foo; def c; 2; end; end\n")
        f.close

        assert_equal true, Ractor.new(f.path) { |path| load(path, true) }.value
        refute defined?(::Foo)

        main_mod = Module.new
        assert_equal true, Ractor.new(f.path, main_mod) { |path, m| load(path, m) }.value
        assert_equal [:b], main_mod.private_instance_methods(false)
        assert_equal 2, main_mod::Foo.new.c

        err = Ractor.new(f.path) do |path|
          m = Module.new
          begin
            load(path, m)
          rescue Ractor::IsolationError => e
            [e.class, e.message]
          end
        end.value
        assert_equal [Ractor::IsolationError, "Can not load into a module that was created by a non-main Ractor"], err
      end
    RUBY
  end

  def test_load_raises_from_ractor
    assert_ractor(<<~'RUBY', timeout: 30)
      require "tempfile"
      err = Ractor.new do
        load "/nonexistent_load_path_#{$$}.rb"
      rescue LoadError => e
        e.class
      end.value
      assert_equal LoadError, err

      Tempfile.create(["load_raise_from_ractor", ".rb"]) do |f|
        f.write("raise 'uh oh'")
        f.close
        err_msg = Ractor.new(f.path) do |path|
          load path
        rescue RuntimeError => e
          e.message
        end.value
        assert_equal "uh oh", err_msg
      end

      Tempfile.create(["load_uncopyable_raise_from_ractor", ".rb"]) do |f|
        f.write("e = RuntimeError.new('uh oh'); e.instance_variable_set(:@m, Mutex.new); raise e")
        f.close
        err_class = Ractor.new(f.path) do |path|
          load path
        rescue Exception => e
          e.class
        end.value
        assert_equal Ractor::Error, err_class
      end
    RUBY
  end

  def test_load_protect_from_ractor
    assert_ractor(<<~'RUBY', require: '-test-/load/protect')
      require "tempfile"
      err = Ractor.new do
        Bug.load_protect("/nonexistent_load_protect_#{$$}.rb")
      rescue LoadError => e
        e.class
      end.value
      assert_equal LoadError, err

      Tempfile.create(["load_protect_from_ractor", ".rb"]) do |f|
        f.write("raise 'from load_protect'")
        f.close
        err_msg = Ractor.new(f.path) do |path|
          Bug.load_protect(path)
        rescue RuntimeError => e
          e.message
        end.value
        assert_equal "from load_protect", err_msg
      end
    RUBY
  end

  # Ex: Rubygems redefines require before single-ractor mode is cancelled. The redefined require
  # from a gem like rubygems should run in the main Ractor regardless of whether the gem is loaded
  # before or after single ractor mode is cancelled.
  #
  # Uses assert_separately rather than assert_ractor: these tests must start out in single-ractor
  # mode, and assert_ractor cancels it by creating a Ractor before the test body runs.
  def test_redefined_require_before_single_ractor_mode_cancelled
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      refute defined?(Gem), "rubygems must not be loaded"
      refute Object.private_method_defined?(:__ractor_original_require), "must still be in single-ractor mode"

      require "tempfile"
      require "pathname"
      f = Tempfile.new(["file_to_require_from_ractor", ".rb"])
      f.write("")
      f.flush
      old = $-w; $-w = nil
      class << Ractor
        alias __orig_ractor_require _require
        def _require(feature)
          (Ractor.current[:required] ||= []) << [self.inspect, __method__, feature.to_s]
          __orig_ractor_require(feature)
        end
      end
      module Kernel
        alias some_original_require require
        def require(feature)
          (Ractor.current[:required] ||= []) << [self.inspect, __method__, feature.to_s]
          some_original_require(feature)
        end
      end
      $-w = old
      result = Ractor.new(f.path) do |path|
        require Pathname.new(path)
        Ractor.current[:required]
      end.value
      assert_equal [["Ractor", :_require, f.path]], result
      assert_equal ["nil", :require, f.path], Ractor.current[:required]&.first
    RUBY
  end

  # Ex: Rubygems redefines require after single-ractor mode is cancelled. The redefined require
  # from a gem like rubygems should run in the main Ractor regardless of whether the gem is loaded
  # before or after single ractor mode is cancelled.
  #
  # Uses assert_separately rather than assert_ractor: these tests must start out in single-ractor
  # mode, and assert_ractor cancels it by creating a Ractor before the test body runs.
  def test_redefined_require_after_single_ractor_mode_cancelled
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      refute defined?(Gem), "rubygems must not be loaded"
      refute Object.private_method_defined?(:__ractor_original_require), "must still be in single-ractor mode"

      require "tempfile"
      require "pathname"
      f = Tempfile.new(["file_to_require_from_ractor", ".rb"])
      f.write("")
      f.flush
      # The second Ractor below must require a *different* file: a require of an
      # already-loaded feature is answered inside the requiring Ractor and never
      # reaches the main one, so it would not exercise Kernel#require at all.
      f2 = Tempfile.new(["file_to_require_from_ractor2", ".rb"])
      f2.write("")
      f2.flush
      old = $-w; $-w = nil
      class << Ractor
        alias __orig_ractor_require _require
        def _require(feature)
          (Ractor.current[:required] ||= []) << [self.inspect, __method__, feature.to_s]
          __orig_ractor_require(feature)
        end
      end
      $-w = old
      result = Ractor.new(f.path) do |path|
        require Pathname.new(path)
        Ractor.current[:required]
      end.value
      assert_equal [["Ractor", :_require, f.path]], result
      assert_nil Ractor.current[:required]
      old = $-w; $-w = nil
      module Kernel
        alias some_original_require require
        def require(feature)
          (Ractor.current[:required] ||= []) << [self.inspect, __method__, feature.to_s]
          some_original_require(feature)
        end
      end
      $-w = old
      result = Ractor.new(f2.path) do |path|
        require Pathname.new(path)
        Ractor.current[:required]
      end.value
      assert_equal [["Ractor", :_require, f2.path]], result
      assert_equal ["nil", :require, f2.path], Ractor.current[:required]&.first
    RUBY
  end

  # A require of an already-loaded feature is answered inside the requiring
  # Ractor, so it must not dispatch require again in the main Ractor.
  def test_require_already_loaded_skips_main_ractor_dispatch
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      refute defined?(Gem), "rubygems must not be loaded"

      require "tempfile"
      f = Tempfile.new(["file_to_require_from_ractor", ".rb"])
      f.write("")
      f.flush
      old = $-w; $-w = nil
      module Kernel
        alias some_original_require require
        def require(feature)
          (Ractor.current[:required] ||= []) << feature.to_s
          some_original_require(feature)
        end
      end
      $-w = old

      # Cold: crosses to the main Ractor, which dispatches the redefined require.
      assert_equal true, Ractor.new(f.path) { |path| require path }.value
      assert_equal [f.path], Ractor.current[:required]

      Ractor.current[:required] = nil
      # Warm: answered locally, so nothing runs in the main Ractor.
      assert_equal false, Ractor.new(f.path) { |path| require path }.value
      assert_nil Ractor.current[:required]
    RUBY
  end

  # [Bug #21398]
  def test_port_receive_dnt_with_port_send
    omit 'unstable on windows' if RUBY_PLATFORM =~ /mswin|mingw/
    assert_ractor(<<~'RUBY', timeout: 90)
      THREADS = 10
      JOBS_PER_THREAD = 50
      ARRAY_SIZE = 20_000
      def ractor_job(job_count, array_size)
        port = Ractor::Port.new
        workers = (1..4).map do |i|
          Ractor.new(port) do |job_port|
            while job = Ractor.receive
              result = job.map { |x| x * 2 }.sum
              job_port.send result
            end
          end
        end
        jobs = Array.new(job_count) { Array.new(array_size) { rand(1000) } }
        jobs.each_with_index do |job, i|
          w_idx = i % 4
          workers[w_idx].send(job)
        end
        results = []
        jobs.size.times do
          result = port.receive # dnt receive
          results << result
        end
        results
      end
      threads = []
      # creates 40 ractors (THREADSx4)
      THREADS.times do
        threads << Thread.new do
          ractor_job(JOBS_PER_THREAD, ARRAY_SIZE)
        end
      end
      threads.each(&:join)
    RUBY
  end

  # [Bug #20146]
  def test_max_cpu_1
    assert_ractor(<<~'RUBY', args: [{ "RUBY_MAX_CPU" => "1" }])
      assert_equal :ok, Ractor.new { :ok }.value
    RUBY
  end

  # [Feature #21869]
  def test_receive_all_collects_all_messages
    assert_ractor(<<~'RUBY')
      port = Ractor::Port.new
      r = Ractor.new(port) do |p|
        p.send 'm1'
        p.send 'm2'
      end
      sleep 0.1 # ensure the messages are sent before we call receive_all
      assert_equal ['m1', 'm2'], port.receive_all
      r.join
    RUBY
  end

  # [Feature #21869]
  def test_receive_all_with_count_limit
    assert_ractor(<<~'RUBY')
      port = Ractor::Port.new
      r = Ractor.new(port) do |p|
        p.send 'a'
        p.send 'b'
        p.send 'c'
      end
      sleep 0.1 # ensure the messages are sent before we call receive_all
      msgs = port.receive_all(limit: 2)
      assert_equal 2, msgs.length
      assert_equal ['a', 'b'], msgs
      r.join
    RUBY
  end

  # [Feature #21869]
  def test_receive_all_zero_raises_error
    assert_ractor(<<~'RUBY')
      port = Ractor::Port.new
      assert_raise(ArgumentError) { port.receive_all(limit: 0) }
    RUBY
  end

  # [Feature #21869]
  def test_ractor_receive_all_on_default_port
    assert_ractor(<<~'RUBY')
      dp = Ractor.current.default_port
      r = Ractor.new(dp) do |p|
        p.send 'x'
      end
      assert_equal ['x'], Ractor.receive_all
      r.join
    RUBY
  end

  # [Feature #21869]
  def test_ractor_receive_all_with_invalid_limit
    assert_ractor(<<~'RUBY')
      assert_raise(ArgumentError) { Ractor.receive_all(limit: 0) }
      assert_raise(ArgumentError) { Ractor.receive_all(limit: -5) }
    RUBY
  end

  # [Feature #21869]
  def test_receive_all_timeout
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      port = Ractor::Port.new

      t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      assert_nil port.receive_all(timeout: 0.1)
      assert_operator Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0, :>=, 0.1

      # messages that are already there win over the timeout
      port << :a
      port << :b
      assert_equal [:a, :b], port.receive_all(timeout: 10)

      # limit and timeout combine
      port << :a
      port << :b
      assert_equal [:a], port.receive_all(timeout: 10, limit: 1)
      assert_equal [:b], port.receive_all(timeout: 0) # the rest is still queued

      # timeout: 0 polls
      assert_nil port.receive_all(timeout: 0)
      port << :c
      assert_equal [:c], port.receive_all(timeout: 0)

      # a negative timeout is invalid
      assert_raise(ArgumentError) { port.receive_all(timeout: -1) }
    RUBY
  end

  # [Feature #21869]
  def test_receive_all_timeout_on_mn_thread
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      # a Ractor's thread is an M:N thread: the timeout must not need a native thread
      r = Ractor.new do
        t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
        [Ractor.receive_all(timeout: 0.1), Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0]
      end
      v, elapsed = r.value
      assert_nil v
      assert_operator elapsed, :>=, 0.1
    RUBY
  end

  # [Feature #21869]
  def test_receive_all_timeout_racing_with_send
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      # the timeout and a send aim at the same instant: both wake the waiter
      results = []
      300.times do
        port = Ractor::Port.new
        th = Thread.new(port) {|p| sleep 0.001; p << :msg }
        results << port.receive_all(timeout: 0.001)
        th.join
      end
      # either the send or the timeout wins; nothing is lost or duplicated
      assert_empty results.uniq - [[:msg], nil]
    RUBY
  end

  # [Feature #21869]
  def test_receive_all_does_not_wait_for_more_messages_after_first
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      # once the first message arrived within the timeout, the queue is
      # drained without blocking for messages that have not been sent yet
      port = Ractor::Port.new
      r = Ractor.new(port) do |p|
        p << :first
        Ractor.receive # wait until the main ractor is done
        p << :second
      end
      t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      assert_equal [:first], port.receive_all(timeout: 2)
      assert_operator Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0, :<, 1
      r.send(:go)
      r.value
    RUBY
  end

  def test_mn_threads
    # Ideally, we would assert that vm->ractor.sched.max_cpu equals sysconf(_SC_NPROCESSORS_ONLN)
    # when RUBY_MAX_CPU is not set.
    assert_ractor(<<~'RUBY', args: [{ "RUBY_MN_THREADS" => "1" }])
      require "etc"
      n = Etc.respond_to?(:nprocessors) ? Etc.nprocessors : 8
      rs = n.times.map { Ractor.new { :ok } }
      assert_equal [:ok] * n, rs.map(&:value)
    RUBY
  end

  # A shared native thread that comes back from a blocking region to a full
  # pool retires, and must not leave the count again if it blocks once more
  # before it gets back to its loop: the pool would look a thread short, the
  # timer thread would make another, and the extra would never end.
  def test_shared_native_threads_stay_capped_across_blocking_io
    omit "needs /proc/self/status" unless File.exist?("/proc/self/status")
    omit 'Other GCs can use more threads (ex: MMTk)' unless GC.config[:implementation] == 'default'
    assert_ractor(<<~'RUBY', args: [{ "RUBY_MAX_CPU" => "4" }], timeout: 60)
      200.times do
        # Dir.children releases the GVL around opendir and readdir
        8.times.map { Ractor.new { 4.times { Dir.children("/") } } }.each(&:value)
      end
      threads = File.read("/proc/self/status")[/^Threads:\s+(\d+)/, 1].to_i
      # max_cpu shared threads, the main and timer threads, and some slack
      assert_operator threads, :<=, 4 + 2 + 4
    RUBY
  end

  # A second thread of a Ractor gets the turn of a computing one while
  # `disturb` keeps the timer thread busy (without it, this does not end),
  # and not before `min` seconds: a time slice is 10 ticks, which load on
  # the machine only makes longer.
  def assert_timeslice_during(disturb, min)
    assert_ractor(<<~RUBY, args: [{ "RUBY_THREAD_TIMESLICE" => nil }], timeout: 60)
      #{disturb}
      waits = Ractor.new do
        clock = Process::CLOCK_MONOTONIC
        3.times.map do
          asked = Process.clock_gettime(clock)
          got = nil
          th = Thread.new { got = Process.clock_gettime(clock) }
          nil until got
          th.join
          got - asked
        end
      end.value
      assert_operator waits.last, :>, #{min}, waits.inspect
    RUBY
  end

  def test_timeslice_during_io_events
    assert_timeslice_during(<<~'RUBY', 0)
      r, w = IO.pipe
      Ractor.new(r.fileno) do |fd|
        io = IO.for_fd(fd, autoclose: false)
        loop { io.wait_readable; io.readpartial(1) }
      end
      Thread.new { loop { w.syswrite("x"); sleep 0.002 } }
    RUBY
  end

  def test_timeslice_during_short_sleeps
    assert_timeslice_during(<<~'RUBY', 0.05)
      Ractor.new { loop { sleep 0.001 } }
    RUBY
  end

  # With one of two shared native threads in a blocking region and the other
  # computing, a third must be made for a Ractor which becomes runnable
  # (without it, this does not end).
  def test_runnable_ractor_gets_a_native_thread_while_another_computes
    assert_ractor(<<~'RUBY', args: [{ "RUBY_MAX_CPU" => "2" }], timeout: 60)
      require "tempfile"
      Tempfile.create("ractor_snt") do |held|
        held.flock(File::LOCK_EX)
        receiver = Ractor.new { Ractor.receive }
        blocker = Ractor.new(held.path) { |path| Ractor.receive; File.open(path) { |f| f.flock(File::LOCK_EX) } }
        computer = Ractor.new(receiver) do |receiver|
          Ractor.receive
          now = -> { Process.clock_gettime(Process::CLOCK_MONOTONIC) }
          t = now.() + 0.3
          nil while now.() < t # the others are blocked by now
          count = Ractor.count
          receiver << true
          nil while Ractor.count == count
          true
        end
        blocker << true
        computer << true
        assert_equal true, computer.value
        held.flock(File::LOCK_UN)
        blocker.value
      end
    RUBY
  end

  def test_symbol_proc_is_shareable
    pr = :symbol.to_proc
    assert_make_shareable(pr)
  end

  def test_dup_of_complex_object_is_shareable
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      class ManyShapes; end
      class ManyShapesString < String; end

      [ManyShapes, ManyShapesString].each do |klass|
        # Exceed the shape variations of klass so that its instances have complex shapes.
        # Use new ivar names for each class since existing shape transitions don't count.
        10.times { |i| klass.new.instance_variable_set(:"@#{klass.name.downcase}#{i}", 1) }
        obj = klass.new
        obj.instance_variable_set(:@iv, 1)

        # The fields of the copy must not be owned by obj, which stays unshareable
        assert_true Ractor.shareable?(obj.dup.freeze)
        GC.verify_internal_consistency
      end
    RUBY
  end

  def test_method_proc_is_shareable
    pr = 1.method(:+).to_proc
    assert_make_shareable(pr)
    assert_equal 3, pr.call(2)
  end

  def test_method_proc_with_unshareable_receiver_not_shareable
    pr = Object.new.method(:itself).to_proc
    assert_unshareable(pr, /receiver of #<Method: .*#itself.*> is not shareable/)
  end

  def test_shareable_proc_from_method
    assert_ractor(<<~'RUBY')
      m = Kernel.method(:format)
      pr = Ractor.shareable_proc(&m)
      assert_predicate pr, :lambda?
      assert_predicate pr, :frozen?
      assert_not_predicate m, :frozen?, "the Method itself is left alone"
      assert_equal "a=1", pr.call("a=%d", 1)
      assert_equal "a=1", Ractor.new(pr) { |pr| pr.call("a=%d", 1) }.value
      assert_equal 2, Ractor.new(&1.method(:succ)).value

      o = Object.new
      assert_raise_with_message(Ractor::IsolationError, /receiver of #<Method: .*#itself.*> is not shareable/) do
        Ractor.new(&o.method(:itself))
      end

      # the receiver can't be replaced
      assert_raise_with_message(ArgumentError, /can not replace self/) do
        Ractor.shareable_proc(self: 5, &1.method(:+))
      end
      assert_raise_with_message(ArgumentError, /can not replace self/) do
        Ractor.shareable_lambda(self: nil, &1.method(:+))
      end
    RUBY
  end

  # $~ set by a shared Method proc must not be written into the frame that
  # called Method#to_proc, which may belong to another Ractor.
  def test_shareable_proc_from_method_backref
    assert_ractor(<<~'RUBY')
      def make
        backref = -> { $~ }
        [Ractor.shareable_proc(&"abc".freeze.method(:match)), backref]
      end
      pr, backref = make
      assert_equal "b", pr.call(/b/)[0]
      assert_nil backref.call
      assert_equal ["c", "c"], Ractor.new(pr) { |pr| [pr.call(/c/)[0], $~[0]] }.value
      assert_nil backref.call
    RUBY
  end

  # [Bug #21775]
  def test_ifunc_proc_not_shareable
    h = Hash.new { self }
    pr = h.to_proc
    assert_unshareable(pr, /can not make a shareable Proc from #<Proc:/)
  end

  # Traversing a T_DATA replays its GC marking, which reaches the imemo holding its
  # fields. That imemo used to fail the lazy shareable check.
  def test_shareable_p_frozen_data_with_object_id
    set = Set[1, 2].freeze
    set.object_id
    assert Ractor.shareable?(set)
  end

  def test_shareable_p_frozen_data_with_ivar
    set = Set[1, 2]
    set.instance_variable_set(:@x, 1)
    set.freeze
    assert Ractor.shareable?(set)
  end

  # Another Ractor must never see a shareable T_OBJECT gain its object_id: that could
  # move its fields out of full embedded slots or st_insert into its complex table
  # under lock-free ivar readers (torn reads, segfaults), and object_id reads the id
  # of a shareable T_OBJECT without the VM lock. With a single Ractor there is no such
  # reader, so sharing leaves the object alone and creating the first Ractor adds the ids.
  # assert_ractor starts a Ractor first, so the single-Ractor tests use assert_separately.
  def test_object_id_not_created_by_make_shareable_with_single_ractor
    assert_separately(%w[-robjspace], <<~RUBY)
      #{SHAREABLE_OBJECT_ID_OBJECTS}
      counts.each do |n|
        obj = new_obj.(n)
        local = layout(obj)
        Ractor.make_shareable(obj)
        assert_equal local, layout(obj), "\#{n} ivars"
      end
    RUBY
  end

  def test_object_id_not_created_by_lazy_shareable_check_with_single_ractor
    assert_separately(%w[-robjspace], <<~RUBY)
      #{SHAREABLE_OBJECT_ID_OBJECTS}
      counts.each do |n|
        obj = new_obj.(n)
        local = layout(obj)
        assert Ractor.shareable?(obj.freeze)
        assert_equal local, layout(obj), "\#{n} ivars"
      end
    RUBY
  end

  def test_object_id_created_for_shareable_objects_by_first_ractor
    assert_separately(%w[-robjspace], <<~RUBY)
      #{SHAREABLE_OBJECT_ID_OBJECTS}
      objs = counts.map { |n| Ractor.make_shareable(new_obj.(n)) }
      Warning[:experimental] = false
      Ractor.new {}.join
      counts.zip(objs) { |n, obj| assert_object_id_created(n, obj) }
    RUBY
  end

  # On the back edge of a cycle, make_shareable's lazy shareable check marks the whole
  # cycle shareable. That used to create the object_id of objects whose ivars were
  # still being iterated, changing their shape under the iteration.
  def test_make_shareable_cycle_after_first_ractor
    assert_ractor(<<~RUBY)
      Ractor.new {}.join
      a = Object.new
      b = Object.new
      a.instance_variable_set(:@b, b)
      b.instance_variable_set(:@a, a)
      Ractor.make_shareable(a)
      assert Ractor.shareable?(a)
      assert Ractor.shareable?(b)
    RUBY
  end

  def test_object_id_created_by_make_shareable_after_first_ractor
    assert_ractor(<<~RUBY, require: "objspace")
      #{SHAREABLE_OBJECT_ID_OBJECTS}
      Ractor.new {}.join
      counts.each { |n| assert_object_id_created(n, Ractor.make_shareable(new_obj.(n))) }
    RUBY
  end

  def test_object_id_created_by_lazy_shareable_check_after_first_ractor
    assert_ractor(<<~RUBY, require: "objspace")
      #{SHAREABLE_OBJECT_ID_OBJECTS}
      Ractor.new {}.join
      counts.each do |n|
        obj = new_obj.(n).freeze
        assert Ractor.shareable?(obj)
        assert_object_id_created(n, obj)
      end
    RUBY
  end

  SHAREABLE_OBJECT_ID_OBJECTS = <<~'RUBY'
    def layout(obj) = ObjectSpace.dump(obj).scan(/"(?:embedded|ivars|complex_shape)":[^,}]*/)
    def assert_object_id_created(n, obj)
      shared = layout(obj)
      assert_include shared, %("ivars":#{n + 1}), "#{n} ivars"
      obj.object_id
      assert_equal shared, layout(obj), "object_id changed a shared object with #{n} ivars"
    end
    counts = [*1..10, 300]
    new_obj = ->(n) do
      klass = Class.new do
        define_method(:initialize) { n.times { instance_variable_set(:"@i#{it}", it) } }
      end
      3.times { klass.new }
      klass.new
    end
  RUBY

  # A reader that makes a dead, unabsorbed Ractor's object shareable creates its
  # object_id only where that allocates no fields object, which would be born in the
  # reader's objspace: in a free slot or in the complex table.
  def test_object_id_created_in_free_slot_when_sharing_zombie_object
    omit 'per-Ractor objspace semantics of the default GC' unless GC.config[:implementation] == 'default'
    assert_ractor(<<~RUBY, require: "objspace")
      #{ZOMBIE_OBJECT_ID_LAYOUTS}
      roomy = layouts.select { |n, before, after| !before.include?('"complex_shape":true') && after.include?(%("ivars":\#{n + 1})) }
      refute_empty roomy
      roomy.each { |n, before, after| assert_equal before.grep(/embedded/), after.grep(/embedded/), "\#{n} ivars" }
    RUBY
  end

  def test_object_id_created_in_complex_table_when_sharing_zombie_object
    assert_ractor(<<~RUBY, require: "objspace")
      #{ZOMBIE_OBJECT_ID_LAYOUTS}
      n, before, after = layouts.last
      assert_include before, '"complex_shape":true'
      assert_include after, %("ivars":\#{n + 1})
    RUBY
  end

  def test_object_id_not_created_when_sharing_full_zombie_object
    omit 'per-Ractor objspace semantics of the default GC' unless GC.config[:implementation] == 'default'
    assert_ractor(<<~RUBY, require: "objspace")
      #{ZOMBIE_OBJECT_ID_LAYOUTS}
      full = layouts.select { |n, before, after| after.include?(%("ivars":\#{n})) }
      refute_empty full
      full.each { |n, before, after| assert_equal before, after, "\#{n} ivars" }
    RUBY
  end

  # layouts: [ivar count, layout in the owner before it died, layout once main shared it]
  ZOMBIE_OBJECT_ID_LAYOUTS = <<~'RUBY'
    def layout(obj) = ObjectSpace.dump(obj).scan(/"(?:shape_id|embedded|ivars|complex_shape)":[^,}]*/)
    counts = [*1..10, 300]
    port = Ractor::Port.new
    r = Ractor.new(port, counts) do |p, counts|
      klass = Class.new
      before = counts.map do |n|
        holder = Class.new do
          define_method(:initialize) { n.times { instance_variable_set(:"@i#{it}", it) } }
        end
        3.times { holder.new }
        klass.const_set(:"OBJ#{n}", holder.new.freeze)
        layout(klass.const_get(:"OBJ#{n}"))
      end
      p.send([klass, before])
      nil
    end
    klass, before = port.receive
    r.join
    layouts = counts.each_with_index.map do |n, i|
      obj = klass.const_get(:"OBJ#{n}")
      assert Ractor.shareable?(obj)
      [n, before[i], layout(obj)]
    end
  RUBY

  def test_copy_unshareable_object_error_message
    assert_ractor(<<~'RUBY')
      pr = proc {}
      err = assert_raise(Ractor::Error) do
        Ractor.new(pr) {}.join
      end
      assert_match(/can not copy Proc object/, err.message)
    RUBY
  end

  def test_ractor_new_allows_reading_shareable_outer_variables
    assert_ractor(<<~'RUBY')
      channel = Ractor::Port.new
      r = Ractor.new(channel) do
        inbound_work = Ractor::Port.new
        channel << inbound_work
      end
      assert_kind_of Ractor::Port, channel.receive
      r.join
    RUBY
  end

  def test_ractor_new_raises_isolation_error_if_unshareable_outer_variables_are_accessed
    assert_ractor(<<~'RUBY')
      assert_raise_with_message(Ractor::IsolationError, /unshareable instance of Array/) do
        list = []
        Ractor.new { list }
      end
    RUBY
  end

  def test_ractor_new_raises_isolation_error_if_outer_variables_are_reassigned
    assert_ractor(<<~'RUBY')
      assert_raise_with_message(Ractor::IsolationError, /'n' may be reassigned/) do
        n = 1
        Ractor.new { n }
        n = 2
      end
    RUBY
  end

  def test_ractor_new_does_not_modify_the_block
    assert_ractor(<<~'RUBY')
      pr = proc { 42 }
      assert_equal 42, Ractor.new(&pr).value
      assert_not_predicate pr, :frozen?
      assert_not_operator Ractor, :shareable?, pr
      assert_equal 42, Ractor.new(&pr).value
    RUBY
  end

  def test_ractor_new_raises_isolation_error_if_proc_uses_yield
    assert_ractor(<<~'RUBY')
      def ractor_with_yield
        Ractor.new do
          yield
        end
      end
      assert_raise(Ractor::IsolationError) { ractor_with_yield }
    RUBY
  end

  def test_ractor_new_with_method_proc
    assert_ractor(<<~'RUBY')
      module Body
        def self.run = :ok
      end
      assert_equal :ok, Ractor.new(&Body.method(:run)).value

      # the receiver is not replaced by the new Ractor, so it must be shareable
      def ractor_body = :ok
      assert_raise_with_message(Ractor::IsolationError, /receiver of .* is not shareable/) do
        Ractor.new(&method(:ractor_body))
      end
    RUBY
  end

  def test_ractor_does_not_inherit_fiber_storage
    assert_ractor(<<~'RUBY')
      Fiber[:key] = "creator"
      assert_nil Ractor.new { Fiber[:key] }.value
    RUBY
  end

  def test_detailed_message_in_ractor
    # The error decoration gems (error_highlight, did_you_mean, and
    # syntax_suggest) are loaded lazily on the first error display. In a
    # non-main Ractor the require is delegated to the main Ractor, so the
    # decorations must appear there too. [Feature #21951]
    assert_ractor(<<~'RUBY', args: ["--enable=gems"], ignore_stderr: true)
      message = Ractor.new do
        begin
          1.timess
        rescue NoMethodError => e
          e.detailed_message(highlight: false)
        end
      end.value
      assert_include(message, "timess")
      assert_include(message, "Did you mean?")
    RUBY
  end

  # With per-Ractor GC, registering, storing and running a finalizer all belong to the
  # object's Ractor, so defining one on another Ractor's object (shareable included) is
  # rejected.
  def test_define_finalizer_on_foreign_object
    omit 'per-Ractor objspace semantics of the default GC' unless GC.config[:implementation] == 'default'
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      r = Ractor.new do
        results = []
        own = Object.new
        ObjectSpace.define_finalizer(own, proc {})
        results << :own_ok
        begin
          ObjectSpace.define_finalizer(String, proc {})  # main's class
          results << :define_did_not_raise
        rescue Ractor::IsolationError
          results << :define_raised
        end
        begin
          ObjectSpace.undefine_finalizer(String)
          results << :undefine_did_not_raise
        rescue Ractor::IsolationError
          results << :undefine_raised
        end
        results
      end
      assert_equal [:own_ok, :define_raised, :undefine_raised], r.value
      GC.verify_internal_consistency
    RUBY
  end

  # ObjectSpace.each_object enumerates every object in the calling Ractor's own objspace plus
  # the shareable objects of other live Ractors (never their unshareable ones).
  def test_each_object_own_all_and_foreign_shareables
    omit 'per-Ractor objspace semantics of the default GC' unless GC.config[:implementation] == 'default'
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      class Marker; end
      main_un = 5.times.map { Marker.new }
      main_sh = 3.times.map { Ractor.make_shareable(Marker.new) }
      ready = Ractor::Port.new
      ch = Ractor.new(ready) do |ready_port|
        un = 7.times.map { Marker.new }               # unshareable: must not be visible
        sh = 4.times.map { Ractor.make_shareable(Marker.new) }
        ready_port << :built
        Ractor.receive                                # keep this objspace alive
        [un.size, sh.size]
      end
      ready.receive                                   # the child finished building markers

      seen = 0
      ObjectSpace.each_object(Marker) { seen += 1 }
      # own 8 (5 unshareable + 3 shareable) + the child's 4 shareable
      assert_equal 12, seen

      ch.send(:go)
      ch.value
      # keep the roots alive across the scan
      assert_equal 5, main_un.size
      assert_equal 3, main_sh.size
    RUBY
  end

  # A Ractor.new that fails with an uncopyable argument (stillborn) must still clean
  # up the half-created objspace (regression guard for double enumeration /
  # use-after-free).
  def test_stillborn_ractor_gc
    assert_ractor(<<~'RUBY', timeout: 60)
      x = Thread.current # an uncopyable argument makes Ractor.new raise Ractor::Error
      worker = Ractor.new { loop { break if Ractor.receive == :quit } }
      assert_raise(Ractor::Error) { Ractor.new(x) { } }
      10.times { GC.start; 500.times { Object.new } }
      GC.verify_internal_consistency
      worker.send(:quit)
      worker.value
      100.times do |i|
        assert_raise(Ractor::Error) { Ractor.new(x) { } }
        if (i % 20).zero?
          Ractor.new { :ok }.value
          GC.start
        end
      end
      GC.start
      GC.verify_internal_consistency
    RUBY
  end

  # A thread that released the GVL keeps its EC, so it still resolves an objspace to
  # charge its frees to.  It must not be sent to the objspace of a child Ractor being
  # built by another thread of the same Ractor: a stillborn child frees that objspace.
  def test_stillborn_ractor_with_free_off_gvl
    assert_ractor(<<~'RUBY', require: '-test-/gvl/call_without_gvl', timeout: 60)
      x = Thread.current # an uncopyable argument makes Ractor.new raise Ractor::Error
      stop = false
      ready = Queue.new
      freers = 4.times.map do
        Thread.new do
          ready << :up
          Bug::Thread.xfree_without_gvl(2_000) until stop
        end
      end
      freers.size.times { ready.pop } # all of them are churning before we start
      2_000.times do
        begin
          Ractor.new(x) { }
        rescue Ractor::Error
        end
      end
      stop = true
      freers.each(&:join)
      GC.start
      GC.verify_internal_consistency
    RUBY
  end

  # Moving a CoW shared-root String must not steal its buffer (regression guard for the
  # remaining sharers reading freed memory).
  def test_move_shared_root_string_keeps_buffer
    assert_ractor(<<~'RUBY', timeout: 60)
      10.times do
        r = Ractor.new { Ractor.receive.bytesize; :done }
        f = "x" * 4096
        f.instance_variable_set(:@x, []) # unshareable ivar => moved, not passed by reference
        f.freeze
        g = f.dup                # shares f's buffer -> f is a shared root
        h = f[10, 3000]          # a long substring shares the buffer too
        r.send(f, move: true)
        r.value
        GC.start
        10.times { "z" * 4096 }
        assert_equal "x" * 4096, g
        assert_equal "x" * 3000, h
      end
    RUBY
  end

  # [Bug #22460] Ractor.shareable? must not replace the buffer of a frozen shared array.
  def test_shareable_p_keeps_frozen_shared_array_buffer
    assert_ractor(<<~'RUBY')
      o = Object.new
      a = Array.new(200) { it }
      a[50] = o
      b = a.pop(150)
      o.define_singleton_method(:to_s) { Ractor.shareable?(b); "x" }
      b.freeze
      assert_nothing_raised { assert_equal "x 51", "%1$s %2$s" % b }
    RUBY
  end

  # Ractor::Port.new must not deadlock under GC.stress (regression guard for a stress GC
  # triggered by malloc while the ractor lock is held).
  def test_port_new_under_gc_stress
    assert_ractor(<<~'RUBY', timeout: 90)
      GC.stress = true
      ports = 4.times.map { Ractor::Port.new }
      GC.stress = false
      assert_equal 4, ports.size
    RUBY
  end

  def test_gc_stress_pooled_pages_no_crash
    assert_separately([{"RUBY_GC_HEAP_OLDOBJECT_LIMIT_FACTOR" => "0.1"}, "-W0"], __FILE__, __LINE__, <<-'RUBY')
      r = Ractor.new do
        GC.stress = true
        +""
      end
      assert_equal "", r.value
    RUBY
  end
  def test_port_receive_timeout
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      port = Ractor::Port.new

      t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      assert_nil port.receive(timeout: 0.1)
      assert_operator Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0, :>=, 0.1

      # a message that is already there wins over the timeout
      port << :a
      assert_equal :a, port.receive(timeout: 10)

      # timeout: 0 polls
      assert_nil port.receive(timeout: 0)
      port << :b
      assert_equal :b, port.receive(timeout: 0)
    RUBY
  end

  def test_receive_timeout_on_mn_thread
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      # a Ractor's thread is an M:N thread: the timeout must not need a native thread
      r = Ractor.new do
        t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
        [Ractor.receive(timeout: 0.1), Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0]
      end
      v, elapsed = r.value
      assert_nil v
      assert_operator elapsed, :>=, 0.1
    RUBY
  end

  def test_select_timeout
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      p1, p2 = Ractor::Port.new, Ractor::Port.new
      assert_nil Ractor.select(p1, p2, timeout: 0.1)

      p2 << :b
      assert_equal [p2, :b], Ractor.select(p1, p2, timeout: 10)
    RUBY
  end

  def test_select_on_port_of_other_ractor
    assert_ractor(<<~'RUBY')
      mine = Ractor::Port.new
      r = Ractor.new { Ractor.main << Ractor::Port.new; Ractor.receive }
      foreign = Ractor.receive
      mine << :secret

      assert_raise(Ractor::Error) { Ractor.select(foreign, timeout: 0) }
      assert_equal :secret, mine.receive(timeout: 0)

      r << :done
      r.join
    RUBY
  end

  def test_select_closed_port_raises_regardless_of_order
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      ready, closed = Ractor::Port.new, Ractor::Port.new
      ready << :msg
      closed.close

      assert_raise(Ractor::ClosedError) { Ractor.select(ready, closed, timeout: 0) }
      assert_raise(Ractor::ClosedError) { Ractor.select(closed, ready, timeout: 0) }
      assert_raise(Ractor::ClosedError) { Ractor.select(ready, closed) }
      assert_equal [ready, :msg], Ractor.select(ready, timeout: 0)

      queued = Ractor::Port.new
      queued << :kept
      queued.close
      assert_equal [queued, :kept], Ractor.select(ready, queued, timeout: 0)
      assert_raise(Ractor::ClosedError) { Ractor.select(ready, queued, timeout: 0) }
    RUBY
  end

  def test_select_port_closed_while_another_receives
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      ready, closed = Ractor::Port.new, Ractor::Port.new
      main = Thread.current
      t = Thread.new do
        Thread.pass until main.status == "sleep"
        # both land before the waiting select runs again
        ready << :msg
        closed.close
      end

      assert_raise(Ractor::ClosedError) { Ractor.select(ready, closed) }
      t.join
      assert_equal :msg, ready.receive(timeout: 0)
    RUBY
  end

  def test_select_all_ports_closed
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      p1, p2 = Ractor::Port.new, Ractor::Port.new
      p1.close
      p2.close

      assert_raise(Ractor::ClosedError) { Ractor.select(p1, p2) }
      assert_raise(Ractor::ClosedError) { Ractor.select(p1, p2, timeout: 0) }
    RUBY
  end

  def test_receive_timeout_racing_with_send
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      # the timeout and a send aim at the same instant: both wake the waiter
      results = []
      100.times do
        port = Ractor::Port.new
        th = Thread.new(port) {|p| sleep 0.001; p << :msg }
        results << port.receive(timeout: 0.001)
        th.join
      end
      assert_empty results.uniq - [:msg, nil]
    RUBY
  end


  # Moving a Hash that has Hash keys must not lose entries (regression guard for inserting a
  # key before its contents are filled in, which corrupts its hash value).
  def test_move_hash_with_hash_keys
    assert_ractor(<<~'RUBY', timeout: 60)
      k1 = { a: 1 }; k2 = { b: 2 }
      h = { k1 => :v1, k2 => :v2, { c: { d: 3 } } => :v3 }
      r = Ractor.new { Ractor.receive }
      r.send(h, move: true)
      m = r.value
      assert_equal 3, m.size
      assert_equal :v1, m[{ a: 1 }]
      assert_equal :v2, m[{ b: 2 }]
      assert_equal :v3, m[{ c: { d: 3 } }]
    RUBY
  end

  # A copy send's in-flight snapshot must not be moved by GC.compact (the global
  # generic_fields entries and the dedup table are keyed by address; YJIT reproduced this
  # deterministically).
  def test_copy_genivar_snapshot_survives_compact
    omit 'GC.compact is unimplemented' unless GC.config[:implementation] == 'default'
    assert_ractor(<<~'RUBY', timeout: 60, args: [{ "RUBY_YJIT_ENABLE" => "1" }])
      port = Ractor::Port.new
      w = Ractor.new(port) do |po|
        mm = Ractor.receive
        res = mm.map { |ss| [ss, ss.frozen?, ss.instance_variable_get(:@sku)] }
        po.send(res)
      end
      items = 4.times.map do |i|
        s = +"item-#{i}"
        s.instance_variable_set(:@sku, "SKU#{1000 + i}")
        s.freeze
      end
      w.send(items)
      GC.compact
      res = port.receive
      res.each_with_index do |(txt, fz, sku), i|
        assert_equal "item-#{i}", txt
        assert fz
        assert_equal "SKU#{1000 + i}", sku
      end
    RUBY
  end

  # A monitor entry holds a port of the monitoring Ractor, and the exit token is sent
  # through it, so that Ractor's wrapper must stay alive while the entry exists.
  def test_monitor_keeps_the_monitoring_ractor_alive
    assert_ractor(<<~'RUBY', timeout: 60)
      long = Ractor.new { Ractor.receive }
      Ractor.new(long) { |l| l.monitor(Ractor::Port.new) }.value
      GC.start                 # used to collect the monitoring Ractor's wrapper
      3000.times { Object.new }
      GC.start(full_mark: true)
      long.send(:bye)
      assert_equal :bye, long.value
    RUBY
  end

  # Port IDs are per-Ractor, so two monitoring Ractors can have the same port ID.
  # Ractor#unmonitor must match both the owning Ractor and the port ID, otherwise
  # it can remove a different Ractor's monitor entry.
  def test_unmonitor_does_not_remove_other_ractors_monitor
    assert_ractor(<<~'RUBY', timeout: 15)
      target = Ractor.new { Ractor.receive }

      b = Ractor.new(target) do |t|
        t.monitor(p = Ractor::Port.new)
        Ractor.main << :ready
        p.receive == [t, :exited]
      end

      Ractor.receive  # b's monitor is registered

      a = Ractor.new(target) do |t|
        t.monitor(p = Ractor::Port.new)
        t.unmonitor(p)
        t << :terminate
        p.close
        begin; p.receive; rescue Ractor::ClosedError; :ok; end
      end

      assert_equal :ok, a.value
      assert_equal true, b.value
    RUBY
  end

  # move must preserve the class of a String/Array/Hash subclass.
  def test_move_preserves_subclass
    assert_ractor(<<~'RUBY', timeout: 60)
      class MyStr < String; end
      class MyArr < Array; end
      class MyHash < Hash; end
      s = MyStr.new("hello"); a = MyArr.new([1, 2]); h = MyHash.new; h[:k] = 1
      r = Ractor.new { 3.times.map { Ractor.receive } }
      r.send(s, move: true); r.send(a, move: true); r.send(h, move: true)
      rs, ra, rh = r.value
      assert_equal [MyStr, MyArr, MyHash], [rs.class, ra.class, rh.class]
      assert_equal "hello", rs
      assert_equal [1, 2], ra
      assert_equal 1, rh[:k]
    RUBY
  end

  def test_move_preflight_matchdata_leaves_graph_intact
    assert_ractor(<<~'RUBY', timeout: 60)
      sibling = +"hello"
      m = "foo".match(Class.new(Regexp).new("o"))
      r = Ractor.new { Ractor.receive }
      refute Ractor.shareable?(m.regexp), "the Regexp subclass must be unshareable for this test"
      r.send([sibling, m], move: true) rescue Ractor::Error # the Regexp subclass is unshareable
      assert_equal "hello", sibling
    RUBY
  end

  def test_bignum_to_s
    assert_ractor(<<~'RUBY')
      8.times.map do
        Ractor.new do
          1_000.times do |i|
            v = (2**96 - 1) + i
            s = v.to_s
            # round-trip through str2big (uses the same cache)
            raise "bad to_s: #{s.inspect}" unless Integer(s) == v
          end
        end
      end.each(&:join)
    RUBY
  end

  def test_io_is_not_shareable
    io = File.open(IO::NULL)
    begin
      assert_unshareable(io, "can not make shareable object for #{io.inspect}",
                         exception: Ractor::Error)
      # freezing an IO does not make it shareable either
      io.freeze
      refute Ractor.shareable?(io)
      assert_raise(Ractor::Error) { Ractor.make_shareable(io) }
    ensure
      io.close
    end
  end

  # Ractor.make_shareable reaches a T_DATA's references through its GC mark function
  # (rb_objspace_reachable_objects_from_local), and the walk's callback runs #freeze on
  # every child it is handed.  So arbitrary Ruby -- allocation, a GC, a compaction, a
  # raise -- runs while the parent's dmark is still on the stack.  Set is the vector: a
  # T_DATA with a non-declarative dmark and RUBY_TYPED_FROZEN_SHAREABLE, so its elements
  # are reachable only through that walk.
  def test_make_shareable_data_child_freeze_runs_gc
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      require 'objspace'
      # If Set stops being a T_DATA, this no longer covers the mark function walk.
      assert_include ObjectSpace.dump(Set.new), '"type":"DATA"'

      frozen = 0
      klass = Class.new do
        define_method(:freeze) do
          frozen += 1
          GC.start
          super()
        end
      end

      5.times do
        set = Set.new(Array.new(10) { klass.new })
        Ractor.make_shareable(set)
        assert Ractor.shareable?(set), "the Set should have become shareable"
        set.each { |e| assert Ractor.shareable?(e), "an element should have become shareable" }
      end
      assert_equal 5 * 10, frozen, "not all elements were not reached through the mark function"
      GC.start
    RUBY
  end

  def test_make_shareable_data_child_freeze_runs_compaction
    omit "GC compaction not supported on this platform" unless GC.respond_to?(:compact)

    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      compactor = Class.new do
        def freeze
          GC.compact
          super
        end
      end

      set = Set.new(Array.new(10) { compactor.new })
      Ractor.make_shareable(set)
      assert Ractor.shareable?(set)
    RUBY
  end

  # An exception out of the walk's callback longjmps through the mark function.  The mark
  # redirect has to be restored on the way out: if it leaks, the next real GC hands its
  # marking to obj_traverse instead of marking, and the heap is corrupted.
  # A StandardError from #freeze is rescued inside the callback, so raise one that isn't.
  def test_make_shareable_data_child_freeze_raise_exception
    raiser = Class.new do
      def freeze
        raise Exception, "boom"
      end
    end
    10.times do
      set = Set.new([raiser.new])
      assert_raise_with_message(Exception, "boom") { Ractor.make_shareable(set) }
      refute Ractor.shareable?(set), "despite raising, the Set became shareable"
    end
    GC.start
  end

  def test_make_shareable_data_child_freeze_raise_runtime_error
    raiser = Class.new do
      def freeze
        raise "boom"
      end
    end
    10.times do
      set = Set.new([raiser.new])
      e = assert_raise_with_message(Ractor::Error, /raised calling #freeze/) { Ractor.make_shareable(set) }
      assert_instance_of RuntimeError, e.cause
      assert_equal "boom", e.cause.message
      refute Ractor.shareable?(set), "despite raising, the Set became shareable"
    end
    GC.start
  end

  # $~ can hold the MatchData that a move hollows out in place.  The husk keeps
  # the old RMatch body, so a later match must allocate instead of reusing it
  # (a reused husk stays frozen and keeps its Ractor::MovedObject shape).
  def test_move_matchdata_kept_in_backref
    assert_ractor(<<~'RUBY', timeout: 60)
      r = Ractor.new { Ractor.receive }
      "abc123xyz".match(/([a-z]+)(\d+)/)      # $~ holds the MatchData
      r.send($~, move: true)                   # husked in place; $~ still points at it
      m = "qqq777".match(/([a-z]+)(\d+)/)
      assert_instance_of MatchData, m
      refute_predicate m, :frozen?
      assert_equal ["qqq777", "qqq", "777"], [m[0], m[1], m[2]]
      r.value
    RUBY
  end

  # The courier hands the moved String's buffer to a String rebuilt by
  # rb_str_new_owned with a capacity that already excludes the terminator of the
  # moved String's encoding.  That String is allocated as ASCII-8BIT, so giving it
  # an encoding with a longer terminator (UTF-16LE here) must not convert the
  # capacity again: it would leave the capacity, and the size the buffer is freed
  # with, one byte short of the allocation.
  def test_move_string_with_multibyte_terminator
    assert_ractor(<<~'RUBY', require: "objspace", timeout: 60)
      def utf16_with_spare_capacity
        str = String.new(capacity: 4096, encoding: Encoding::UTF_16LE)
        str << "\u3042".encode(Encoding::UTF_16LE) * 1000
        str
      end

      # Too long to embed and with spare capacity, so the buffer is handed over as it is.
      r = Ractor.new { Ractor.receive }
      r.send(utf16_with_spare_capacity, move: true)
      moved = r.value

      assert_equal utf16_with_spare_capacity, moved
      assert_equal Encoding::UTF_16LE, moved.encoding
      assert_equal ObjectSpace.memsize_of(utf16_with_spare_capacity),
                   ObjectSpace.memsize_of(moved)

      # An embedded String is copied into a courier buffer sized for its own
      # terminator, which must not be converted either.
      embedded = "\u3042".encode(Encoding::UTF_16LE) * 10
      r = Ractor.new { Ractor.receive }
      r.send(embedded, move: true)
      assert_equal "\u3042".encode(Encoding::UTF_16LE) * 10, r.value
    RUBY
  end

  # String#dup of a frozen string shares the original's bytes, and for an embedded
  # string those bytes live in its slot.  Moving the original must leave that slot
  # alone: the sharer reads it for as long as it lives.
  def test_move_string_sharing_its_embedded_bytes
    assert_ractor(<<~'RUBY', timeout: 60)
      [24, 100, 300].each do |len|
        r = Ractor.new { Ractor.receive }
        str = "x" * len
        str.instance_variable_set(:@iv, [])   # unshareable, so it is moved
        str.freeze
        dup = str.dup                         # reads str's bytes in place
        r.send(str, move: true)
        assert_equal "x" * len, dup, "corrupted for length #{len}"
        r.value
      end
    RUBY
  end

  # A frozen array is handed out as a shared root as it is, so a subseq of an embedded
  # one reads the elements out of its slot.  Moving the original must leave that slot
  # alone, and must not let it move afterwards: the sharer has no other copy.
  def test_move_array_sharing_its_embedded_elements
    assert_ractor(<<~'RUBY', timeout: 60)
      [8, 20, 40].each do |len|
        r = Ractor.new { Ractor.receive }
        ary = Array.new(len) { |i| i + 1 }    # embedded
        ary.instance_variable_set(:@iv, [])   # unshareable, so it is moved
        ary.freeze
        sharer = ary[1, len - 2]              # reads ary's elements in place
        r.send(ary, move: true)
        assert_equal (2..len - 1).to_a, sharer, "corrupted for length #{len}"

        begin
          GC.verify_compaction_references(expand_heap: true, toward: :empty)
        rescue NotImplementedError
          # no compaction on this platform
        end
        assert_equal (2..len - 1).to_a, sharer, "corrupted by compaction, length #{len}"
        r.value
      end
    RUBY
  end

  def test_io_priority_wait_on_mn_thread
    # A timeout-less IO#wait(IO::PRIORITY) on an M:N thread must take the
    # blocking path: the M:N scheduler has no event for POLLPRI and used to
    # register nothing yet park the thread forever.
    assert_separately([], __FILE__, __LINE__, <<-'RUBY')
      Warning[:experimental] = false
      require 'socket'
      r = Ractor.new do
        serv = TCPServer.new("127.0.0.1", 0)
        c = TCPSocket.new("127.0.0.1", serv.addr[1])
        s = serv.accept
        t = Thread.new { c.wait(IO::PRIORITY, nil) }
        sleep 0.5
        s.send("!", Socket::MSG_OOB)
        woken = t.join(5)
        [serv, c, s].each(&:close)
        woken ? :ok : :timeout
      end
      assert_equal :ok, r.value
    RUBY
  end
  def test_port_queue_dropped_when_port_unreachable
    omit 'not fixed for mmtk: it never calls rb_ractor_finish_marking, where the reap runs' unless GC.config[:implementation] == 'default'
    assert_ractor(<<~'RUBY')
      200.times do
        port = Ractor::Port.new
        Ractor.new(port) { |p| p << Ractor::Port.new; nil }.join
      end
      8.times { GC.start }
      # A dropped message holding a port used to root the sending Ractor, and with it
      # that Ractor's whole objspace, for the life of the process: every one of the 200
      # survived.  A few of the last still can -- the reap needs a second full mark, and
      # a conservative stack scan holds whatever it holds -- so this is not exact.
      assert_operator ObjectSpace.each_object(Ractor).count, :<, 20
    RUBY
  end


  def test_move_object_with_finalizer
    # The moved-from shell keeps its finalizer table entry, so it has to keep
    # FL_FINALIZE with it; the two disagreeing failed an assertion at shutdown.
    assert_normal_exit(<<~'RUBY', '[Bug #21368]')
      Warning[:experimental] = false
      r = Ractor.new { Ractor.receive }
      1000.times do
        o = Object.new
        ObjectSpace.define_finalizer(o, proc { |id| })
        r.send(o, move: true)
      end
    RUBY

    assert_in_out_err(%w[-W0], <<~'RUBY', %w[sent finalized], [], '[Bug #21368]')
      r = Ractor.new { Ractor.receive }
      o = Object.new
      ObjectSpace.define_finalizer(o, proc { |id| $stdout.puts "finalized" })
      r.send(o, move: true)
      $stdout.puts "sent"
    RUBY
  end

  def test_attached_object_of_unshareable_object
    omit 'objspace per Ractor is how an object\'s owner is known' unless GC.config[:implementation] == 'default'
    assert_ractor(<<~'RUBY')
      # A singleton class is shareable whatever it is attached to, so sending one used to
      # hand the attached object to another Ractor through #attached_object.
      o = Object.new
      assert_equal true, Ractor.shareable?(o.singleton_class)
      assert_same o, o.singleton_class.attached_object

      r = Ractor.new(o.singleton_class) do |sc|
        begin
          sc.attached_object
        rescue Ractor::IsolationError
          :isolated
        end
      end
      assert_equal :isolated, r.value

      # A shareable attached object, and a Ractor's own unshareable one, are fine.
      shareable = Ractor.make_shareable(Object.new)
      assert_same shareable, Ractor.new(shareable.singleton_class) { |sc| sc.attached_object }.value
      assert_same String, Ractor.new(String.singleton_class) { |sc| sc.attached_object }.value
      assert_equal true, Ractor.new { own = Object.new; own.singleton_class.attached_object.equal?(own) }.value
    RUBY
  end

  # The ractor-local GC tests below run through assert_separately rather than
  # assert_ractor: -W0 silences the experimental-Ractor warning on its own, so the
  # child does not need assert_ractor's warm-up Ractor, whose objspace would linger
  # as a zombie and perturb what these tests measure.
  RACTOR_GC_HELPER = File.expand_path('ractor_gc_helper.rb', __dir__)

  def test_incremental_marking_in_main_and_non_main_ractors
    omit 'incremental marking gate lives in the default GC' unless GC.config[:implementation] == 'default'
    assert_separately(%W[-W0 -r-test-/gc/disable -r#{RACTOR_GC_HELPER}], <<~'RUBY', timeout: 120)
      _blocker = Ractor.new { Ractor.receive }

      assert_equal :marking, start_local_incremental_major

      # Creating a Ractor that is not the first one must leave the creator's mark running:
      # vm_insert_ractor0 rests only on the 1 -> 2 transition, which _blocker consumed.
      # (test_first_ractor_new_settles_creator_mid_mark covers the other side.)  The local
      # disable rules out a collection started behind the assertion's back by the malloc
      # accounting of Ractor creation; unlike GC.disable it leaves the cycle running.
      # Page exhaustion in that window also advances the mark, and finishes it in one step
      # when few pages were pooled.  That depends on the heap layout, so retry from a new
      # mark: Ractor creation settling the mark would still fail every attempt.
      attempts = 0
      while true
        attempts += 1
        slots_before = GC.stat(:total_allocated_objects)
        state_after_new = without_local_gc do
          Ractor.new { Ractor.receive }
          GC.latest_gc_info(:state)
        end
        creator_slots = GC.stat(:total_allocated_objects) - slots_before
        break if state_after_new == :marking || attempts == 3
        assert_equal :marking, start_local_incremental_major
      end
      assert_equal :marking, state_after_new, "after #{attempts} attempts"
      # Incremental marking still advances on page exhaustion inside that window, so the
      # assertion also needs Ractor creation to cost its creator far less than draining a
      # mark (~5_000 slots; measured 13).  Fail on the premise if that ever changes.
      assert_operator creator_slots, :<, 500

      GC.start
      assert_equal :none, GC.latest_gc_info(:state)
      GC.verify_internal_consistency

      entered, first_change, final, mark_steps, retained = value_of(Ractor.new do
        working_set = retain_for_incremental_mark
        child_entered = start_local_incremental_major
        child_first_change, child_final, child_mark_steps = drain_incremental_cycle
        [child_entered, child_first_change, child_final, child_mark_steps, working_set.sum(&:size)]
      end)
      assert_equal :marking, entered
      assert_includes [:sweeping, :none], first_change
      assert_equal :none, final
      # The states above are reached whether or not the mark was incremental: a fresh Ractor
      # objspace holds so little that its major marks everything in one step.  The working set
      # is what gives the mark enough to do to be worth stepping, so assert it really was
      # stepped, and that the Ractor still held the whole set while that happened.
      assert_equal MARK_HEAP_ROUNDS * MARK_HEAP_OBJECTS_PER_ROUND, retained
      assert_operator mark_steps, :>=, 2, 'non-main Ractor major mark was not incremental'
    RUBY
  end

  def test_global_gc_supersedes_ractor_local_incremental_mark
    omit 'incremental marking gate lives in the default GC' unless GC.config[:implementation] == 'default'
    assert_separately(%W[-W0 -r#{RACTOR_GC_HELPER}], <<~'RUBY', timeout: 120)
      child = Ractor.new do
        # Two WeakMaps, one of which goes unreachable, so the aborted mark has weak
        # references to drop: marking a WeakMap queues it into objspace->weak_references,
        # and that is the darray gc_abort_incremental_marking clears.  Ruby cannot say
        # whether the mark reached either map before the global GC cut it short, so this
        # is best-effort coverage; the assertion below only demands that the map still
        # reachable afterwards resolves its key.
        weak_map = ObjectSpace::WeakMap.new
        key = Object.new
        weak_map[key] = :live
        doomed = ObjectSpace::WeakMap.new
        doomed[key] = 1

        # A working set large enough that the mark has real work left, and a couple of
        # steps spent on it, so what the global GC below interrupts is provably a mark in
        # flight rather than one that already finished on its own.
        working_set = retain_for_incremental_mark
        start_local_incremental_major
        Ractor.main << advance_incremental_mark
        doomed = nil
        receive_from
        after_global = GC.latest_gc_info(:state)
        alive = weak_map[key]
        GC.verify_internal_consistency
        GC.start(full_mark: false)
        again = start_local_incremental_major
        [after_global, alive, again, working_set.sum(&:size)]
      end

      assert_equal :marking, receive_from(child)
      GC.start
      child << :continue

      after_global, alive, again, retained = value_of(child)
      assert_equal :none, after_global
      assert_equal :live, alive
      assert_equal :marking, again
      assert_equal MARK_HEAP_ROUNDS * MARK_HEAP_OBJECTS_PER_ROUND, retained
    RUBY
  end

  def test_global_gc_clears_pending_major_request
    omit 'incremental marking gate lives in the default GC' unless GC.config[:implementation] == 'default'
    assert_separately(%W[-W0 -r#{RACTOR_GC_HELPER}], <<~'RUBY', timeout: 120)
      _blocker = Ractor.new { Ractor.receive }

      EnvUtil.without_gc { request_local_major_gc }
      assert_not_nil GC.latest_gc_info(:need_major_by)

      # gc_start_global clears every objspace's need_major_gc in its step 5, and nothing
      # in this test can put a flag back: the only writer of GPR_FLAG_MAJOR_BY_FORCE is
      # objspace_absorb, which needs a join or an orphaned zombie objspace to merge
      # (_blocker never terminates and no other Ractor is created), and the sweep's own
      # GPR_FLAG_MAJOR_BY_NOFREE is ruled out by the last_major_gc step 5 just set.
      GC.start
      assert_nil GC.latest_gc_info(:need_major_by)
      assert_equal :none, GC.latest_gc_info(:state)
      GC.verify_internal_consistency
    RUBY
  end

  def test_fork_absorbs_mid_mark_zombie
    omit 'incremental marking gate lives in the default GC' unless GC.config[:implementation] == 'default'
    omit 'fork is not supported' unless Process.respond_to?(:fork)
    assert_separately(%W[-W0 -r#{RACTOR_GC_HELPER}], <<~'RUBY', timeout: 120)
      r = Ractor.new do
        Ractor.main << start_local_incremental_major
        Ractor.receive
      end
      assert_equal :marking, receive_from(r)

      pid = fork_child do
        # Only main survives the fork, so rb_ractor_terminate_atfork has already retired
        # r and set its legacy value to nil (ractor_sync_terminate_atfork).  The join
        # must reach the absorb at once rather than wait for a thread that is not there;
        # checking the value pins that down, since an error raised before
        # rb_gc_objspace_absorb_into_current would leave the merge below untested.
        value = with_wait_bound('value of a Ractor that did not survive the fork') { r.value }
        raise "Ractor#value after fork returned #{value.inspect}, not nil" unless value.nil?
        GC.verify_internal_consistency
        # r's pages were merged carrying the mark bits of a mark that never finished, so
        # drive the merged heap with minors only: a major would re-derive those bits and
        # hide a stale one.  gc_start_body honours the config over the absorb's own
        # need_major_gc |= GPR_FLAG_MAJOR_BY_FORCE, which is what makes that possible.
        GC.config(rgengc_allow_full_mark: false)
        counts = [GC.stat(:count), GC.stat(:major_gc_count)]
        400_000.times { Object.new }
        raise "no collection ran after absorb" unless GC.stat(:count) > counts[0]
        raise "a major collection ran with full marks disabled" unless GC.stat(:major_gc_count) == counts[1]
        GC.verify_internal_consistency
      end
      assert_predicate wait_for_pid(pid), :success?
    RUBY
  end

  def test_first_ractor_new_settles_creator_mid_mark
    omit 'incremental marking gate lives in the default GC' unless GC.config[:implementation] == 'default'
    assert_separately(%W[-W0 -r#{RACTOR_GC_HELPER}], <<~'RUBY', timeout: 120)
      wait_until_single_ractor

      assert_equal :marking, start_local_incremental_major
      Ractor.new { Ractor.receive }
      assert_equal :none, GC.latest_gc_info(:state)
      assert_equal :marking, start_local_incremental_major
      GC.verify_internal_consistency
    RUBY
  end

  def test_ractor_join_absorbs_zombie_while_joiner_mid_mark
    omit 'incremental marking gate lives in the default GC' unless GC.config[:implementation] == 'default'
    assert_separately(%W[-W0 -r#{RACTOR_GC_HELPER}], <<~'RUBY', timeout: 120)
      zombie = Ractor.new { :done }

      assert_equal :marking, start_local_incremental_major
      # The join is the operation under test (it absorbs the zombie's objspace into a
      # mid-mark joiner), so it is bounded in place rather than through Ractor.select,
      # which would reach the value through that same path.
      assert_equal :done, with_wait_bound('zombie join') { zombie.value }
      assert_equal :none, GC.latest_gc_info(:state)
      GC.verify_internal_consistency
      assert_equal :marking, start_local_incremental_major
    RUBY
  end

  def test_incremental_major_with_zombie_objspace
    omit 'incremental marking gate lives in the default GC' unless GC.config[:implementation] == 'default'
    assert_separately(%W[-W0 -r#{RACTOR_GC_HELPER}], <<~'RUBY', timeout: 120)
      zombie = Ractor.new { 1000.times { Object.new } }
      with_wait_bound('zombie join') { zombie.join }
      wait_until_single_ractor

      assert_equal :marking, start_local_incremental_major
      assert_equal :none, finish_incremental_major
      GC.verify_internal_consistency
      assert_equal :marking, start_local_incremental_major
    RUBY
  end

  def test_concurrent_incremental_marks_with_shareable_exchange
    omit 'incremental marking gate lives in the default GC' unless GC.config[:implementation] == 'default'
    assert_separately(%W[-W0 -r#{RACTOR_GC_HELPER}], <<~'RUBY', timeout: 120)
      worker = Ractor.new do
        results = []
        3.times do
          entered = start_local_incremental_major
          Ractor.main << :ready
          inbound = receive_from
          Ractor.main << Ractor.make_shareable([inbound])
          count_before = GC.stat(:count)
          results << [entered, finish_incremental_major, GC.stat(:count) - count_before]
        end
        GC.verify_internal_consistency
        results
      end

      main_results = []
      3.times do
        entered = start_local_incremental_major
        assert_equal :ready, receive_from(worker)
        worker << Ractor.make_shareable([:payload])
        receive_from(worker)
        count_before = GC.stat(:count)
        main_results << [entered, finish_incremental_major, GC.stat(:count) - count_before]
      end

      (value_of(worker) + main_results).each do |entered, final, extra_cycles|
        assert_equal :marking, entered
        assert_equal :none, final
        # finish_incremental_major drives the cycle it was handed to :none and stops there.
        # A second cycle means the drain outran the handshake and the pair is no longer
        # exchanging shareables across two marks that overlap, which is the whole premise.
        assert_equal 0, extra_cycles, 'the drain started another cycle: the marks did not overlap'
      end
      GC.verify_internal_consistency
    RUBY
  end

  def test_writebarrier_foreign_objects_during_incremental_mark
    omit 'incremental marking gate lives in the default GC' unless GC.config[:implementation] == 'default'
    assert_separately(%W[-W0 -r-test-/gc/writebarrier -r#{RACTOR_GC_HELPER}], <<~'RUBY', timeout: 120)
      box = Bug::GC::WriteBarrier::Box.new

      Ractor.make_shareable(box)

      worker = Ractor.new(box) do |box|
        results = []
        2.times do
          entered = start_local_incremental_major
          Ractor.main << :ready
          inbound = receive_from

          retained = Array.new(200) { [] }
          200.times { |i| retained[i] << inbound }
          retained = nil

          # Local parent holding a foreign shareable child: re-greying it mid-mark must
          # re-traverse it without touching the foreign child's GC state.
          holder = [inbound]
          Bug::GC::WriteBarrier.remember(holder)

          mine = Object.new
          box.store(mine)
          mine_id = mine.object_id
          mine = nil
          # box is foreign to this Ractor, so this must be a no-op rather than a crash.
          Bug::GC::WriteBarrier.remember(box)

          Ractor.main << Ractor.make_shareable([:reply, mine_id])
          results << [entered, finish_incremental_major, box.child.object_id == mine_id, holder[0]]
        end
        GC.verify_internal_consistency
        results
      end

      main_retained = Array.new(200) { [] }
      2.times do
        entered = start_local_incremental_major
        assert_equal :ready, receive_from(worker)
        worker << Ractor.make_shareable([:payload])
        reply = receive_from(worker)
        200.times { |i| main_retained[i] << reply }
        # Local parents now hold a foreign shareable child; the barrier's multi-Ractor
        # bail-out leaves that edge to the shareable bits, so re-greying the parents
        # mid-mark must re-traverse them safely.
        Bug::GC::WriteBarrier.remember(main_retained)
        # reply is foreign to the main Ractor, so this must be a no-op.
        Bug::GC::WriteBarrier.remember(reply)
        assert_equal :marking, entered
        assert_equal :none, finish_incremental_major
        assert_equal :reply, reply.first
      end

      value_of(worker).each do |entered, final, child_kept, held|
        assert_equal :marking, entered
        assert_equal :none, final
        # mine was stored into a shareable box mid-mark from the objspace that owns it.
        # The barrier bails out on that edge, so nothing greys mine; it survives the
        # worker's mark only because the store set a shref bit that pinned_roots_mark
        # picks up in gc_marks_finish.
        assert child_kept, 'an unshareable stored into a shareable mid-mark was collected'
        assert_equal [:payload], held
      end
      GC.verify_internal_consistency
    RUBY
  end

  def test_make_shareable_match_data_regexp
    assert_ractor(<<~'RUBY')
      class SubRegexp < Regexp; end

      re = SubRegexp.new("f(o+)")
      re.instance_variable_set(:@tag, +"mutable")
      m = re.match("foobar")

      assert_equal false, Ractor.shareable?(re)
      assert_equal false, Ractor.shareable?(m)

      m_copy = Ractor.make_shareable(m, copy: true)
      assert_not_same m, m_copy
      assert_not_same re, m_copy.regexp
      assert_kind_of SubRegexp, m_copy.regexp
      assert_equal true, Ractor.shareable?(m_copy)
      assert_equal true, Ractor.shareable?(m_copy.regexp)
      assert_equal true, Ractor.shareable?(m_copy.regexp.instance_variable_get(:@tag))
      assert_equal false, Ractor.shareable?(re)
      assert_equal false, Ractor.shareable?(re.instance_variable_get(:@tag))

      re_copy = Ractor.make_shareable(re, copy: true)
      assert_not_same re, re_copy
      assert_kind_of SubRegexp, re_copy
      assert_equal true, Ractor.shareable?(re_copy)
      assert_equal "mutable", re_copy.instance_variable_get(:@tag)

      re_base_ivar = Regexp.allocate
      re_base_ivar.instance_variable_set(:@meta, [+"x"])
      re_base_ivar.send(:initialize, "a+", timeout: 1.5)
      re_base_ivar.freeze
      assert_equal true, re_base_ivar.frozen?
      assert_equal false, Ractor.shareable?(re_base_ivar)
      m_timeout = re_base_ivar.match("aaa")
      m_timeout_copy = Ractor.make_shareable(m_timeout, copy: true)
      assert_in_delta 1.5, m_timeout_copy.regexp.timeout, 0.001
      assert_equal true, Ractor.shareable?(m_timeout_copy.regexp)
      assert_equal ["x"], m_timeout_copy.regexp.instance_variable_get(:@meta)
      assert_equal false, Ractor.shareable?(re_base_ivar)

      Ractor.make_shareable(m)
      assert_equal true, Ractor.shareable?(m)
      assert_equal true, Ractor.shareable?(m.regexp)
      assert_equal true, Ractor.shareable?(re)
      assert_equal true, Ractor.shareable?(re.instance_variable_get(:@tag))

      val = Ractor.new(m, m_copy) do |shared_m, shared_copy|
        [shared_m[1], shared_m.regexp.instance_variable_get(:@tag), shared_copy[1]]
      end.value
      assert_equal ["oo", "mutable", "oo"], val

      sub_m = nil
      "hello".sub("el") { sub_m = $~ }
      sub_m.instance_variable_set(:@note, [+"sub"])
      sub_m_copy = Ractor.make_shareable(sub_m, copy: true)
      assert_equal false, Ractor.shareable?(sub_m)
      Ractor.make_shareable(sub_m)
      r_re, r_copy_re, r_copy_note = Ractor.new(sub_m, sub_m_copy) do |sm, smc|
        reg = sm.regexp
        creg = smc.regexp
        [reg, creg, smc.instance_variable_get(:@note)]
      end.value
      assert_equal(/el/, r_re)
      assert_equal(/el/, r_copy_re)
      assert_equal ["sub"], r_copy_note
      GC.verify_internal_consistency
    RUBY
  end

  def test_error_includes_ivar
    obj = Class.new do
      def initialize
        @unshareable = -> {}
      end
    end.new
    assert_unshareable(obj, detailed_message: /from @unshareable on an instance of #<Class:/)
  end

  def test_error_includes_array_index
    assert_unshareable([0, -> {}], detailed_message: /from Array element at index 1/)
  end

  def test_error_includes_hash_key_and_value
    assert_unshareable({ unshareable: -> {} }, detailed_message: /from Hash value at key :unshareable/)
  end

  def test_error_includes_hash_unshareable_key
    assert_unshareable({ -> {} => true }, detailed_message: /from Hash key \x23<Proc:0x[[:xdigit:]]+ #{Regexp.quote(__FILE__)}:#{__LINE__}/)
  end

  def test_shareable_p_does_not_call_inspect_on_hash_key
    no_inspect_key = Class.new { undef_method :inspect }.new.freeze
    refute Ractor.shareable?({ no_inspect_key => +"mutable" }.freeze)

    bad_inspect_key = Class.new do
      def inspect = raise "should not inspect"
    end.new.freeze
    refute Ractor.shareable?({ bad_inspect_key => +"mutable" }.freeze)
  end

  def test_error_chain_falls_back_when_hash_key_inspect_fails
    bad_key = Class.new do
      def inspect = raise "inspect boom"
    end.new.freeze
    e = assert_unshareable({ bad_key => Mutex.new }, exception: Ractor::Error)
    assert_match(/from Hash value at key \x23<\x23<Class:/, e.detailed_message)

    no_inspect_key = Class.new { undef_method :inspect }.new.freeze
    e2 = assert_unshareable({ no_inspect_key => Mutex.new }, exception: Ractor::Error)
    assert_match(/from Hash value at key \x23<\x23<Class:/, e2.detailed_message)

    e3 = assert_unshareable({ String => Mutex.new }, exception: Ractor::Error)
    assert_match(/from Hash value at key String$/, e3.detailed_message)
  end

  def test_error_chain_falls_back_when_proc_inspect_fails
    x = [+"mutable"].freeze
    pr = nil.instance_exec { -> { x } }
    def pr.inspect = raise "inspect boom"
    e = assert_unshareable([pr], /\Acannot make a shareable Proc because it can refer to an unshareable instance of /)
    assert_match(/from variable 'x' captured by \x23<Proc:/, e.detailed_message)

    pr2 = nil.instance_exec { y = 1; cb = -> { y }; y = 2; cb }
    def pr2.inspect = raise "inspect boom"
    e2 = assert_unshareable([pr2], /'y' may be reassigned/)
    assert_match(/\n  from \x23<Proc:/, e2.detailed_message)
  end

  def test_error_chain_escapes_nul_in_temporary_class_name
    klass = Class.new
    klass.set_temporary_name("a\0b")
    obj = klass.new
    obj.instance_variable_set(:@m, Mutex.new)
    e = assert_unshareable([obj], exception: Ractor::Error)
    assert_match(/from @m on an instance of a\\0b/, e.detailed_message)

    e2 = assert_unshareable({ klass.new.freeze => Mutex.new }, exception: Ractor::Error)
    assert_match(/from Hash value at key \x23<a\\0b:0x/, e2.detailed_message)

    e3 = assert_unshareable(klass.new.instance_exec { -> {} })
    assert_match(/from block's self \(an instance of a\\0b\)/, e3.detailed_message)
  end

  def test_error_chain_handles_internal_ivar_ids
    err = NameError.new("msg", :x, receiver: Mutex.new)
    e = assert_unshareable([err], exception: Ractor::Error)
    lines = e.detailed_message.lines[1..].map(&:chomp)
    assert_equal "  from an instance of NameError", lines[0]
    assert_equal "  from Array element at index 0", lines[1]
  end

  def test_error_includes_hash_default_proc
    h = Hash.new {}
    assert_unshareable(h, detailed_message: /from Hash default proc/)
  end

  # The message must name the unshareable default value, not the Hash we were
  # asked to make shareable (whose #inspect does not even show the default).
  def test_error_includes_hash_default_value
    h = Hash.new(Mutex.new)
    assert_unshareable(h, /\Acan not make shareable object for #<Thread::Mutex:/,
                       detailed_message: /from Hash default value/, exception: Ractor::Error)
  end

  # Traversal must stop at the first unshareable object: walking the remaining
  # siblings appends a second chain, reports the wrong object, and freezes
  # objects that were never reported.
  def test_error_chain_stops_at_first_failure
    a = [-> {}]
    b = [-> {}]
    e = assert_unshareable(Set.new([a, b]), /\AProc's self is not shareable/)
    assert_equal 1, e.detailed_message.scan("from Array element at index 0").size
    assert_equal 1, [a, b].count(&:frozen?)
  end

  S = Struct.new(:member)
  def test_error_includes_struct_member
    s = S.new(-> {})
    assert_unshareable(s, detailed_message: /from member :member on an instance of TestRactor::S \(a Struct\)/)
  end

  D = Data.define(:member)
  def test_error_includes_data_member
    d = D.new(-> {})
    e = assert_unshareable(d, detailed_message: /from member :member on an instance of TestRactor::D$/)
    refute_match(/\(a Struct\)/, e.detailed_message)
  end

  def test_error_includes_captured_outer_variable_chain
    pr = nil.instance_exec do
      x = [+"mutable"].freeze
      -> { x }
    end
    e = assert_unshareable([pr], /\Acannot make a shareable Proc because it can refer to an unshareable instance of /)
    refute_match(/\n  from /, e.message)
    lines = e.detailed_message.lines[1..].map(&:chomp)
    assert_equal "  from Array element at index 0", lines[0]
    assert_match(/\A  from variable 'x' captured by \x23<Proc:/, lines[1])
    assert_equal "  from Array element at index 0", lines[2]
  end

  def test_error_chain_does_not_repeat_cycle_through_captured_outer_variable
    app = Object.new
    cb = nil.instance_exec { -> { app } }
    app.instance_variable_set(:@cb, cb)

    e = assert_unshareable([app], /\Acannot make a shareable Proc because it can refer to an unshareable instance of /)
    lines = e.detailed_message.lines[1..].map(&:chomp)
    assert_equal 3, lines.size
    assert_match(/\A  from variable 'app' captured by \x23<Proc:/, lines[0])
    assert_equal "  from @cb on an instance of Object", lines[1]
    assert_equal "  from Array element at index 0", lines[2]
  end

  def test_error_includes_reassigned_outer_variable_proc_chain
    pr = nil.instance_exec do
      x = 1
      cb = -> { x }
      x = 2
      cb
    end
    e = assert_unshareable([pr], /'x' may be reassigned/)
    refute_match(/\n  from /, e.message)
    lines = e.detailed_message.lines[1..].map(&:chomp)
    assert_match(/\A  from \x23<Proc:/, lines[0])
    assert_equal "  from Array element at index 0", lines[1]
  end

  def test_shareable_proc_error_puts_chain_in_detailed_message_only
    self_arg = [+"mutable"].freeze
    e1 = assert_raise(Ractor::IsolationError) do
      Ractor.shareable_proc(self: self_arg) {}
    end
    refute_match(/\n  from /, e1.message)
    assert_match(/from Array element at index 0/, e1.detailed_message)

    captured = [+"mutable"].freeze
    e2 = assert_raise(Ractor::IsolationError) do
      Ractor.shareable_proc { captured }
    end
    refute_match(/\n  from /, e2.message)
    assert_match(/from Array element at index 0\n  from variable 'captured' captured by \x23<Proc:/, e2.detailed_message)
  end

  def test_error_includes_block_self
    pr = -> {}
    assert_unshareable(pr, detailed_message: /from block's self \(an instance of #{self.class.name}\)/)
  end

  def test_error_splices_block_self_chain
    pr = [+"mutable"].freeze.instance_exec { -> {} }
    e = assert_unshareable([pr])
    assert_equal ["  from Array element at index 0",
                  "  from block's self (an instance of Array)",
                  "  from Array element at index 0"],
                 e.detailed_message.lines[1..].map(&:chomp)
  end

  def test_error_includes_outer_variable_and_yield_proc_chains
    mutating = nil.instance_exec do
      x = 1
      -> { x = 2 }
    end
    e = assert_unshareable([mutating], /accesses outer variables \(x\)/)
    lines = e.detailed_message.lines[1..].map(&:chomp)
    assert_match(/\A  from \x23<Proc:/, lines[0])
    assert_equal "  from Array element at index 0", lines[1]

    yielding = Object.new.instance_eval do
      def make_yielding = nil.instance_exec { proc { yield } }
      make_yielding
    end
    e2 = assert_unshareable([yielding], /uses 'yield'/)
    lines2 = e2.detailed_message.lines[1..].map(&:chomp)
    assert_match(/\A  from \x23<Proc:/, lines2[0])
    assert_equal "  from Array element at index 0", lines2[1]
  end

  def test_error_includes_forwarded_arguments_chain
    holder = Object.new
    def holder.capture(...)
      nil.instance_exec { -> { call_target(...) } }
    end
    pr = holder.capture([+"mutable"].freeze)
    e = assert_unshareable([pr], /\Acannot make a shareable Proc because it can refer to an unshareable instance of /)
    lines = e.detailed_message.lines[1..].map(&:chomp)
    assert_equal "  from Array element at index 0", lines[0]
    assert_match(/\A  from variable '\.\.\.' captured by \x23<Proc:/, lines[1])
    assert_equal "  from Array element at index 0", lines[2]
  end

  class SelfRef
    def initialize
      @ivar = Hash.new { |h, k| h[k] = [] } # the default proc holds self
    end
  end

  # The proc's self is checked by a nested traversal, which walks the same
  # references the enclosing one did. Its chain must not be repeated.
  def test_error_chain_does_not_repeat_cycle_through_block_self
    e = assert_unshareable(SelfRef.new)
    assert_equal ["  from Hash default proc",
                  "  from @ivar on an instance of TestRactor::SelfRef"],
                 e.detailed_message.lines[1..].map(&:chomp)
  end

  class SelfHolder
    def initialize(other)
      @other = other
    end
  end

  # Same, but the proc's self is not itself on the enclosing path: the nested
  # traversal only loops back once it reaches @other.
  def test_error_chain_does_not_repeat_cycle_reached_from_block_self
    outer = Object.new
    holder = SelfHolder.new(outer).freeze
    outer.instance_variable_set(:@pr, holder.instance_eval { -> {} })

    e = assert_unshareable([outer])
    assert_equal ["  from @pr on an instance of Object",
                  "  from Array element at index 0"],
                 e.detailed_message.lines[1..].map(&:chomp)
  end

  def test_error_chain_elides_middle_of_long_chain
    e = assert_unshareable(nested_hash(100, Mutex.new), exception: Ractor::Error)
    expected = (0...9).map { |i| "  from Hash value at key :l#{i}" } +
               ["  ... 87 levels..."] +
               (96...100).map { |i| "  from Hash value at key :l#{i}" }
    assert_equal expected, e.detailed_message.lines[1..].map(&:chomp)
  end

  def test_error_chain_elides_only_past_threshold
    e = assert_unshareable(nested_hash(18, Mutex.new), exception: Ractor::Error)
    assert_equal (0...18).map { |i| "  from Hash value at key :l#{i}" },
                 e.detailed_message.lines[1..].map(&:chomp)

    e = assert_unshareable(nested_hash(19, Mutex.new), exception: Ractor::Error)
    expected = (0...9).map { |i| "  from Hash value at key :l#{i}" } +
               ["  ... 6 levels..."] +
               (15...19).map { |i| "  from Hash value at key :l#{i}" }
    assert_equal expected, e.detailed_message.lines[1..].map(&:chomp)
  end

  def test_error_chain_elides_across_captured_outer_variable
    x = nested_hash(10, +"mutable", freeze: true)
    obj = nil.instance_exec { -> { x } }
    10.times { obj = [obj] }

    e = assert_unshareable(obj, /\Acannot make a shareable Proc because it can refer to an unshareable instance of /)
    lines = e.detailed_message.lines[1..].map(&:chomp)
    assert_equal (0...9).map { |i| "  from Hash value at key :l#{i}" }, lines[0, 9]
    assert_equal "  ... 8 levels...", lines[9]
    assert_equal ["  from Array element at index 0"] * 4, lines[10..]

    x_short = nested_hash(5, +"mutable", freeze: true)
    obj_short = nil.instance_exec { -> { x_short } }
    15.times { obj_short = [obj_short] }
    e_short = assert_unshareable(obj_short, /\Acannot make a shareable Proc because it can refer to an unshareable instance of /)
    lines_short = e_short.detailed_message.lines[1..].map(&:chomp)
    assert_equal (0...5).map { |i| "  from Hash value at key :l#{i}" }, lines_short[0, 5]
    assert_match(/\A  from variable 'x_short' captured by \x23<Proc:/, lines_short[5])
    assert_equal ["  from Array element at index 0"] * 3, lines_short[6, 3]
    assert_equal "  ... 8 levels...", lines_short[9]
    assert_equal ["  from Array element at index 0"] * 4, lines_short[10..]

    x_deep = nested_hash(20, +"mutable", freeze: true)
    obj_deep = nil.instance_exec { -> { x_deep } }
    3.times { obj_deep = [obj_deep] }
    e_deep = assert_unshareable(obj_deep, /\Acannot make a shareable Proc because it can refer to an unshareable instance of /)
    lines_deep = e_deep.detailed_message.lines[1..].map(&:chomp)
    assert_equal (0...9).map { |i| "  from Hash value at key :l#{i}" }, lines_deep[0, 9]
    assert_equal "  ... 11 levels...", lines_deep[9]
    assert_match(/\A  from variable 'x_deep' captured by \x23<Proc:/, lines_deep[10])
    assert_equal ["  from Array element at index 0"] * 3, lines_deep[11..]
  end

  def test_error_chain_from_other_ractor_is_elided
    assert_ractor(<<~'RUBY')
      DEEP_UNSHAREABLE = 30.times.inject(+"mutable") { |obj, i| { "l#{i}": obj }.freeze }
      e = Ractor.new { DEEP_UNSHAREABLE rescue $! }.value
      assert_kind_of Ractor::IsolationError, e
      refute_match(/\n  from /, e.message)
      lines = e.detailed_message.lines[1..].map(&:chomp)
      assert_equal 14, lines.size
      assert_equal "  from Hash value at key :l0", lines[0]
      assert_equal "  ... 17 levels...", lines[9]
      assert_equal "  from Hash value at key :l29", lines[13]
    RUBY
  end

  def test_error_chain_with_mixed_encodings_in_same_ractor
    obj = Object.new
    obj.instance_variable_set("@\u3042".to_sym, Mutex.new)
    9.times { |i| obj = { i => obj } }
    outer = Object.new
    outer.instance_variable_set("@\xFF".b.to_sym, obj)

    e = assert_unshareable(outer, exception: Ractor::Error)
    message = e.detailed_message
    assert_predicate message, :valid_encoding?
    assert_include message, "from @\u3042 on an instance of Object"
    assert_include message, "from Hash value at key 8\n  from @"
    assert_equal 12, message.lines.size
  end

  def test_error_chain_with_mixed_encodings_in_buffered_tail
    assert_ractor(<<~'RUBY')
      build_mixed = -> do
        obj = Object.new
        obj.instance_variable_set("@\u3042".to_sym, +"mutable")
        obj.freeze
        9.times { |i| obj = { i => obj }.freeze }
        outer = Object.new
        outer.instance_variable_set("@\xFF".b.to_sym, obj)
        outer.freeze
      end

      MIXED = build_mixed.call
      e = Ractor.new { MIXED rescue $! }.value
      assert_kind_of Ractor::IsolationError, e
      assert_include(e.detailed_message, "from @\\u3042 on an instance of Object")
      assert_include(e.detailed_message, "from Hash value at key 8\n  from @\\xFF on an instance of Object")

      port = Ractor::Port.new
      r = Ractor.new(port) do |p|
        klass = Class.new
        obj = Object.new
        obj.instance_variable_set("@\u3042".to_sym, +"mutable")
        obj.freeze
        9.times { |i| obj = { i => obj }.freeze }
        outer = Object.new
        outer.instance_variable_set("@\xFF".b.to_sym, obj)
        klass.const_set(:MIXED, outer.freeze)
        p.send(klass)
        nil
      end
      klass = port.receive
      r.join
      e2 = assert_raise(Ractor::IsolationError) { klass::MIXED }
      assert_include(e2.detailed_message, "from @\\u3042 on an instance of Object")
      assert_include(e2.detailed_message, "from Hash value at key 8\n  from @\\xFF on an instance of Object")
    RUBY
  end

  def test_error_chain_escapes_mixed_encodings_across_ractors
    assert_ractor(<<~'RUBY')
      build_mixed = -> do
        obj = Object.new
        obj.instance_variable_set("@\u3042".to_sym, +"mutable")
        obj.freeze
        outer = Object.new
        outer.instance_variable_set("@\xFF".b.to_sym, obj)
        outer.freeze
      end

      MIXED = build_mixed.call
      e = Ractor.new { MIXED rescue $! }.value
      assert_kind_of Ractor::IsolationError, e
      assert_include(e.detailed_message, "from @\\u3042 on an instance of Object\n  from @\\xFF on an instance of Object")

      port = Ractor::Port.new
      r = Ractor.new(port) do |p|
        klass = Class.new
        obj = Object.new
        obj.instance_variable_set("@\u3042".to_sym, +"mutable")
        obj.freeze
        outer = Object.new
        outer.instance_variable_set("@\xFF".b.to_sym, obj)
        klass.const_set(:MIXED, outer.freeze)
        p.send(klass)
        nil
      end
      klass = port.receive
      r.join
      e2 = assert_raise(Ractor::IsolationError) { klass::MIXED }
      assert_include(e2.detailed_message, "from @\\u3042 on an instance of Object\n  from @\\xFF on an instance of Object")
    RUBY
  end

  def test_error_chain_from_live_ractor_never_calls_inspect
    assert_ractor(<<~'RUBY')
      $inspected = false
      key = Class.new { def inspect = ($inspected = true; "key") }.new.freeze
      LIVE_INSPECT = { key => [+"mutable"].freeze }.freeze

      e = Ractor.new { LIVE_INSPECT rescue $! }.value
      assert_kind_of Ractor::IsolationError, e
      assert_match(/from Hash value at key \x23<\x23<Class:/, e.detailed_message)
      refute $inspected
    RUBY
  end

  def test_error_wraps_freeze_error_with_reraisable_cause
    obj = Class.new { undef_method :freeze }.new
    e = assert_unshareable(obj, /raised calling \x23freeze/, exception: Ractor::Error)
    inner = assert_raise(NoMethodError) { raise e.cause }
    assert_same e.cause, inner
    assert_nil inner.cause
  end

  def test_error_wraps_freeze_error
    obj = Class.new do
      undef_method :freeze
    end.new
    e = assert_unshareable({ target: obj }, /raised calling \x23freeze/,
                           detailed_message: /from Hash value at key :target/, exception: Ractor::Error)
    assert_equal NoMethodError, e.cause.class
    assert_equal :freeze, e.cause.name

    non_freezing = Class.new do
      def freeze = self
    end.new
    assert_unshareable({ target: non_freezing }, /\x23freeze does not freeze object correctly/,
                       detailed_message: /from Hash value at key :target/, exception: Ractor::Error)
  end

  def test_ractor_error_detailed_message_options_and_nil_chain
    e = Ractor::Error.new("boom")
    assert_equal "boom (Ractor::Error)", e.detailed_message(highlight: false)
    assert_match(/boom/, e.detailed_message(highlight: true))
  end

  def test_error_for_module_instance_variable
    assert_ractor(<<~'RUBY')
      h = Hash.new {}.freeze
      mod = Module.new do
        attr_reader :unshareable
        @unshareable = h
      end
      mod.extend(mod)
      e = Ractor.new(mod) do |mod|
        mod.unshareable
      rescue
        $!
      end.value
      assert_kind_of Ractor::IsolationError, e
      refute_match(/from Hash default proc/, e.message)
      assert_match(/from Hash default proc/, e.detailed_message)
    RUBY
  end

  def test_error_for_class_variable
    assert_ractor(<<~'RUBY')
      module ModuleWithUnshareableClassVariable
        def self.unshareable = @@unshareable
        @@unshareable = Hash.new {}.freeze
      end
      e = Ractor.new do
        ModuleWithUnshareableClassVariable.unshareable
      rescue
        $!
      end.value
      assert_kind_of Ractor::IsolationError, e
      refute_match(/from Hash default proc/, e.message)
      assert_match(/from Hash default proc/, e.detailed_message)
    RUBY
  end

  def test_error_for_module_constant
    assert_ractor(<<~'RUBY')
      module ModuleWithUnshareableConstant
        UNSHAREABLE = Hash.new {}.freeze
      end

      e = Ractor.new do
        ModuleWithUnshareableConstant::UNSHAREABLE
      rescue
        $!
      end.value
      assert_kind_of(Ractor::IsolationError, e)
      refute_match(/from Hash default proc/, e.message)
      assert_match(/from Hash default proc/, e.detailed_message)
    RUBY
  end

  def test_error_for_autoload_constant
    assert_ractor(<<~'RUBY')
      require "tmpdir"
      Dir.mktmpdir do |dir|
        path = File.join(dir, "unshareable_auto.rb")
        File.write(path, "ModuleWithAutoload::UNSHAREABLE = { target: [+\"mutable\"].freeze }.freeze\n")
        module ModuleWithAutoload
        end
        ModuleWithAutoload.autoload(:UNSHAREABLE, path)
        e = Ractor.new do
          ModuleWithAutoload::UNSHAREABLE
        rescue
          $!
        end.value
        assert_kind_of(Ractor::IsolationError, e)
        refute_match(/from Array element/, e.message)
        assert_match(/from Array element at index 0\n  from Hash value at key :target/, e.detailed_message)
      end
    RUBY
  end

  def test_error_for_zombie_ractor_class_constant
    assert_ractor(<<~'RUBY')
      port = Ractor::Port.new
      r = Ractor.new(port) do |p|
        klass = Class.new
        bad_key = Class.new { def inspect = raise("boom") }.new.freeze
        klass.const_set(:UNSHAREABLE, { target: [+"mutable"].freeze }.freeze)
        klass.const_set(:BAD_INSPECT, { bad_key => [+"mutable"].freeze }.freeze)
        klass.const_set(:NUL_SYM, { :"a\0b" => [+"mutable"].freeze }.freeze)
        klass.const_set(:DEEP, 25.times.inject(+"mutable") { |obj, i| { "l#{i}": obj }.freeze })
        p.send(klass)
        nil
      end
      klass = port.receive
      r.join

      e = assert_raise(Ractor::IsolationError) { klass::UNSHAREABLE }
      refute_match(/from Array element/, e.message)
      assert_match(/from Array element at index 0\n  from Hash value at key :target/, e.detailed_message)

      e2 = assert_raise(Ractor::IsolationError) { klass::BAD_INSPECT }
      assert_match(/from Hash value at key \x23<\x23<Class:/, e2.detailed_message)

      e3 = assert_raise(Ractor::IsolationError) { klass::NUL_SYM }
      assert_match(/from Hash value at key :"a\\0b"/, e3.detailed_message)

      e4 = assert_raise(Ractor::IsolationError) { klass::DEEP }
      lines = e4.detailed_message.lines[1..].map(&:chomp)
      assert_equal 14, lines.size
      assert_equal "  ... 12 levels...", lines[9]
    RUBY
  end

  # C code may hold RSTRING_PTR of a frozen string, so making it shareable
  # must not give it a new buffer.  cstr_noembed and dup share the buffer
  # whatever the slot sizes are.
  def test_make_shareable_keeps_buffer_of_shared_string
    assert_ractor(<<~'RUBY', require: ['objspace', '-test-/string'])
      s = Bug::String.cstr_noembed("x" * 100).freeze
      t = +s
      assert_include ObjectSpace.dump(t), '"shared":true'
      Ractor.make_shareable(t)
      assert_include ObjectSpace.dump(t), '"shared":true'
      assert_predicate s, :frozen?
      assert Ractor.shareable?(s)
      assert_equal 100, Ractor.new(t) { it.size }.value
    RUBY
  end

  def test_shareable_p_keeps_buffer_of_shared_string
    assert_ractor(<<~'RUBY', require: ['objspace', '-test-/string'])
      t = (+Bug::String.cstr_noembed("x" * 100).freeze).freeze
      assert Ractor.shareable?(t)
      assert_include ObjectSpace.dump(t), '"shared":true'
    RUBY
  end

  # A frozen string with ivars is not used as a shared root: making the root
  # shareable would make the ivars reachable from other Ractors.
  def test_make_shareable_shared_string_of_string_with_ivars
    assert_ractor(<<~'RUBY', require: 'objspace')
      # 300: embedded but too long for the embedded copy of rb_str_dup (String#+@)
      [100, 300, 1000].each do |n|
        s = "x" * n
        s.instance_variable_set(:@a, [])
        s.freeze
        subs = [s[1..], s.dup, s.clone(freeze: false), +s]
        subs[1..2].each { it.remove_instance_variable(:@a) }
        subs.each do |t|
          Ractor.make_shareable(t)
          assert Ractor.shareable?(t)
        end
        GC.start
        assert_equal false, s.instance_variable_get(:@a).frozen?
        assert_equal false, Ractor.shareable?(s)
        expected = ["x" * (n - 1), "x" * n, "x" * n, "x" * n]
        assert_equal expected, subs
        assert_equal expected, Ractor.new(subs) { it.map(&:itself) }.value
      end
    RUBY
  end

  # An encoding index >= ENCODING_INLINE_MAX is kept in an Integer ivar,
  # which does not keep the string from being a shared root.
  def test_make_shareable_shared_string_with_ivar_encoding_index
    omit 'mmtk reads the encoding ivar on a GC thread when it moves the string' unless GC.config[:implementation] == 'default'
    assert_ractor(<<~'RUBY', require: ['objspace', '-test-/string'])
      enc = 130.times.map { Bug::String.rb_define_dummy_encoding("DUMMY-SHAREABLE-ROOT-#{it}") }.last
      s = Bug::String.cstr_noembed(("x" * 100).force_encoding(enc)).freeze
      t = +s
      Ractor.make_shareable(t)
      assert_include ObjectSpace.dump(t), '"shared":true'
      assert_equal enc, t.encoding
      assert Ractor.shareable?(s)

      # with an unshareable ivar too: the buffer goes to a hidden root
      [300, 1000].each do |n|
        s = ("x" * n).force_encoding(enc)
        s.instance_variable_set(:@a, [])
        s.freeze
        subs = [s.byteslice(1..), +s]
        subs.each { Ractor.make_shareable(it) }
        GC.start
        assert_equal [enc, enc], subs.map(&:encoding)
        assert_equal [n - 1, n], Ractor.new(subs) { it.map(&:bytesize) }.value
        assert_equal false, Ractor.shareable?(s)
      end
    RUBY
  end

  # RB_OBJ_SET_SHAREABLE without make_shareable's traversal marks the root too.
  def test_ractor_name_keeps_buffer_of_shared_string
    assert_ractor(<<~'RUBY', require: ['objspace', '-test-/string'])
      s = Bug::String.cstr_noembed("x" * 100).freeze
      t = (+s).freeze
      r = Ractor.new(name: t) { Ractor.current.name.size }
      assert_equal 100, r.value
      assert Ractor.shareable?(r.name)
      assert_include ObjectSpace.dump(r.name), '"shared":true'
      # "shareable" is object metadata of the default GC
      if GC.config[:implementation] == 'default'
        assert_include ObjectSpace.dump(s), '"shareable":true'
      end
    RUBY
  end

  private

  def assert_make_shareable(obj)
    refute Ractor.shareable?(obj), "object was already shareable"
    Ractor.make_shareable(obj)
    assert Ractor.shareable?(obj), "object didn't become shareable"
  end

  def assert_unshareable(obj, msg=//, detailed_message: nil, exception: Ractor::IsolationError)
    refute Ractor.shareable?(obj), "object is already shareable"
    e = assert_raise_with_message(exception, msg) do
      Ractor.make_shareable(obj)
    end
    refute_match(/\n  from /, e.message)
    assert_match(detailed_message, e.detailed_message) if detailed_message
    refute Ractor.shareable?(obj), "despite raising, object became shareable"
    e
  end

  def nested_hash(depth, leaf, freeze: false)
    depth.times.inject(leaf) do |obj, i|
      h = { "l#{i}": obj }
      freeze ? h.freeze : h
    end
  end
end
