# frozen_string_literal: false
require 'test/unit'
require 'stringio'
require "rbconfig/sizeof"
require_relative '../ruby/ut_eof'

class TestStringIO < Test::Unit::TestCase
  include TestEOF
  def open_file(content)
    f = StringIO.new(content)
    yield f
  end
  alias open_file_rw open_file

  include TestEOF::Seek

  def test_do_not_mutate_shared_buffers
    # Ensure we have two strings that are not embedded but have the same shared
    # string reference.
    #
    # In this case, we must use eval because we need two strings literals that
    # are long enough they cannot be embedded, but also contain the same bytes.

    a = eval("+"+("x" * 1024).dump)
    b = eval("+"+("x" * 1024).dump)

    s = StringIO.new(b)
    s.getc
    s.ungetc '#'

    # We mutated b, so a should not be mutated
    assert_equal("x", a[0])
  end

  def test_version
    assert_kind_of(String, StringIO::VERSION)
  end

  def test_initialize
    assert_kind_of StringIO, StringIO.new
    assert_kind_of StringIO, StringIO.new('str')
    assert_kind_of StringIO, StringIO.new('str', 'r+')
    assert_kind_of StringIO, StringIO.new(nil)
    assert_raise(ArgumentError) { StringIO.new('', 'x') }
    assert_raise(ArgumentError) { StringIO.new('', 'rx') }
    assert_raise(ArgumentError) { StringIO.new('', 'rbt') }
    assert_raise(TypeError) { StringIO.new(Object) }

    o = Object.new
    def o.to_str
      nil
    end
    assert_raise(TypeError) { StringIO.new(o) }

    o = Object.new
    def o.to_str
      'str'
    end
    assert_kind_of StringIO, StringIO.new(o)
  end

  def test_null
    io = StringIO.new(nil)
    assert_nil io.gets
    io.puts "abc"
    assert_nil io.string

    # Null device StringIO just drop ungot string
    io.ungetc '#'
    assert_nil io.getc
  end

  def test_eof_null
    io = StringIO.new(nil)
    assert_predicate io, :eof?
  end

  def test_each_null
    io = StringIO.new(nil)
    assert_equal([], io.each_line.to_a)
    assert_equal([], io.readlines)
    assert_equal([], io.each_byte.to_a)
    assert_equal([], io.each_codepoint.to_a)
  end

  def test_binmode_null
    io = StringIO.new(nil)
    assert_same(io, io.binmode)
  end

  def test_pread_null
    io = StringIO.new(nil)
    assert_raise(EOFError) { io.pread(1, 0) }
  end

  def test_read_null
    io = StringIO.new(nil)
    assert_equal "", io.read(0)
  end

  def test_seek_null
    io = StringIO.new(nil)
    assert_equal(0, io.seek(0, IO::SEEK_SET))
    assert_equal(0, io.pos)
    assert_equal(0, io.seek(0, IO::SEEK_CUR))
    assert_equal(0, io.pos)
    assert_equal(0, io.seek(0, IO::SEEK_END))  # This should not segfault
    assert_equal(0, io.pos)
  end

  def test_truncate
    io = StringIO.new("")
    io.puts "abc"
    assert_equal(0, io.truncate(0))
    io.puts "def"
    assert_equal("\0\0\0\0def\n", io.string, "[ruby-dev:24190]")
    assert_raise(Errno::EINVAL) { io.truncate(-1) }
    assert_equal(0, io.truncate(10))
    assert_equal("\0\0\0\0def\n\0\0", io.string)
  end

  def test_seek_beyond_eof
    io = StringIO.new
    n = 100
    io.seek(n)
    io.print "last"
    assert_equal("\0" * n + "last", io.string, "[ruby-dev:24194]")
  end

  def test_overwrite
    stringio = StringIO.new
    responses = ['', 'just another ruby', 'hacker']
    responses.each do |resp|
      stringio.puts(resp)
      stringio.rewind
    end
    assert_equal("hacker\nother ruby\n", stringio.string, "[ruby-core:3836]")
  end

  def test_gets
    assert_equal(nil, StringIO.new("").gets)
    assert_equal("\n", StringIO.new("\n").gets)
    assert_equal("a\n", StringIO.new("a\n").gets)
    assert_equal("a\n", StringIO.new("a\nb\n").gets)
    assert_equal("a", StringIO.new("a").gets)
    assert_equal("a\n", StringIO.new("a\nb").gets)
    assert_equal("abc\n", StringIO.new("abc\n\ndef\n").gets)
    assert_equal("abc\n\ndef\n", StringIO.new("abc\n\ndef\n").gets(nil))
    assert_equal("abc\n\n", StringIO.new("abc\n\ndef\n").gets(""))
    stringio = StringIO.new("abc\n\ndef\n")
    assert_equal("abc\n\n", stringio.gets(""))
    assert_equal("def\n", stringio.gets(""))
    assert_raise(TypeError){StringIO.new("").gets(1, 1)}
    assert_nothing_raised {StringIO.new("").gets(nil, nil)}

    assert_string("", Encoding::UTF_8, StringIO.new("foo").gets(0))
  end

  def test_read_from_inside_a_character
    [
      "\u00e9\u00e9",
      "\u65e5\u672c".encode("Shift_JIS"),
      "\u65e5\u672c".encode("EUC-JP"),
      "\u65e5\u672c".encode("UTF-16LE"),
      "a\x95\x5Cb".force_encoding("Shift_JIS"),
    ].each do |str|
      str.valid_encoding?
      [:gets, :getc, :read].each do |m|
        f = StringIO.new(str)
        f.read(1)
        s = f.public_send(m)
        assert_equal(str.byteslice(1, s.bytesize).b, s.b)
        # Shift_JIS 93 FA 96 7B without its first byte is FA 96 7B, which
        # is valid, so compare with a fresh scan of the same bytes.
        fresh = s.b.force_encoding(s.encoding).valid_encoding?
        assert_equal(fresh, s.valid_encoding?, "#{str.encoding} #{m}")
      end
    end
  end

  def test_read_from_inside_a_character_at_an_ascii_byte
    # The second byte of this GB18030 character is "0".
    str = "\u0080".encode("GB18030")
    str.valid_encoding?
    f = StringIO.new(str)
    f.pos = 1
    assert_not_predicate(f.read, :valid_encoding?)
  end

  def test_gets_8bit_separator
    assert_equal("a\xFF".b, StringIO.new("a\xFFb".b).gets("\xFF".b))
  end

  def test_gets_separator_inside_a_character
    # U+3042 is E3 81 82 in UTF-8, so "\x81" matches its second byte.
    str = "\u3042\u3042"
    str.valid_encoding?
    lines = StringIO.new(str).each_line("\x81".b.force_encoding("UTF-8")).to_a
    assert_equal([str], lines)
    assert_predicate(lines[0], :valid_encoding?)
  end

  def test_gets_separator_inside_a_double_byte_character
    # "\x83\x5C" is one character in Shift_JIS whose second byte is "\\".
    c = "\x83\x5C".force_encoding("Shift_JIS")
    str = "a#{c}b\\c#{c}"
    assert_equal(["a#{c}b\\", "c#{c}"], StringIO.new(str).each_line("\\").to_a)
    assert_equal(["a#{c}b", "c#{c}"], StringIO.new(str).each_line("\\", chomp: true).to_a)
    assert_equal(["a#{c}Zb\\Z", "c"], StringIO.new("a#{c}Zb\\Zc").each_line("\\Z").to_a)
    long = "x" * 1024
    assert_equal(["#{long}#{c}Zb\\Z", "c"], StringIO.new("#{long}#{c}Zb\\Zc").each_line("\\Z").to_a)
  end

  def test_gets_utf_16_newline_across_characters
    # "\u0A41\u4E00" contains "\n" across the two characters in UTF-16LE
    # and UTF-32LE (41 0A 00 4E), and "\u4E00\u0A41" in UTF-16BE and
    # UTF-32BE (4E 00 0A 41).
    %w[UTF-16LE UTF-16BE UTF-32LE UTF-32BE].each do |name|
      lines = ["x\u0A41\u4E00\u0A41y\n", "z"].map {|line| line.encode(name)}
      assert_equal(lines, StringIO.new(lines.join).each_line.to_a, name)
      assert_equal(lines, StringIO.new(lines.join).readlines, name)
    end
  end

  def test_gets_keeps_ascii_only
    f = StringIO.new("a\nb\u00e9")
    f.string.valid_encoding?
    assert_predicate(f.gets, :ascii_only?)
    assert_predicate(f.gets, :valid_encoding?)
  end

  def test_gets_paragraph_extra_newlines
    # Like IO, return the paragraph with only one empty line and skip
    # the rest.
    stringio = StringIO.new("abc\n\n\n\ndef\n\n\n")
    assert_equal("abc\n\n", stringio.gets(""))
    assert_equal(7, stringio.pos)
    assert_equal("def\n\n", stringio.gets(""))
    assert_equal(13, stringio.pos)
    assert_nil(stringio.gets(""))
    assert_equal(["abc\n\n", "def\n\n"], StringIO.new("abc\n\n\n\ndef\n\n\n").readlines(""))
    assert_equal(["abc", "def"], StringIO.new("abc\n\n\n\ndef\n\n\n").readlines("", chomp: true))
  end

  def test_gets_paragraph_only_newlines
    stringio = StringIO.new("\n\n\n")
    assert_nil(stringio.gets(""))
    assert_equal(3, stringio.pos)
  end

  def test_gets_paragraph_limit
    # Like IO, the limit starts after the leading newlines.
    stringio = StringIO.new("\n\nabc\n\ndef")
    assert_equal("a", stringio.gets("", 1))
    assert_equal("bc", stringio.gets("", 2))
    # and the empty lines after a line cut by the limit are skipped.
    assert_equal(7, stringio.pos)
    assert_equal("def", stringio.gets("", 5))
    assert_nil(stringio.gets("", 1))

    assert_equal("\u3042", StringIO.new("\n\n\u3042\u3044").gets("", 1))
    assert_equal("abc\n\n", StringIO.new("abc\n\n\n\nd").gets("", 5))
  end

  def test_gets_utf_16
    stringio = StringIO.new("line1\nline2\nline3\n".encode("utf-16le"))
    assert_equal("line1\n".encode("utf-16le"), stringio.gets)
    assert_equal("line2\n".encode("utf-16le"), stringio.gets)
    assert_equal("line3\n".encode("utf-16le"), stringio.gets)
    assert_nil(stringio.gets)
  end

  def test_gets_limit_in_truncated_fixed_width_char
    # 6 bytes: one UTF-32 code unit and a truncated one.  The limit
    # falls inside the truncated unit, and the line must stop at the
    # end of the string, not beyond it.
    stringio = StringIO.new("abcdef".b.freeze)
    stringio.set_encoding(Encoding::UTF_32LE)
    assert_equal("abcdef".b, stringio.gets(5).b)
    assert_equal(6, stringio.pos)
    assert_nil(stringio.gets(5))
  end

  def test_gets_limit_around_truncated_char
    # The limit is at the start of or inside the truncated last character.
    [
      ["\xE3\x81", Encoding::UTF_8, 1, 2],
      ["ab", Encoding::UTF_32LE, 1, 2],
      ["abc", Encoding::UTF_16LE, 2, 2],
    ].each do |string, encoding, limit, pos|
      stringio = StringIO.new(string.dup.force_encoding(encoding))
      stringio.gets(limit)
      assert_equal(pos, stringio.pos, encoding.name)
    end
  end

  def test_getc_at_truncated_char
    # The last character is truncated: only 2 bytes of a 3-byte UTF-8
    # character remain.  IO#getc returns the remaining bytes of the
    # incomplete character together, not one byte at a time.
    stringio = StringIO.new("a\xE3\x81".dup.force_encoding(Encoding::UTF_8))
    assert_equal("a", stringio.getc)
    assert_equal("\xE3\x81".dup.force_encoding(Encoding::UTF_8), stringio.getc)
    assert_nil(stringio.getc)
  end

  def test_getc_external_encoding
    stringio = StringIO.new("\u00e9".freeze)
    stringio.set_encoding(Encoding::ISO_8859_1)
    assert_equal("\xC3".dup.force_encoding(Encoding::ISO_8859_1), stringio.getc)
  end

  def test_readchar_at_truncated_char
    stringio = StringIO.new("\xE3\x81".dup.force_encoding(Encoding::UTF_8))
    assert_equal("\xE3\x81".dup.force_encoding(Encoding::UTF_8), stringio.readchar)
    assert_raise(EOFError) { stringio.readchar }
  end

  def test_gets_chomp
    assert_equal(nil, StringIO.new("").gets(chomp: true))
    assert_equal("", StringIO.new("\n").gets(chomp: true))
    assert_equal("a", StringIO.new("a\n").gets(chomp: true))
    assert_equal("a", StringIO.new("a\nb\n").gets(chomp: true))
    assert_equal("a", StringIO.new("a").gets(chomp: true))
    assert_equal("a", StringIO.new("a\nb").gets(chomp: true))
    assert_equal("abc", StringIO.new("abc\n\ndef\n").gets(chomp: true))
    assert_equal("abc\n\ndef\n", StringIO.new("abc\n\ndef\n").gets(nil, chomp: true))
    assert_equal("abc", StringIO.new("abc\n\ndef\n").gets("", chomp: true))
    stringio = StringIO.new("abc\n\ndef\n")
    assert_equal("abc", stringio.gets("", chomp: true))
    assert_equal("def\n", stringio.gets("", chomp: true))

    assert_string("", Encoding::UTF_8, StringIO.new("\n").gets(chomp: true))

    assert_equal("", StringIO.new("ab").gets("ab", chomp: true))

    sio = StringIO.new("abcde\r\n" "fghij\r\n" + "z"*1024)
    assert_equal("abcde", sio.gets("\r\n", chomp: true))
    assert_equal("fghij", sio.gets("\r\n", chomp: true))
  end

  def test_gets_chomp_eol
    assert_equal(nil, StringIO.new("").gets(chomp: true))
    assert_equal("", StringIO.new("\r\n").gets(chomp: true))
    assert_equal("a", StringIO.new("a\r\n").gets(chomp: true))
    assert_equal("a", StringIO.new("a\r\nb\r\n").gets(chomp: true))
    assert_equal("a", StringIO.new("a").gets(chomp: true))
    assert_equal("a", StringIO.new("a\r\nb").gets(chomp: true))
    assert_equal("abc", StringIO.new("abc\r\n\r\ndef\r\n").gets(chomp: true))
    assert_equal("abc\r\n\r\ndef\r\n", StringIO.new("abc\r\n\r\ndef\r\n").gets(nil, chomp: true))
    # Like IO, "\r\n" isn't a newline in paragraph mode.
    stringio = StringIO.new("abc\r\n\r\ndef\r\n")
    assert_equal("abc\r\n\r\ndef\r\n", stringio.gets("", chomp: true))
    assert_nil(stringio.gets("", chomp: true))
    stringio = StringIO.new("abc\r\n\ndef")
    assert_equal("abc\r", stringio.gets("", chomp: true))
    assert_equal("def", stringio.gets("", chomp: true))
  end

  def test_readlines_past_end
    f = StringIO.new("a")
    f.pos = 2
    assert_equal([], f.readlines)
    assert_raise(ArgumentError) { f.readlines(0) }
    assert_raise(ArgumentError) { f.each_line(0) {} }
  end

  def test_readlines
    assert_equal([], StringIO.new("").readlines)
    assert_equal(["\n"], StringIO.new("\n").readlines)
    assert_equal(["a\n"], StringIO.new("a\n").readlines)
    assert_equal(["a\n", "b\n"], StringIO.new("a\nb\n").readlines)
    assert_equal(["a"], StringIO.new("a").readlines)
    assert_equal(["a\n", "b"], StringIO.new("a\nb").readlines)
    assert_equal(["abc\n", "\n", "def\n"], StringIO.new("abc\n\ndef\n").readlines)
    assert_equal(["abc\n\ndef\n"], StringIO.new("abc\n\ndef\n").readlines(nil), "[ruby-dev:34591]")
    assert_equal(["abc\n\n", "def\n"], StringIO.new("abc\n\ndef\n").readlines(""))
  end

  def test_write
    s = ""
    f = StringIO.new(s, "w")
    f.print("foo")
    f.close
    assert_equal("foo", s)

    f = StringIO.new(s, File::WRONLY)
    f.print("bar")
    f.close
    assert_equal("bar", s)

    f = StringIO.new(s, "a")
    o = Object.new
    def o.to_s; "baz"; end
    f.print(o)
    f.close
    assert_equal("barbaz", s)
  ensure
    f.close unless f.closed?
  end

  def test_write_nonblock_no_exceptions
    s = ""
    f = StringIO.new(s, "w")
    f.write_nonblock("foo", exception: false)
    f.close
    assert_equal("foo", s)
  end

  def test_write_nonblock
    s = ""
    f = StringIO.new(s, "w")
    f.write_nonblock("foo")
    f.close
    assert_equal("foo", s)

    f = StringIO.new(s, File::WRONLY)
    f.write_nonblock("bar")
    f.close
    assert_equal("bar", s)

    f = StringIO.new(s, "a")
    o = Object.new
    def o.to_s; "baz"; end
    f.write_nonblock(o)
    f.close
    assert_equal("barbaz", s)
  ensure
    f.close unless f.closed?
  end

  def test_write_encoding
    s = "".force_encoding(Encoding::UTF_8)
    f = StringIO.new(s)
    f.print("\u{3053 3093 306b 3061 306f ff01}".b)
    assert_equal(Encoding::UTF_8, s.encoding, "honor the original encoding over ASCII-8BIT")
  end

  def test_write_encoding_conversion
    convertible = "\u{3042}"
    inconvertible = "\u{1f363}"
    conversion_encoding = Encoding::Windows_31J

    s = StringIO.new.set_encoding(conversion_encoding)
    s.write(convertible)
    assert_equal(conversion_encoding, s.string.encoding)

    s = StringIO.new.set_encoding(Encoding::UTF_8)
    s.write("foo".force_encoding("ISO-8859-1"), convertible)
    assert_equal(Encoding::UTF_8, s.string.encoding)

    s = StringIO.new.set_encoding(Encoding::US_ASCII)
    s.write("foo".force_encoding("US-ASCII"), convertible)
    assert_equal(Encoding::UTF_8, s.string.encoding)

    all_assertions do |a|
      [
        inconvertible,
        convertible + inconvertible,
        [convertible, inconvertible],
        ["a", inconvertible],
      ].each do |data|
        a.for(data.inspect) do
          s = StringIO.new.set_encoding(conversion_encoding)
          assert_raise(Encoding::CompatibilityError) do
            s.write(*data)
          end
        end
      end
    end
  end

  def test_write_integer_overflow
    f = StringIO.new
    f.pos = StringIO::MAX_LENGTH
    assert_raise(ArgumentError) {
      f.write("pos + len overflows")
    }
  end

  def test_write_with_multiple_arguments
    s = ""
    f = StringIO.new(s, "w")
    f.write("foo", "bar")
    f.close
    assert_equal("foobar", s)
  ensure
    f.close unless f.closed?
  end

  def test_set_encoding
    bug10285 = '[ruby-core:65240] [Bug #10285]'
    f = StringIO.new()
    f.set_encoding(Encoding::ASCII_8BIT)
    f.write("quz \x83 mat".b)
    s = "foo \x97 bar".force_encoding(Encoding::WINDOWS_1252)
    assert_nothing_raised(Encoding::CompatibilityError, bug10285) {
      f.write(s)
    }
    assert_equal(Encoding::ASCII_8BIT, f.string.encoding, bug10285)

    bug11827 = '[ruby-core:72189] [Bug #11827]'
    f = StringIO.new("foo\x83".freeze)
    assert_nothing_raised(RuntimeError, bug11827) {
      f.set_encoding(Encoding::ASCII_8BIT)
    }
    assert_equal("foo\x83".b, f.gets)

    f = StringIO.new()
    f.set_encoding("ISO-8859-16:ISO-8859-1")
    assert_equal(Encoding::ISO_8859_16, f.external_encoding)
    assert_equal(Encoding::ISO_8859_16, f.string.encoding)
    assert_nil(f.internal_encoding)
  end

  def test_mode_error
    f = StringIO.new("", "r")
    assert_raise(IOError) { f.write("foo") }

    f = StringIO.new("", "w")
    assert_raise(IOError) { f.read }

    assert_raise(Errno::EACCES) { StringIO.new("".freeze, "w") }
    s = ""
    f = StringIO.new(s, "w")
    s.freeze
    assert_raise(IOError) { f.write("foo") }

    assert_raise(IOError) { StringIO.allocate.read }
  ensure
    f.close unless f.closed?
  end

  def test_open
    s = ""
    StringIO.open("foo") {|f| s = f.read }
    assert_equal("foo", s)
  end

  def test_isatty
    assert_equal(false, StringIO.new("").isatty)
    assert_equal(false, StringIO.new("").tty?)
    assert_nothing_raised { StringIO.new("").freeze.isatty}
    assert_nothing_raised { StringIO.new("").freeze.tty?}
  end

  def test_fsync
    assert_equal(0, StringIO.new("").fsync)
  end

  def test_sync
    assert_equal(true, StringIO.new("").sync)
    assert_equal(false, StringIO.new("").sync = false)
    assert_nothing_raised { StringIO.new("").freeze.sync}
  end

  def test_set_fcntl
    assert_raise(NotImplementedError) { StringIO.new("").fcntl }
  end

  def test_close
    f = StringIO.new("")
    f.close
    assert_nil(f.close)

    f = StringIO.new("")
    f.close_read
    f.close_write
    assert_nil(f.close)
  ensure
    f.close unless f.closed?
  end

  def test_close_read
    f = StringIO.new("")
    f.close_read
    assert_raise(IOError) { f.read }
    assert_nothing_raised(IOError) {f.close_read}
    f.close

    f = StringIO.new("", "w")
    assert_raise(IOError) { f.close_read }
    f.close
  ensure
    f.close unless f.closed?
  end

  def test_close_write
    f = StringIO.new("")
    f.close_write
    assert_raise(IOError) { f.write("foo") }
    assert_nothing_raised(IOError) {f.close_write}
    f.close

    f = StringIO.new("", "r")
    assert_raise(IOError) { f.close_write }
    f.close
  ensure
    f.close unless f.closed?
  end

  def test_closed
    f = StringIO.new("")
    assert_equal(false, f.closed?)
    f.close
    assert_equal(true, f.closed?)
    f.freeze
    assert_nothing_raised { f.closed? }
  end

  def test_closed_read
    f = StringIO.new("")
    assert_equal(false, f.closed_read?)
    f.close_write
    assert_equal(false, f.closed_read?)
    f.close_read
    assert_equal(true, f.closed_read?)
    f.freeze
    assert_nothing_raised { f.closed_read? }
  end

  def test_closed_write
    f = StringIO.new("")
    assert_equal(false, f.closed_write?)
    f.close_read
    assert_equal(false, f.closed_write?)
    f.close_write
    assert_equal(true, f.closed_write?)
    f.freeze
    assert_nothing_raised { f.closed_write? }
  end

  def test_dup
    f1 = StringIO.new("1234")
    assert_equal("1", f1.getc)
    f2 = f1.dup
    assert_equal("2", f2.getc)
    assert_equal("3", f1.getc)
    assert_equal("4", f2.getc)
    assert_equal(nil, f1.getc)
    assert_equal(true, f2.eof?)
    f1.close
    assert_equal(false, f2.closed?, '[ruby-core:48443]')
  ensure
    f1.close unless f1.closed?
    f2.close unless f2.closed?
  end

  def test_lineno
    f = StringIO.new("foo\nbar\nbaz\n")
    assert_equal([0, "foo\n"], [f.lineno, f.gets])
    assert_equal([1, "bar\n"], [f.lineno, f.gets])
    f.lineno = 1000
    assert_equal([1000, "baz\n"], [f.lineno, f.gets])
    assert_equal([1001, nil], [f.lineno, f.gets])
    f.freeze
    assert_nothing_raised { f.lineno }
  end

  def test_pos
    f = StringIO.new("foo\nbar\nbaz\n")
    assert_equal([0, "foo\n"], [f.pos, f.gets])
    assert_equal([4, "bar\n"], [f.pos, f.gets])
    assert_raise(Errno::EINVAL) { f.pos = -1 }
    f.pos = 1
    assert_equal([1, "oo\n"], [f.pos, f.gets])
    assert_equal([4, "bar\n"], [f.pos, f.gets])
    assert_equal([8, "baz\n"], [f.pos, f.gets])
    assert_equal([12, nil], [f.pos, f.gets])
    f.freeze
    assert_nothing_raised { f.pos }
  end

  def test_pos_to_int
    f = StringIO.new("foo")
    f.pos = 1.0
    assert_equal(1, f.pos)
  end

  def test_reopen
    f = StringIO.new("foo\nbar\nbaz\n")
    assert_equal("foo\n", f.gets)
    f.reopen("qux\nquux\nquuux\n")
    assert_equal("qux\n", f.gets)

    f2 = StringIO.new("")
    f2.reopen(f)
    assert_equal("quux\n", f2.gets)
  ensure
    f.close unless f.closed?
  end

  def test_seek
    f = StringIO.new("1234")
    assert_raise(Errno::EINVAL) { f.seek(-1) }
    f.seek(-1, 2)
    assert_equal("4", f.getc)
    f.seek(-2, 2.0)
    assert_equal("3", f.getc)
    assert_raise(Errno::EINVAL) { f.seek(1, 3) }
    f.close
    assert_raise(IOError) { f.seek(0) }
    f = StringIO.new(-"1234")
    assert_equal(0, f.seek(1))
  ensure
    f.close unless f.closed?
  end

  def test_seek_symbol_whence
    stringio = StringIO.new("1234")
    stringio.seek(1, :SET)
    assert_equal(1, stringio.pos)
    stringio.seek(1, :CUR)
    assert_equal(2, stringio.pos)
    stringio.seek(-1, :END)
    assert_equal(3, stringio.pos)
    assert_raise(TypeError) {stringio.seek(0, :UNKNOWN)}
  end

  def test_convert_integer_argument_before_frozen_check
    stringio = StringIO.new("abc").freeze
    assert_raise(TypeError) {stringio.pos = Object.new}
    assert_raise(TypeError) {stringio.seek(Object.new)}
    assert_raise(TypeError) {stringio.truncate(Object.new)}
  end

  def test_lineno_closed
    stringio = StringIO.new("abc")
    stringio.close
    assert_raise(IOError) {stringio.lineno = 1}
    assert_equal(0, stringio.lineno)
  end

  def test_lineno_write_only
    stringio = StringIO.new("abc", "w")
    assert_raise(IOError) {stringio.lineno = 1}
    assert_equal(0, stringio.lineno)
  end

  def test_set_encoding_closed
    stringio = StringIO.new("abc")
    stringio.close
    assert_raise(IOError) {stringio.set_encoding("EUC-JP")}
    assert_equal(Encoding::UTF_8, stringio.external_encoding)
  end

  def test_lineno_check_frozen_before_conversion
    stringio = StringIO.new("abc").freeze
    assert_raise(FrozenError) {stringio.lineno = Object.new}
  end

  def test_write_convert_argument_before_closed_check
    stringio = StringIO.new("abc")
    stringio.close
    arg = Object.new
    arg.define_singleton_method(:to_s) {raise TypeError}
    assert_raise(TypeError) {stringio.write(arg)}
    assert_raise(TypeError) {stringio.putc(Object.new)}
  end

  def test_write_convert_argument_before_frozen_check
    stringio = StringIO.new("abc").freeze
    arg = Object.new
    arg.define_singleton_method(:to_s) {raise TypeError}
    assert_raise(TypeError) {stringio.write(arg)}
    assert_raise(TypeError) {stringio.putc(Object.new)}
  end

  def test_truncate_convert_argument_before_writable_check
    stringio = StringIO.new("abc")
    stringio.close
    assert_raise(TypeError) {stringio.truncate(Object.new)}
  end

  def test_seek_closed_after_whence_conversion
    stringio = StringIO.new("1234")
    stringio.close
    assert_raise(TypeError) {stringio.seek(0, Object.new)}
    assert_raise(IOError) {stringio.seek(0, :SET)}
  end

  def test_each_byte
    f = StringIO.new("1234")
    a = []
    f.each_byte {|c| a << c }
    assert_equal(%w(1 2 3 4).map {|c| c.ord }, a)
  ensure
    f.close unless f.closed?
  end

  def test_each_byte_closed
    f = StringIO.new("1234")
    assert_equal("1".ord, f.each_byte {|c| f.close; break c })
    f = StringIO.new("1234")
    assert_raise(IOError) do
      f.each_byte { f.close }
    end
  end

  def test_each_byte_append_in_block
    stringio = StringIO.new("a")
    bytes = []
    stringio.each_byte do |byte|
      bytes << byte
      stringio.string << "b" if bytes.size == 1
    end
    assert_equal("ab".bytes, bytes)
  end

  def test_each_byte_set_string_in_block
    stringio = StringIO.new("ab")
    bytes = []
    stringio.each_byte do |byte|
      bytes << byte
      stringio.string = "xyz" if bytes.size == 1
    end
    assert_equal("axyz".bytes, bytes)
  end

  def test_getbyte
    f = StringIO.new("1234")
    assert_equal("1".ord, f.getbyte)
    assert_equal("2".ord, f.getbyte)
    assert_equal("3".ord, f.getbyte)
    assert_equal("4".ord, f.getbyte)
    assert_equal(nil, f.getbyte)
  ensure
    f.close unless f.closed?
  end

  def test_ungetbyte
    s = "foo\nbar\n"
    t = StringIO.new(s, "r")
    t.ungetbyte(0x41)
    assert_equal(0x41, t.getbyte)
    t.ungetbyte("qux")
    assert_equal("quxfoo\n", t.gets)
    t.set_encoding("utf-8")
    t.ungetbyte(0x89)
    t.ungetbyte(0x8e)
    t.ungetbyte("\xe7")
    t.ungetbyte("\xe7\xb4\x85")
    assert_equal("\u7d05\u7389bar\n", t.gets)
    assert_equal("q\u7d05\u7389bar\n", s)
    t.pos = 1
    t.ungetbyte("\u{30eb 30d3 30fc}")
    assert_equal(0, t.pos)
    assert_equal("\u{30eb 30d3 30fc}\u7d05\u7389bar\n", s)

    assert_nothing_raised {t.ungetbyte(-1)}
    assert_nothing_raised {t.ungetbyte(256)}
    assert_nothing_raised {t.ungetbyte(1<<64)}
  end

  def test_ungetc
    s = "1234"
    f = StringIO.new(s, "r")
    assert_nothing_raised { f.ungetc("x") }
    assert_equal("x", f.getc) # bug? -> it's a feature from 1.9.
    assert_equal("1", f.getc)

    s = "1234"
    f = StringIO.new(s, "r")
    assert_equal("1", f.getc)
    f.ungetc("y".ord)
    assert_equal("y", f.getc)
    assert_equal("2", f.getc)

    assert_raise(RangeError) {f.ungetc(0x1ffffff)}
    assert_raise(RangeError) {f.ungetc(0xffffffffffffff)}
  ensure
    f.close unless f.closed?
  end

  def test_readchar
    f = StringIO.new("1234")
    a = ""
    assert_raise(EOFError) { loop { a << f.readchar } }
    assert_equal("1234", a)
  end

  def test_readbyte
    f = StringIO.new("1234")
    a = []
    assert_raise(EOFError) { loop { a << f.readbyte } }
    assert_equal("1234".unpack("C*"), a)
  end

  def test_each_char
    f = StringIO.new("1234")
    assert_equal(%w(1 2 3 4), f.each_char.to_a)
  end

  def test_each_char_closed
    f = StringIO.new("1234")
    assert_equal("1", f.each_char {|c| f.close; break c })
    f = StringIO.new("1234")
    assert_raise(IOError) do
      f.each_char { f.close }
    end
  end

  def test_each_codepoint
    f = StringIO.new("1234")
    assert_equal([49, 50, 51, 52], f.each_codepoint.to_a)
  end

  def test_each_codepoint_closed
    f = StringIO.new("1234")
    assert_equal("1".ord, f.each_codepoint {|c| f.close; break c })
    f = StringIO.new("1234")
    assert_raise(IOError) do
      f.each_codepoint { f.close }
    end
  end

  def test_reopen_in_each_byte_block
    stringio = StringIO.new("ab")
    target = StringIO.new("xy")
    bytes = []
    stringio.each_byte {|byte| bytes << byte; stringio.reopen(target)}
    assert_equal("axy".bytes, bytes)
  end

  def test_reopen_in_each_codepoint_block
    stringio = StringIO.new("ab")
    target = StringIO.new("xy")
    codepoints = []
    stringio.each_codepoint {|codepoint| codepoints << codepoint; stringio.reopen(target)}
    assert_equal("axy".codepoints, codepoints)
  end

  def test_close_in_last_each_byte_block
    stringio = StringIO.new("a")
    assert_raise(IOError) {stringio.each_byte {stringio.close}}
  end

  def test_each_codepoint_append_in_block
    stringio = StringIO.new("a")
    codepoints = []
    stringio.each_codepoint do |codepoint|
      codepoints << codepoint
      stringio.string << "b" if codepoints.size == 1
    end
    assert_equal("ab".codepoints, codepoints)
  end

  def test_each_codepoint_set_string_in_block
    stringio = StringIO.new("ab")
    codepoints = []
    stringio.each_codepoint do |codepoint|
      codepoints << codepoint
      stringio.string = "xyz" if codepoints.size == 1
    end
    assert_equal("axyz".codepoints, codepoints)
  end

  def test_each_codepoint_enumerator
    io = StringIO.new('你好построить')

    chinese_part = io.each_codepoint.take(2).pack('U*')
    russian_part = io.read(40).force_encoding('UTF-8')

    assert_equal("你好", chinese_part)
    assert_equal("построить", russian_part)
  end

  def test_gets2
    f = StringIO.new("foo\nbar\nbaz\n")
    assert_equal("fo", f.gets(2))

    o = Object.new
    def o.to_str; "z"; end
    assert_equal("o\nbar\nbaz", f.gets(o))

    f = StringIO.new("foo\nbar\nbaz\n")
    assert_equal("foo\nbar\nbaz", f.gets("az"))
    f = StringIO.new("a" * 10000 + "zz!")
    assert_equal("a" * 10000 + "zz", f.gets("zz"))
    f = StringIO.new("a" * 10000 + "zz!")
    assert_equal("a" * 10000 + "zz!", f.gets("zzz"))

    bug4112 = '[ruby-dev:42674]'
    ["a".encode("utf-16be"), "\u3042"].each do |s|
      assert_equal(s, StringIO.new(s).gets(1), bug4112)
      assert_equal(s, StringIO.new(s).gets(nil, 1), bug4112)
    end
  end

  def test_each_string_sep
    f = StringIO.new('a||b||c')
    assert_equal(["a||", "b||", "c"], f.each("||").to_a)
    f.rewind
    assert_equal(["a", "b", "c"], f.each("||", chomp: true).to_a)
  end

  def test_each
    f = StringIO.new("foo\nbar\nbaz\n")
    assert_equal(["foo\n", "bar\n", "baz\n"], f.each.to_a)
    f.rewind
    assert_equal(["foo", "bar", "baz"], f.each(chomp: true).to_a)
    f = StringIO.new("foo\nbar\n\n\nbaz\n")
    assert_equal(["foo\nbar\n\n", "baz\n"], f.each("").to_a)
    f.rewind
    assert_equal(["foo\nbar", "baz\n"], f.each("", chomp: true).to_a)

    f = StringIO.new("foo\r\n\r\nbar\r\n\n\nbaz\r\n")
    assert_equal(["foo\r\n\r\nbar\r\n\n", "baz\r\n"], f.each("").to_a)
    f.rewind
    assert_equal(["foo\r\n\r\nbar\r", "baz\r\n"], f.each("", chomp: true).to_a)

    f = StringIO.new("abc\n\ndef\n")
    assert_equal(["ab", "c\n", "\nd", "ef", "\n"], f.each(nil, 2, chomp: true).to_a)
  end

  def test_close_in_each_line_block
    f = StringIO.new("a\nb\n")
    lines = []
    assert_raise(IOError) {f.each_line {|l| lines << l; f.close}}
    assert_equal(["a\n"], lines)
  end

  def test_each_line_without_block_on_closed_stream
    f = StringIO.new("a\nb\n")
    f.close
    enum = f.each_line
    assert_raise(IOError) {enum.next}
  end

  def test_getline_methods_convert_arguments_before_readable_check
    f = StringIO.new("a\nb\n")
    f.close
    c = Object.new
    c.define_singleton_method(:to_str) {raise TypeError, "converted"}
    assert_raise_with_message(TypeError, "converted") {f.gets(c)}
    assert_raise_with_message(TypeError, "converted") {f.readlines(c)}
    assert_raise_with_message(TypeError, "converted") {f.each_line(c) {}}
  end

  def test_putc
    s = ""
    f = StringIO.new(s, "w")
    f.putc("1")
    f.putc("2")
    f.putc("3")
    f.close
    assert_equal("123", s)

    s = "foo"
    f = StringIO.new(s, "a")
    f.putc("1")
    f.putc("2")
    f.putc("3")
    f.close
    assert_equal("foo123", s)
  end

  def test_putc_nonascii
    s = ""
    f = StringIO.new(s, "w")
    f.putc("\u{3042}")
    f.putc(0x3044)
    f.close
    assert_equal("\u{3042}D", s)

    s = "foo"
    f = StringIO.new(s, "a")
    f.putc("\u{3042}")
    f.putc(0x3044)
    f.close
    assert_equal("foo\u{3042}D", s)
  end

  def test_read
    f = StringIO.new("\u3042\u3044")
    assert_raise(ArgumentError) { f.read(-1) }
    assert_raise(ArgumentError) { f.read(1, 2, 3) }
    assert_equal("\u3042\u3044", f.read)
    assert_nil(f.read(1))
    f.rewind
    assert_equal("\u3042\u3044".force_encoding(Encoding::ASCII_8BIT), f.read(f.size))

    bug5207 = '[ruby-core:39026]'
    f.rewind
    assert_equal("\u3042\u3044", f.read(nil, nil), bug5207)
    f.rewind
    s = ""
    assert_same(s, f.read(nil, s))
    assert_equal("\u3042\u3044", s, bug5207)
    f.rewind
    # not empty buffer
    s = "0123456789"
    assert_same(s, f.read(nil, s))
    assert_equal("\u3042\u3044", s)
    # at EOF
    s = "buf".b
    assert_same(s, f.read(0, s))
    assert_equal("", s)

    bug13806 = '[ruby-core:82349] [Bug #13806]'
    assert_string("", Encoding::UTF_8, f.read, bug13806)
    assert_string("", Encoding::UTF_8, f.read(nil, nil), bug13806)
    s.force_encoding(Encoding::US_ASCII)
    assert_same(s, f.read(nil, s))
    assert_string("", Encoding::UTF_8, s, bug13806)

    bug20418 = '[Bug #20418] ™€®'.b
    f = StringIO.new(bug20418)
    s = ""
    assert_equal(Encoding::UTF_8, s.encoding, bug20418)
    f.read(4, s)
    assert_equal(Encoding::UTF_8, s.encoding, bug20418)

    f.rewind
    s = ""
    f.read(nil, s)
    assert_equal(Encoding::ASCII_8BIT, s.encoding, bug20418)

    assert_raise(ArgumentError) {f.read(1, f.string)}
  end

  def test_readpartial
    f = StringIO.new("\u3042\u3044")
    assert_raise(ArgumentError) { f.readpartial(-1) }
    assert_raise(ArgumentError) { f.readpartial(1, 2, 3) }
    assert_equal("\u3042\u3044".force_encoding(Encoding::ASCII_8BIT), f.readpartial(100))
    f.rewind
    assert_equal("\u3042\u3044".force_encoding(Encoding::ASCII_8BIT), f.readpartial(f.size))
    f.rewind
    # not empty buffer
    s = '0123456789'.b
    assert_equal("\u3042\u3044".b, f.readpartial(f.size, s))
  end

  def test_read_nonblock
    f = StringIO.new("\u3042\u3044")
    assert_raise(ArgumentError) { f.read_nonblock(-1) }
    assert_raise(ArgumentError) { f.read_nonblock(1, 2, 3) }
    assert_equal("\u3042\u3044".force_encoding("BINARY"), f.read_nonblock(100))
    assert_raise(EOFError) { f.read_nonblock(10) }
    f.rewind
    assert_equal("\u3042\u3044".force_encoding(Encoding::ASCII_8BIT), f.read_nonblock(f.size))
  end

  def test_read_nonblock_no_exceptions
    f = StringIO.new("\u3042\u3044")
    assert_raise(ArgumentError) { f.read_nonblock(-1, exception: false) }
    assert_raise(ArgumentError) { f.read_nonblock(1, 2, 3, exception: false) }
    assert_raise(ArgumentError) { f.read_nonblock }
    assert_equal("\u3042\u3044".force_encoding(Encoding::ASCII_8BIT), f.read_nonblock(100, exception: false))
    assert_equal(nil, f.read_nonblock(10, exception: false))
    f.rewind
    assert_equal("\u3042\u3044".force_encoding(Encoding::ASCII_8BIT), f.read_nonblock(f.size))
    f.rewind
    # not empty buffer
    s = '0123456789'.b
    assert_equal("\u3042\u3044".b, f.read_nonblock(f.size, s))
  end

  def test_sysread
    f = StringIO.new("sysread \u{30c6 30b9 30c8}")
    assert_equal "sysread \u{30c6 30b9 30c8}", f.sysread
    assert_equal "", f.sysread
    assert_raise(EOFError) { f.sysread(1) }
    f.rewind
    assert_equal Encoding::ASCII_8BIT, f.sysread(3).encoding
  end

  def test_pread
    f = StringIO.new("pread")
    f.read

    assert_equal "pre".b, f.pread(3, 0)
    assert_equal "read".b, f.pread(4, 1)
    assert_equal Encoding::ASCII_8BIT, f.pread(4, 1).encoding

    buf = "".b
    f.pread(3, 0, buf)
    assert_equal "pre".b, buf
    f.pread(4, 1, buf)
    assert_equal "read".b, buf

    assert_raise(EOFError) { f.pread(1, 5) }
    assert_raise(ArgumentError) { f.pread(-1, 0) }
    assert_raise(ArgumentError) { f.pread(0, 0, f.string) }
    assert_raise(Errno::EINVAL) { f.pread(3, -1) }
    assert_raise(Errno::EINVAL) { f.pread(0, -1) }
    assert_raise(IOError) { StringIO.new(nil, "w").pread(3, 0) }
    assert_raise(TypeError) { f.pread(3, 0, []) }

    assert_equal "".b, StringIO.new("").pread(0, 0)

    buf = "stale".b
    assert_same buf, StringIO.new("").pread(0, 0, buf)
    assert_equal "".b, buf

    assert_nothing_raised { StringIO.new("pread").freeze.pread(3, 0)}
  end

  def test_read_convert_arguments_before_readable_check
    stringio = StringIO.new("abc")
    stringio.close
    assert_raise(TypeError) {stringio.read(Object.new)}
    assert_raise(TypeError) {stringio.read(1, Object.new)}
    assert_raise(IOError) {stringio.read(nil, Object.new)}
    assert_raise(TypeError) {stringio.pread(Object.new, 0)}
    assert_raise(TypeError) {stringio.pread(1, 0, Object.new)}
  end

  def test_read_check_length_before_converting_buffer
    stringio = StringIO.new("abc")
    assert_raise(ArgumentError) {stringio.read(-1, Object.new)}
    assert_raise(ArgumentError) {stringio.pread(-1, Object.new)}
    assert_raise(TypeError) {stringio.pread(1, -1, Object.new)}
  end

  def test_size
    f = StringIO.new("1234")
    assert_equal(4, f.size)
    assert_equal(4, f.length)
    f.freeze
    assert_nothing_raised { f.size }
    assert_nothing_raised { f.length }
  end

  # This test is should in ruby/test_method.rb
  # However this test depends on stringio library,
  # we write it here.
  class C < StringIO
    alias old_init initialize
    attr_reader :foo
    def initialize
      @foo = :ok
      old_init
    end
  end

  def test_method
    assert_equal(:ok, C.new.foo, 'Bug #632 [ruby-core:19282]')
  end

  def test_ungetc_pos
    b = '\\b00010001 \\B00010001 \\b1 \\B1 \\b000100011'
    s = StringIO.new( b )
    expected_pos = 0
    while n = s.getc
      assert_equal( expected_pos + 1, s.pos )

      s.ungetc( n )
      assert_equal( expected_pos, s.pos )
      assert_equal( n, s.getc )

      expected_pos += 1
    end
  end

  def test_getc_broken_multibyte
    # A character the remaining bytes cannot complete yields one byte, and never
    # reads or seeks past the end of the string.
    truncated = "x\u3042".byteslice(0, 2)
    s = StringIO.new(truncated)
    assert_equal("x", s.getc)
    assert_equal("\xE3".b, s.getc.b)
    assert_equal(2, s.pos)
    assert_nil(s.getc)

    # The same holds starting inside a complete character.
    s = StringIO.new("\u3042")
    s.pos = 1
    assert_equal("\x81".b, s.getc.b)
    assert_equal(2, s.pos)

    # A whole character is still returned whole.
    s = StringIO.new("\u3042")
    assert_equal("\u3042", s.getc)
    assert_equal(3, s.pos)

    # A string that shares a backing buffer with a longer one must be measured at
    # its own offset, not the buffer's start.
    s = StringIO.new("\u3042\u3044\u3046".byteslice(1, 3))
    assert_equal("\x81".b, s.getc.b)
    assert_equal(1, s.pos)
  end

  def test_each_codepoint_broken_multibyte
    # A string that shares a backing buffer with a longer one must not
    # read the buffer past its own end.
    s = StringIO.new("\u3042\u3044".byteslice(0, 2))
    assert_raise(ArgumentError) {s.each_codepoint {}}
  end

  def test_ungetc_padding
    s = StringIO.new()
    s.pos = 2
    s.ungetc("a")
    assert_equal("\0""a", s.string)
    s.pos = 0
    s.ungetc("b")
    assert_equal("b""\0""a", s.string)

    s = StringIO.new("abc")
    s.pos = 5
    s.ungetc("d")
    assert_equal("abc""\0""d", s.string)
    assert_equal(4, s.pos)
  end

  def test_ungetc_fill
    count = 100
    s = StringIO.new
    s.print 'a' * count
    s.ungetc('b' * (count * 5))
    assert_equal((count * 5), s.string.size)
    assert_match(/\Ab+\z/, s.string)
  end

  def test_ungetc_same_string
    s = StringIO.new("abc" * 30)
    s.ungetc(s.string)
    assert_match(/\A(?:abc){60}\z/, s.string)

    s = StringIO.new("abc" * 30)
    s.pos = 70 # ("abc".size * 30 - 70).divmod(3) == [6, 2]
    s.ungetc(s.string)
    assert_match(/\A(?:abc){30}bc(?:abc){6}\z/, s.string)
  end

  def test_unget_frozen
    stringio = StringIO.new("abc")
    stringio.getc
    stringio.freeze
    assert_raise(FrozenError) {stringio.ungetc("x")}
    assert_raise(FrozenError) {stringio.ungetbyte(0x79)}
    assert_raise(FrozenError) {stringio.ungetc(nil)}
    assert_raise(FrozenError) {stringio.ungetbyte(nil)}
    assert_equal(["abc", 1], [stringio.string, stringio.pos])
  end

  def test_ungetbyte_pos
    b = '\\b00010001 \\B00010001 \\b1 \\B1 \\b000100011'
    s = StringIO.new( b )
    expected_pos = 0
    while n = s.getbyte
      assert_equal( expected_pos + 1, s.pos )

      s.ungetbyte( n )
      assert_equal( expected_pos, s.pos )
      assert_equal( n, s.getbyte )

      expected_pos += 1
    end
  end

  def test_ungetbyte_padding
    s = StringIO.new()
    s.pos = 2
    s.ungetbyte("a".ord)
    assert_equal("\0""a", s.string)
    s.pos = 0
    s.ungetbyte("b".ord)
    assert_equal("b""\0""a", s.string)

    s = StringIO.new("abc")
    s.pos = 5
    s.ungetbyte("d".ord)
    assert_equal("abc""\0""d", s.string)
    assert_equal(4, s.pos)

    s = StringIO.new("abcde")
    s.pos = 9
    s.ungetbyte("f")
    assert_equal("abcde""\0\0\0""f", s.string)
    assert_equal(8, s.pos)

    s = StringIO.new("abc")
    s.pos = 4
    s.ungetbyte("de")
    assert_equal("abde", s.string)
    assert_equal(2, s.pos)
  end

  def test_ungetbyte_fill
    count = 100
    s = StringIO.new
    s.print 'a' * count
    s.ungetbyte('b' * (count * 5))
    assert_equal((count * 5), s.string.size)
    assert_match(/\Ab+\z/, s.string)
  end

  def test_ungetbyte_same_string
    s = StringIO.new("abc" * 30)
    s.ungetc(s.string)
    assert_match(/\A(?:abc){60}\z/, s.string)

    s = StringIO.new("abc" * 30)
    s.pos = 70 # ("abc".size * 30 - 70).divmod(3) == [6, 2]
    s.ungetbyte(s.string)
    assert_match(/\A(?:abc){30}bc(?:abc){6}\z/, s.string)
  end

  def test_frozen
    s = StringIO.new
    s.freeze
    bug = '[ruby-core:33648]'
    exception_class = defined?(FrozenError) ? FrozenError : RuntimeError
    assert_raise(exception_class, bug) {s.puts("foo")}
    assert_raise(exception_class, bug) {s.string = "foo"}
    assert_raise(exception_class, bug) {s.reopen("")}
  end

  def test_frozen_read
    stringio = StringIO.new("abc\ndef\n")
    stringio.getc
    stringio.freeze
    assert_raise(FrozenError) {stringio.getc}
    assert_raise(FrozenError) {stringio.getbyte}
    assert_raise(FrozenError) {stringio.read}
    assert_raise(FrozenError) {stringio.gets}
    assert_raise(FrozenError) {stringio.each_line {}}
    assert_raise(FrozenError) {stringio.each_byte {}}
    assert_raise(FrozenError) {stringio.each_codepoint {}}
    assert_equal([1, 0], [stringio.pos, stringio.lineno])
  end

  def test_frozen_query
    stringio = StringIO.new("abc\ndef\n")
    stringio.getc
    stringio.freeze
    assert_equal([1, 0, false, false, 8, "abc\ndef\n"],
                 [stringio.pos, stringio.lineno, stringio.eof?,
                  stringio.closed?, stringio.size, stringio.string])
    assert_equal("ab", stringio.pread(2, 0))
  end

  def test_frozen_string
    s = StringIO.new("".freeze)
    bug = '[ruby-core:48530]'
    assert_raise(IOError, bug) {s.write("foo")}
    assert_raise(IOError, bug) {s.ungetc("a")}
    assert_raise(IOError, bug) {s.ungetbyte("a")}
  end

  def test_readlines_limit_0
    assert_raise(ArgumentError, "[ruby-dev:43392]") { StringIO.new.readlines(0) }
  end

  def test_each_line_limit_0
    assert_raise(ArgumentError, "[ruby-dev:43392]") { StringIO.new.each_line(0){} }
    assert_raise(ArgumentError, "[ruby-dev:43392]") { StringIO.new.each_line("a",0){} }
  end

  def test_binmode
    s = StringIO.new
    s.set_encoding('utf-8')
    assert_same s, s.binmode

    bug_11945 = '[ruby-core:72699] [Bug #11945]'
    assert_equal Encoding::ASCII_8BIT, s.external_encoding, bug_11945
  end

  def test_new_block_warning
    assert_warn(/does not take block/) do
      StringIO.new {}
    end
  end

  def test_overflow
    intptr_max = RbConfig::LIMITS["INTPTR_MAX"]
    return if intptr_max > StringIO::MAX_LENGTH
    limit = intptr_max - 0x10
    assert_separately(%w[-W0 -rstringio], "#{<<-"begin;"}\n#{<<-"end;"}")
    begin;
      limit = #{limit}
      ary = []
      begin
        x = "a"*0x100000
        break if [x].pack("p").unpack("i!")[0] < 0
        ary << x
      end while ary.size <= 100
      s = StringIO.new(x)
      s.gets("xxx", limit)
      assert_equal(0x100000, s.pos)
    end;
  end

  def test_encoding_write
    s = StringIO.new("", "w:utf-32be")
    s.print "abc"
    assert_equal("abc".encode("utf-32be"), s.string)
  end

  def test_encoding_read
    s = StringIO.new("abc".encode("utf-32be"), "r:utf-8")
    assert_equal("\0\0\0a\0\0\0b\0\0\0c", s.read)
  end

  %w/UTF-8 UTF-16BE UTF-16LE UTF-32BE UTF-32LE/.each do |name|
    define_method("test_strip_bom:#{name}") do
      text = "\uFEFF\u0100a"
      content = text.encode(name)
      result = StringIO.new(content, mode: 'rb:BOM|UTF-8').read
      assert_equal(Encoding.find(name), result.encoding, name)
      assert_equal(content[1..-1].b, result.b, name)

      StringIO.open(content) {|f|
        assert_equal(Encoding.find(name), f.set_encoding_by_bom)
      }
    end
  end

  def test_binary_encoding_read_and_default_internal
    verbose, $VERBOSE = $VERBOSE, nil
    default_internal = Encoding.default_internal
    Encoding.default_internal = Encoding::UTF_8
    $VERBOSE = verbose
    assert_equal Encoding::BINARY, StringIO.new("Hello".b).read.encoding
  ensure
    $VERBOSE = nil
    Encoding.default_internal = default_internal
    $VERBOSE = verbose
  end

  def test_coderange_after_overwrite
    s = StringIO.new("".b)

    s.write("a=b&c=d")
    s.rewind
    assert_predicate(s.string, :ascii_only?)
    s.write "\u{431 43e 433 443 441}"
    assert_not_predicate(s.string, :ascii_only?)

    s = StringIO.new("\u{3042}")
    s.rewind
    assert_not_predicate(s.string, :ascii_only?)
    s.write('aaaa')
    assert_predicate(s.string, :ascii_only?)
  end

  def test_coderange_after_ungetc
    s = StringIO.new("1234")
    assert_predicate(s.string, :ascii_only?)
    s.pos = 2
    s.ungetc("\u{3c6}")
    assert_not_predicate(s.string, :ascii_only?)
    assert_equal(["\u{3c6}", "3", "4"], s.string.chars)

    s = StringIO.new("1234")
    assert_predicate(s.string, :ascii_only?)
    s.pos = 2
    s.ungetc(0x3c6)
    assert_not_predicate(s.string, :ascii_only?)

    s = StringIO.new("\u{3c6 3c6}")
    assert_predicate(s.string, :valid_encoding?)
    s.pos = 1
    s.ungetc("a")
    assert_not_predicate(s.string, :valid_encoding?)
  end

  def test_coderange_after_ungetbyte
    s = StringIO.new("1234")
    assert_predicate(s.string, :ascii_only?)
    s.pos = 2
    s.ungetbyte("\u{3c6}")
    assert_not_predicate(s.string, :ascii_only?)

    s = StringIO.new("1234")
    assert_predicate(s.string, :ascii_only?)
    s.pos = 1
    s.ungetbyte(0xff)
    assert_not_predicate(s.string, :valid_encoding?)

    s = StringIO.new("\u{3c6 3c6}")
    assert_predicate(s.string, :valid_encoding?)
    s.pos = 1
    s.ungetbyte(0x61)
    assert_not_predicate(s.string, :valid_encoding?)
  end

  def test_coderange_after_read_into_buffer
    s = StringIO.new("01234567890".b)

    buf = "¿Cómo estás? Ça va bien?"
    assert_not_predicate(buf, :ascii_only?)

    assert_predicate(s.string, :ascii_only?)

    s.read(10, buf)

    assert_predicate(buf, :ascii_only?)
    assert_equal '0123456789', buf
  end

  require "objspace"
  if ObjectSpace.respond_to?(:dump) && ObjectSpace.dump(eval(%{"test"})).include?('"chilled":true') # Ruby 3.4+ chilled strings
    def test_chilled_string
      chilled_string = eval(%{""})
      io = StringIO.new(chilled_string)
      assert_warning(/literal string will be frozen/) { io << "test" }
      assert_equal("test", io.string)
      assert_same(chilled_string, io.string)
    end

    def test_chilled_string_string_set
      io = StringIO.new
      chilled_string = eval(%{""})
      io.string = chilled_string
      assert_warning(/literal string will be frozen/) { io << "test" }
      assert_equal("test", io.string)
      assert_same(chilled_string, io.string)
    end

    def test_chilled_string_set_enocoding
      chilled_string = eval(%{""})
      io = StringIO.new(chilled_string)
      assert_warning("") { io.set_encoding(Encoding::BINARY) }
      assert_same(chilled_string, io.string)
    end
  end

  def test_eof
    f = StringIO.new
    assert_equal(true, f.eof)
    assert_equal(true, f.eof?)
    f.ungetc("1234")
    assert_equal(false, f.eof)
    assert_equal(false, f.eof?)
    f.freeze
    assert_nothing_raised { f.eof }
    assert_nothing_raised { f.eof? }
  end

  def test_pid
    f = StringIO.new
    assert_equal(nil, f.pid)
    f.freeze
    assert_nothing_raised { f.pid }
  end

  def test_fileno
    f = StringIO.new
    assert_equal(nil, f.fileno)
    f.freeze
    assert_nothing_raised { f.fileno }
  end

  def test_external_encoding
    f = StringIO.new
    assert_equal(Encoding.find("external"), f.external_encoding)
    f = StringIO.new("1234".encode("UTF-16BE"))
    assert_equal(Encoding::UTF_16BE, f.external_encoding)
    f.freeze
    assert_nothing_raised { f.external_encoding }
  end

  def test_string
    f = StringIO.new
    assert_equal("", f.string)
    f = StringIO.new("1234")
    assert_equal("1234", f.string)
    f.freeze
    assert_nothing_raised { f.string }
  end

  def test_initialize_copy
    f = StringIO.new("1234")
    f.read(1)
    f2 = f.dup
    assert_equal(1, f2.pos)
    f.read(1)
    assert_equal(2, f2.pos)
    f.ungetc("56")
    assert_equal(0, f2.pos)
    assert_equal("5634", f2.string)
    f.freeze
    f2 = f.dup
    assert_not_predicate(f2, :frozen?)
  end

  def test_set_string_via_dup_with_gc
    omit "This is for the write barrier of CRuby" unless RUBY_ENGINE == "ruby"
    assert_separately(%w[-rstringio], "#{<<-"begin;"}\n#{<<-"end;"}")
    begin;
      io = StringIO.new("old".dup)
      4.times {GC.start} # Promote io to the old generation
      io.dup.string = "new" * 100
      GC.verify_internal_consistency
    end;
  end

  def test_set_string_conversion_error
    stringio = StringIO.new("hello")
    assert_raise(TypeError) {stringio.string = Object.new}
    assert_equal([false, false], [stringio.closed_read?, stringio.closed_write?])
  end

  def test_new_during_mode_conversion
    mode = Object.new
    mode.define_singleton_method(:to_str) {StringIO.new("", "a"); "r"}
    assert_predicate(StringIO.new("".dup, mode), :closed_write?)
  end

  def test_reopen_during_argument_conversion
    ops = [
      ->(stringio, arg) {stringio.read(arg)},
      ->(stringio, arg) {stringio.read(5, arg)},
      ->(stringio, arg) {stringio.pread(5, arg)},
      ->(stringio, arg) {stringio.pread(5, 0, arg)},
      ->(stringio, arg) {stringio.pos = arg},
      ->(stringio, arg) {stringio.seek(arg)},
      ->(stringio, arg) {stringio.lineno = arg},
      ->(stringio, arg) {stringio.truncate(arg)},
      ->(stringio, arg) {stringio.write(arg)},
      ->(stringio, arg) {stringio.putc(arg)},
      ->(stringio, arg) {stringio.print(arg)},
      ->(stringio, arg) {stringio << arg},
      ->(stringio, arg) {stringio.syswrite(arg)},
      ->(stringio, arg) {stringio.write_nonblock(arg)},
      ->(stringio, arg) {stringio.ungetc(arg)},
      ->(stringio, arg) {stringio.ungetbyte(arg)},
      ->(stringio, arg) {stringio.string = arg},
      ->(stringio, arg) {stringio.reopen("", arg)},
      ->(stringio, arg) {stringio.send(:initialize, arg)},
      ->(stringio, arg) {stringio.gets(arg)},
      ->(stringio, arg) {stringio.gets(nil, arg)},
      ->(stringio, arg) {stringio.readlines(arg)},
      ->(stringio, arg) {stringio.each_line(arg) {}},
    ]
    ops.each do |op|
      # Applies op to stringio.  stringio is reopened to target during
      # the argument conversion if target is given.
      run = ->(stringio, target) do
        arg = Object.new
        arg.define_singleton_method(:to_int) {stringio.reopen(target) if target; 5}
        arg.define_singleton_method(:to_str) {stringio.reopen(target) if target; "r"}
        arg.define_singleton_method(:to_s) {stringio.reopen(target) if target; "r"}
        result = op.call(stringio, arg)
        result = nil if result.equal?(arg) or result.equal?(stringio)
        [result, stringio.pos, stringio.lineno, stringio.string]
      end
      message = op.source_location.join(":")
      stringio = StringIO.new("hello\n" * 10)
      target = StringIO.new("world\n" * 10)
      actual = run.call(stringio, target)
      assert_same(target.string, stringio.string, message)
      # The operation must be applied to the reopened stream.
      expected = run.call(StringIO.new("world\n" * 10), nil)
      assert_equal(expected, actual, message)
    end
  end

  def test_reopen_during_argument_conversion_to_underlying_string
    ops = [
      ->(stringio, arg, target) {stringio.read(arg, target.string)},
      ->(stringio, arg, target) {stringio.read(5, arg)},
      ->(stringio, arg, target) {stringio.pread(5, 0, arg)},
    ]
    ops.each do |op|
      stringio = StringIO.new("hello")
      target = StringIO.new("world")
      arg = Object.new
      arg.define_singleton_method(:to_int) {stringio.reopen(target); 5}
      arg.define_singleton_method(:to_str) {stringio.reopen(target); target.string}
      assert_raise(ArgumentError, op.source_location.join(":")) do
        op.call(stringio, arg, target)
      end
    end
  end

  # Loading a transcoder or an encoding calls #to_path of objects in
  # $LOAD_PATH.  This must run in a separate process because it's
  # called only when they aren't loaded yet.
  def assert_reopen_during_load(prepare, operate)
    omit "JRuby doesn't load transcoders and encodings" if RUBY_ENGINE == "jruby"
    assert_separately(%w[-rstringio], "#{<<-"begin;"}\n#{<<-"end;"}")
    begin;
      stringio, target = #{prepare}
      reopening = stringio
      path = Object.new
      path.define_singleton_method(:to_path) do
        if reopening
          reopening.reopen(target)
          reopening = nil
          GC.start
        end
        "/nonexistent"
      end
      $LOAD_PATH.unshift(path)
      begin
        actual = #{operate}
      ensure
        $LOAD_PATH.delete(path)
      end
      stringio, = #{prepare}
      expected = #{operate}
      assert_equal(expected, actual)
    end;
  end

  def test_reopen_during_transcoder_load_in_write
    assert_reopen_during_load(<<-'PREPARE', <<-'OPERATE')
      2.times.map {StringIO.new("".encode("EUC-JP"))}
    PREPARE
      [stringio.write("\u3042"), stringio.string]
    OPERATE
  end

  def test_reopen_during_transcoder_load_in_ungetc
    assert_reopen_during_load(<<-'PREPARE', <<-'OPERATE')
      2.times.map {StringIO.new("abc".encode("EUC-JP"))}
    PREPARE
      [stringio.ungetc("\u3042"), stringio.string]
    OPERATE
  end

  def test_reopen_during_encoding_load_in_set_encoding_by_bom
    assert_reopen_during_load(<<-'PREPARE', <<-'OPERATE')
      2.times.map {StringIO.new("\xFE\xFFab".b)}
    PREPARE
      [stringio.set_encoding_by_bom, stringio.pos, stringio.string.encoding]
    OPERATE
  end

  def test_reopen_during_integer_and_in_ungetbyte
    omit "JRuby doesn't call Integer#&" if RUBY_ENGINE == "jruby"
    assert_separately(%w[-rstringio], "#{<<-"begin;"}\n#{<<-"end;"}")
    begin;
      stringio = StringIO.new("hello".dup)
      target = StringIO.new("world".dup)
      reopening = stringio
      Integer.class_eval do
        alias_method :and_without_reopen, :&
        define_method(:&) do |other|
          if reopening
            reopening.reopen(target)
            reopening = nil
            GC.start
          end
          and_without_reopen(other)
        end
      end
      stringio.ungetbyte(0x41)
      assert_equal("A", stringio.read(1))
    end;
  end

  def test_reopen_to_other_encoding_during_separator_conversion
    ops = [
      ->(stringio, arg) {stringio.gets(arg)},
      ->(stringio, arg) {stringio.readlines(arg)},
      ->(stringio, arg) {stringio.each_line(arg) {}},
    ]
    ops.each do |op|
      stringio = StringIO.new("a\nb\n")
      target = StringIO.new("x\ny\n".encode("UTF-16LE"))
      arg = Object.new
      arg.define_singleton_method(:to_str) {stringio.reopen(target); "\n"}
      assert_raise(ArgumentError, op.source_location.join(":")) do
        op.call(stringio, arg)
      end
    end
  end

  def test_reopen_during_set_encoding_conversion
    stringio = StringIO.new("hello")
    target = StringIO.new("world")
    arg = Object.new
    arg.define_singleton_method(:to_str) {stringio.reopen(target); "US-ASCII"}
    stringio.set_encoding(arg)
    assert_equal(Encoding::US_ASCII, target.external_encoding)
  end

  def test_reopen_to_closed_during_set_encoding_conversion
    stringio = StringIO.new("hello")
    target = StringIO.new("world")
    target.close
    arg = Object.new
    arg.define_singleton_method(:to_str) {stringio.reopen(target); "EUC-JP"}
    assert_raise(IOError) {stringio.set_encoding(arg)}
    assert_equal(Encoding::UTF_8, target.external_encoding)
  end

  def test_set_encoding_check_frozen_before_conversion
    stringio = StringIO.new("abc").freeze
    arg = Object.new
    arg.define_singleton_method(:to_str) {raise TypeError}
    assert_raise(FrozenError) {stringio.set_encoding(arg)}
  end

  def test_set_string_reopen_during_conversion_keeps_shared_stream
    stringio = StringIO.new("hello")
    shared = stringio.dup
    target = StringIO.new("world")
    arg = Object.new
    arg.define_singleton_method(:to_str) {stringio.reopen(target); "new"}
    stringio.string = arg
    assert_equal(["new", "hello"], [target.string, shared.read])
  end

  def test_reopen_to_unreadable_during_ungetc_conversion
    stringio = StringIO.new("hello")
    target = StringIO.new("world")
    target.close_read
    arg = Object.new
    arg.define_singleton_method(:to_str) {stringio.reopen(target); "x"}
    assert_raise(IOError) {stringio.ungetc(arg)}
    assert_equal("world", target.string)
  end

  def test_reopen_to_unreadable_during_ungetbyte_conversion
    stringio = StringIO.new("hello")
    target = StringIO.new("world")
    target.close_read
    arg = Object.new
    arg.define_singleton_method(:to_str) {stringio.reopen(target); "x"}
    assert_raise(IOError) {stringio.ungetbyte(arg)}
    assert_equal("world", target.string)
  end

  def test_reopen_to_unwritable_during_write_conversion
    stringio = StringIO.new("hello")
    target = StringIO.new("world", "r")
    arg = Object.new
    arg.define_singleton_method(:to_s) {stringio.reopen(target); "XY"}
    assert_raise(IOError) {stringio.write(arg)}
    assert_equal("world", target.string)
  end

  def test_reopen_to_unwritable_during_truncate_conversion
    stringio = StringIO.new("hello")
    target = StringIO.new("world", "r")
    arg = Object.new
    arg.define_singleton_method(:to_int) {stringio.reopen(target); 0}
    assert_raise(IOError) {stringio.truncate(arg)}
    assert_equal("world", target.string)
  end

  def test_reopen_freeze_during_argument_conversion
    f = StringIO.new("hello")
    c = Object.new
    c.define_singleton_method(:to_str) {f.freeze; "new"}
    assert_raise(FrozenError) {f.reopen(c, "r")}
    assert_equal(["hello", false], [f.string, f.closed_write?])
  end

  def test_initialize_frozen
    f = StringIO.new("hello")
    f.freeze
    assert_raise(FrozenError) {f.send(:initialize, "new")}
    assert_equal("hello", f.string)
  end

  def test_reopen_freeze_during_to_strio
    f = StringIO.new("hello")
    g = StringIO.new("world")
    c = Object.new
    c.define_singleton_method(:to_strio) {f.freeze; g}
    assert_raise(FrozenError) {f.reopen(c)}
    assert_equal("hello", f.string)
  end

  def test_initialize_copy_frozen
    f = StringIO.new("hello")
    f.freeze
    assert_raise(FrozenError) {f.send(:initialize_copy, StringIO.new("world"))}
    assert_equal("hello", f.string)
    # Like Object#initialize_copy, copying from itself does nothing.
    assert_same(f, f.send(:initialize_copy, f))
  end

  def test_dup_and_clone_frozen
    f = StringIO.new("hello")
    f.freeze
    assert_equal(["hello", false], [f.dup.string, f.dup.frozen?])
    assert_equal(["hello", true], [f.clone.string, f.clone.frozen?])
  end

  def test_write_null_device_with_encoding
    f = StringIO.new(nil, external_encoding: "UTF-8")
    assert_equal(0, f.write("abc"))
    assert_nil(f.string)
  end

  def test_set_encoding_by_bom_null_device
    assert_nil(StringIO.new(nil).set_encoding_by_bom)
    assert_nil(StringIO.new(nil, "r:BOM|UTF-8").string)
  end

  def test_reopen_during_chilled_string_warning
    verbose = $VERBOSE
    deprecated = Warning[:deprecated]
    Warning[:deprecated] = true
    other = StringIO.new(+"other")
    cases = {
      write: [StringIO.new(eval('""')), ->(io) { io.write("A") }],
      ungetc: [StringIO.new(eval('"abc"')), ->(io) { io.getc; io.ungetc(0x41) }],
      reopen: [StringIO.new(+"x"), ->(io) { io.reopen(eval('"y"'), "w") }],
      bom: [StringIO.new(eval('"\\u{feff}abc"')), ->(io) { io.set_encoding_by_bom }],
    }

    cases.each do |name, (victim, operation)|
      Warning.define_singleton_method(:warn) do |_message, category: nil, **|
        victim.reopen(other) if category == :deprecated && victim
        nil
      end
      assert_raise(IOError, name.to_s) do
        operation.call(victim)
      end
    end
  ensure
    wclass = Warning.singleton_class
    wclass.remove_method(:warn) if wclass.method_defined?(:warn, false)
    Warning[:deprecated] = deprecated
    $VERBOSE = verbose
  end if RUBY_ENGINE == "ruby" and RUBY_VERSION >= "3.4."

  private

  def assert_string(content, encoding, str, mesg = nil)
    assert_equal([content, encoding], [str, str.encoding], mesg)
  end
end
