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
    gdb_run('def go = "abc".upcase; Kernel.sleep(0); $stdout.puts("RESULT: " + go)',
            "set var #{var} = #{value}")
  end

  # Runs +script+, running the gdb commands +tampering+ when it calls sleep
  def gdb_run(script, *tampering, options: [])
    Tempfile.create(["cfguard", ".rb"]) do |f|
      f.write(script)
      f.close
      commands = [
        "set breakpoint pending on", "break rb_f_sleep", "run",
        *tampering, "delete", "continue",
      ]
      IO.popen([GDB, "-q", "-batch", *commands.flat_map {|c| ["-ex", c]},
                "--args", EnvUtil.rubybin, "--disable-gems", *options, f.path],
               err: [:child, :out], &:read)
    end
  end

  def assert_blocked(out)
    assert_include(out, "[cfguard] invalid indirect call target")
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

  # Integer#abs is written with Primitive, so its bytecode is
  # opt_invokebuiltin_delegate_leave with the address of an rb_builtin_function
  BUILTIN_SCRIPT = 'def go = -5.abs; Kernel.sleep(0); $stdout.puts("RESULT: #{go}")'
  BUILTIN_BODY = '((rb_method_entry_t *)rb_method_entry(rb_cInteger, rb_intern2("abs", 3)))->def->body.iseq.iseqptr->body'

  def test_builtin_function
    out = gdb_run(BUILTIN_SCRIPT,
                  "set var $bf = (struct rb_builtin_function *)#{BUILTIN_BODY}->iseq_encoded[1]",
                  "set var *(void **)$bf = (void *)&getpid")
    assert_blocked(out)
  end

  # A structure at an address which was never registered
  def test_forged_builtin_function
    out = gdb_run(BUILTIN_SCRIPT,
                  "set var $fake = (struct rb_builtin_function *)malloc(sizeof(struct rb_builtin_function))",
                  "set var *(void **)$fake = (void *)&getpid",
                  "set var *(int *)((char *)$fake + sizeof(void *)) = 0",
                  "set var *(VALUE *)(#{BUILTIN_BODY}->iseq_encoded + 1) = (VALUE)$fake")
    assert_blocked(out)
  end

  def test_jit_entry_outside_jit_code
    omit "YJIT is not supported" unless defined?(RubyVM::YJIT.enable)
    body = '((rb_method_entry_t *)rb_method_entry(rb_cObject, rb_intern2("target", 6)))->def->body.iseq.iseqptr->body'
    out = gdb_run('def target = 1; Kernel.sleep(0); $stdout.puts("RESULT: #{target}")',
                  "set var #{body}->jit_entry = (rb_jit_func_t)&getpid",
                  options: ["--yjit-call-threshold=100000"])
    assert_blocked(out)
  end

  # leave in YJIT code jumps to cfp->jit_return
  def test_jit_return_outside_jit_code
    omit "YJIT is not supported" unless defined?(RubyVM::YJIT.enable)
    script = <<~'RUBY'
      def g(x) = (Kernel.sleep(0) if x; 1)
      def f(x) = g(x) + 1
      100.times {f(false)}
      $stdout.puts "RESULT: #{f(true)}"
    RUBY
    # g's frame is below the frame of the sleep method it is calling
    out = gdb_run(script,
                  "set var (((rb_control_frame_t *)rb_current_ec_noinline()->cfp)[1]).jit_return = (void *)&getpid",
                  options: ["--yjit-call-threshold=2"])
    assert_blocked(out)
  end

  # Not covered: replacing the whole definition pointer with that of another
  # method calls that other method, consistently
  def test_replaced_definition_is_allowed
    other = '((rb_method_entry_t *)rb_method_entry(rb_cString, rb_intern2("capitalize", 10)))->def'
    method = '((rb_method_entry_t *)rb_method_entry(rb_cString, rb_intern2("upcase", 6)))->def'
    assert_include(tamper_var(method, other), "RESULT: Abc")
  end
end
