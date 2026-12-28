class String
  #  call-seq:
  #    valid_encoding? -> true or false
  #
  #  Returns whether +self+ is encoded correctly:
  #
  #    s = 'Straße'
  #    s.valid_encoding?                                 # => true
  #    s.encoding                                        # => #<Encoding:UTF-8>
  #    s.force_encoding(Encoding::ASCII).valid_encoding? # => false
  #
  #  Related: see {Querying}[rdoc-ref:String@Querying].
  #
  def valid_encoding?
    Primitive.attr! :leaf
    Primitive.cexpr! 'rb_str_valid_encoding_p(self)'
  end

  #  call-seq:
  #    ascii_only? -> true or false
  #
  #  Returns whether +self+ contains only ASCII characters:
  #
  #    'abc'.ascii_only?         # => true
  #    "abc\u{6666}".ascii_only? # => false
  #
  #  Related: see {Querying}[rdoc-ref:String@Querying].
  def ascii_only?
    Primitive.attr! :leaf
    Primitive.cexpr! 'rb_str_is_ascii_only_p(self)'
  end

  #  call-seq:
  #    String.new(string = ''.encode(Encoding::ASCII_8BIT) , **options) -> new_string
  #
  #  Returns a new \String object containing the given +string+.
  #
  #  The +options+ are optional keyword options (see below).
  #
  #  With no argument given and keyword +encoding+ also not given,
  #  returns an empty string with the Encoding <tt>ASCII-8BIT</tt>:
  #
  #    s = String.new # => ""
  #    s.encoding     # => #<Encoding:ASCII-8BIT>
  #
  #  With argument +string+ given and keyword option +encoding+ not given,
  #  returns a new string with the same encoding as +string+:
  #
  #    s0 = 'foo'.encode(Encoding::UTF_16)
  #    s1 = String.new(s0)
  #    s1.encoding # => #<Encoding:UTF-16 (dummy)>
  #
  #  (Unlike \String.new,
  #  a {string literal}[rdoc-ref:syntax/literals.rdoc@String+Literals] like <tt>''</tt> or a
  #  {here document literal}[rdoc-ref:syntax/literals.rdoc@Here+Document+Literals]
  #  always has {script encoding}[rdoc-ref:encodings.rdoc@Script+Encoding].)
  #
  #  With keyword option +encoding+ given,
  #  returns a string with the specified encoding;
  #  the +encoding+ may be an Encoding object, an encoding name,
  #  or an encoding name alias:
  #
  #    String.new(encoding: Encoding::US_ASCII).encoding        # => #<Encoding:US-ASCII>
  #    String.new('', encoding: Encoding::US_ASCII).encoding    # => #<Encoding:US-ASCII>
  #    String.new('foo', encoding: Encoding::US_ASCII).encoding # => #<Encoding:US-ASCII>
  #    String.new('foo', encoding: 'US-ASCII').encoding         # => #<Encoding:US-ASCII>
  #    String.new('foo', encoding: 'ASCII').encoding            # => #<Encoding:US-ASCII>
  #
  #  The given encoding need not be valid for the string's content,
  #  and its validity is not checked:
  #
  #    s = String.new('こんにちは', encoding: 'ascii')
  #    s.valid_encoding? # => false
  #
  #  But the given +encoding+ itself is checked:
  #
  #    String.new('foo', encoding: 'bar') # Raises ArgumentError.
  #
  #  With keyword option +capacity+ given,
  #  the given value is advisory only,
  #  and may or may not set the size of the internal buffer,
  #  which may in turn affect performance:
  #
  #    String.new('foo', capacity: 1)    # Buffer size is at least 4 (includes terminal null byte).
  #    String.new('foo', capacity: 4096) # Buffer size is at least 4;
  #                                      # may be equal to, greater than, or less than 4096.
  def initialize(string = Primitive.unset!, encoding: Primitive.unset!, capacity: 0)
    Primitive.rb_str_init(string, encoding, capacity)
  end

  #  call-seq:
  #    bit_get(offset, lsb_first: true) -> 0, 1, or nil
  #    bit_get(offset, length, lsb_first: true) -> integer or nil
  #    bit_get(range, lsb_first: true) -> integer or nil
  #
  #  Returns +0+ or +1+ for the bit at zero-based bit +offset+:
  #
  #    s = "\xAA" # 0b10101010
  #    s.bit_get(0) # => 0
  #    s.bit_get(1) # => 1
  #
  #  Returns +nil+ if +offset+ is beyond the end of +self+:
  #
  #    s.bit_get(8) # => nil
  #
  #  With +offset+ and +length+, returns the +length+ bits beginning at +offset+ as
  #  a non-negative Integer; with a Range, returns the bits covered by +range+.
  #  This is the same extension that Integer#[] has for the bits of an Integer.
  #  By default, the first bit of the region is the least significant bit of the
  #  result, so a byte-aligned region reads as a little-endian number:
  #
  #    data = "\xF0\xAA"
  #    data.bit_get(0, 8)  # => 240
  #    data.bit_get(8, 8)  # => 170
  #    data.bit_get(0, 4)  # => 0
  #    data.bit_get(4, 4)  # => 15
  #    data.bit_get(4, 8)  # => 175
  #    data.bit_get(0..7)  # => 240
  #    data.bit_get(0, 16) # => 43760
  #
  #  A negative Range endpoint does not count from the end of +self+. Use an
  #  endless Range to read to the end:
  #
  #    data.bit_get(8..)   # => 170
  #    data.bit_get(8..-1) # Raises IndexError
  #
  #  A region that extends beyond the end of +self+ is not clamped, because a
  #  truncated value would be wrong; the method returns +nil+ instead. An empty
  #  region returns +0+, unless it begins beyond the end of +self+:
  #
  #    data.bit_get(8, 9)  # => nil
  #    data.bit_get(16, 1) # => nil
  #    data.bit_get(8, 0)  # => 0
  #    data.bit_get(5..2)  # => 0
  #    data.bit_get(16, 0) # => 0
  #    data.bit_get(17, 0) # => nil
  #
  #  The result has no width limit; a region wider than 64 bits returns a Bignum.
  #
  #  By default, bits within each byte are numbered from least-significant to
  #  most-significant. If +lsb_first+ is +false+, byte order is unchanged but bits
  #  within each byte are numbered from most-significant to least-significant:
  #
  #    s.bit_get(0, lsb_first: false) # => 1
  #    s.bit_get(1, lsb_first: false) # => 0
  #
  #  For a region, +lsb_first: false+ also makes the first bit of the region the
  #  most significant bit of the result. This is the order of RFC bit diagrams and
  #  of other MSB-first packed formats:
  #
  #    "\xAC".bit_get(0, 4, lsb_first: false) # => 10
  #    hdr = "\x12\x34\x81\x80"               # a DNS header
  #    hdr.bit_get(0, 16, lsb_first: false)   # => 0x1234
  #    hdr.bit_get(16, 16, lsb_first: false)  # => 0x8180
  #    hdr.bit_get(4, 12, lsb_first: false)   # => 0x234
  #
  #  The value is read from the bytes of +self+ and is independent of string
  #  encoding.
  #  Raises +IndexError+ if +offset+ or a Range endpoint is negative.
  #  Raises +ArgumentError+ if +length+ is negative.
  #  Raises +ArgumentError+ if a bit position is too large to be represented.
  #  Raises +ArgumentError+ if +lsb_first+ is neither +true+ nor +false+.
  #
  def bit_get(offset, length = Primitive.unset!, lsb_first: true)
    Primitive.rb_str_bit_get(offset, length, lsb_first)
  end
end
