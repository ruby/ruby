# frozen_string_literal: true
require 'test/unit'
require 'rbconfig'
require 'tempfile'

# AArch64 Branch Target Identification: an indirect branch to anything but a
# landing pad faults.
class TestBTI < Test::Unit::TestCase
  GDB = ENV["PATH"].split(File::PATH_SEPARATOR).map {|d| File.join(d, "gdb")}.find {|f| File.executable?(f)}

  def setup
    omit "AArch64 Linux only" unless RUBY_PLATFORM.match?(/aarch64.*linux/)
    omit "the CPU lacks BTI" unless File.read("/proc/cpuinfo").match?(/^Features.*\bbti\b/)
    omit "built without BTI" unless RbConfig::CONFIG["hardenflags"].include?("-mbranch-protection=standard")
  end

  # The kernel marks mappings which enforce BTI with "bt"
  def test_jit_code_is_guarded
    jits = [:YJIT, :ZJIT].select {|jit| RubyVM.const_defined?(jit)}
    omit "no JIT" if jits.empty?
    jits.each do |jit|
      name = jit.to_s.downcase
      assert_separately(["--#{name}", "--#{name}-call-threshold=2"], <<~'RUBY')
        def f(x) = x + 1
        100.times {f(_1)}
        maps = File.read("/proc/self/smaps").split(/^(?=\h+-\h+ )/)
        code = maps.grep(/\A\S+ r-x.*rb_jit_reserve_addr_space/)
        omit "cannot find the JIT mappings" if code.empty?
        code.each {|m| assert_include(m[/^VmFlags:.*/].split, "bt")}
      RUBY
    end
  end

  # A JIT return address just past its landing pad
  def test_corrupted_jit_return
    omit "no YJIT" unless defined?(RubyVM::YJIT)
    out = run_gdb(<<~'RUBY', "(((rb_control_frame_t *)rb_current_ec_noinline()->cfp)[1]).jit_return", 4, "--yjit", "--yjit-call-threshold=2")
      def g(x) = (Kernel.sleep(0) if x; 1)
      def f(x) = g(x) + 1
      100.times {f(false)}
      $stdout.puts "RESULT: #{f(true)}"
    RUBY
    assert_include(out, "SIGILL")
    assert_not_include(out, "RESULT:")
  end

  # A C function pointer which the control flow guard does not cover
  def test_corrupted_c_function_pointer
    # BTI is off for the whole binary if any object in it lacks it
    omit "the ruby binary is not guarded" unless guarded_binary?
    out = run_gdb(<<~'RUBY', "end_procs->func", "(void *)((char *)&rb_str_upcase + 8)")
      at_exit {}
      Kernel.sleep(0)
    RUBY
    assert_include(out, "SIGILL")
  end

  private

  def guarded_binary?
    exe = File.realpath("/proc/self/exe")
    File.read("/proc/self/smaps").split(/^(?=\h+-\h+ )/).any? do |m|
      m.lines[0].include?(exe) && m.lines[0].include?(" r-x") && m[/^VmFlags:.*/].split.include?("bt")
    end
  end

  # Runs +script+ and adds or assigns +value+ to +var+ when it calls sleep
  def run_gdb(script, var, value, *ruby_opts)
    omit "gdb is required" unless GDB
    assign = value.is_a?(Integer) ? "#{var} = (char *)#{var} + #{value}" : "#{var} = #{value}"
    Tempfile.create(["bti", ".rb"]) do |f|
      f.write(script)
      f.close
      commands = ["set breakpoint pending on", "break rb_f_sleep", "run", "set var #{assign}", "delete", "continue"]
      IO.popen([GDB, "-q", "-batch", *commands.flat_map {|c| ["-ex", c]},
                "--args", EnvUtil.rubybin, "--disable-gems", *ruby_opts, f.path],
               err: [:child, :out], &:read)
    end
  end
end
