# frozen_string_literal: false
require 'test/unit'
require "-test-/typeddata"

class Test_TypedData < Test::Unit::TestCase
  def test_wrong_argtype
    assert_raise_with_message(TypeError, "wrong argument type false (expected typed_data)") {Bug::TypedData.check(false)}

    assert_raise_with_message(TypeError, "wrong argument type true (expected typed_data)") {Bug::TypedData.check(true)}

    assert_raise_with_message(TypeError, "wrong argument type Symbol (expected typed_data)") {Bug::TypedData.check(:e)}

    assert_raise_with_message(TypeError, "wrong argument type Integer (expected typed_data)") {Bug::TypedData.check(0)}

    assert_raise_with_message(TypeError, "wrong argument type String (expected typed_data)") {Bug::TypedData.check("a")}

    obj = eval("class C\u{1f5ff}; self; end").new
    assert_raise_with_message(TypeError, /C\u{1f5ff}/) {Bug::TypedData.check(obj)}
  end

  def test_deferred_free
    assert_ruby_status([], "#{<<-"begin;"}\n#{<<-"end;"}")
    require "-test-/typeddata"
    begin;
      n = 1 << 20
      Bug::TypedData.make(n)
    end;
  end

  def test_dynamic_data_type_free
    assert_ruby_status([], "#{<<-"begin;"}\n#{<<-"end;"}")
    require "-test-/typeddata"
    begin;
      100.times { Bug::TypedData.dynamic_type }
      GC.start
    end;
  end

  def test_dup_with_ivars_set_by_allocator
    assert_separately([], "#{<<~"begin;"}\n#{<<~'end;'}")
    require "-test-/typeddata"
    begin;
      obj = Bug::TypedDataWithAllocIvar.new
      obj.instance_variable_set(:@alloc, 1)
      obj.instance_variable_set(:@other, 2)

      copy = obj.dup
      assert_equal([:@alloc, :@other], copy.instance_variables)
      assert_equal(1, copy.instance_variable_get(:@alloc))
      assert_equal(2, copy.instance_variable_get(:@other))

      obj.object_id
      assert_equal([:@alloc, :@other], obj.dup.instance_variables)
      assert_equal([:@alloc, :@other], obj.clone.instance_variables)
      assert_equal(1, obj.clone.instance_variable_get(:@alloc))
      GC.start
    end;
  end
end
