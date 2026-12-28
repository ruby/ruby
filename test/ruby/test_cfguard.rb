# frozen_string_literal: true
require 'test/unit'
require 'rbconfig'
require 'tempfile'

# Overwrites a method's C function pointers from a debugger, as memory
# corruption would, and checks that the control flow guard stops the call.
class TestCFGuard < Test::Unit::TestCase
  GDB = ENV["PATH"].split(File::PATH_SEPARATOR).map {|d| File.join(d, "gdb")}.find {|f| File.executable?(f)}
  METHOD = '((rb_method_entry_t *)rb_method_entry(rb_cString, rb_intern2("upcase", 6)))->def->body.cfunc'

  def setup
    omit "not configured with --enable-cfguard" unless RbConfig::CONFIG["configure_args"].include?("--enable-cfguard")
    omit "gdb is required" unless GDB
  end

  def tamper(field, value)
    tamper_var("#{METHOD}.#{field}", value)
  end

  def tamper_var(var, value)
    Tempfile.create(["cfguard", ".rb"]) do |f|
      f.write('def go = "abc".upcase; Kernel.sleep(0); $stdout.puts("RESULT: " + go)')
      f.close
      commands = [
        "set breakpoint pending on", "break rb_f_sleep", "run",
        "set var #{var} = #{value}", "delete", "continue",
      ]
      IO.popen([GDB, "-q", "-batch", *commands.flat_map {|c| ["-ex", c]},
                "--args", EnvUtil.rubybin, "--disable-gems", f.path],
               err: [:child, :out], &:read)
    end
  end

  def assert_blocked(out)
    assert_include(out, "[cfguard] C method call does not match its definition")
    assert_include(out, "SIGABRT")
    assert_not_include(out, "RESULT:")
  end

  def test_unregistered_function
    assert_blocked(tamper("func", "(void *)&getpid"))
  end

  def test_middle_of_function
    assert_blocked(tamper("func", "(void *)((char *)&rb_str_upcase + 8)"))
  end

  def test_function_of_another_arity
    assert_blocked(tamper("func", "(void *)&rb_str_length"))
  end

  def test_unregistered_invoker
    assert_blocked(tamper("invoker", "(void *)&getpid"))
  end

  def test_function_of_same_arity
    assert_blocked(tamper("func", "(void *)&rb_str_capitalize"))
  end

  def test_argument_count
    assert_blocked(tamper("argc", "0"))
  end

  # Not covered: replacing the whole definition pointer with that of another
  # method calls that other method, consistently
  def test_replaced_definition_is_allowed
    other = '((rb_method_entry_t *)rb_method_entry(rb_cString, rb_intern2("capitalize", 10)))->def'
    method = '((rb_method_entry_t *)rb_method_entry(rb_cString, rb_intern2("upcase", 6)))->def'
    assert_include(tamper_var(method, other), "RESULT: Abc")
  end
end
