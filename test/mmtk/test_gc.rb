# frozen_string_literal: true

require_relative "helper"

module MMTk
  class TestGC < TestCase
    def test_start_from_ractors_while_disabled
      assert_separately([], <<~RUBY)
        Warning[:experimental] = false

        GC.disable
        ractors = 4.times.map do
          Ractor.new do
            10.times { GC.start }
          end
        end
        ractors.each(&:join)

        assert_equal(true, GC.enable)
      RUBY
    end

    def test_deferred_free_with_finalizers
      assert_separately([], <<~'RUBY', timeout: 60)
        FINALIZER = proc {}

        def allocate_garbage
          Array.new(20_000) { ObjectSpace.define_finalizer(Object.new, FINALIZER) }
          Array.new(200) { File.open(IO::NULL) }
          nil
        end

        # The lowest free file descriptor grows if closing dead IOs is skipped
        first = File.open(IO::NULL, &:fileno)
        100.times do
          Fiber.new { allocate_garbage }.resume
          GC.start
        end
        5.times { GC.start }

        ios = Array.new(50) { File.open(IO::NULL) }
        assert_operator(ios.last.fileno, :<, first + 100)
      RUBY
    end
  end
end
