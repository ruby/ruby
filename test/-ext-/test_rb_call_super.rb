# frozen_string_literal: true
require 'test/unit'
require '-test-/rb_call_super_kw'

# Bug::RbCallSuperKw#m is written in C and calls rb_call_super_kw().
# These are for the is-a check on `self` when `super` lands in a method
# from a class, [Bug #22562].
class Test_RbCallSuper < Test::Unit::TestCase
  # #m with a block that does `super` with a different `self`
  module SwitchSelf
    attr_accessor(:block_self)

    def m = block_self.instance_exec { super() }
  end

  class NotArray
    include(SwitchSelf)
  end

  def test_landing_in_class_method
    array_sub = Class.new(Array) { alias_method(:m, :first) }
    receiver = Class.new(array_sub) { include(SwitchSelf, Bug::RbCallSuperKw) }.new.push(:elem)
    assert_equal([SwitchSelf, Bug::RbCallSuperKw, array_sub], receiver.class.ancestors[1, 3])
    assert_wrong_self_then_control(receiver)
  end

  def test_landing_in_refined_class_method
    array_sub = Class.new(Array) { alias_method(:m, :first) }
    # Not activated. Having it puts a wrapper around the method in the class.
    Module.new { refine(array_sub) { def m = :unused } }
    receiver = Class.new(array_sub) { include(SwitchSelf, Bug::RbCallSuperKw) }.new.push(:elem)
    assert_equal([SwitchSelf, Bug::RbCallSuperKw, array_sub], receiver.class.ancestors[1, 3])
    assert_wrong_self_then_control(receiver)
  end

  def test_landing_in_class_method_through_refined_module
    array_sub = Class.new(Array) { alias_method(:m, :first) }
    pass_through = Module.new
    # Not activated. Having it puts an entry in the module that passes
    # the call on to the next method.
    Module.new { refine(pass_through) { def m = :unused } }
    receiver = Class.new(array_sub) { include(SwitchSelf, Bug::RbCallSuperKw, pass_through) }.new.push(:elem)
    assert_equal([SwitchSelf, Bug::RbCallSuperKw, pass_through, array_sub], receiver.class.ancestors[1, 4])
    assert_wrong_self_then_control(receiver)
  end

  def test_self_switch_with_rb_block_call_then_rb_call_super_kw
    array_sub = Class.new(Array) { alias_method(:in_instance_exec, :first) }
    [
      Class.new(array_sub) { include(Bug::RbCallSuperKw) },
      # Also when the method doing `super` is from a class
      Class.new(array_sub) { define_method(:in_instance_exec, Bug::RbCallSuperKw.instance_method(:in_instance_exec)) },
    ].each do |klass|
      receiver = klass.new.push(:elem)
      assert_raise_with_message(TypeError, /wrong type to call super in this context: #{NotArray}/) do
        receiver.in_instance_exec(NotArray.new)
      end

      # Control: fine to `super` into Array#first with an instance of the class
      assert_equal(:other, receiver.in_instance_exec(klass.new.push(:other)))
    end
  end

  private

  def assert_wrong_self_then_control(receiver)
    # [Bug #22562]
    receiver.block_self = NotArray.new
    assert_raise_with_message(TypeError, /wrong type to call super in this context: #{NotArray}/) do
      receiver.m
    end

    # Control: fine to `super` into Array#first with an instance of the class
    receiver.block_self = receiver
    assert_equal(:elem, receiver.m)
  end
end
