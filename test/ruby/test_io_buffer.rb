# frozen_string_literal: false

require 'tempfile'
require 'rbconfig/sizeof'
require 'io/nonblock'
require '-test-/io_buffer'
require "-test-/memory_view"

class TestIOBuffer < Test::Unit::TestCase
  def assert_negative(value)
    assert(value < 0, "Expected #{value} to be negative!")
  end

  def assert_positive(value)
    assert(value > 0, "Expected #{value} to be positive!")
  end

  def test_version
    assert_equal 4, IO::Buffer::VERSION
  end

  def test_no_experimental_warning
    assert_in_out_err(["-W:experimental"], "IO::Buffer.new(1); IO::Buffer.for('test')", [], [])
  end

  def test_buffer_and_slice_share_view_interface
    buffer = IO::Buffer.new(8)
    buffer.set_string("abcdefgh")
    slice = buffer.slice(1, 4)
    assert_instance_of IO::Buffer::Storage, buffer
    assert_instance_of IO::Buffer::Slice, slice
    assert_kind_of IO::Buffer, buffer
    assert_kind_of IO::Buffer, slice
    assert_same IO::Buffer, IO::Buffer::Storage.superclass
    assert_same IO::Buffer, IO::Buffer::Slice.superclass
    refute IO::Buffer.const_defined?(:View, false)
    assert_raise(TypeError) {IO::Buffer.allocate}

    [:internal?, :external?, :mapped?, :shared?, :private?, :free, :transfer].each do |method|
      assert_respond_to buffer, method
      refute_respond_to slice, method
    end
    [:locked?, :locked, :valid?, :null?, :empty?, :readonly?, :size, :source].each do |method|
      assert_respond_to buffer, method
      assert_respond_to slice, method
    end
    assert_equal true, Bug::IOBuffer.buffer?(buffer)
    assert_equal true, Bug::IOBuffer.buffer?(slice)
    assert_equal false, Bug::IOBuffer.buffer?("abcd")
    assert_equal 0, Bug::IOBuffer.get_bytes_flags(slice)
  ensure
    buffer&.free
  end

  def test_storage_factories_and_subclasses
    [IO::Buffer, IO::Buffer::Storage].each do |factory|
      storage = factory.new(8)
      assert_instance_of IO::Buffer::Storage, storage
      assert_nil storage.source
      storage.free

      storage = factory.for("data")
      assert_instance_of IO::Buffer::Storage, storage
      assert_equal "data", storage.get_string
      storage.free

      factory.for(+"data") {|buffer| assert_instance_of IO::Buffer::Storage, buffer}
      result = factory.string(4) do |buffer|
        assert_instance_of IO::Buffer::Storage, buffer
        buffer.set_string("test")
      end
      assert_equal "test", result

      File.open(__FILE__) do |file|
        storage = factory.map(file, nil, 0, IO::Buffer::READONLY)
        assert_instance_of IO::Buffer::Storage, storage
        assert_predicate storage, :mapped?
        storage.free
      end
    end

    subclass = Class.new(IO::Buffer::Storage) do
      attr_reader :tag
      def initialize(size, tag:)
        super(size)
        @tag = tag
        yield self if block_given?
      end
    end
    storage = subclass.new(4, tag: :test) {|buffer| buffer.set_string("data")}
    assert_instance_of subclass, storage
    assert_equal :test, storage.tag
    assert_equal "data", storage.get_string

    slice_class = Class.new(IO::Buffer::Slice)
    slice = slice_class.new(storage, 1, 2)
    assert_instance_of slice_class, slice
    assert_equal "at", slice.get_string
    [:for, :map, :string].each {|method| refute_respond_to slice_class, method}
  ensure
    storage&.free
  end

  def test_storage_subclass_factories_preserve_receiver_class
    subclass = Class.new(IO::Buffer::Storage)
    storage = subclass.for("data")
    assert_instance_of subclass, storage
    assert_equal "data", storage.get_string
    storage.free

    subclass.for(+"data") {|buffer| assert_instance_of subclass, buffer}
    result = subclass.string(4) do |buffer|
      assert_instance_of subclass, buffer
      buffer.set_string("test")
    end
    assert_equal "test", result

    File.open(__FILE__) do |file|
      storage = subclass.map(file, nil, 0, IO::Buffer::READONLY)
      assert_instance_of subclass, storage
      assert_predicate storage, :mapped?
      assert_predicate storage, :readonly?
      assert_equal File.binread(__FILE__, 16), storage.get_string(0, 16)
    end
  ensure
    storage&.free
  end

  def test_slice_dup_and_clone_copy_the_view
    buffer = IO::Buffer.new(8)
    buffer.set_string("abcdefgh")
    slice = buffer.slice(1, 4)
    duplicate = slice.dup
    assert_instance_of IO::Buffer::Slice, duplicate
    assert_same buffer, duplicate.source
    duplicate.advance(1)
    assert_equal "cde", duplicate.get_string
    assert_equal "bcde", slice.get_string
    duplicate.set_string("XYZ")
    assert_equal "abXYZfgh", buffer.get_string
    assert_equal "bXYZ", slice.get_string
    slice.freeze
    assert_predicate slice.clone, :frozen?
    refute_predicate slice.clone(freeze: false), :frozen?
  ensure
    buffer&.free
  end

  def test_slice_c_lifecycle_rejects_allocation_operations
    buffer = IO::Buffer.new(8)
    buffer.set_string("abcdefgh")
    slice = buffer.slice(1, 4)
    slice.locked do
      assert_raise(IO::Buffer::AccessError) {Bug::IOBuffer.free(slice)}
      assert_raise(IO::Buffer::AccessError) {Bug::IOBuffer.transfer(slice)}
      assert_raise(IO::Buffer::AccessError) {Bug::IOBuffer.free_locked(slice)}
      assert_predicate buffer, :locked?
      assert_equal "bcde", slice.get_string
    end
    refute_predicate buffer, :locked?
    assert_same buffer, buffer.free
    assert_same buffer, buffer.free
  ensure
    buffer&.free
  end

  def test_uninitialized_slice_cannot_allocate_storage
    slice = IO::Buffer::Slice.allocate
    assert_nil slice.source
    refute_predicate slice, :valid?
    refute_predicate slice, :locked?
    assert_raise(IO::Buffer::InvalidatedError) {slice.resize(8)}
    assert_raise(IO::Buffer::InvalidatedError) {slice.locked {flunk}}
    assert_raise(IO::Buffer::AccessError) {Bug::IOBuffer.free(slice)}
    buffer = IO::Buffer.new(4)
    buffer.set_string("test")
    slice.send(:initialize, buffer, 1, 2)
    assert_equal "es", slice.get_string
    slice.locked do
      assert_raise(RuntimeError) {slice.send(:initialize, buffer, 0, 4)}
    end
    assert_equal "es", slice.get_string
  ensure
    buffer&.free
  end

  def test_initialization_respects_allocation_lock
    buffer = IO::Buffer.new(4)
    buffer.set_string("test")
    source = IO::Buffer.new(4)
    source.set_string("copy")
    slice = buffer.slice
    slice.locked do
      assert_raise(IO::Buffer::LockedError) {buffer.send(:initialize, 8)}
      assert_raise(IO::Buffer::LockedError) {buffer.send(:initialize_copy, source)}
      assert_predicate buffer, :locked?
      assert_equal "test", slice.get_string
    end
    assert_same buffer, buffer.send(:initialize_copy, buffer)
    buffer.send(:initialize, 4)
    assert_equal "\0" * 4, buffer.get_string
  ensure
    source&.free
    buffer&.free
  end

  def test_internal_coercion_accepts_slices
    buffer = IO::Buffer.new(8)
    buffer.set_string("abcdefgh")
    slice = buffer.slice(1, 4)
    assert_equal "bcde", Bug::IOBuffer.for_reading_get_string(slice)
    assert_equal true, Bug::IOBuffer.for_reading_locked?(slice)
    Bug::IOBuffer.for_writing_set_string(slice, "TEST")
    assert_equal "aTESTfgh", buffer.get_string
    refute_predicate buffer, :locked?
  ensure
    buffer&.free
  end

  def test_flags
    assert_equal 1, IO::Buffer::EXTERNAL
    assert_equal 2, IO::Buffer::INTERNAL
    assert_equal 4, IO::Buffer::MAPPED

    assert_equal 64, IO::Buffer::PRIVATE

    assert_equal 128, IO::Buffer::READONLY
  end

  def test_map_alignment
    assert_kind_of Integer, IO::Buffer::MAP_ALIGNMENT
    assert_positive IO::Buffer::MAP_ALIGNMENT
  end

  def test_internal_for_reading_with_string
    string = "hello"

    assert_equal "hello", Bug::IOBuffer.for_reading_get_string(string)
    assert_equal true, Bug::IOBuffer.for_reading_readonly?(string)
    assert_equal true, Bug::IOBuffer.for_reading_locked?(string)
  end

  def test_internal_for_reading_with_io_buffer
    buffer = IO::Buffer.for("hello")

    assert_equal buffer.object_id, Bug::IOBuffer.for_reading_object_id(buffer)
    assert_equal true, Bug::IOBuffer.for_reading_locked?(buffer)
    refute_predicate buffer, :locked?
  end

  def test_internal_for_writing_with_string
    string = "hello"

    Bug::IOBuffer.for_writing_set_string(string, "world")

    assert_equal "world", string
    assert_equal false, Bug::IOBuffer.for_writing_readonly?(string)
    assert_equal true, Bug::IOBuffer.for_writing_locked?(string)
  end

  def test_internal_for_writing_with_io_buffer
    buffer = IO::Buffer.new(5)

    assert_equal true, Bug::IOBuffer.for_writing_locked?(buffer)
    refute_predicate buffer, :locked?
  end

  def test_internal_for_writing_rejects_readonly_buffer
    buffer = IO::Buffer.for("hello")

    assert_raise(ArgumentError) do
      Bug::IOBuffer.for_writing_set_string(buffer, "world")
    end
  end

  def test_internal_for_writing_unlocks_after_callback_exception
    string = "hello"

    assert_raise(RuntimeError) do
      Bug::IOBuffer.for_writing_modify_string(string)
    end

    string << "!"
    assert_equal "hello!", string
  end

  def test_internal_for_reading_unlocks_after_callback_exception
    string = "hello"

    assert_raise(RuntimeError) do
      Bug::IOBuffer.for_reading_raise(string)
    end

    string << "!"
    assert_equal "hello!", string
  end

  def test_internal_for_reading_unlocks_io_buffer_after_callback_exception
    buffer = IO::Buffer.new(5)

    assert_raise(RuntimeError) do
      Bug::IOBuffer.for_reading_raise(buffer)
    end

    refute_predicate buffer, :locked?
  end

  def test_internal_for_writing_unlocks_io_buffer_after_callback_exception
    buffer = IO::Buffer.new(5)

    assert_raise(RuntimeError) do
      Bug::IOBuffer.for_writing_raise(buffer)
    end

    refute_predicate buffer, :locked?
  end

  def test_internal_for_reading_preserves_existing_lock
    buffer = IO::Buffer.new(5)
    Bug::IOBuffer.lock(buffer)

    assert_equal true, Bug::IOBuffer.for_reading_locked?(buffer)
    assert_predicate buffer, :locked?
  ensure
    Bug::IOBuffer.unlock(buffer) if buffer&.locked?
  end

  def test_internal_for_writing_preserves_existing_lock
    buffer = IO::Buffer.new(5)
    Bug::IOBuffer.lock(buffer)

    assert_equal true, Bug::IOBuffer.for_writing_locked?(buffer)
    assert_predicate buffer, :locked?
  ensure
    Bug::IOBuffer.unlock(buffer) if buffer&.locked?
  end

  def test_internal_locked_for_reading
    buffer = IO::Buffer.for("hello")

    assert_equal [true, 5, "h".ord], Bug::IOBuffer.locked_for_reading(buffer)
    refute_predicate buffer, :locked?
  end

  def test_internal_locked_for_reading_unlocks_after_callback_exception
    buffer = IO::Buffer.for("hello")

    assert_raise(RuntimeError) do
      Bug::IOBuffer.locked_for_reading_raise(buffer)
    end

    refute_predicate buffer, :locked?
  end

  def test_internal_locked_for_writing
    buffer = IO::Buffer.new(5)
    buffer.set_string("hello")

    assert_equal true, Bug::IOBuffer.locked_for_writing(buffer)
    assert_equal "xello", buffer.get_string
    refute_predicate buffer, :locked?
  end

  def test_internal_locked_for_writing_rejects_readonly_buffer
    buffer = IO::Buffer.for("hello")

    assert_raise(IO::Buffer::AccessError) do
      Bug::IOBuffer.locked_for_writing(buffer)
    end

    refute_predicate buffer, :locked?
  end

  def test_internal_locked_for_writing_unlocks_after_callback_exception
    buffer = IO::Buffer.new(5)

    assert_raise(RuntimeError) do
      Bug::IOBuffer.locked_for_writing_raise(buffer)
    end

    refute_predicate buffer, :locked?
  end

  def test_endian
    assert_equal 4, IO::Buffer::LITTLE_ENDIAN
    assert_equal 8, IO::Buffer::BIG_ENDIAN
    assert_equal 8, IO::Buffer::NETWORK_ENDIAN

    assert_include [IO::Buffer::LITTLE_ENDIAN, IO::Buffer::BIG_ENDIAN], IO::Buffer::HOST_ENDIAN
  end

  def test_default_size
    assert_equal IO::Buffer::DEFAULT_SIZE, IO::Buffer.new.size
  end

  def test_new_internal
    buffer = IO::Buffer.new(1024, IO::Buffer::INTERNAL)
    assert_equal 1024, buffer.size
    refute_predicate buffer, :external?
    assert_predicate buffer, :internal?
    refute_predicate buffer, :mapped?
  end

  def test_new_mapped
    buffer = IO::Buffer.new(1024, IO::Buffer::MAPPED)
    assert_equal 1024, buffer.size
    refute_predicate buffer, :external?
    refute_predicate buffer, :internal?
    assert_predicate buffer, :mapped?
  end

  def test_new_readonly
    buffer = IO::Buffer.new(128, IO::Buffer::INTERNAL|IO::Buffer::READONLY)
    assert_predicate buffer, :readonly?

    assert_raise IO::Buffer::AccessError do
      buffer.set_string("")
    end

    assert_raise IO::Buffer::AccessError do
      buffer.set_string("!", 1)
    end
  end

  def test_new_invalid_flags
    assert_raise(ArgumentError) do
      IO::Buffer.new(128, IO::Buffer::EXTERNAL)
    end

    assert_raise(ArgumentError) do
      IO::Buffer.new(128, IO::Buffer::INTERNAL | IO::Buffer::MAPPED)
    end

    assert_raise(ArgumentError) do
      IO::Buffer.new(128, IO::Buffer::INTERNAL | IO::Buffer::SHARED)
    end

    assert_raise(ArgumentError) do
      IO::Buffer.new(128, IO::Buffer::INTERNAL | IO::Buffer::PRIVATE)
    end

    assert_raise(ArgumentError) do
      IO::Buffer.new(128, IO::Buffer::MAPPED | IO::Buffer::SHARED | IO::Buffer::PRIVATE)
    end
  end

  def test_new_infers_allocation_mode_with_flags
    internal = IO::Buffer.new(128, IO::Buffer::READONLY)
    assert_predicate internal, :internal?
    assert_predicate internal, :readonly?

    mapped = IO::Buffer.new(IO::Buffer::PAGE_SIZE, IO::Buffer::READONLY)
    assert_predicate mapped, :mapped?
    assert_predicate mapped, :readonly?

    shared = IO::Buffer.new(128, IO::Buffer::SHARED)
    assert_predicate shared, :mapped?
    assert_predicate shared, :shared?

    private_buffer = IO::Buffer.new(128, IO::Buffer::PRIVATE)
    assert_predicate private_buffer, :mapped?
    assert_predicate private_buffer, :private?
  end

  def test_map_invalid_flags
    File.open(__FILE__) do |file|
      assert_raise(ArgumentError) do
        IO::Buffer.map(file, nil, 0, IO::Buffer::INTERNAL)
      end

      assert_raise(ArgumentError) do
        IO::Buffer.map(file, nil, 0, IO::Buffer::EXTERNAL)
      end

      assert_raise(ArgumentError) do
        IO::Buffer.map(file, nil, 0, IO::Buffer::SHARED | IO::Buffer::PRIVATE)
      end
    end
  end

  def test_map_allows_redundant_mapped_flag
    buffer = File.open(__FILE__) do |file|
      IO::Buffer.map(file, nil, 0, IO::Buffer::MAPPED | IO::Buffer::READONLY)
    end

    assert_predicate buffer, :mapped?
    assert_predicate buffer, :shared?
    assert_predicate buffer, :readonly?
  ensure
    buffer&.free
  end

  def test_file_mapped
    buffer = File.open(__FILE__) {|file| IO::Buffer.map(file, nil, 0, IO::Buffer::READONLY)}
    assert_equal File.size(__FILE__), buffer.size

    contents = buffer.get_string
    assert_include contents, "Hello World"
    assert_equal Encoding::BINARY, contents.encoding
  end

  def test_file_mapped_with_size
    buffer = File.open(__FILE__) {|file| IO::Buffer.map(file, 30, 0, IO::Buffer::READONLY)}
    assert_equal 30, buffer.size

    contents = buffer.get_string
    assert_equal "# frozen_string_literal: false", contents
    assert_equal Encoding::BINARY, contents.encoding
  end

  def test_file_mapped_with_aligned_offset
    alignment = IO::Buffer::MAP_ALIGNMENT

    Tempfile.create do |file|
      file.binmode
      file.write("\0" * alignment)
      file.write("test")
      file.flush

      buffer = IO::Buffer.map(file, 4, alignment, IO::Buffer::READONLY)
      assert_equal "test", buffer.get_string
    ensure
      buffer&.free
    end
  end

  def test_file_mapped_with_unaligned_offset
    alignment = IO::Buffer::MAP_ALIGNMENT
    message = "Offset (1) must be a multiple of IO::Buffer::MAP_ALIGNMENT (#{alignment})!"

    File.open(__FILE__) do |file|
      assert_raise_with_message(ArgumentError, message) do
        IO::Buffer.map(file, 1, 1, IO::Buffer::READONLY)
      end
    end
  end

  def test_file_mapped_size_too_large
    size = File.size(__FILE__) + 1
    file_size = File.size(__FILE__)
    message = "Size (#{size}) can't be larger than file size (#{file_size})"
    assert_raise_with_message ArgumentError, message do
      File.open(__FILE__) {|file| IO::Buffer.map(file, size, 0, IO::Buffer::READONLY)}
    end
  end

  def test_file_mapped_size_just_enough
    File.open(__FILE__) {|file|
      assert_equal File.size(__FILE__), IO::Buffer.map(file, File.size(__FILE__), 0, IO::Buffer::READONLY).size
    }
  end

  def test_file_mapped_offset_negative
    offset = -1
    message = "Offset (#{offset}) can't be negative!"
    assert_raise_with_message ArgumentError, message do
      File.open(__FILE__) {|file| IO::Buffer.map(file, nil, offset, IO::Buffer::READONLY)}
    end
  end

  def test_file_mapped_offset_too_large
    file_size = File.size(__FILE__)
    alignment_count = file_size / IO::Buffer::MAP_ALIGNMENT
    offset = IO::Buffer::MAP_ALIGNMENT * (alignment_count + 1)
    message = "Offset (#{offset}) can't be larger than file size (#{file_size})"
    assert_raise_with_message ArgumentError, message do
      File.open(__FILE__) {|file| IO::Buffer.map(file, nil, offset, IO::Buffer::READONLY)}
    end

    if alignment_count > 0
      offset = IO::Buffer::MAP_ALIGNMENT * alignment_count
      available_size = file_size - offset
      size = available_size + 1
      maximum_alignment_count = (file_size - size) / IO::Buffer::MAP_ALIGNMENT
      maximum_offset = IO::Buffer::MAP_ALIGNMENT * maximum_alignment_count
      message = "Offset (#{offset}) can't be larger than #{maximum_offset} " +
                "for requested size (#{size})"
      assert_raise_with_message ArgumentError, message do
        File.open(__FILE__) {|file| IO::Buffer.map(file, size, offset, IO::Buffer::READONLY)}
      end
    end
  end

  def test_file_mapped_zero_size
    assert_raise ArgumentError do
      File.open(__FILE__) {|file| IO::Buffer.map(file, 0, 0, IO::Buffer::READONLY)}
    end
  end

  def test_file_mapped_negative_size
    assert_raise ArgumentError do
      File.open(__FILE__) {|file| IO::Buffer.map(file, -10, 0, IO::Buffer::READONLY)}
    end
  end

  def test_file_mapped_negative_offset
    assert_raise ArgumentError do
      File.open(__FILE__) {|file| IO::Buffer.map(file, 20, -1, IO::Buffer::READONLY)}
    end
  end

  def test_file_mapped_invalid
    assert_raise TypeError do
      IO::Buffer.map("foobar")
    end
  end

  def test_string_mapped
    string = "Hello World"
    buffer = IO::Buffer.for(string)
    assert_predicate buffer, :readonly?
  end

  def test_string_mapped_frozen
    string = "Hello World".freeze
    buffer = IO::Buffer.for(string)
    assert_predicate buffer, :readonly?
  end

  def test_string_mapped_mutable
    string = "Hello World"
    buffer = nil
    IO::Buffer.for(string) do |instance|
      buffer = instance
      refute_predicate buffer, :readonly?
      assert_predicate buffer, :locked?

      buffer.set_value(:U8, 0, "h".ord)

      # The buffer is locked until the block returns:
      assert_raise(IO::Buffer::LockedError) {buffer.free}

      assert_equal "hello World", string
    end
    assert_predicate buffer, :null?
    refute_predicate buffer, :locked?
  end

  def test_string_mapped_buffer_locked
    string = "Hello World"
    IO::Buffer.for(string) do |buffer|
      # Cannot modify string as it's locked by the buffer:
      assert_raise RuntimeError do
        string[0] = "h"
      end
    end
  end

  def test_string_mapped_buffer_locked_nested
    string = "Hello World"
    IO::Buffer.for(string) do |buffer|
      # Cannot map the string again as it's already locked by the buffer
      assert_raise RuntimeError do
        IO::Buffer.for(string) {}
      end

      # The failed attempt must not release the lock held by the outer buffer
      assert_raise RuntimeError do
        string[0] = "h"
      end
    end

    string[0] = "h"
    assert_equal "hello World", string
  end

  # Lock the target returned by the block, until after IO::Buffer.for has returned.
  def assert_string_unlocked_after_buffer(string, target = :itself.to_proc)
    locked = Thread::Queue.new
    continue = Thread::Queue.new
    buffer = thread = nil

    assert_raise(IO::Buffer::LockedError) do
      IO::Buffer.for(string) do |instance|
        buffer = instance
        thread = Thread.new do
          target.call(buffer).locked do
            locked << true
            continue.pop
            # The string is still locked, so it's safe to use the buffer:
            assert_equal string, buffer.get_string
          end
        end
        locked.pop
      end
    end

    assert_raise(RuntimeError) {string << "!"}
    continue << true
    thread.join

    string << "!"
    assert_predicate buffer, :null?
    refute_predicate buffer, :locked?
  ensure
    continue << true
    thread&.join
  end

  def test_string_mapped_buffer_locked_after_block
    assert_string_unlocked_after_buffer(+"Hello World")
    assert_string_unlocked_after_buffer("Hello World" * 1000)
  end

  def test_string_mapped_slice_locked_after_block
    assert_string_unlocked_after_buffer(+"Hello World", ->(buffer) {buffer.slice(0, 5)})
  end

  def test_string_mapped_buffer_nested_locks_after_block
    string = +"Hello World"
    fiber = nil

    assert_raise(IO::Buffer::LockedError) do
      IO::Buffer.for(string) do |buffer|
        fiber = Fiber.new do
          buffer.locked do
            buffer.locked {Fiber.yield}
            Fiber.yield
          end
        end
        fiber.resume
      end
    end

    fiber.resume
    assert_raise(RuntimeError) {string << "!"}
    fiber.resume
    assert_equal "Hello World!", string << "!"
  end

  def test_string_mapped_buffer_string_frozen_in_block
    freeze = Kernel.instance_method(:freeze)

    string = +"Hello World"
    IO::Buffer.for(string) {freeze.bind_call(string)}
    assert_predicate string, :frozen?

    string = +"Hello World"
    fiber = nil
    assert_raise(IO::Buffer::LockedError) do
      IO::Buffer.for(string) do |buffer|
        freeze.bind_call(string)
        fiber = Fiber.new {buffer.locked {Fiber.yield}}
        fiber.resume
      end
    end
    assert_nothing_raised {fiber.resume}
  end

  def test_string_mapped_buffer_frozen
    string = "Hello World".freeze
    IO::Buffer.for(string) do |buffer|
      assert_raise IO::Buffer::AccessError, "Buffer is not writable!" do
        buffer.set_string("abc")
      end
      assert_equal "H".ord, buffer.get_value(:U8, 0)
    end
  end

  def test_non_string
    not_string = Object.new

    assert_raise TypeError do
      IO::Buffer.for(not_string)
    end
  end

  def test_string
    result = IO::Buffer.string(12) do |buffer|
      buffer.set_string("Hello World!")
    end

    assert_equal "Hello World!", result
  end

  def test_string_negative
    assert_raise ArgumentError do
      IO::Buffer.string(-1)
    end
  end

  def test_resize_mapped
    buffer = IO::Buffer.new

    buffer.resize(2048)
    assert_equal 2048, buffer.size

    buffer.resize(4096)
    assert_equal 4096, buffer.size
  end

  def test_resize_preserve
    message = "Hello World"
    buffer = IO::Buffer.new(1024)
    buffer.set_string(message)
    buffer.resize(2048)
    assert_equal message, buffer.get_string(0, message.bytesize)
  end

  def test_resize_zero_internal
    buffer = IO::Buffer.new(1)

    buffer.resize(0)
    assert_equal 0, buffer.size

    buffer.resize(1)
    assert_equal 1, buffer.size
  end

  def test_resize_zero_mapped
    buffer = IO::Buffer.new(IO::Buffer::PAGE_SIZE)
    assert_predicate buffer, :mapped?

    buffer.resize(0)
    assert_predicate buffer, :null?
    assert_equal "", buffer.get_string

    buffer.resize(1)
    assert_equal 1, buffer.size
  end

  def test_resize_zero_slice
    buffer = IO::Buffer.new(64)
    slice = buffer.slice(0, 8)

    slice.resize(0)
    refute_predicate slice, :null?
    assert_predicate slice, :empty?
    assert_predicate slice, :valid?
    assert_equal 64, buffer.size

    slice.resize(1)
    assert_equal 1, slice.size
    assert_predicate slice, :valid?
  end

  def test_resize_slice_changes_view
    buffer = IO::Buffer.for("abcdef").dup
    slice = buffer.slice(2, 2)

    assert_same slice, slice.resize(4)
    assert_equal "cdef", slice.get_string

    slice.set_string("X")
    assert_equal "abXdef", buffer.get_string

    slice.resize(1)
    assert_equal "X", slice.get_string
  end

  def test_resize_slice_beyond_source
    buffer = IO::Buffer.for("abcdef").dup
    slice = buffer.slice(2, 2)

    error = assert_raise(ArgumentError) do
      slice.resize(5)
    end

    assert_equal "Resized slice exceeds its source buffer!", error.message
    assert_equal 2, slice.size
    assert_equal "cd", slice.get_string
  end

  def test_resize_locked_slice
    buffer = IO::Buffer.for("abcdef").dup
    slice = buffer.slice(2, 2)

    slice.locked do
      slice.resize(4)
      assert_equal "cdef", slice.get_string

      assert_raise(IO::Buffer::LockedError) do
        buffer.resize(8)
      end
    end
  end

  def test_resize_nested_slice_uses_parent_bounds
    buffer = IO::Buffer.for("abcdef").dup
    parent = buffer.slice(1, 2)
    slice = parent.slice(1, 1)

    assert_raise(ArgumentError) { slice.resize(4) }

    parent.resize(5)
    slice.resize(4)
    assert_equal "cdef", slice.get_string
  end

  def test_resize_zero_external
    buffer = IO::Buffer.for('1')

    assert_raise IO::Buffer::AccessError do
      buffer.resize(0)
    end
  end

  def test_resize_invalidated_slice
    inner = IO::Buffer.new(IO::Buffer::PAGE_SIZE)
    slice = inner.slice(0, 8)
    inner.free

    assert_raise(ArgumentError) do
      slice.resize(16)
    end

    slice.resize(0)
    assert_predicate slice, :valid?
    assert_predicate slice, :null?
    assert_predicate slice, :empty?
  end

  def test_resize_invalidated_slice_beyond_null_source
    inner = IO::Buffer.new(IO::Buffer::PAGE_SIZE)
    slice = inner.slice(2, 8)
    inner.free

    assert_raise(IO::Buffer::InvalidatedError) do
      slice.resize(0)
    end
    refute_predicate slice, :valid?

    inner.resize(IO::Buffer::PAGE_SIZE)
    inner.set_string("abcdefghij")
    assert_predicate slice, :valid?
    assert_equal "cdefghij", slice.get_string
  ensure
    inner&.free unless inner&.null?
  end

  def test_resize_after_free
    buffer = IO::Buffer.new(4)
    buffer.set_string("test")
    buffer.free
    assert_predicate buffer, :null?

    buffer.resize(8)
    assert_equal 8, buffer.size
    refute_predicate buffer, :null?
  end

  def test_free_frozen
    buffer = IO::Buffer.new(4)
    buffer.set_string("test")
    buffer.freeze

    assert_raise(FrozenError) do
      buffer.free
    end

    refute_predicate buffer, :null?
    assert_equal "test", buffer.get_string
  end

  def test_free_frozen_external
    string = "Hello World".freeze
    buffer = IO::Buffer.for(string)
    buffer.freeze

    assert_raise(FrozenError) do
      buffer.free
    end

    refute_predicate buffer, :null?
    assert_equal string, buffer.get_string
  end

  def test_free_frozen_in_block
    string = +"Hello World"

    buffer = IO::Buffer.for(string, &:freeze)
    assert_predicate buffer, :null?

    # The string is no longer locked by the buffer:
    assert_equal "Hello World!", string << "!"
  end

  def test_resize_frozen
    buffer = IO::Buffer.new(4)
    buffer.set_string("test")
    buffer.freeze

    assert_raise(FrozenError) do
      buffer.resize(8)
    end

    assert_equal 4, buffer.size
    assert_equal "test", buffer.get_string
  end

  def test_resize_frozen_external
    string = "Hello World".freeze
    buffer = IO::Buffer.for(string)
    buffer.freeze

    assert_raise(FrozenError) do
      buffer.resize(8)
    end

    assert_equal string.bytesize, buffer.size
    assert_equal string, buffer.get_string
  end

  def test_compare_same_size
    buffer1 = IO::Buffer.new(1)
    assert_equal buffer1, buffer1

    buffer2 = IO::Buffer.new(1)
    buffer1.set_value(:U8, 0, 0x10)
    buffer2.set_value(:U8, 0, 0x20)

    assert_negative buffer1 <=> buffer2
    assert_positive buffer2 <=> buffer1
  end

  def test_compare_different_size
    buffer1 = IO::Buffer.new(3)
    buffer2 = IO::Buffer.new(5)

    assert_negative buffer1 <=> buffer2
    assert_positive buffer2 <=> buffer1
  end

  def test_compare_zero_length
    buffer1 = IO::Buffer.new(0)
    buffer2 = IO::Buffer.new(1)
    buffer3 = IO::Buffer.new(0)

    assert_negative buffer1 <=> buffer2
    assert_positive buffer2 <=> buffer1
    assert_equal 0, buffer1 <=> buffer3
  end

  def test_equal
    buffer = IO::Buffer.for("abc")

    assert_equal buffer, IO::Buffer.for("abc")
    assert_not_equal buffer, IO::Buffer.for("abd")
    assert_not_equal buffer, IO::Buffer.for("ab")
    assert_not_equal buffer, "abc"
  end

  def test_slice
    buffer = IO::Buffer.new(128)
    slice = buffer.slice(8, 32)
    slice.set_string("Hello World")
    assert_equal("Hello World", buffer.get_string(8, 11))
  end

  def test_advance_borrowed_native_buffer
    buffer = Bug::IOBuffer.new_borrowed

    assert_predicate buffer, :external?
    assert_equal "test", buffer.get_string
    assert_same buffer, buffer.advance(2)
    assert_equal 2, buffer.size
    assert_equal "st", buffer.get_string
    assert_equal "test", Bug::IOBuffer.new_borrowed.get_string
  ensure
    buffer&.free unless buffer&.null?
  end

  def test_advance_string_backed_buffer
    buffer = IO::Buffer.for("test")
    source = buffer.source

    assert_same buffer, buffer.advance(1)
    assert_equal 3, buffer.size
    assert_equal "est", buffer.get_string
    assert_same source, buffer.source
    assert_equal "test", source
  ensure
    buffer&.free unless buffer&.null?
  end

  def test_advance_nested_slice
    buffer = IO::Buffer.for("abcdef").dup
    parent = buffer.slice(1, 5)
    slice = parent.slice(1, 4)

    assert_same slice, slice.advance(2)
    assert_equal 2, slice.size
    assert_equal "ef", slice.get_string
    assert_equal "bcdef", parent.get_string
    assert_equal "abcdef", buffer.get_string
  ensure
    buffer&.free unless buffer&.null?
  end

  def test_advance_full_size
    buffer = IO::Buffer.for("test")

    buffer.advance(buffer.size)

    assert_predicate buffer, :valid?
    assert_predicate buffer, :empty?
    assert_equal "", buffer.get_string
  ensure
    buffer&.free unless buffer&.null?
  end

  def test_advance_locked_slice
    buffer = IO::Buffer.new(4)
    buffer.set_string("test")
    slice = buffer.slice

    buffer.locked do
      assert_predicate slice, :locked?
      assert_same slice, slice.advance(1)
      assert_predicate slice, :locked?
      assert_equal "est", slice.get_string
    end
  ensure
    buffer&.free unless buffer&.null?
  end

  def test_advance_readonly_buffer
    buffer = IO::Buffer.for("test")

    assert_predicate buffer, :readonly?
    buffer.advance(2)
    assert_equal "st", buffer.get_string
  ensure
    buffer&.free unless buffer&.null?
  end

  def test_advance_bounds
    buffer = IO::Buffer.for("test")

    assert_raise(ArgumentError, "Amount can't be negative!") { buffer.advance(-1) }
    assert_raise(ArgumentError, "Advance amount exceeds buffer size!") { buffer.advance(5) }
    assert_equal "test", buffer.get_string
  ensure
    buffer&.free unless buffer&.null?
  end

  def test_advance_invalidated_slice
    buffer = IO::Buffer.new(8)
    slice = buffer.slice(2, 4)
    buffer.resize(1)

    assert_raise(IO::Buffer::InvalidatedError) { slice.advance(1) }
    assert_equal 4, slice.size
  ensure
    buffer&.free unless buffer&.null?
  end

  def test_advance_rejects_owning_buffer
    buffer = IO::Buffer.new(4)

    assert_raise(IO::Buffer::AccessError) { buffer.advance(1) }
    assert_equal 4, buffer.size
  ensure
    buffer&.free unless buffer&.null?
  end

  def test_advance_rejects_frozen_buffer
    buffer = IO::Buffer.for("test").freeze

    assert_raise(FrozenError) { buffer.advance(1) }
    assert_equal "test", buffer.get_string
  end

  def test_advance_progress_survives_exception
    buffer = IO::Buffer.for("test")

    assert_raise(RuntimeError, "stop") do
      buffer.advance(2)
      raise "stop"
    end

    assert_equal "st", buffer.get_string
  ensure
    buffer&.free unless buffer&.null?
  end

  def test_slice_arguments
    buffer = IO::Buffer.for("Hello World")

    slice = buffer.slice
    assert_equal "Hello World", slice.get_string

    slice = buffer.slice(2)
    assert_equal("llo World", slice.get_string)
  end

  def test_slice_bounds_error
    buffer = IO::Buffer.new(128)

    assert_raise ArgumentError do
      buffer.slice(128, 10)
    end

    assert_raise ArgumentError do
      buffer.slice(-10, 10)
    end
  end

  def test_slice_readonly
    hello = %w"Hello World".join(" ").freeze
    buffer = IO::Buffer.for(hello)
    slice = buffer.slice
    assert_predicate slice, :readonly?
    assert_raise IO::Buffer::AccessError do
      # This breaks the literal in string pool and many other tests in this file.
      slice.set_string("Adios", 0, 5)
    end
    assert_equal "Hello World", hello
  end

  def test_slice_readonly_permission_follows_source_replacement
    buffer = IO::Buffer.new(8)
    slice = buffer.slice(2, 4)

    buffer.free
    buffer.send(:initialize, 8, IO::Buffer::INTERNAL | IO::Buffer::READONLY)

    assert_predicate slice, :valid?
    assert_predicate slice, :readonly?
    assert_equal IO::Buffer::READONLY, Bug::IOBuffer.get_bytes_flags(slice) & IO::Buffer::READONLY
    assert_raise(IO::Buffer::AccessError) {slice.set_string("test")}

    buffer.free
    buffer.resize(8)

    assert_predicate slice, :valid?
    refute_predicate slice, :readonly?
    assert_equal 0, Bug::IOBuffer.get_bytes_flags(slice) & IO::Buffer::READONLY
    slice.set_string("test")
    assert_equal "\0\0test\0\0", buffer.get_string
  ensure
    buffer&.free unless buffer&.null?
  end

  def test_slice_of_frozen_source_is_readonly
    buffer = IO::Buffer.new(8)
    slice = buffer.slice(2, 4)
    buffer.freeze

    assert_predicate slice, :readonly?
    assert_equal IO::Buffer::READONLY, Bug::IOBuffer.get_bytes_flags(slice) & IO::Buffer::READONLY
    assert_raise(IO::Buffer::AccessError) {slice.set_string("test")}
  end

  def test_slice_tracks_same_range_after_source_reallocation
    buffer = IO::Buffer.new(8)
    blocker = IO::Buffer.new(8)
    buffer.set_string("ABCDEFGH")
    slice = buffer.slice(2, 4)

    original_address = Bug::IOBuffer.get_bytes_address(buffer)
    buffer.resize(1 << 20)
    relocated_address = Bug::IOBuffer.get_bytes_address(buffer)
    omit "resize did not relocate the allocation" if relocated_address == original_address

    assert_predicate slice, :valid?
    assert_equal "CDEF", slice.get_string
    slice.set_string("test")
    assert_equal "ABtestGH", buffer.get_string(0, 8)
    assert_true MemoryViewTestUtils.set_data(slice, 1, "?".ord)
    assert_equal "ABt?stGH", buffer.get_string(0, 8)
  ensure
    blocker&.free
    buffer&.free unless buffer&.null?
  end

  def test_string_backed_slice_is_invalidated_when_root_is_freed
    buffer = IO::Buffer.for("Hello World")
    slice = buffer.slice(0, 5)

    assert_predicate slice, :valid?
    buffer.free
    refute_predicate slice, :valid?
    assert_raise(IO::Buffer::InvalidatedError) {slice.get_string}
  ensure
    buffer&.free
  end

  def test_string_backed_slice_escaping_block_is_invalidated
    slice = nil

    IO::Buffer.for(+"Hello World") do |buffer|
      slice = buffer.slice(0, 5)
      assert_predicate slice, :valid?
    end

    refute_predicate slice, :valid?
    assert_raise(IO::Buffer::InvalidatedError) {slice.get_string}
  end

  def test_transfer
    hello = %w"Hello World".join(" ")
    buffer = IO::Buffer.for(hello)
    transferred = buffer.transfer
    assert_equal "Hello World", transferred.get_string
    assert_predicate buffer, :null?
    assert_predicate buffer, :empty?
    assert_predicate buffer, :valid?
    refute_predicate buffer, :external?
    refute_predicate buffer, :internal?
    refute_predicate buffer, :mapped?
    refute_predicate buffer, :shared?
    refute_predicate buffer, :private?
    refute_predicate buffer, :readonly?
    assert_equal "", buffer.get_string
    assert_equal 0, buffer.set_string("")
    assert_raise IO::Buffer::AccessError do
      transferred.set_string("Goodbye")
    end
    assert_equal "Hello World", hello
  end

  def test_transfer_in_block
    hello = %w"Hello World".join(" ")
    IO::Buffer.for(hello) do |buffer|
      # The transferred buffer would outlive the lock on the string:
      assert_raise(IO::Buffer::LockedError) {buffer.transfer}

      # The buffer is still usable:
      buffer.set_string("Ciao!")
    end
    assert_equal "Ciao! World", hello

    assert_raise(IO::Buffer::LockedError) do
      IO::Buffer.string(4, &:transfer)
    end
  end

  def test_transfer_in_block_frozen
    hello = "Hello World".freeze
    buffer = IO::Buffer.for(hello, &:transfer)
    assert_equal "Hello World", buffer.get_string
    assert_predicate buffer, :readonly?
  end

  def test_transfer_frozen
    buffer = IO::Buffer.new(4)
    buffer.set_string("test")
    buffer.freeze

    assert_raise(FrozenError) do
      buffer.transfer
    end

    refute_predicate buffer, :null?
    assert_equal "test", buffer.get_string
  end

  def test_transfer_frozen_external
    string = "Hello World".freeze
    buffer = IO::Buffer.for(string)
    buffer.freeze

    assert_raise(FrozenError) do
      buffer.transfer
    end

    refute_predicate buffer, :null?
    assert_equal string, buffer.get_string
  end

  def test_write_frozen
    buffer = IO::Buffer.new(8)
    buffer.freeze

    mask = IO::Buffer.new(8)

    assert_raise(FrozenError) {buffer.set_string("x")}
    assert_raise(FrozenError) {buffer.copy(IO::Buffer.new(8))}
    assert_raise(FrozenError) {buffer.clear}
    assert_raise(FrozenError) {buffer.set_value(:U8, 0, 1)}
    assert_raise(FrozenError) {buffer.set_values([:U8], 0, [1])}
    assert_raise(FrozenError) {buffer.and!(mask)}
    assert_raise(FrozenError) {buffer.or!(mask)}
    assert_raise(FrozenError) {buffer.xor!(mask)}
    assert_raise(FrozenError) {buffer.not!}

    File.open(__FILE__) do |file|
      assert_raise(FrozenError) {buffer.read(file)}
      assert_raise(FrozenError) {buffer.pread(file, 0)}
    end

    assert_equal "\0" * 8, buffer.get_string
  end

  def test_counted_locking
    buffer = IO::Buffer.new(128)

    Bug::IOBuffer.lock(buffer)
    Bug::IOBuffer.lock(buffer)

    assert_predicate buffer, :locked?
    assert_raise(IO::Buffer::LockedError) {buffer.free}

    Bug::IOBuffer.unlock(buffer)

    assert_predicate buffer, :locked?
    assert_raise(IO::Buffer::LockedError) {buffer.resize(256)}

    Bug::IOBuffer.unlock(buffer)

    refute_predicate buffer, :locked?
    buffer.resize(256)
    assert_equal 256, buffer.size
  ensure
    Bug::IOBuffer.unlock(buffer) while buffer&.locked?
    buffer&.free
  end

  def test_new_locked
    buffer = Bug::IOBuffer.new_locked(128)

    assert_predicate buffer, :locked?
    assert_raise(IO::Buffer::LockedError) {buffer.free}

    Bug::IOBuffer.free_locked(buffer)

    refute_predicate buffer, :locked?
    assert_predicate buffer, :null?
  ensure
    Bug::IOBuffer.free_locked(buffer) if buffer&.locked?
    buffer&.free
  end

  def test_slice_and_root_share_lock_count
    buffer = IO::Buffer.new(128)
    slice = buffer.slice(0, 64)

    Bug::IOBuffer.lock(buffer)
    Bug::IOBuffer.lock(slice)

    Bug::IOBuffer.unlock(buffer)

    assert_predicate buffer, :locked?
    assert_predicate slice, :locked?
    assert_raise(IO::Buffer::LockedError) {buffer.free}

    Bug::IOBuffer.unlock(slice)

    refute_predicate buffer, :locked?
    refute_predicate slice, :locked?
    buffer.free
    refute_predicate slice, :valid?
  ensure
    Bug::IOBuffer.unlock(buffer) while buffer&.locked?
    buffer&.free
  end

  def test_invalid_slice_does_not_lock_source
    buffer = IO::Buffer.new(128)
    slice = buffer.slice(0, 64)

    buffer.free

    yielded = false
    assert_raise(IO::Buffer::InvalidatedError) do
      slice.locked do
        yielded = true
      end
    end

    refute yielded
    refute_predicate buffer, :locked?
    refute_predicate slice, :locked?
  ensure
    buffer&.free
  end

  def test_string_backed_slice_shares_root_lock
    buffer = IO::Buffer.for("test")
    slice = buffer.slice(0, 2)

    slice.locked do
      assert_predicate buffer, :locked?
      assert_raise(IO::Buffer::LockedError) {buffer.free}
    end
  ensure
    buffer&.free
  end

  def test_get_string
    message = "Hello World 🤓"

    buffer = IO::Buffer.new(128)
    buffer.set_string(message)

    chunk = buffer.get_string(0, message.bytesize, Encoding::UTF_8)
    assert_equal message, chunk
    assert_equal Encoding::UTF_8, chunk.encoding

    chunk = buffer.get_string(0, message.bytesize, Encoding::BINARY)
    assert_equal Encoding::BINARY, chunk.encoding

    assert_raise_with_message(ArgumentError, /bigger than the buffer size/) do
      buffer.get_string(0, 129)
    end

    assert_raise_with_message(ArgumentError, /bigger than the buffer size/) do
      buffer.get_string(129)
    end

    assert_raise_with_message(ArgumentError, /Offset can't be negative/) do
      buffer.get_string(-1)
    end

    encoding = Struct.new(:buffer) do
      def to_str
        buffer.free
        "BINARY"
      end
    end.new(buffer.dup)
    slice = encoding.buffer.slice(0, 8)
    assert_raise(IO::Buffer::InvalidatedError) do
      slice.get_string(0, 8, encoding)
    end

    # [Bug #22336]
    encoding = Struct.new(:buffer) do
      def to_str
        buffer.resize(64 * 1024 * 1024)
        "UTF-8"
      end
    end.new(IO::Buffer.new(2_000_000))
    assert_equal 1_000_000, encoding.buffer.get_string(0, 1_000_000, encoding).length
  end

  def test_get_string_resolves_storage_after_encoding_coercion
    [false, true].each do |sliced|
      buffer = IO::Buffer.new(8)
      previous = nil
      begin
        buffer.set_string("original")
        view = sliced ? buffer.slice(0, 4) : buffer
        encoding = Object.new
        encoding.define_singleton_method(:to_str) do
          # Retain the old allocation so a stale read is observable without
          # accessing released storage. The new allocation cannot overlap it.
          previous = buffer.transfer
          buffer.resize(8)
          buffer.set_string("replaced")
          "BINARY"
        end

        assert_equal "repl", view.get_string(0, 4, encoding)
        assert_equal "original", previous.get_string
        assert_equal "replaced", buffer.get_string
        refute_predicate buffer, :locked?
      ensure
        previous&.free
        buffer.free
      end
    end
  end

  def test_get_string_resolves_parent_after_encoding_coercion
    buffer = IO::Buffer.new(8)
    buffer.set_string("abcdefgh")
    parent = buffer.slice(1, 6)
    child = parent.slice(1, 2)
    encoding = Object.new
    encoding.define_singleton_method(:to_str) do
      parent.advance(1)
      "BINARY"
    end

    assert_equal "de", child.get_string(0, 2, encoding)
    refute_predicate buffer, :locked?
  ensure
    buffer&.free
  end

  def test_get_string_range_error_preserves_existing_lock
    buffer = IO::Buffer.new(8)
    view = buffer.slice(0, 4)
    encoding = Object.new
    encoding.define_singleton_method(:to_str) do
      view.resize(0)
      "BINARY"
    end

    buffer.locked do
      assert_raise(ArgumentError) {view.get_string(0, 4, encoding)}
      assert_predicate buffer, :locked?
    end
  end

  def test_read_rechecks_permissions_after_io_coercion
    [:read, :pread].each do |method|
      buffer = IO::Buffer.new(8)
      begin
        buffer.set_string("original")
        view = buffer.slice(0, 4)
        Tempfile.create("io-buffer-coercion") do |file|
          file.binmode
          file.write("data")
          file.rewind
          proxy = Object.new
          proxy.define_singleton_method(:to_io) do
            view.freeze
            file
          end
          args = [proxy]
          args << 0 if method == :pread
          assert_raise(FrozenError, method.to_s) {view.public_send(method, *args)}
          assert_equal "original", buffer.get_string
          assert_equal "data", file.read
          refute_predicate buffer, :locked?
        end
      ensure
        buffer.free
      end
    end
  end

  def test_zero_length_get_string
    buffer = IO::Buffer.new.slice(0, 0)
    assert_equal "", buffer.get_string

    buffer = IO::Buffer.new(0)
    assert_equal "", buffer.get_string
  end

  # We check that values are correctly round tripped.
  RANGES = {
    :U8 => [0, 2**8-1],
    :S8 => [-2**7, 0, 2**7-1],

    :U16 => [0, 2**16-1],
    :S16 => [-2**15, 0, 2**15-1],
    :u16 => [0, 2**16-1],
    :s16 => [-2**15, 0, 2**15-1],

    :U32 => [0, 2**32-1],
    :S32 => [-2**31, 0, 2**31-1],
    :u32 => [0, 2**32-1],
    :s32 => [-2**31, 0, 2**31-1],

    :U64 => [0, 2**64-1],
    :S64 => [-2**63, 0, 2**63-1],
    :u64 => [0, 2**64-1],
    :s64 => [-2**63, 0, 2**63-1],

    :U128 => [0, 2**64, 2**127-1, 2**128-1],
    :S128 => [-2**127, -2**63-1, -1, 0, 2**63, 2**127-1],
    :u128 => [0, 2**64, 2**127-1, 2**128-1],
    :s128 => [-2**127, -2**63-1, -1, 0, 2**63, 2**127-1],

    :F32 => [-1.0, 0.0, 0.5, 1.0, 128.0],
    :F64 => [-1.0, 0.0, 0.5, 1.0, 128.0],
  }

  SIZE_MAX = RbConfig::LIMITS["SIZE_MAX"]

  def test_get_set_value
    buffer = IO::Buffer.new(128)

    RANGES.each do |data_type, values|
      values.each do |value|
        buffer.set_value(data_type, 0, value)
        assert_equal value, buffer.get_value(data_type, 0), "Converting #{value} as #{data_type}."
      end
      assert_raise(ArgumentError) {buffer.get_value(data_type, 128)}
      assert_raise(ArgumentError) {buffer.set_value(data_type, 128, 0)}
      case data_type
      when :U8, :S8
      else
        assert_raise(ArgumentError) {buffer.get_value(data_type, 127)}
        assert_raise(ArgumentError) {buffer.set_value(data_type, 127, 0)}
        assert_raise(ArgumentError) {buffer.get_value(data_type, SIZE_MAX)}
        assert_raise(ArgumentError) {buffer.set_value(data_type, SIZE_MAX, 0)}
      end
    end
  end

  def test_get_set_values
    buffer = IO::Buffer.new(128)

    RANGES.each do |data_type, values|
      format = [data_type] * values.size

      buffer.set_values(format, 0, values)
      assert_equal values, buffer.get_values(format, 0), "Converting #{values} as #{format}."
    end
  end

  def test_set_values_invalidated_slice
    to_int = Struct.new(:buffer) do
      def to_int
        buffer.free
        0x41
      end
    end
    buffer = IO::Buffer.new(128)
    slice = buffer.slice(0, 8)
    value = to_int.new(buffer)
    assert_raise(IO::Buffer::InvalidatedError) {slice.set_value(:U8, 0, value)}

    buffer = IO::Buffer.new(128)
    slice = buffer.slice(0, 8)
    value = to_int.new(buffer)
    assert_raise(IO::Buffer::InvalidatedError) {
      slice.set_values([:U8, :U8], 0, [0, value])
    }
  end

  def test_zero_length_get_set_values
    buffer = IO::Buffer.new(0)

    assert_equal [], buffer.get_values([], 0)
    assert_equal 0, buffer.set_values([], 0, [])
  end

  def test_values
    buffer = IO::Buffer.new(128)

    RANGES.each do |data_type, values|
      format = [data_type] * values.size

      buffer.set_values(format, 0, values)
      assert_equal values, buffer.values(data_type, 0, values.size), "Reading #{values} as #{format}."
    end
  end

  def test_each
    buffer = IO::Buffer.new(128)

    RANGES.each do |data_type, values|
      format = [data_type] * values.size
      data_type_size = IO::Buffer.size_of(data_type)
      values_with_offsets = values.map.with_index{|value, index| [index * data_type_size, value]}

      buffer.set_values(format, 0, values)
      assert_equal values_with_offsets, buffer.each(data_type, 0, values.size).to_a, "Reading #{values} as #{data_type}."
    end
  end

  def test_each_locks_backing_allocation
    buffer = IO::Buffer.for("Hello World").dup

    assert_raise(IO::Buffer::LockedError) do
      buffer.each(:U8) do
        buffer.free
      end
    end

    assert_equal "Hello World", buffer.get_string
    refute_predicate buffer, :locked?
  ensure
    buffer&.free
  end

  def test_each_on_slice_locks_root_allocation
    buffer = IO::Buffer.for("Hello World").dup
    slice = buffer.slice

    assert_raise(IO::Buffer::LockedError) do
      slice.each(:U8) do
        buffer.resize(32)
      end
    end

    assert_equal "Hello World", slice.get_string
    refute_predicate buffer, :locked?
    refute_predicate slice, :locked?
  ensure
    buffer&.free
  end

  def test_zero_length_each
    buffer = IO::Buffer.new(0)

    assert_equal [], buffer.each(:U8).to_a
  end

  def test_each_byte
    string = "The quick brown fox jumped over the lazy dog."
    buffer = IO::Buffer.for(string)

    assert_equal string.bytes, buffer.each_byte.to_a
    assert_equal string.bytes[3, 5], buffer.each_byte(3, 5).to_a
  end

  def test_each_byte_locks_backing_allocation
    buffer = IO::Buffer.for("Hello World").dup

    assert_raise(IO::Buffer::LockedError) do
      buffer.each_byte do
        buffer.transfer
      end
    end

    assert_equal "Hello World", buffer.get_string
    refute_predicate buffer, :locked?
  ensure
    buffer&.free
  end

  def test_each_byte_bounds_error
    buffer = IO::Buffer.for("A")

    assert_raise(ArgumentError) { buffer.each_byte(0, 2).to_a }
    assert_raise(ArgumentError) { buffer.each_byte(1, 1).to_a }
    assert_raise(ArgumentError) { buffer.each_byte(SIZE_MAX, 0).to_a }
  end

  def test_zero_length_each_byte
    buffer = IO::Buffer.new(0)

    assert_equal [], buffer.each_byte.to_a
  end

  def test_clear
    buffer = IO::Buffer.new(16)
    assert_equal "\0" * 16, buffer.get_string
    buffer.clear(1)
    assert_equal "\1" * 16, buffer.get_string
    buffer.clear(2, 1, 2)
    assert_equal "\1" + "\2"*2 + "\1"*13, buffer.get_string
    buffer.clear(2, 1)
    assert_equal "\1" + "\2"*15, buffer.get_string
    buffer.clear(260)
    assert_equal "\4" * 16, buffer.get_string
    assert_raise(TypeError) {buffer.clear("x")}

    assert_raise(ArgumentError) {buffer.clear(0, 20)}
    assert_raise(ArgumentError) {buffer.clear(0, 0, 20)}
    assert_raise(ArgumentError) {buffer.clear(0, 10, 10)}
    assert_raise(ArgumentError) {buffer.clear(0, SIZE_MAX-7, 10)}
  end

  def test_clear_zero_length
    buffer = IO::Buffer.new(0)

    assert_same buffer, buffer.clear
    assert_predicate buffer, :empty?
  end

  def test_invalidation
    input, output = IO.pipe

    # (1) rb_write_internal creates IO::Buffer object,
    buffer = IO::Buffer.new(128)

    # (2) it is passed to (malicious) scheduler
    # (3) scheduler starts a thread which call system call with the buffer object
    thread = Thread.new{buffer.locked{input.read}}

    Thread.pass until thread.stop?

    # (4) scheduler returns
    # (5) rb_write_internal invalidate the buffer object
    assert_raise IO::Buffer::LockedError do
      buffer.free
    end

    # (6) the system call access the memory area after invalidation
    output.write("Hello World")
    output.close
    thread.join

    input.close
  end

  def test_overlapping_reads_retain_independent_locks
    input1, output1 = IO.pipe
    input2, output2 = IO.pipe
    input1.nonblock = false
    input2.nonblock = false
    buffer = IO::Buffer.new(2)

    thread1 = Thread.new {buffer.read(input1, 0, 1)}
    thread2 = Thread.new {buffer.read(input2, 1, 1)}

    Thread.pass until thread1.stop? && thread2.stop?

    assert_predicate buffer, :locked?

    output1.write("A")
    assert_equal 1, thread1.value

    assert_predicate thread2, :alive?
    assert_predicate buffer, :locked?
    assert_raise(IO::Buffer::LockedError) {buffer.free}

    output2.write("B")
    assert_equal 1, thread2.value

    refute_predicate buffer, :locked?
    assert_equal "AB", buffer.get_string
  ensure
    thread1&.kill&.join
    thread2&.kill&.join
    input1&.close
    output1&.close
    input2&.close
    output2&.close
    buffer&.free
  end

  def hello_world_tempfile(repeats = 1)
    io = Tempfile.new
    repeats.times do
      io.write("Hello World")
    end
    io.seek(0)

    yield io
  ensure
    io&.close!
  end

  def test_read
    hello_world_tempfile do |io|
      buffer = IO::Buffer.new(128)
      buffer.read(io)
      assert_equal "Hello", buffer.get_string(0, 5)
    end
  end

  def test_read_with_length
    hello_world_tempfile do |io|
      buffer = IO::Buffer.new(128)
      buffer.read(io, 0, 5)
      assert_equal "Hello", buffer.get_string(0, 5)
    end
  end

  def test_read_returns_short_result
    input, output = IO.pipe
    input.nonblock = true
    output.write("abc")

    buffer = IO::Buffer.new(5)
    assert_equal 3, buffer.read(input, 0, 5)
    assert_equal "abc", buffer.get_string(0, 3)
  ensure
    input&.close
    output&.close
  end

  def test_read_with_length_over_4gb
    omit "32-bit size_t" if RbConfig::SIZEOF["size_t"] < 8
    length = 2**32
    begin
      buffer = IO::Buffer.new(length)
    rescue SystemCallError
      omit "cannot allocate #{length} bytes"
    end
    hello_world_tempfile do |io|
      assert_equal 11, buffer.read(io, 0, length)
      assert_equal 11, buffer.pread(io, 0, 0, length)
    end
  ensure
    buffer&.free
  end if /mswin|mingw/ =~ RUBY_PLATFORM

  def test_read_with_offset
    hello_world_tempfile do |io|
      buffer = IO::Buffer.new(128)
      buffer.read(io, 6)
      assert_equal "Hello", buffer.get_string(6, 5)
    end
  end

  def test_read_with_length_and_offset
    hello_world_tempfile(100) do |io|
      buffer = IO::Buffer.new(1024)
      # Only read 24 bytes from the file, as we are starting at offset 1000 in the buffer.
      assert_equal 24, buffer.read(io, 1000)
      assert_equal "Hello World", buffer.get_string(1000, 11)
    end
  end

  def test_write
    io = Tempfile.new

    buffer = IO::Buffer.new(128)
    buffer.set_string("Hello")
    buffer.write(io)

    io.seek(0)
    assert_equal "Hello", io.read(5)
  ensure
    io.close!
  end

  def test_write_with_length_and_offset
    io = Tempfile.new

    buffer = IO::Buffer.new(5)
    buffer.set_string("Hello")
    buffer.write(io, 1, 4)

    io.seek(0)
    assert_equal "ello", io.read(4)
  ensure
    io.close!
  end

  def test_write_with_length_over_4gb
    omit "32-bit size_t" if RbConfig::SIZEOF["size_t"] < 8
    length = 2**32 + 1
    begin
      buffer = IO::Buffer.new(length)
    rescue SystemCallError
      omit "cannot allocate #{length} bytes"
    end
    File.open(File::NULL, "wb") do |io|
      assert_operator buffer.write(io, 0, length), :>, 1
      assert_operator buffer.pwrite(io, 0, 0, length), :>, 1
    end
  ensure
    buffer&.free
  end if /mswin|mingw/ =~ RUBY_PLATFORM

  def test_zero_length_io
    io = Tempfile.new

    assert_zero_length_io = proc do |buffer, offset = 0|
      assert_equal 0, buffer.read(io, offset, 0)
      assert_equal 0, buffer.pread(io, 0, offset, 0)
      assert_equal 0, buffer.write(io, offset, 0)
      assert_equal 0, buffer.pwrite(io, 0, offset, 0)
    end

    buffer = IO::Buffer.new(0)
    assert_predicate buffer, :null?
    assert_zero_length_io.call(buffer)

    IO::Buffer.for("") do |buffer|
      refute_predicate buffer, :null?
      assert_zero_length_io.call(buffer)
    end

    buffer = IO::Buffer.new(8)
    assert_zero_length_io.call(buffer, buffer.size)
  ensure
    io.close!
  end

  def test_pread
    io = Tempfile.new
    io.write("Hello World")
    io.seek(0)

    buffer = IO::Buffer.new(128)
    buffer.pread(io, 6, 0, 5)

    assert_equal "World", buffer.get_string(0, 5)
    assert_equal 0, io.tell
  ensure
    io.close!
  end

  def test_pread_offset
    io = Tempfile.new
    io.write("Hello World")
    io.seek(0)

    buffer = IO::Buffer.new(128)
    buffer.pread(io, 6, 6, 5)

    assert_equal "World", buffer.get_string(6, 5)
    assert_equal 0, io.tell
  ensure
    io.close!
  end

  def test_pwrite
    io = Tempfile.new

    buffer = IO::Buffer.new(128)
    buffer.set_string("World")
    buffer.pwrite(io, 6, 0, 5)

    assert_equal 0, io.tell

    io.seek(6)
    assert_equal "World", io.read(5)
  ensure
    io.close!
  end

  def test_pwrite_offset
    io = Tempfile.new

    buffer = IO::Buffer.new(128)
    buffer.set_string("Hello World")
    buffer.pwrite(io, 6, 6, 5)

    assert_equal 0, io.tell

    io.seek(6)
    assert_equal "World", io.read(5)
  ensure
    io.close!
  end

  def test_operators
    source = IO::Buffer.for("1234123412")
    mask = IO::Buffer.for("133\x00")

    assert_equal IO::Buffer.for("123\x00123\x0012"), (source & mask)
    assert_equal IO::Buffer.for("1334133413"), (source | mask)
    assert_equal IO::Buffer.for("\x00\x01\x004\x00\x01\x004\x00\x01"), (source ^ mask)
    assert_equal IO::Buffer.for("\xce\xcd\xcc\xcb\xce\xcd\xcc\xcb\xce\xcd"), ~source
  end

  def test_inplace_operators
    source = IO::Buffer.for("1234123412")
    mask = IO::Buffer.for("133\x00")

    assert_equal IO::Buffer.for("123\x00123\x0012"), source.dup.and!(mask)
    assert_equal IO::Buffer.for("1334133413"), source.dup.or!(mask)
    assert_equal IO::Buffer.for("\x00\x01\x004\x00\x01\x004\x00\x01"), source.dup.xor!(mask)
    assert_equal IO::Buffer.for("\xce\xcd\xcc\xcb\xce\xcd\xcc\xcb\xce\xcd"), source.dup.not!
  end

  [:and!, :or!, :xor!].each do |operation|
    define_method("test_#{operation.to_s.delete('!')}_empty_range_does_not_overlap") do
      buffer = IO::Buffer.new(8)
      buffer.set_string("abcdefgh")
      [0, 4, 8].each do |offset|
        view = buffer.slice(offset, 0)
        refute_predicate view, :null?
        assert_nothing_raised do
          assert_same view, view.public_send(operation, buffer)
        end
        assert_predicate view, :empty?
        assert_equal "abcdefgh", buffer.get_string
      end
    ensure
      buffer&.free
    end
  end

  def test_inplace_operators_reject_nonempty_overlap
    buffer = IO::Buffer.new(8)
    buffer.set_string("abcdefgh")
    ranges = [
      [[0, 4], [0, 4]],
      [[0, 4], [2, 4]],
      [[2, 4], [0, 4]],
      [[1, 6], [2, 2]],
      [[2, 2], [1, 6]],
    ]
    [:and!, :or!, :xor!].each do |operation|
      ranges.each do |left, right|
        error = assert_raise(IO::Buffer::MaskError) do
          buffer.slice(*left).public_send(operation, buffer.slice(*right))
        end
        assert_equal "Mask overlaps source buffer!", error.message
      end
      assert_equal "abcdefgh", buffer.get_string
    end
  ensure
    buffer&.free
  end

  def test_inplace_operators_accept_disjoint_ranges
    buffer = IO::Buffer.new(8)
    ranges = [
      [[0, 4], [4, 4]],
      [[4, 4], [0, 4]],
      [[0, 2], [6, 2]],
      [[6, 2], [0, 2]],
    ]
    [:and!, :or!, :xor!].each do |operation|
      ranges.each do |left, right|
        buffer.set_string("abcdefgh")
        target = buffer.slice(*left)
        mask = buffer.slice(*right)
        original_mask = mask.get_string
        assert_same target, target.public_send(operation, mask)
        assert_equal original_mask, mask.get_string
      end
    end
  ensure
    buffer&.free
  end

  def test_inplace_operators_still_reject_empty_masks
    buffer = IO::Buffer.new(8)
    buffer.set_string("abcdefgh")
    [:and!, :or!, :xor!].each do |operation|
      [buffer, buffer.slice(4, 0)].each do |target|
        error = assert_raise(IO::Buffer::MaskError) do
          target.public_send(operation, buffer.slice(4, 0))
        end
        assert_equal "Zero-length mask given!", error.message
      end
    end
    assert_equal "abcdefgh", buffer.get_string
  ensure
    buffer&.free
  end

  def test_operators_raise_on_freed_self
    inner = IO::Buffer.new(IO::Buffer::PAGE_SIZE)
    slice = inner.slice(0, 8)
    inner.free

    mask = IO::Buffer.for("ABCDEFGH")
    assert_raise(IO::Buffer::InvalidatedError) { slice & mask }
    assert_raise(IO::Buffer::InvalidatedError) { slice | mask }
    assert_raise(IO::Buffer::InvalidatedError) { slice ^ mask }
    assert_raise(IO::Buffer::InvalidatedError) { ~slice }

    assert_raise(IO::Buffer::InvalidatedError) { slice.and!(mask) }
    assert_raise(IO::Buffer::InvalidatedError) { slice.or!(mask) }
    assert_raise(IO::Buffer::InvalidatedError) { slice.xor!(mask) }
  end

  def test_operators_raise_on_freed_mask
    inner = IO::Buffer.new(IO::Buffer::PAGE_SIZE)
    mask_slice = inner.slice(0, 8)
    inner.free

    source = IO::Buffer.for("ABCDEFGH")
    assert_raise(IO::Buffer::InvalidatedError) { source & mask_slice }
    assert_raise(IO::Buffer::InvalidatedError) { source | mask_slice }
    assert_raise(IO::Buffer::InvalidatedError) { source ^ mask_slice }

    source = source.dup
    assert_raise(IO::Buffer::InvalidatedError) { source.and!(mask_slice) }
    assert_raise(IO::Buffer::InvalidatedError) { source.or!(mask_slice) }
    assert_raise(IO::Buffer::InvalidatedError) { source.xor!(mask_slice) }
  end

  def test_bit_count
    # All ones: 8 bits set per byte
    assert_equal 8,  IO::Buffer.for("\xFF").bit_count
    # All zeros: no bits set
    assert_equal 0,  IO::Buffer.for("\x00").bit_count
    # Mixed: 0xFF (8) + 0x00 (0) + 0x0F (4) = 12
    assert_equal 12, IO::Buffer.for("\xFF\x00\x0F").bit_count
    # Subrange: offset=0, length=1 => 0xFF => 8
    assert_equal 8,  IO::Buffer.for("\xFF\x00\x0F").bit_count(0, 1)
    # Subrange: offset=1, length=1 => 0x00 => 0
    assert_equal 0,  IO::Buffer.for("\xFF\x00\x0F").bit_count(1, 1)
    # Subrange: offset=2, length=1 => 0x0F => 4
    assert_equal 4,  IO::Buffer.for("\xFF\x00\x0F").bit_count(2, 1)
    # Subrange: offset=1, length=2 => 0x00 + 0x0F = 4
    assert_equal 4,  IO::Buffer.for("\xFF\x00\x0F").bit_count(1, 2)
    # Empty buffer: 0
    assert_equal 0,  IO::Buffer.new(0).bit_count
    # 8-byte aligned: 8 bytes of 0xFF => 64 bits
    assert_equal 64, IO::Buffer.for("\xFF" * 8).bit_count
    # Cross 8-byte boundary: 9 bytes of 0xFF => 72 bits
    assert_equal 72, IO::Buffer.for("\xFF" * 9).bit_count
    # offset=0 with no length => defaults to full buffer:
    assert_equal 12, IO::Buffer.for("\xFF\x00\x0F").bit_count(0)
    # offset=1 with no length => 0x00 + 0x0F = 4:
    assert_equal 4,  IO::Buffer.for("\xFF\x00\x0F").bit_count(1)
    # Out-of-range raises
    assert_raise(ArgumentError) { IO::Buffer.for("\xFF").bit_count(0, 2) }
    assert_raise(ArgumentError) { IO::Buffer.for("\xFF").bit_count(1, 1) }
  end

  def test_index_integer
    buffer = IO::Buffer.for("Hello World")

    assert_equal 4,  buffer.index("o".ord)
    assert_equal 0,  buffer.index("H".ord)
    assert_equal 10, buffer.index("d".ord)
    assert_nil       buffer.index("!".ord)

    # NUL is an ordinary byte here, not a terminator:
    assert_equal 5, IO::Buffer.for("Hello\x00World").index(0)
  end

  def test_index_string
    buffer = IO::Buffer.for("Hello World")

    assert_equal 0,  buffer.index("Hello")
    assert_equal 6,  buffer.index("World")
    assert_equal 4,  buffer.index("o")
    assert_equal 0,  buffer.index("Hello World")
    assert_nil       buffer.index("world")
    assert_nil       buffer.index("Hello!")

    assert_equal 6, buffer.index("World".dup.force_encoding(Encoding::UTF_8))
  end

  def test_index_string_long
    # Values longer than SIZEOF_VALUE take a different search path internally:
    buffer = IO::Buffer.for(("x" * 100) + "abcdefghijklmnop" + ("y" * 100))

    assert_equal 100, buffer.index("abcdefghijklmnop")
    assert_nil        buffer.index("abcdefghijklmnopq")
  end

  def test_index_binary
    buffer = IO::Buffer.for("\x00\x01\xFF\xFE\x00\x01")

    assert_equal 2, buffer.index("\xFF\xFE".b)
    assert_equal 0, buffer.index("\x00\x01".b)
    assert_equal 4, buffer.index("\x00\x01".b, 1)
  end

  def test_index_buffer
    buffer = IO::Buffer.for("Hello World")

    assert_equal 6, buffer.index(IO::Buffer.for("World"))
    assert_equal 3, buffer.index(IO::Buffer.for("lo W"))
    assert_equal 4, buffer.index(IO::Buffer.for("o"))
    assert_nil      buffer.index(IO::Buffer.for("world"))

    assert_equal 6, buffer.index(buffer.slice(6, 5))
  end

  def test_index_invalid_object
    buffer = IO::Buffer.for("Hello World")

    assert_raise_with_message(TypeError, "expected Integer, String or IO::Buffer, not Symbol") { buffer.index(:World) }
    assert_raise(TypeError) { buffer.index(nil) }
    assert_raise(TypeError) { buffer.index(1.0) }

    assert_raise(ArgumentError) { buffer.index(256) }
    assert_raise(ArgumentError) { buffer.index(-1) }
  end

  def test_index_slice
    buffer = IO::Buffer.for("Hello World")
    slice = buffer.slice(6, 5)

    # Offsets are relative to the slice, not to the underlying buffer:
    assert_equal 1, slice.index("o")
    assert_equal 0, slice.index("World")
    assert_nil      slice.index("Hello")
    assert_nil      slice.index("H")
  end

  def test_index_offset
    buffer = IO::Buffer.for("Hello World")

    # The result is relative to the start of the buffer, not to the offset:
    assert_equal 4, buffer.index("o", 0)
    assert_equal 4, buffer.index("o", 4)
    assert_equal 7, buffer.index("o", 5)
    assert_nil      buffer.index("o", 8)

    # An offset equal to the size searches an empty range:
    assert_nil buffer.index("o", buffer.size)
  end

  def test_index_length
    buffer = IO::Buffer.for("Hello World")

    assert_equal 4, buffer.index("o", 0, 5)
    assert_nil      buffer.index("o", 0, 4)
    assert_equal 7, buffer.index("o", 5, 3)
    assert_nil      buffer.index("o", 5, 2)

    # The search value must fit entirely within the range:
    assert_equal 6, buffer.index("World", 0, 11)
    assert_nil      buffer.index("World", 0, 10)

    assert_nil buffer.index("H", 0, 0)
  end

  def test_index_empty_object
    buffer = IO::Buffer.for("Hello World")

    assert_equal 0, buffer.index("")
    assert_equal 3, buffer.index("", 3)
    assert_equal 11, buffer.index("", buffer.size)
    assert_equal 3, buffer.index("", 3, 0)
    assert_equal 0, buffer.index(IO::Buffer.new(0))

    assert_equal 0, IO::Buffer.new(0).index("")
  end

  def test_index_object_longer_than_range
    buffer = IO::Buffer.for("Hello")

    assert_nil buffer.index("Hello World")
    assert_nil buffer.index("Hello", 1)
    assert_nil buffer.index("ello", 0, 4)
    assert_nil IO::Buffer.new(0).index("H")
  end

  def test_index_out_of_range
    buffer = IO::Buffer.for("Hello World")

    # Following String#index, an offset past the end does not match, and a
    # length past the end searches to the end of the buffer:
    assert_nil      buffer.index("o", 12)
    assert_nil      buffer.index("", 12)
    assert_equal 4, buffer.index("o", 0, 12)
    assert_equal 7, buffer.index("o", 6, 6)
    assert_equal 6, buffer.index("World", 0, 100)

    # Negative offsets and lengths remain an error:
    assert_raise(ArgumentError) { buffer.index("o", -1) }
    assert_raise(ArgumentError) { buffer.index("o", 0, -1) }
    assert_raise(ArgumentError) { buffer.index("o", 12, -1) }
  end

  def test_index_freed
    buffer = IO::Buffer.new(128)
    buffer.set_string("Hello World")
    buffer.free

    # A freed buffer is empty rather than invalid, so there is nothing to find:
    assert_nil buffer.index("World")
    assert_equal 0, buffer.index("")
    assert_nil buffer.index("World", 1)
    assert_nil buffer.index("", 1)
  end

  def test_index_invalidated
    inner = IO::Buffer.new(IO::Buffer::PAGE_SIZE)
    slice = inner.slice(0, 16)
    inner.free

    assert_raise(IO::Buffer::InvalidatedError) { slice.index("A") }

    inner2 = IO::Buffer.new(IO::Buffer::PAGE_SIZE)
    object = inner2.slice(0, 16)
    inner2.free

    assert_raise(IO::Buffer::InvalidatedError) { IO::Buffer.for("Hello World").index(object) }
  end

  def test_shared
    message = "Hello World"
    buffer = IO::Buffer.new(64, IO::Buffer::MAPPED | IO::Buffer::SHARED)

    pid = fork do
      buffer.set_string(message)
    end

    Process.wait(pid)
    string = buffer.get_string(0, message.bytesize)
    assert_equal message, string
  rescue NotImplementedError
    omit "Fork/shared memory is not supported."
  end

  def test_readonly_private_file_mapping
    Tempfile.create do |file|
      file.write("test")
      file.flush

      File.open(file.path, "rb") do |input|
        buffer = IO::Buffer.map(input, nil, 0, IO::Buffer::READONLY | IO::Buffer::PRIVATE)
        begin
          assert_predicate buffer, :private?
          assert_predicate buffer, :readonly?
          assert_equal "test", buffer.get_string
          assert_raise(IO::Buffer::AccessError) { buffer.set_string("X") }
        ensure
          buffer.free
        end

        assert_predicate buffer, :null?
        assert_equal 0, buffer.size
        assert_raise(ArgumentError) { buffer.get_value(:U8, 0) }
      end
    end
  end

  def test_private
    Tempfile.create(%w"buffer .txt") do |file|
      file.write("Hello World")

      buffer = IO::Buffer.map(file, nil, 0, IO::Buffer::PRIVATE)
      begin
        assert_predicate buffer, :private?
        refute_predicate buffer, :readonly?

        buffer.set_string("J")
        assert_equal "Jello World", buffer.get_string

        # It was not changed because the mapping was private:
        file.seek(0)
        assert_equal "Hello World", file.read
      ensure
        buffer&.free
      end
    end
  end

  def test_resize_private_file_mapping_beyond_end_of_file
    Tempfile.create(%w"buffer .txt") do |file|
      file.write("Hello World")
      file.flush

      buffer = IO::Buffer.map(file, nil, 0, IO::Buffer::PRIVATE)
      begin
        buffer.set_string("J")
        size = IO::Buffer::PAGE_SIZE * 3
        buffer.resize(size)
        assert_equal size, buffer.size
        assert_equal "Jello World", buffer.get_string(0, 11)
        assert_equal "\0" * (size - 11), buffer.get_string(11)

        file.seek(0)
        assert_equal "Hello World", file.read
      ensure
        buffer&.free
      end
    end
  end

  def test_empty_views_do_not_overlap_nonempty_masks
    buffer = IO::Buffer.new(8)
    buffer.set_string("abcdefgh")
    [:and!, :or!, :xor!].each do |operation|
      [0, 4, 8].each do |offset|
        view = buffer.slice(offset, 0)
        assert_same view, view.public_send(operation, buffer)
        assert_predicate view, :empty?
        assert_equal "abcdefgh", buffer.get_string
      end
      assert_raise(IO::Buffer::MaskError) {buffer.slice(2, 2).public_send(operation, buffer)}
      assert_raise(IO::Buffer::MaskError) {buffer.public_send(operation, buffer.slice(0, 0))}
    end
  ensure
    buffer&.free
  end

  def test_copy_overlapped_fwd
    buf = IO::Buffer.for('0123456789').dup
    buf.copy(buf, 3, 7)
    assert_equal '0120123456', buf.get_string
  end

  def test_copy_overlapped_bwd
    buf = IO::Buffer.for('0123456789').dup
    buf.copy(buf, 0, 7, 3)
    assert_equal '3456789789', buf.get_string
  end

  def test_copy_null_destination
    buf = IO::Buffer.new(0)
    assert_predicate buf, :null?
    buf.copy(IO::Buffer.for('a'), 0, 0)
    assert_predicate buf, :empty?
  end

  def test_copy_null_source
    buf = IO::Buffer.for('a').dup
    src = IO::Buffer.new(0)
    assert_predicate src, :null?
    buf.copy(src, 0, 0)
    assert_equal 'a', buf.get_string
  end

  def test_set_string_overlapped_fwd
    str = +'0123456789'
    IO::Buffer.for(str) do |buf|
      buf.set_string(str, 3, 7)
    end
    assert_equal '0120123456', str
  end

  def test_set_string_overlapped_bwd
    str = +'0123456789'
    IO::Buffer.for(str) do |buf|
      buf.set_string(str, 0, 7, 3)
    end
    assert_equal '3456789789', str
  end

  def test_set_string_null_destination
    buf = IO::Buffer.new(0)
    assert_predicate buf, :null?
    buf.set_string('a', 0, 0)
    assert_predicate buf, :empty?
  end

  def test_set_string_source_modified_during_copy
    size = 64 * 1024 * 1024
    buffer = IO::Buffer.new(size)
    source = "A" * size

    writer = Thread.new {buffer.set_string(source)}
    # The buffer is locked while the copy is running without the GVL.
    Thread.pass until buffer.locked? || !writer.alive?
    source.replace("") if buffer.locked?
    replacement = "B" * size

    assert_equal size, writer.value
    assert_equal size, buffer.get_string.count("A")
    assert_equal size, replacement.bytesize
  ensure
    writer&.join
    buffer&.free
  end

  def test_set_string_resize_race
    assert_normal_exit("#{<<-"begin;"}\n#{<<-'end;'}")
    begin;
      buf = IO::Buffer.new(64 * 1024 * 1024)
      src = "x" * (64 * 1024 * 1024)

      stop = false
      writer = Thread.new do
        until stop
          begin
            buf.set_string(src)
          rescue ArgumentError
          end
        end
      end

      resizer = Thread.new do
        until stop
          buf.resize(8)
          buf.resize(64 * 1024 * 1024)
        end
      end

      sleep 0.5
      stop = true
      writer.join
      resizer.join
    end;
  end

  def test_set_string_unlocks_after_large_bounds_error
    buffer = IO::Buffer.new(16)

    assert_raise(ArgumentError) {buffer.set_string("A" * (2 * 1024 * 1024))}
    refute_predicate buffer, :locked?
  end

  def test_set_string_unlocks_after_interrupt
    size = 64 * 1024 * 1024
    buffer = IO::Buffer.new(size)
    source = "A" * size

    writer = Thread.new {buffer.set_string(source)}
    # The buffer is locked while the copy is running without the GVL.
    Thread.pass until buffer.locked? || !writer.alive?
    writer.kill
    writer.join

    refute_predicate buffer, :locked?
  end

  # https://bugs.ruby-lang.org/issues/21210
  def test_bug_21210
    omit "compaction is not supported on this platform" unless GC.respond_to?(:compact)

    str = +"hello"
    buf = IO::Buffer.for(str)
    assert_predicate buf, :valid?

    GC.verify_compaction_references(expand_heap: true, toward: :empty)

    assert_predicate buf, :valid?
  end

  def test_128_bit_integers
    buffer = IO::Buffer.new(32)

    # Test unsigned 128-bit integers
    test_values_u128 = [
      0,
      1,
      2**64 - 1,
      2**64,
      2**127 - 1,
      2**128 - 1,
    ]

    test_values_u128.each do |value|
      buffer.set_value(:u128, 0, value)
      assert_equal value, buffer.get_value(:u128, 0), "u128: #{value}"

      buffer.set_value(:U128, 0, value)
      assert_equal value, buffer.get_value(:U128, 0), "U128: #{value}"
    end

    # Test signed 128-bit integers
    test_values_s128 = [
      -2**127,
      -2**63 - 1,
      -1,
      0,
      1,
      2**63,
      2**127 - 1,
    ]

    test_values_s128.each do |value|
      buffer.set_value(:s128, 0, value)
      assert_equal value, buffer.get_value(:s128, 0), "s128: #{value}"

      buffer.set_value(:S128, 0, value)
      assert_equal value, buffer.get_value(:S128, 0), "S128: #{value}"
    end

    # Test size_of
    assert_equal 16, IO::Buffer.size_of(:u128)
    assert_equal 16, IO::Buffer.size_of(:U128)
    assert_equal 16, IO::Buffer.size_of(:s128)
    assert_equal 16, IO::Buffer.size_of(:S128)
    assert_equal 32, IO::Buffer.size_of([:u128, :u128])
  end

  def test_integer_endianness_swapping
    # Test that byte order is swapped correctly for all signed and unsigned integers > 1 byte
    host_is_le = IO::Buffer::HOST_ENDIAN == IO::Buffer::LITTLE_ENDIAN
    host_is_be = IO::Buffer::HOST_ENDIAN == IO::Buffer::BIG_ENDIAN

    # Test values that will produce different byte patterns when swapped
    # Format: [little_endian_type, big_endian_type, test_value, expected_swapped_value]
    # expected_swapped_value is the result when writing as le_type and reading as be_type
    # (or vice versa) on a little-endian host
    test_cases = [
      [:u16, :U16, 0x1234, 0x3412],
      [:s16, :S16, 0x1234, 0x3412],
      [:u32, :U32, 0x12345678, 0x78563412],
      [:s32, :S32, 0x12345678, 0x78563412],
      [:u64, :U64, 0x0123456789ABCDEF, 0xEFCDAB8967452301],
      [:s64, :S64, 0x0123456789ABCDEF, -1167088121787636991],
      [:u128, :U128, 0x0123456789ABCDEF0123456789ABCDEF, 0xEFCDAB8967452301EFCDAB8967452301],
      [:u128, :U128, 0x0123456789ABCDEFFEDCBA9876543210, 0x1032547698BADCFEEFCDAB8967452301],
      [:u128, :U128, 0xFEDCBA98765432100123456789ABCDEF, 0xEFCDAB89674523011032547698BADCFE],
      [:u128, :U128, 0x123456789ABCDEF0FEDCBA9876543210, 0x1032547698BADCFEF0DEBC9A78563412],
      [:s128, :S128, 0x0123456789ABCDEF0123456789ABCDEF, -21528975894082904073953971026863512831],
      [:s128, :S128, 0x0123456789ABCDEFFEDCBA9876543210, 0x1032547698BADCFEEFCDAB8967452301],
    ]

    test_cases.each do |le_type, be_type, value, expected_swapped|
      buffer_size = IO::Buffer.size_of(le_type)
      buffer = IO::Buffer.new(buffer_size * 2)

      # Test little-endian round-trip
      buffer.set_value(le_type, 0, value)
      result_le = buffer.get_value(le_type, 0)
      assert_equal value, result_le, "#{le_type}: round-trip failed"

      # Test big-endian round-trip
      buffer.set_value(be_type, buffer_size, value)
      result_be = buffer.get_value(be_type, buffer_size)
      assert_equal value, result_be, "#{be_type}: round-trip failed"

      # Verify byte patterns are different when endianness differs from host
      if host_is_le
        # On little-endian host: le_type should match host, be_type should be swapped
        # So the byte patterns should be different (unless value is symmetric)
        # Read back with opposite endianness to verify swapping
        result_le_read_as_be = buffer.get_value(be_type, 0)
        result_be_read_as_le = buffer.get_value(le_type, buffer_size)

        # The swapped reads should NOT equal the original value (unless it's symmetric)
        # For most values, this will be different
        if value != 0 && value != -1 && value.abs != 1
          refute_equal value, result_le_read_as_be, "#{le_type} written, read as #{be_type} should be swapped on LE host"
          refute_equal value, result_be_read_as_le, "#{be_type} written, read as #{le_type} should be swapped on LE host"
        end

        # Verify that reading back with correct endianness works
        assert_equal value, buffer.get_value(le_type, 0), "#{le_type} should read correctly on LE host"
        assert_equal value, buffer.get_value(be_type, buffer_size), "#{be_type} should read correctly on LE host (with swapping)"
      elsif host_is_be
        # On big-endian host: be_type should match host, le_type should be swapped
        result_le_read_as_be = buffer.get_value(be_type, 0)
        result_be_read_as_le = buffer.get_value(le_type, buffer_size)

        # The swapped reads should NOT equal the original value (unless it's symmetric)
        if value != 0 && value != -1 && value.abs != 1
          refute_equal value, result_le_read_as_be, "#{le_type} written, read as #{be_type} should be swapped on BE host"
          refute_equal value, result_be_read_as_le, "#{be_type} written, read as #{le_type} should be swapped on BE host"
        end

        # Verify that reading back with correct endianness works
        assert_equal value, buffer.get_value(be_type, buffer_size), "#{be_type} should read correctly on BE host"
        assert_equal value, buffer.get_value(le_type, 0), "#{le_type} should read correctly on BE host (with swapping)"
      end

      # Verify that when we write with one endianness and read with the opposite,
      # we get the expected swapped value
      buffer.set_value(le_type, 0, value)
      swapped_value_le_to_be = buffer.get_value(be_type, 0)
      assert_equal expected_swapped, swapped_value_le_to_be, "#{le_type} written, read as #{be_type} should produce expected swapped value"

      # Also verify the reverse direction
      buffer.set_value(be_type, buffer_size, value)
      swapped_value_be_to_le = buffer.get_value(le_type, buffer_size)
      assert_equal expected_swapped, swapped_value_be_to_le, "#{be_type} written, read as #{le_type} should produce expected swapped value"

      # Verify that writing the swapped value back and reading with original endianness
      # gives us the original value (double-swap should restore original)
      buffer.set_value(be_type, 0, swapped_value_le_to_be)
      round_trip_value = buffer.get_value(le_type, 0)
      assert_equal value, round_trip_value, "#{le_type}/#{be_type}: double-swap should restore original value"
    end
  end

  class Bug21882 < RuntimeError; end
  def test_locked_exception
    buf = IO::Buffer.new(10)
    assert_raise(Bug21882, '#locked should propagate exception') do
      buf.locked { raise Bug21882 }
    end

    # should be unlocked now and can be locked again
    refute_predicate buf, :locked?
    buf.locked { }
  end

  def test_locked_break
    buf = IO::Buffer.new(10)
    assert_equal :ok, (buf.locked { break :ok })

    # should be unlocked now and can be locked again
    refute_predicate buf, :locked?
    buf.locked { }
  end

  def test_locked_throw
    buf = IO::Buffer.new(10)
    assert_equal :ok, (catch(:bug21882) { buf.locked { throw :bug21882, :ok } })

    # should be unlocked now and can be locked again
    refute_predicate buf, :locked?
    buf.locked { }
  end

  def test_hexdump_default_width
    buffer = IO::Buffer.for("Hello World")
    hexdump = buffer.hexdump
    assert_include hexdump, "Hello World"
    assert_include hexdump, "0x00000000"
  end

  def test_hexdump_custom_width
    buffer = IO::Buffer.for("A" * 64)
    hexdump = buffer.hexdump(0, 64, 32)
    assert_include hexdump, "0x00000000"
    assert_include hexdump, "0x00000020"
  end

  def test_hexdump_maximum_width
    buffer = IO::Buffer.for("A" * 2048)
    # Maximum width is 1024
    hexdump = buffer.hexdump(0, 1024, 1024)
    assert_include hexdump, "0x00000000"
  end

  def test_hexdump_width_too_large
    buffer = IO::Buffer.for("A")
    # Width exceeding maximum (1024) should raise ArgumentError
    assert_raise(ArgumentError) do
      buffer.hexdump(0, 1, 1025)
    end
  end

  def test_hexdump_width_negative
    buffer = IO::Buffer.for("A")
    assert_raise(ArgumentError) do
      buffer.hexdump(0, 1, -1)
    end
  end

  def test_hexdump_width_zero
    buffer = IO::Buffer.for("A")
    # Width must be at least 1
    assert_raise(ArgumentError) do
      buffer.hexdump(0, 1, 0)
    end
  end

  def test_memory_view_null
    buffer = IO::Buffer.new(0)
    assert_false(MemoryViewTestUtils.available?(buffer))
  end

  def test_memory_view_available
    buffer = IO::Buffer.new(8)
    assert_true(MemoryViewTestUtils.available?(buffer))
  end

  def test_memory_view_get_simple
    data = +"\x00\x01\x02\x03"
    IO::Buffer.for(data) do |buffer|
      info = MemoryViewTestUtils.get_memory_view_info(buffer)
      assert_equal({
                     obj: buffer,
                     byte_size: data.bytesize,
                     readonly: true,
                     format: nil,
                     item_size: 1,
                     ndim: 1,
                     shape: nil,
                     strides: nil,
                     sub_offsets: nil,
                   },
                   info)
    end
  end

  def test_memory_view_get_writable
    data = +"\x00\x01\x02\x03"
    IO::Buffer.for(data) do |buffer|
      flags = MemoryViewTestUtils::WRITABLE
      info = MemoryViewTestUtils.get_memory_view_info(buffer, flags)
      assert_equal({
                     obj: buffer,
                     byte_size: data.bytesize,
                     readonly: false,
                     format: nil,
                     item_size: 1,
                     ndim: 1,
                     shape: nil,
                     strides: nil,
                     sub_offsets: nil,
                   },
                   info)
    end
  end

  def test_memory_view_get_format
    data = "\x00\x01\x02\x03".freeze
    IO::Buffer.for(data) do |buffer|
      flags = MemoryViewTestUtils::FORMAT
      info = MemoryViewTestUtils.get_memory_view_info(buffer, flags)
      assert_equal({
                     obj: buffer,
                     byte_size: data.bytesize,
                     readonly: true,
                     format: "C",
                     item_size: 1,
                     ndim: 1,
                     shape: nil,
                     strides: nil,
                     sub_offsets: nil,
                   },
                   info)
    end
  end

  def test_memory_view_get_multi_dimensional
    data = "\x00\x01\x02\x03".freeze
    IO::Buffer.for(data) do |buffer|
      flags = MemoryViewTestUtils::MULTI_DIMENSIONAL
      info = MemoryViewTestUtils.get_memory_view_info(buffer, flags)
      assert_equal({
                     obj: buffer,
                     byte_size: data.bytesize,
                     readonly: true,
                     format: nil,
                     item_size: 1,
                     ndim: 1,
                     shape: [data.bytesize],
                     strides: nil,
                     sub_offsets: nil,
                   },
                   info)
    end
  end

  def test_memory_view_get_strides
    data = "\x00\x01\x02\x03".freeze
    IO::Buffer.for(data) do |buffer|
      flags = MemoryViewTestUtils::STRIDES
      info = MemoryViewTestUtils.get_memory_view_info(buffer, flags)
      assert_equal({
                     obj: buffer,
                     byte_size: data.bytesize,
                     readonly: true,
                     format: nil,
                     item_size: 1,
                     ndim: 1,
                     shape: [data.bytesize],
                     strides: [1],
                     sub_offsets: nil,
                   },
                   info)
    end
  end

  def test_memory_view_get_row_major
    data = "\x00\x01\x02\x03".freeze
    IO::Buffer.for(data) do |buffer|
      flags = MemoryViewTestUtils::ROW_MAJOR
      info = MemoryViewTestUtils.get_memory_view_info(buffer, flags)
      assert_equal({
                     obj: buffer,
                     byte_size: data.bytesize,
                     readonly: true,
                     format: nil,
                     item_size: 1,
                     ndim: 1,
                     shape: [data.bytesize],
                     strides: [1],
                     sub_offsets: nil,
                   },
                   info)
    end
  end

  def test_memory_view_get_column_major
    data = "\x00\x01\x02\x03".freeze
    IO::Buffer.for(data) do |buffer|
      flags = MemoryViewTestUtils::COLUMN_MAJOR
      info = MemoryViewTestUtils.get_memory_view_info(buffer, flags)
      assert_equal({
                     obj: buffer,
                     byte_size: data.bytesize,
                     readonly: true,
                     format: nil,
                     item_size: 1,
                     ndim: 1,
                     shape: [data.bytesize],
                     strides: [1],
                     sub_offsets: nil,
                   },
                   info)
    end
  end

  def test_memory_view_get_any_contiguous
    data = "\x00\x01\x02\x03".freeze
    IO::Buffer.for(data) do |buffer|
      flags = MemoryViewTestUtils::ANY_CONTIGUOUS
      info = MemoryViewTestUtils.get_memory_view_info(buffer, flags)
      assert_equal({
                     obj: buffer,
                     byte_size: data.bytesize,
                     readonly: true,
                     format: nil,
                     item_size: 1,
                     ndim: 1,
                     shape: [data.bytesize],
                     strides: [1],
                     sub_offsets: nil,
                   },
                   info)
    end
  end

  def test_memory_view_get_indirect
    data = "\x00\x01\x02\x03".freeze
    IO::Buffer.for(data) do |buffer|
      flags = MemoryViewTestUtils::INDIRECT
      info = MemoryViewTestUtils.get_memory_view_info(buffer, flags)
      assert_equal({
                     obj: buffer,
                     byte_size: data.bytesize,
                     readonly: true,
                     format: nil,
                     item_size: 1,
                     ndim: 1,
                     shape: [data.bytesize],
                     strides: [1],
                     sub_offsets: nil,
                   },
                   info)
    end
  end

  def test_memory_view_readonly
    data = "\x00\x01\x02\x03".freeze
    buffer = IO::Buffer.for(data)
    # rb_memory_view_get(RUBY_MEMORY_VIEW_WRITABLE) is failed with
    # readonly IO::Buffer.
    assert_nil(MemoryViewTestUtils.set_data(buffer, 1, 0x11))
    assert_equal(data, MemoryViewTestUtils.get_data(buffer, 0..(data.bytesize)))
  end

  def test_memory_view_writable
    IO::Buffer.for(+"\x00\x01\x02\x03") do |buffer|
      assert_true(MemoryViewTestUtils.set_data(buffer, 1, 0x11))
      assert_equal(0x11, buffer.get_value(:U8, 1))
    end
  end

  def test_memory_view_locked
    IO::Buffer.for("\x00\x01\x02\x03".freeze) do |buffer|
      flags = MemoryViewTestUtils::SIMPLE
      MemoryViewTestUtils.get(buffer, flags) do
        assert_predicate buffer, :locked?
      end
      refute_predicate buffer, :locked?
    end
  end

  def test_memory_view_nested_locked
    IO::Buffer.for("\x00\x01\x02\x03".freeze) do |buffer|
      flags = MemoryViewTestUtils::SIMPLE
      MemoryViewTestUtils.get(buffer, flags) do
        MemoryViewTestUtils.get(buffer, flags) do
          assert_predicate buffer, :locked?
        end
        assert_predicate buffer, :locked?
      end
      refute_predicate buffer, :locked?
    end
  end

  def test_memory_view_sliced_nested_locked
    IO::Buffer.for("\x00\x01\x02\x03".freeze) do |buffer|
      sliced = buffer.slice(1, 2)
      flags = MemoryViewTestUtils::SIMPLE
      MemoryViewTestUtils.get(sliced, flags) do
        MemoryViewTestUtils.get(sliced, flags) do
          assert_predicate sliced, :locked?
          assert_predicate buffer, :locked?
        end
        assert_predicate sliced, :locked?
        assert_predicate buffer, :locked?
      end
      refute_predicate sliced, :locked?
      refute_predicate buffer, :locked?
    end
  end
end
