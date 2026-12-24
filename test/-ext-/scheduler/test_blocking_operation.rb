# frozen_string_literal: true
require 'test/unit'
require 'tmpdir'

class TestSchedulerNativeBlockingOperation < Test::Unit::TestCase
  # Executes operations without the GVL, but doesn't wait for them.
  SCHEDULER = <<~RUBY
    require '-test-/scheduler'

    class AbandoningScheduler < Scheduler
      def blocking_operation_wait(operation)
        thread = Thread.new {Bug::Scheduler.execute_operation(operation)}
        Thread.pass until thread.stop?
        raise "abandoned"
      end
    end
  RUBY

  def assert_scheduler(source, *arguments, **options)
    assert_separately(["-I#{File.expand_path('../../fiber', __dir__)}", "-rscheduler", *arguments], SCHEDULER + source, **options)
  end

  # The thread may finish the operation while it is being interrupted.
  def test_interrupt_while_operation_finishes
    assert_scheduler(<<~RUBY, timeout: 60)
      Thread.new do
        Fiber.set_scheduler(AbandoningScheduler.new)
        3000.times do |i|
          Fiber.schedule {File.stat(__dir__ || ".") rescue nil}
          GC.start if i % 500 == 0
        end
      end.join
    RUBY
  end

  def test_interrupt_unblocks_operation
    omit "mkfifo is not supported" unless File.respond_to?(:mkfifo)

    Dir.mktmpdir do |directory|
      path = File.join(directory, "fifo")
      begin
        File.mkfifo(path)
      rescue NotImplementedError
        omit "mkfifo is not supported"
      end

      assert_scheduler(<<~RUBY, timeout: 30)
        error = nil
        Thread.new do
          Fiber.set_scheduler(AbandoningScheduler.new)
          Fiber.schedule do
            # Blocks until the other end is opened:
            File.open(#{path.dump}, "r") {}
          rescue RuntimeError => error
          end
        end.join
        assert_equal "abandoned", error&.message
      RUBY
    end
  end

  # The operation must not use the scheduler of the thread waiting for it.
  def test_interrupt_copy_stream
    assert_scheduler(<<~RUBY, timeout: 30)
      source, _input = IO.pipe
      _output, destination = IO.pipe
      error = nil
      Thread.new do
        Fiber.set_scheduler(AbandoningScheduler.new)
        Fiber.schedule do
          IO.copy_stream(source, destination)
        rescue RuntimeError => error
        end
      end.join
      assert_equal "abandoned", error&.message
    RUBY
  end
end
