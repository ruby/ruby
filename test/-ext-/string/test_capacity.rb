# frozen_string_literal: true
require 'test/unit'
require '-test-/string'
require 'rbconfig/sizeof'
require 'objspace'

class Test_StringCapacity < Test::Unit::TestCase
  UNICODE_ENCODINGS = %w[UTF-8 UTF-16BE UTF-16LE UTF-32BE UTF-32LE].freeze

  def test_capacity_embedded
    assert_equal pool_slot_size(0) - embed_header_size - 1, capa('foo')
    assert_equal max_embed_len, capa('1' * max_embed_len)
    assert_include ((max_embed_len - 1)..max_embed_len), capa('1' * (max_embed_len - 1))
  end

  def test_capacity_shared
    source = ("a" * pool_slot_size(0)).freeze
    assert_equal 0, capa(Bug::String.rb_str_new_shared(source))
  end

  def test_capacity_normal
    assert_equal max_embed_len + 1, capa('1' * (max_embed_len + 1))
    assert_equal max_embed_len + 100, capa('1' * (max_embed_len + 100))
  end

  def test_s_new_capacity
    assert_equal("", String.new(capacity: 1000))
    assert_equal(String, String.new(capacity: 1000).class)
    assert_equal(10_000, capa(String.new(capacity: 10_000)))

    assert_equal("", String.new(capacity: -1000))
    assert_equal(capa(String.new(capacity: -10000)), capa(String.new(capacity: -1000)))
  end

  def test_io_read
    s = String.new(capacity: 1000)
    open(__FILE__) {|f|f.read(1024*1024, s)}
    assert_equal(1024*1024, capa(s))
    open(__FILE__) {|f|s = f.read(1024*1024)}
    assert_operator(capa(s), :<=, s.bytesize+4096)
  end

  def test_literal_capacity
    s = eval(%{
      # frozen_string_literal: true
      "#{"a" * (max_embed_len + 1)}"
    })
    assert_equal(s.length, capa(s))
  end

  def test_capacity_frozen
    s = String.new("I am testing", capacity: 1000)
    s << "a" * pool_slot_size(0)
    s.freeze
    assert_equal(s.length, capa(s))
  end

  def test_capacity_fstring
    s = String.new("a" * max_embed_len, capacity: max_embed_len * 3)
    s << "fstring capacity"
    s = -s
    assert_equal(s.length, capa(s))
  end

  # Temporarily handing a string's buffer over to a frozen shared root
  # (rb_str_tmp_frozen_acquire) uses an internal ASCII-8BIT string.  Use
  # UTF-16LE so that the terminator length of the root differs from the
  # terminator length of the string to verify that releasing the root restores
  # the capacity in the string's own encoding.
  def test_frozen_root_capacity_with_multibyte_terminator
    s = multibyte_terminator_string
    capacity = capa(s)
    assert_operator(capacity, :>=, s.bytesize)

    Bug::String.tmp_frozen_acquire_release(s)

    assert_equal(capacity, capa(s))
  end

  def test_frozen_root_no_embed_capacity_with_multibyte_terminator
    # This approximates heap strings returned by C extensions: non-embedded,
    # not shared, and with an exactly-sized external buffer.
    s = Bug::String.cstr_noembed(multibyte_terminator_string)
    capacity = capa(s)
    assert_operator(capacity, :>=, s.bytesize)

    Bug::String.no_gvl_safe_acquire_release(s)

    assert_equal(capacity, capa(s))
  end

  def test_no_gvl_safe_acquire_embeddable_shared_string
    # A short string sharing the buffer of a long one.
    s = ("a" * 10_000)[-300, 300]

    refute(Bug::String.no_gvl_safe_acquire_embedded?(s))
  end

  def test_no_gvl_safe_acquire_frozen_string_with_embedded_root
    # A frozen string sharing the buffer of an embedded one.
    s = ("a" * 300).dup.freeze

    refute(Bug::String.no_gvl_safe_acquire_embedded?(s))
  end

  def test_no_gvl_safe_acquire_terminated
    [
      # Embedded.
      +"a",
      # Embedded, filling its slot.
      "a" * (pool_slot_size(0) - embed_header_size - 1),
      # Heap allocated.
      "a" * 10_000,
      # Shared with a heap allocated root.
      ("a" * 10_000)[-5_000, 5_000],
      # Shared middle substring followed by a NUL byte.
      ("a" * 5_000 + "\0" + "a" * 5_000)[0, 5_000],
      # Middle substring, shared only with SHARABLE_MIDDLE_SUBSTRING.
      ("a" * 10_000)[0, 5_000],
      # Shared with an embedded root.
      ("a" * 300).dup.freeze,
      # Shared with an embedded root, with a multibyte terminator.
      ("a" * 100).encode("UTF-16LE").dup.freeze,
      # Interned.
      -("a" * 5_000),
    ].each do |s|
      assert(Bug::String.no_gvl_safe_acquire_terminated?(s), "#{s.encoding} #{s.bytesize}")
    end
  end

  def test_encode_bang_capacity_with_multibyte_terminator
    s = smallest_slot_utf16le_string
    assert(Bug::String.cstr_embedded?(s))

    s.encode!("UTF-8")

    # The UTF-8 form no longer fits in the slot so the buffer is on heap.
    refute(Bug::String.cstr_embedded?(s))

    # and sized precisely
    assert_equal(s.bytesize, capa(s))
  end

  # String#initialize sizes the buffer before it switches to the new encoding.
  # A capacity that needs the same buffer size under the new encoding's wider
  # terminator skips the reallocation, and the capacity must still be updated.
  def test_initialize_capacity_with_wider_terminator
    s = Bug::String.cstr_noembed("a" * 10_000)
    assert_equal(10_000, capa(s))

    # 9,997 bytes plus UTF-32LE's 4-byte terminator need the same 10,001 bytes.
    s.send(:initialize, capacity: 9_997, encoding: "UTF-32LE")
    assert_equal(9_997, capa(s))

    # Going back to a 1-byte terminator hands its 3 extra bytes to the capacity.
    s.force_encoding("BINARY")
    assert_equal(10_000, capa(s))
  end

  def test_concat_codepoint_preserves_reserved_capacity
    UNICODE_ENCODINGS.each do |enc|
      s = String.new(capacity: 4096, encoding: enc)
      capacity = capa(s)
      assert_operator(capacity, :>=, 4096, enc)

      s << 65
      assert_equal(capacity, capa(s), enc)
      assert_equal("A".encode(enc), s)
      assert_nil(Bug::String.cstr_term_char(s), enc)

      s.concat(0x1f601)
      assert_equal(capacity, capa(s), enc)
      assert_equal("A\u{1f601}".encode(enc), s)
      assert_nil(Bug::String.cstr_term_char(s), enc)
    end
  end

  def test_concat_codepoint_leaves_spare_capacity_when_growing
    UNICODE_ENCODINGS.each do |enc|
      s = Bug::String.cstr_noembed("A".encode(enc) * 10_000)
      refute(Bug::String.cstr_embedded?(s), enc)
      assert_equal(s.bytesize, capa(s), enc)

      s << 65
      assert_operator(capa(s), :>, s.bytesize, enc)
      assert_equal("A".encode(enc) * 10_001, s)
      assert_nil(Bug::String.cstr_term_char(s), enc)
    end
  end

  private

  def capa(str)
    Bug::String.capacity(str)
  end

  # A UTF-16LE string that fills the smallest slot, so that its UTF-8 form
  # (1.5x as long) cannot stay embedded.
  def smallest_slot_utf16le_string
    embed_capa = pool_slot_size(0) - embed_header_size
    str = ("\u{30AF}" * ((embed_capa - 2) / 2)).encode("UTF-16LE").b
    str.force_encoding("UTF-16LE")
    str
  end

  def multibyte_terminator_string
    ("\u{30AF}\u{30FC}\u{30DD}\u{30F3}\u{1F381}" * 100).encode("UTF-16LE")
  end

  def embed_header_size
    GC::INTERNAL_CONSTANTS[:RBASIC_SIZE] + RbConfig::SIZEOF['void*']
  end

  def pool_slot_size(_idx = 0)
    Integer(ObjectSpace.dump("")[/"slot_size":(\d+)/, 1])
  end

  def max_embed_len
    GC::INTERNAL_CONSTANTS[:RVARGC_MAX_ALLOCATE_SIZE] - embed_header_size - 1
  end
end
