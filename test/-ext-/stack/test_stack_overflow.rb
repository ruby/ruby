# frozen_string_literal: true
require 'test/unit'

class Test_StackOverflow < Test::Unit::TestCase
  def setup
    omit "Stack overflow tests are not supported on this platform: #{RUBY_PLATFORM.inspect}" unless RUBY_PLATFORM =~ /x86_64-linux|aarch64-linux|darwin/

    require '-test-/stack'

    omit "Stack overflow tests are not supported with ASAN" if Thread.asan?
  end

  def test_overflow
    assert_separately([], <<~RUBY)
      # GC may try to scan the top of the stack and cause a SEGV.
      GC.disable
      require '-test-/stack'

      assert_raise(SystemStackError) do
        Thread.stack_overflow
      end
    RUBY
  end

  # Only on the main thread: below a thread or fiber stack there can be other
  # mapped memory, which a large frame could skip into without faulting.
  def test_overflow_with_large_frames
    assert_separately([], <<~RUBY)
      # GC may try to scan the top of the stack and cause a SEGV.
      GC.disable
      require '-test-/stack'

      assert_raise(SystemStackError) do
        Thread.stack_overflow_with_large_frames
      end
    RUBY
  end

  def test_thread_stack_overflow
    assert_separately([], <<~RUBY)
      require '-test-/stack'
      GC.disable

      thread = Thread.new do
        Thread.current.report_on_exception = false
        Thread.stack_overflow
      end

      assert_raise(SystemStackError) do
        thread.join
      end
    RUBY
  end

  def test_fiber_stack_overflow
    assert_separately([], <<~RUBY)
      require '-test-/stack'
      GC.disable

      fiber = Fiber.new do
        Thread.stack_overflow
      end

      assert_raise(SystemStackError) do
        fiber.resume
      end
    RUBY
  end
end
