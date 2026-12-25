# frozen_string_literal: true
require 'test/unit'
require_relative 'scheduler'

class TestFiberMutex < Test::Unit::TestCase
  def test_mutex_synchronize
    mutex = Thread::Mutex.new

    thread = Thread.new do
      scheduler = Scheduler.new
      Fiber.set_scheduler scheduler

      Fiber.schedule do
        assert_not_predicate Fiber, :blocking?

        mutex.synchronize do
          assert_not_predicate Fiber, :blocking?
        end
      end
    end

    thread.join
  end

  def test_mutex_interleaved_locking
    mutex = Thread::Mutex.new

    thread = Thread.new do
      scheduler = Scheduler.new
      Fiber.set_scheduler scheduler

      Fiber.schedule do
        mutex.lock
        sleep 0.1
        mutex.unlock
      end

      Fiber.schedule do
        mutex.lock
        sleep 0.1
        mutex.unlock
      end

      scheduler.run
    end

    thread.join
  end

  def test_mutex_thread
    mutex = Thread::Mutex.new
    mutex.lock

    thread = Thread.new do
      scheduler = Scheduler.new
      Fiber.set_scheduler scheduler

      Fiber.schedule do
        mutex.lock
        sleep 0.1
        mutex.unlock
      end

      scheduler.run
    end

    sleep 0.1
    mutex.unlock

    thread.join
  end

  def test_mutex_fiber_raise
    mutex = Thread::Mutex.new
    ran = false

    main = Thread.new do
      mutex.lock

      thread = Thread.new do
        scheduler = Scheduler.new
        Fiber.set_scheduler scheduler

        f = Fiber.schedule do
          assert_raise_with_message(RuntimeError, "bye") do
            mutex.lock
          end

          ran = true
        end

        Fiber.schedule do
          f.raise "bye"
        end
      end

      thread.join
    end

    main.join # causes mutex to be released
    assert_equal false, mutex.locked?
    assert_equal true, ran
  end

  def test_mutex_unlock_wakeup_passed_on_after_fiber_raise
    bug22719 = '[Bug #22719]'
    mutex = Thread::Mutex.new
    result = []

    thread = Thread.new do
      Fiber.set_scheduler Scheduler.new

      f1 = nil
      Fiber.schedule do
        mutex.lock
        sleep 0.1
        # f1 is woken but raised before it runs
        mutex.unlock
        f1.raise "bye"
      end
      f1 = Fiber.schedule do
        mutex.lock
      rescue => e
        result << e.message
      end
      Fiber.schedule do
        mutex.synchronize { result << :f2 }
      end
    end

    assert_equal(thread, thread.join(5), bug22719)
    assert_equal(["bye", :f2], result)
  ensure
    thread&.kill&.join
  end

  def test_mutex_wakeup_passed_on_after_fiber_kill_errinfo
    bug22719 = '[Bug #22719]'
    scheduler_class = Class.new(Scheduler) do
      attr_reader :seen
      def initialize(*)
        super
        @seen = []
      end
      def unblock(blocker, fiber)
        @seen << $!
        super
      end
    end
    mutex = Thread::Mutex.new
    result = []
    scheduler = nil

    thread = Thread.new do
      Fiber.set_scheduler(scheduler = scheduler_class.new)

      f1 = nil
      Fiber.schedule do
        mutex.lock
        sleep 0.1
        mutex.unlock
        # f1 passes the wakeup on to f2 while it is being killed
        scheduler.seen.clear
        f1.kill
      end
      f1 = Fiber.schedule { mutex.lock }
      Fiber.schedule { mutex.synchronize { result << :f2 } }
    end

    assert_equal(thread, thread.join(5), bug22719)
    assert_equal([:f2], result)
    assert(scheduler.seen.all? { |e| e.nil? || Exception === e },
           "#{bug22719}: $! in unblock must be nil or an exception: #{scheduler.seen.inspect}")
  ensure
    thread&.kill&.join
  end

  def test_condition_variable
    mutex = Thread::Mutex.new
    condition = Thread::ConditionVariable.new

    signalled = 0
    pending = 0

    Thread.new do
      scheduler = Scheduler.new
      Fiber.set_scheduler scheduler

      Fiber.schedule do
        mutex.synchronize do
          3.times do
            condition.wait(mutex) while pending.zero?
            pending -= 1
            signalled += 1
          end
        end
      end

      Fiber.schedule do
        3.times do
          mutex.synchronize do
            pending += 1
            condition.signal
          end

          sleep 0.1
        end
      end

      scheduler.run
    end.join

    assert_equal 3, signalled
  end

  def test_queue
    queue = Thread::Queue.new
    processed = 0

    thread = Thread.new do
      scheduler = Scheduler.new
      Fiber.set_scheduler scheduler

      Fiber.schedule do
        3.times do |i|
          queue << i
          sleep 0.1
        end

        queue.close
      end

      Fiber.schedule do
        while item = queue.pop
          processed += 1
        end
      end

      scheduler.run
    end

    thread.join

    assert_equal 3, processed
  end

  def test_queue_pop_waits
    queue = Thread::Queue.new
    running = false

    thread = Thread.new do
      scheduler = Scheduler.new
      Fiber.set_scheduler scheduler

      result = nil
      Fiber.schedule do
        result = queue.pop
      end

      running = true
      scheduler.run
      result
    end

    Thread.pass until running
    sleep 0.1

    queue << :done
    assert_equal :done, thread.value
  end

  def test_mutex_deadlock
    error_pattern = /lock already owned by another fiber/

    assert_in_out_err %W[-I#{__dir__} -], <<-RUBY, ['in synchronize'], error_pattern, success: false
    require 'scheduler'
    mutex = Thread::Mutex.new

    thread = Thread.new do
      scheduler = Scheduler.new
      Fiber.set_scheduler scheduler

      Fiber.schedule do
        mutex.synchronize do
          puts 'in synchronize'
          scheduler.transfer
        end
      end

      mutex.lock
    end

    thread.join
    RUBY
  end

  def test_mutex_fiber_deadlock_no_scheduler
    thr = Thread.new do
      loop do
        sleep 1
      end
    end

    mutex = Mutex.new
    mutex.synchronize do
      error = assert_raise ThreadError do
        Fiber.new do
          mutex.lock
        end.resume
      end
      assert_include error.message, "deadlock; lock already owned by another fiber belonging to the same thread"
    end
  ensure
    thr&.kill&.join
  end
end
