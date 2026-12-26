# frozen_string_literal: false
require 'test/unit'
require 'socket'

module Bug
  module Win32
    class TestSocketSelect < Test::Unit::TestCase
      def setup
        require '-test-/win32/socket_mode'
        @r, @w = Socket.pair(:INET, :STREAM)
      end

      def teardown
        @r&.close
        @w&.close
      end

      def test_wakes_on_data
        echo = Thread.new {@w.write(@w.readpartial(1)) while @w.wait_readable}
        times = 51.times.map do
          start = Process.clock_gettime(Process::CLOCK_MONOTONIC)
          @r.write("x")
          @r.wait_readable
          @r.readpartial(1)
          Process.clock_gettime(Process::CLOCK_MONOTONIC) - start
        end
        # a round trip takes 10ms or more when select sleeps between polls
        assert_operator(times.sort[25], :<, 0.005)
      ensure
        echo&.kill&.join
      end

      def test_blocking_after_select
        assert_nil(IO.select([@r], nil, nil, 0.05))
        assert_equal(false, Bug::Win32.nonblocking?(@r))

        th = Thread.new {IO.select([@r], nil, nil, 10)}
        sleep 0.05
        @w.write("x")
        assert_equal([[@r], [], []], th.value)
        @r.readpartial(1)
        assert_equal(false, Bug::Win32.nonblocking?(@r))
      end

      def test_nonblocking_after_select
        Bug::Win32.set_nonblocking(@r, true)
        assert_nil(IO.select([@r], nil, nil, 0.05))
        assert_equal(true, Bug::Win32.nonblocking?(@r))
      end

      def test_change_mode_during_select
        [true, false].each do |nonblock|
          Bug::Win32.set_nonblocking(@r, !nonblock)
          th = Thread.new {IO.select([@r], nil, nil, 0.3)}
          sleep 0.1
          assert_nothing_raised {Bug::Win32.set_nonblocking(@r, nonblock)}
          assert_nil(th.value)
          assert_equal(nonblock, Bug::Win32.nonblocking?(@r))
        end
      end

      def test_select_same_socket_in_threads
        ths = 2.times.map {Thread.new {IO.select([@r], nil, nil, 10)}}
        sleep 0.05
        @w.write("x")
        ths.each {|th| assert_equal([[@r], [], []], th.value)}
        @r.readpartial(1)
        assert_equal(false, Bug::Win32.nonblocking?(@r))
      end
    end
  end
end if /mswin|mingw/ =~ RUBY_PLATFORM
