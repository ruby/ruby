require_relative 'spec_helper'

load_extension('util')

describe "C-API Util function" do
  before :each do
    @o = CApiUtilSpecs.new
  end

  describe "rb_scan_args" do
    before :each do
      @prc = -> { 1 }
      @acc = []
      ScratchPad.record @acc
    end

    it "assigns the required arguments scanned" do
      obj = Object.new
      @o.rb_scan_args([obj, 2], "2", 2, @acc).should == 2
      ScratchPad.recorded.should == [obj, 2]
    end

    it "raises an ArgumentError if there are insufficient arguments" do
      -> { @o.rb_scan_args([1, 2], "3", 0, @acc) }.should.raise(ArgumentError, "wrong number of arguments (given 2, expected 3)")
    end

    it "raises an ArgumentError if there are too many arguments" do
      -> { @o.rb_scan_args([1, 2, 3, 4], "3", 0, @acc) }.should.raise(ArgumentError, "wrong number of arguments (given 4, expected 3)")
    end

    it "assigns the required and optional arguments scanned" do
      @o.rb_scan_args([1, 2], "11", 2, @acc).should == 2
      ScratchPad.recorded.should == [1, 2]
    end

    it "assigns the optional arguments scanned" do
      @o.rb_scan_args([1, 2], "02", 2, @acc).should == 2
      ScratchPad.recorded.should == [1, 2]
    end

    it "assigns nil for optional arguments that are not present" do
      @o.rb_scan_args([1], "03", 3, @acc).should == 1
      ScratchPad.recorded.should == [1, nil, nil]
    end

    it "assigns the required and optional arguments and splats the rest" do
      @o.rb_scan_args([1, 2, 3, 4], "11*", 3, @acc).should == 4
      ScratchPad.recorded.should == [1, 2, [3, 4]]
    end

    it "assigns the required and optional arguments and empty Array when there are no arguments to splat" do
      @o.rb_scan_args([1, 2], "11*", 3, @acc).should == 2
      ScratchPad.recorded.should == [1, 2, []]
    end

    it "assigns required, optional arguments scanned and the passed block" do
      @o.rb_scan_args([1, 2], "11&", 3, @acc, &@prc).should == 2
      ScratchPad.recorded.should == [1, 2, @prc]
    end

    it "assigns required, optional, splatted arguments scanned and the passed block" do
      @o.rb_scan_args([1, 2, 3, 4], "11*&", 4, @acc, &@prc).should == 4
      ScratchPad.recorded.should == [1, 2, [3, 4], @prc]
    end

    it "assigns required arguments, nil for missing optional arguments and the passed block" do
      @o.rb_scan_args([1], "12&", 4, @acc, &@prc).should == 1
      ScratchPad.recorded.should == [1, nil, nil, @prc]
    end

    it "assigns required, splatted arguments and the passed block" do
      @o.rb_scan_args([1, 2, 3], "1*&", 3, @acc, &@prc).should == 3
      ScratchPad.recorded.should == [1, [2, 3], @prc]
    end

    it "assigns post-splat arguments" do
      @o.rb_scan_args([1, 2, 3], "00*1", 2, @acc).should == 3
      ScratchPad.recorded.should == [[1, 2], 3]
    end

    it "assigns required, optional, splat and post-splat arguments" do
      @o.rb_scan_args([1, 2, 3, 4, 5], "11*1", 4, @acc).should == 5
      ScratchPad.recorded.should == [1, 2, [3, 4], 5]
    end

    it "assigns required, splat, post-splat arguments" do
      @o.rb_scan_args([1, 2, 3, 4], "10*1", 3, @acc).should == 4
      ScratchPad.recorded.should == [1, [2, 3], 4]
    end

    it "assigns optional, splat, post-splat arguments" do
      @o.rb_scan_args([1, 2, 3, 4], "01*1", 3, @acc).should == 4
      ScratchPad.recorded.should == [1, [2, 3], 4]
    end

    it "assigns required, optional, splat, post-splat and block arguments" do
      @o.rb_scan_args([1, 2, 3, 4, 5], "11*1&", 5, @acc, &@prc).should == 5
      ScratchPad.recorded.should == [1, 2, [3, 4], 5, @prc]
    end

    it "assigns Hash arguments" do
      h = {a: 1, b: 2}
      @o.rb_scan_args([h], "k0:", 1, @acc).should == 0
      ScratchPad.recorded.should == [h]
    end

    it "assigns required and Hash arguments" do
      h = {a: 1, b: 2}
      @o.rb_scan_args([1, h], "k1:", 2, @acc).should == 1
      ScratchPad.recorded.should == [1, h]
    end

    it "assigns required and Hash arguments with optional Hash" do
      @o.rb_scan_args([1], "1:", 2, @acc).should == 1
      ScratchPad.recorded.should == [1, nil]
    end

    it "rejects the use of nil as a hash" do
      -> {
        @o.rb_scan_args([1, nil], "1:", 2, @acc)
      }.should.raise(ArgumentError, "wrong number of arguments (given 2, expected 1)")
      ScratchPad.recorded.should == []
    end

    it "rejects the use of of a non-Hash as keywords" do
      -> {
        @o.rb_scan_args([42], ":", 1, @acc)
      }.should.raise(ArgumentError, "wrong number of arguments (given 1, expected 0)")
      ScratchPad.recorded.should == []
    end

    it "assigns required and optional arguments with no hash argument given" do
      @o.rb_scan_args([1, 7, 4], "21:", 3, @acc).should == 3
      ScratchPad.recorded.should == [1, 7, 4]
    end

    it "assigns optional arguments with no hash argument given" do
      @o.rb_scan_args([1, 7], "02:", 3, @acc).should == 2
      ScratchPad.recorded.should == [1, 7, nil]
    end

    it "assigns optional arguments with no hash argument given and rejects the use of optional nil argument as a hash" do
      -> {
        @o.rb_scan_args([1, nil], "02:", 3, @acc).should == 2
      }.should_not complain

      ScratchPad.recorded.should == [1, nil, nil]
    end

    it "assigns required, optional, splat, post-splat, Hash and block arguments" do
      h = {a: 1, b: 2}
      @o.rb_scan_args([1, 2, 3, 4, 5, h], "k11*1:&", 6, @acc, &@prc).should == 5
      ScratchPad.recorded.should == [1, 2, [3, 4], 5, h, @prc]
    end

    it "does not reject non-symbol keys in keyword arguments" do
      h = {1 => 2, 3 => 4}
      @o.rb_scan_args([h], "k0:", 1, @acc).should == 0
      ScratchPad.recorded.should == [h]
    end

    it "does not reject non-symbol keys in keyword arguments with required argument" do
      h = {1 => 2, 3 => 4}
      @o.rb_scan_args([1, h], "k1:", 2, @acc).should == 1
      ScratchPad.recorded.should == [1, h]
    end

    it "considers keyword arguments with non-symbol keys as keywords when using splat and post arguments" do
      h = {1 => 2, 3 => 4}
      @o.rb_scan_args([1, 2, 3, 4, 5, h], "k11*1:&", 6, @acc, &@prc).should == 5
      ScratchPad.recorded.should == [1, 2, [3, 4], 5, h, @prc]
    end
  end

  describe "rb_get_kwargs" do
    it "extracts required arguments in the order requested" do
      h = { :a => 7, :b => 5 }
      @o.rb_get_kwargs(h, [:b, :a], 2, 0).should == [5, 7]
      h.should == {}
    end

    it "extracts required and optional arguments in the order requested" do
      h = { :a => 7, :c => 12, :b => 5 }
      @o.rb_get_kwargs(h, [:b, :a, :c], 2, 1).should == [5, 7, 12]
      h.should == {}
    end

    it "accepts nil instead of a hash when only optional arguments are requested" do
      h = nil
      @o.rb_get_kwargs(h, [:b, :a, :c], 0, 3).should == []
      h.should == nil
    end

    it "raises an error if a required argument is not in the hash" do
      h = { :a => 7, :c => 12, :b => 5 }
      -> { @o.rb_get_kwargs(h, [:b, :d], 2, 0) }.should.raise(ArgumentError, "missing keyword: :d")
      h.should == {:a => 7, :c => 12}
    end

    it "raises an error if given hash is nil and required arguments are specified" do
      h = nil
      -> { @o.rb_get_kwargs(h, [:a], 1, 0) }.should.raise(ArgumentError, "missing keyword: :a")
      h.should == nil
    end

    it "raises an error if given hash is nil and multiple required arguments are specified" do
      h = nil
      -> { @o.rb_get_kwargs(h, [:a, :b], 2, 0) }.should.raise(ArgumentError, "missing keywords: :a, :b")
      h.should == nil
    end

    it "does not raise an error for an optional argument not in the hash" do
      h = { :a => 7, :b => 5 }
      @o.rb_get_kwargs(h, [:b, :a, :c], 2, 1).should == [5, 7]
      h.should == {}
    end

    it "raises an error if there are additional arguments  and optional is positive" do
      h = { :a => 7, :c => 12, :b => 5 }
      -> { @o.rb_get_kwargs(h, [:b, :a], 2, 0) }.should.raise(ArgumentError, "unknown keyword: :c")
      h.should == {:c => 12}
    end

    it "leaves additional arguments in the hash if optional is negative" do
      h = { :a => 7, :c => 12, :b => 5 }
      @o.rb_get_kwargs(h, [:b, :a], 2, -1).should == [5, 7]
      h.should == {:c => 12}
    end
  end

  platform_is c_long_size: 64 do
    describe "rb_long2int" do
      it "raises a RangeError if the value is outside the range of a C int" do
        -> { @o.rb_long2int(0xffff_ffff_ffff) }.should.raise(RangeError)
      end
    end

    it "returns the C int value" do
      @o.rb_long2int(1234).should == 1234
    end
  end

  # #7896
  describe "rb_iter_break" do
    before :each do
      ScratchPad.record []
    end

    it "breaks a loop" do
      3.times do |i|
        if i == 2
          @o.rb_iter_break
        end
        ScratchPad << i
      end
      ScratchPad.recorded.should == [0, 1]
    end

    it "breaks the inner loop" do
      3.times do |i|
        3.times do |j|
          if i == 1
            @o.rb_iter_break
          end
          ScratchPad << [i, j]
        end
      end
      ScratchPad.recorded.should == [[0, 0], [0, 1], [0, 2], [2, 0], [2, 1], [2, 2]]
    end
  end

  describe "rb_sourcefile" do
    it "returns the current ruby file" do
      @o.rb_sourcefile.should == __FILE__
    end
  end

  describe "rb_sourceline" do
    it "returns the current ruby file" do
      @o.rb_sourceline.should.is_a?(Integer)
    end
  end

  # ruby/util.h redefines strtod as a macro calling ruby_strtod

  describe "strtod" do
    it "converts a string to a double and returns the remaining string" do
      d, s = @o.strtod("14.25test")
      d.should == 14.25
      s.should == "test"
    end

    it "returns 0 and the full string if there's no numerical value" do
      d, s = @o.strtod("test")
      d.should == 0
      s.should == "test"
    end
  end

  describe "ruby_strtod" do
    it "converts a string to a double and returns the remaining string" do
      d, s = @o.ruby_strtod("14.25test")
      d.should == 14.25
      s.should == "test"
    end

    it "returns 0 and the full string if there's no numerical value" do
      d, s = @o.ruby_strtod("test")
      d.should == 0
      s.should == "test"
    end
  end

  ruby_version_is "4.1" do
    describe "ruby_scan_float" do
      it "converts the start of a string to a double and returns the number of bytes scanned" do
        @o.ruby_scan_float("14.25test", 9).should == [14.25, 5]
      end

      it "accepts a sign and an exponent" do
        @o.ruby_scan_float("-1.5e3", 6).should == [-1500.0, 6]
        @o.ruby_scan_float("+2E-2", 5).should == [0.02, 5]
        @o.ruby_scan_float("-125.0E-4", 9).should == [-0.0125, 9]
      end

      it "accepts leading zeros" do
        @o.ruby_scan_float("007", 3).should == [7.0, 3]
      end

      it "stops before trailing spaces" do
        @o.ruby_scan_float("1 ", 2).should == [1.0, 1]
      end

      it "scans numbers longer than 128 bytes" do
        @o.ruby_scan_float("1" + "0" * 200, 201).should == [1e200, 201]
        @o.ruby_scan_float("0." + "0" * 300 + "1", 303).should == [1e-301, 303]
      end

      it "stops before a point or an exponent that is not followed by digits" do
        @o.ruby_scan_float("1.", 2).should == [1.0, 1]
        @o.ruby_scan_float("1.e5", 4).should == [1.0, 1]
        @o.ruby_scan_float("1e", 2).should == [1.0, 1]
        @o.ruby_scan_float("1e+", 3).should == [1.0, 1]
      end

      it "does not read past the given length" do
        @o.ruby_scan_float("1.25", 3).should == [1.2, 3]
        @o.ruby_scan_float("1e5", 2).should == [1.0, 1]
      end

      it "reads up to the NUL terminator when the length is -1" do
        @o.ruby_scan_float("1.25", -1).should == [1.25, 4]
        @o.ruby_scan_float("12x", -1).should == [12.0, 2]
        @o.ruby_scan_float("", -1).should == [0.0, 0]
      end

      it "returns 0.0 and scans 0 bytes when the string does not start with a number" do
        @o.ruby_scan_float("", 0).should == [0.0, 0]
        @o.ruby_scan_float("test", 4).should == [0.0, 0]
        @o.ruby_scan_float("-", 1).should == [0.0, 0]
        @o.ruby_scan_float("+", 1).should == [0.0, 0]
        @o.ruby_scan_float(".5", 2).should == [0.0, 0]
        @o.ruby_scan_float("-.5", 3).should == [0.0, 0]
        @o.ruby_scan_float("e5", 2).should == [0.0, 0]
        @o.ruby_scan_float(" 1", 2).should == [0.0, 0]
        @o.ruby_scan_float("\x001", 2).should == [0.0, 0]
        @o.ruby_scan_float("Infinity", 8).should == [0.0, 0]
        @o.ruby_scan_float("inf", 3).should == [0.0, 0]
        @o.ruby_scan_float("NaN", 3).should == [0.0, 0]
        @o.ruby_scan_float("nan", 3).should == [0.0, 0]
        @o.ruby_scan_float("_1", 2).should == [0.0, 0]
      end

      it "scans 0 bytes when the length is 0" do
        @o.ruby_scan_float("1", 0).should == [0.0, 0]
      end

      it "returns 0.0 and scans the bytes for a zero" do
        @o.ruby_scan_float("0", 1).should == [0.0, 1]
        @o.ruby_scan_float("0.0", 3).should == [0.0, 3]
      end

      it "returns a negative zero" do
        value, len = @o.ruby_scan_float("-0.0", 4)
        len.should == 4
        (1 / value).should == -Float::INFINITY
      end

      it "does not accept underscores or hexadecimal notation" do
        @o.ruby_scan_float("1_000", 5).should == [1.0, 1]
        @o.ruby_scan_float("0x10", 4).should == [0.0, 1]
      end

      it "returns an infinity for a number too large for a double" do
        @o.ruby_scan_float("1e400", 5).should == [Float::INFINITY, 5]
        @o.ruby_scan_float("-1e400", 6).should == [-Float::INFINITY, 6]
        @o.ruby_scan_float("1e99999999999999", 15).should == [Float::INFINITY, 15]
      end

      it "returns zero for a number too small for a double" do
        @o.ruby_scan_float("1e-400", 6).should == [0.0, 6]
      end

      it "scans the output of Float#to_s back to the same Float" do
        @o.ruby_scan_float("0.1", 3).should == [0.1, 3]
        @o.ruby_scan_float("0.3333333333333333", 18).should == [1.0 / 3, 18]
        @o.ruby_scan_float("1.0e+20", 7).should == [1e20, 7]
        @o.ruby_scan_float("1.0e-05", 7).should == [1e-5, 7]
        @o.ruby_scan_float("1.7976931348623157e+308", 23).should == [Float::MAX, 23]
        @o.ruby_scan_float("2.2250738585072014e-308", 23).should == [Float::MIN, 23]
        @o.ruby_scan_float("5.0e-324", 8).should == [5e-324, 8]
      end
    end

    describe "ruby_format_float" do
      before :each do
        @maxlen = CApiUtilSpecs::RUBY_FLOAT_FORMAT_MAXLEN
      end

      it "writes the same representation as Float#to_s and returns its length" do
        @o.ruby_format_float(0.0, @maxlen).should == [3, "0.0".ljust(@maxlen + 1, "*")]
        @o.ruby_format_float(-0.0, @maxlen).should == [4, "-0.0".ljust(@maxlen + 1, "*")]
        @o.ruby_format_float(1.5, @maxlen).should == [3, "1.5".ljust(@maxlen + 1, "*")]
        @o.ruby_format_float(-1.5, @maxlen).should == [4, "-1.5".ljust(@maxlen + 1, "*")]
        @o.ruby_format_float(0.1, @maxlen).should == [3, "0.1".ljust(@maxlen + 1, "*")]
        @o.ruby_format_float(100.0, @maxlen).should == [5, "100.0".ljust(@maxlen + 1, "*")]
        @o.ruby_format_float(0.0001, @maxlen).should == [6, "0.0001".ljust(@maxlen + 1, "*")]
        @o.ruby_format_float(1.0 / 3, @maxlen).should == [18, "0.3333333333333333".ljust(@maxlen + 1, "*")]
        @o.ruby_format_float(1e15, @maxlen).should == [7, "1.0e+15".ljust(@maxlen + 1, "*")]
        @o.ruby_format_float(1234567890123456.8, @maxlen).should == [18, "1234567890123456.8".ljust(@maxlen + 1, "*")]
        @o.ruby_format_float(Float::MAX, @maxlen).should == [23, "1.7976931348623157e+308".ljust(@maxlen + 1, "*")]
        @o.ruby_format_float(Float::MIN, @maxlen).should == [23, "2.2250738585072014e-308".ljust(@maxlen + 1, "*")]
        @o.ruby_format_float(5e-324, @maxlen).should == [8, "5.0e-324".ljust(@maxlen + 1, "*")]
      end

      it "writes exponents with a lowercase e, a sign and at least two digits" do
        @o.ruby_format_float(1e20, @maxlen)[1].should.start_with?("1.0e+20*")
        @o.ruby_format_float(1e-5, @maxlen)[1].should.start_with?("1.0e-05*")
        @o.ruby_format_float(1e100, @maxlen).should == [8, "1.0e+100".ljust(@maxlen + 1, "*")]
      end

      it "writes infinities and NaN" do
        @o.ruby_format_float(Float::INFINITY, @maxlen)[1].should.start_with?("Infinity*")
        @o.ruby_format_float(-Float::INFINITY, @maxlen)[1].should.start_with?("-Infinity*")
        @o.ruby_format_float(Float::NAN, @maxlen)[1].should.start_with?("NaN*")
        @o.ruby_format_float(-Float::NAN, @maxlen)[1].should.start_with?("NaN*")
      end

      it "does not write a terminating NUL" do
        len, buf = @o.ruby_format_float(1.5, @maxlen)
        buf.should == "1.5" + "*" * (buf.bytesize - len)
      end

      it "fits -Float::MIN in RUBY_FLOAT_FORMAT_MAXLEN bytes" do
        len, buf = @o.ruby_format_float(-Float::MIN, @maxlen)
        len.should <= @maxlen
        buf[0, len].should == (-Float::MIN).to_s
        Float(buf[0, len]).should == -Float::MIN
        buf[len..].should == "*" * (@maxlen + 1 - len)
      end

      it "writes the representation when the size is just large enough" do
        @o.ruby_format_float(1.5, 3).should == [3, "1.5" + "*" * (@maxlen - 2)]
      end

      it "returns 0 and writes nothing when the size is too small" do
        @o.ruby_format_float(1.5, 2).should == [0, "*" * (@maxlen + 1)]
        @o.ruby_format_float(1.5, 0).should == [0, "*" * (@maxlen + 1)]
        size = (-Float::MIN).to_s.bytesize - 1
        @o.ruby_format_float(-Float::MIN, size).should == [0, "*" * (@maxlen + 1)]
      end
    end
  end
end
