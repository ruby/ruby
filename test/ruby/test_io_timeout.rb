# frozen_string_literal: false

require 'io/nonblock'
require 'socket'

class TestIOTimeout < Test::Unit::TestCase
  def with_pipe
    omit "UNIXSocket is not defined!" unless defined?(UNIXSocket)

    begin
      i, o = UNIXSocket.pair

      yield i, o
    ensure
      i.close
      o.close
    end
  end

  def test_timeout_attribute
    with_pipe do |i, o|
      assert_nil i.timeout

      i.timeout = 10
      assert_equal 10, i.timeout
      assert_nil o.timeout

      o.timeout = 20
      assert_equal 20, o.timeout
      assert_equal 10, i.timeout
    end
  end

  def test_timeout_read_exception
    with_pipe do |i, o|
      i.timeout = 0.0001

      assert_raise(IO::TimeoutError) {i.read}
    end
  end

  def test_timeout_read_preserves_buffered_data
    with_pipe do |i, o|
      data = "Hello" * 4_000
      o.write(data.byteslice(0, 1024))
      writer = Thread.new { o.write(data.byteslice(1024, data.bytesize - 1024)) }
      i.timeout = 0.1

      assert_raise(IO::TimeoutError) {i.read}
      i.timeout = 1
      assert_equal data, i.read(data.bytesize)
      writer.join
    end
  end

  def test_timeout_sized_read_preserves_partial_data
    with_pipe do |i, o|
      o.write("Hello")
      i.timeout = 0.0001

      assert_raise(IO::TimeoutError) {i.read(10)}
      assert_equal "Hello", i.read_nonblock(5)
    end
  end

  def test_timeout_read_preserves_existing_read_buffer
    with_pipe do |i, o|
      data = "Hello" * 3_276 + "Hell"
      o.write("header\n" + data.byteslice(0, 1024))
      writer = Thread.new { o.write(data.byteslice(1024, data.bytesize - 1024)) }
      assert_equal "header\n", i.gets
      i.timeout = 0.1

      assert_raise(IO::TimeoutError) {i.read(data.bytesize + 1)}
      i.timeout = 1
      assert_equal data, i.read(data.bytesize)
      writer.join
    end
  end

  def test_timeout_read_with_another_reader
    omit "a blocked read cannot be interrupted on Windows" if /mswin|mingw/ =~ RUBY_PLATFORM

    with_pipe do |i, o|
      data = "a" * 10_000
      o.write(data.byteslice(0, 1024))
      writer = Thread.new { o.write(data.byteslice(1024, data.bytesize - 1024)) }
      i.timeout = 10

      reader1 = Thread.new { i.read(data.bytesize + 1) }
      reader1.report_on_exception = false
      writer.join
      sleep 0.01 while i.wait_readable(0)
      Thread.pass until reader1.stop?

      reader2 = Thread.new { i.getc }
      Thread.pass until reader2.stop?

      reader1.raise(IO::TimeoutError)
      assert_raise(IO::TimeoutError) { reader1.value }

      o.write("b")
      assert_equal "b", reader2.value
    end
  end

  def test_timeout_read_with_blocked_writer
    with_pipe do |i, o|
      data = "Hello" * 3_276 + "Hell"
      o.write("header\n" + data.byteslice(0, 1024))
      assert_equal "header\n", i.gets

      filler = "x" * 65536
      nil until i.write_nonblock(filler, exception: false) == :wait_writable
      blocked = Thread.new { i.write(filler) }
      Thread.pass until blocked.stop?

      writer = Thread.new { o.write(data.byteslice(1024, data.bytesize - 1024)) }
      i.timeout = 0.1

      assert_raise(IO::TimeoutError) {i.read(data.bytesize + 1)}
      i.timeout = 1
      assert_equal data, i.read(data.bytesize)
      writer.join
    ensure
      if blocked
        blocked.kill
        o.read_nonblock(65536, exception: false) until blocked.join(0.01)
      end
    end
  end

  def test_timeout_gets_exception
    with_pipe do |i, o|
      i.timeout = 0.0001

      assert_raise(IO::TimeoutError) {i.gets}
    end
  end

  def test_timeout_readpartial_exception
    with_pipe do |i, o|
      i.timeout = 0.0001

      assert_raise(IO::TimeoutError) {i.readpartial(10)}
    end
  end

  def test_timeout_sysread_exception
    with_pipe do |i, o|
      i.timeout = 0.0001

      assert_raise(IO::TimeoutError) {i.sysread(10)}
    end
  end

  def test_timeout_puts
    with_pipe do |i, o|
      i.timeout = 0.0001
      o.puts("Hello World")
      o.close

      assert_equal "Hello World", i.gets.chomp
    end
  end
end
