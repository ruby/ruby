# frozen_string_literal: true
require 'test/unit'
require 'tmpdir'
require_relative 'scheduler'

class TestFiberBlockingOperation < Test::Unit::TestCase
  # Doesn't stop the operation if the fiber is interrupted.
  class AbandoningScheduler < Scheduler
    attr_reader :thread

    def blocking_operation_wait(operation)
      @thread = Thread.new {operation.call}
      @thread.join
    end
  end

  class RaisingScheduler < Scheduler
    attr_reader :operation

    def blocking_operation_wait(operation)
      @operation = operation
      raise "not executed"
    end
  end

  class DirectScheduler < Scheduler
    def blocking_operation_wait(operation)
      operation.call
    end
  end

  # Schedule the block, and interrupt it while its operation is executing.
  def interrupt_operation(&block)
    Thread.new do
      scheduler = AbandoningScheduler.new
      Fiber.set_scheduler(scheduler)

      fiber = Fiber.schedule(&block)
      # The thread stops when it releases the GVL to execute the operation:
      Thread.pass until scheduler.thread.stop?
      fiber.raise("interrupted") if fiber.alive?
    end.join
  end

  def test_interrupt_waits_for_operation
    size = 256 * 1024 * 1024
    source = IO::Buffer.new(size)
    source.clear(1)
    buffer = IO::Buffer.new(size)

    last = nil
    interrupt_operation do
      buffer.copy(source)
    rescue RuntimeError
    ensure
      last = buffer.get_value(:U8, size - 1)
      buffer.free
    end

    assert_equal 1, last
  ensure
    source&.free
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

      error = nil
      thread = Thread.new do
        interrupt_operation do
          # Blocks until the other end is opened:
          File.open(path, "r") {}
        rescue RuntimeError => error
        end
      end

      assert thread.join(EnvUtil.apply_timeout_scale(10)), "operation was not interrupted"
      assert_equal "interrupted", error&.message
    ensure
      thread&.kill
    end
  end

  def test_exception_before_operation_is_executed
    size = 2 * 1024 * 1024
    source = IO::Buffer.new(size)
    buffer = IO::Buffer.new(size)
    scheduler = RaisingScheduler.new

    error = nil
    Thread.new do
      Fiber.set_scheduler(scheduler)
      Fiber.schedule do
        buffer.copy(source)
      rescue RuntimeError => error
      end
    end.join

    assert_equal "not executed", error&.message
    # The operation can't be executed after the fiber has stopped waiting for it:
    assert_raise(RuntimeError) {scheduler.operation.call}
  ensure
    source&.free
    buffer&.free
  end

  def test_call_in_non_blocking_fiber
    size = 2 * 1024 * 1024
    source = IO::Buffer.new(size)
    source.clear(1)
    buffer = IO::Buffer.new(size)

    Thread.new do
      Fiber.set_scheduler(DirectScheduler.new)
      Fiber.schedule {buffer.copy(source)}
    end.join

    assert_equal 1, buffer.get_value(:U8, size - 1)
  ensure
    source&.free
    buffer&.free
  end

  # The operation waits for data which only another fiber on the same thread can
  # provide, so waiting for it without interrupting it would never finish.
  def assert_interrupt_copy_stream(nonblock)
    omit "blocking pipes can't be interrupted" if /mswin|mingw/ =~ RUBY_PLATFORM

    source, input = IO.pipe
    output, destination = IO.pipe
    source.nonblock = nonblock

    error = nil
    thread = Thread.new do
      interrupt_operation do
        IO.copy_stream(source, destination)
      rescue RuntimeError => error
      end
    end

    assert thread.join(EnvUtil.apply_timeout_scale(10)), "operation was not interrupted"
    assert_equal "interrupted", error&.message
  ensure
    # Allow the operation to finish, even if it was not interrupted:
    input&.close
    thread&.join
    [source, output, destination].each {|io| io&.close}
  end

  # Doesn't block, but never finishes:
  def test_interrupt_endless_copy_stream
    omit "/dev/zero is not available" unless File.chardev?("/dev/zero") && File.chardev?("/dev/null")

    assert_separately(["-r#{File.join(__dir__, "test_blocking_operation")}"], <<~RUBY, timeout: 20)
      # Open these first, so that copying is the only operation:
      source = File.open("/dev/zero", "rb")
      destination = File.open("/dev/null", "wb")
      error = nil
      TestFiberBlockingOperation.new(nil).interrupt_operation do
        IO.copy_stream(source, destination)
      rescue RuntimeError => error
      end
      assert_equal "interrupted", error&.message
    RUBY
  end

  def test_interrupt_copy_stream
    assert_interrupt_copy_stream(false)
  end

  def test_interrupt_copy_stream_nonblock
    assert_interrupt_copy_stream(true)
  end

  # The operation must not use the scheduler, as it is executed by another thread.
  def test_copy_stream_while_another_fiber_is_running
    source, input = IO.pipe
    output, destination = IO.pipe
    result = nil

    Thread.new do
      scheduler = AbandoningScheduler.new
      Fiber.set_scheduler(scheduler)

      Fiber.schedule {result = IO.copy_stream(source, destination)}
      Fiber.schedule do
        # Let the operation find that the source is empty:
        Thread.pass until scheduler.thread.stop?
        20.times {Thread.pass; Fiber.blocking {sleep 0.001}}
        input.write("hello")
        input.close
      end
    end.join

    assert_equal 5, result
    assert_equal "hello", output.readpartial(10)
  ensure
    [source, input, output, destination].each {|io| io&.close}
  end

  class QueueingScheduler < Scheduler
    attr_reader :operation

    def blocking_operation_wait(operation)
      @operation = operation
      @fiber.transfer
    end
  end

  # The operation is queued before the fork, but executed after it.
  def test_interrupt_waits_for_operation_after_fork
    omit "fork is not supported" unless Process.respond_to?(:fork)

    pid = fork do
      # Don't run the parent's at_exit handlers:
      status = 1
      size = 256 * 1024 * 1024
      source = IO::Buffer.new(size)
      source.clear(1)
      buffer = IO::Buffer.new(size)

      Thread.new do
        scheduler = QueueingScheduler.new
        Fiber.set_scheduler(scheduler)

        last = nil
        fiber = Fiber.schedule do
          buffer.copy(source)
        rescue RuntimeError
          last = buffer.get_value(:U8, size - 1)
        end

        child = Process.fork do
          thread = Thread.new {scheduler.operation.call}
          Thread.pass until thread.stop?
          fiber.raise("interrupted")
          exit!(last == 1 ? 0 : 2)
        end
        status = Process::Status.wait(child).exitstatus || 3
        exit!(status)
      end.join
    ensure
      exit!(status)
    end

    _, status = Process.wait2(pid)
    assert_equal 0, status.exitstatus
  end
end
