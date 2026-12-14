# Copyright © 2016 Kimihito Matsui (松井 仁人) and Martin J. Dürst (duerst@it.aoyama.ac.jp)

require "test/unit"

# preliminary tests, using  as a guard
# to test new implementation strategy
class TestCaseMappingPreliminary < Test::Unit::TestCase
  # checks, including idempotence and non-modification; not always guaranteed
  def check_upcase_properties(expected, start, *flags)
    assert_equal expected, start.upcase(*flags)
    temp = start.dup
    assert_equal expected, temp.upcase!(*flags) unless expected==temp
    assert_equal nil, temp.upcase!(*flags) if expected==temp
    assert_equal expected, expected.upcase(*flags)
    temp = expected.dup
    assert_nil   temp.upcase!(*flags)
  end

  def check_downcase_properties(expected, start, *flags)
    assert_equal expected, start.downcase(*flags)
    temp = start.dup
    assert_equal expected, temp.downcase!(*flags) unless expected==temp
    assert_equal nil, temp.downcase!(*flags) if expected==temp
    assert_equal expected, expected.downcase(*flags)
    temp = expected.dup
    assert_nil   temp.downcase!(*flags)
  end

  def check_foldcase_properties(expected, start, *flags)
    assert_equal expected, start.foldcase(*flags)
    temp = start.dup
    assert_equal expected, temp.foldcase!(*flags) unless expected==temp
    assert_equal nil, temp.foldcase!(*flags) if expected==temp
    assert_equal expected, expected.foldcase(*flags)
    temp = expected.dup
    assert_nil   temp.foldcase!(*flags)
  end

  def check_capitalize_properties(expected, start, *flags)
    assert_equal expected, start.capitalize(*flags)
    temp = start.dup
    assert_equal expected, temp.capitalize!(*flags) unless expected==temp
    assert_equal nil, temp.capitalize!(*flags) if expected==temp
    assert_equal expected, expected.capitalize(*flags)
    temp = expected.dup
    assert_nil   temp.capitalize!(*flags)
  end

  def check_capitalize_suffixes(lower, upper)
    while upper.length > 1
      lower = lower[1..-1]
      check_capitalize_properties upper[0]+lower, upper
      upper = upper[1..-1]
    end
  end

  # different properties; careful: roundtrip isn't always guaranteed
  def check_swapcase_properties(expected, start, *flags)
    assert_equal expected, start.swapcase(*flags)
    temp = +start
    assert_equal expected, temp.swapcase!(*flags)
    assert_equal start, start.swapcase(*flags).swapcase(*flags)
    assert_equal expected, expected.swapcase(*flags).swapcase(*flags)
  end

  def test_ascii
    check_downcase_properties   'yukihiro matsumoto (matz)', 'Yukihiro MATSUMOTO (MATZ)'
    check_upcase_properties     'YUKIHIRO MATSUMOTO (MATZ)', 'yukihiro matsumoto (matz)'
    check_capitalize_properties 'Yukihiro matsumoto (matz)', 'yukihiro MATSUMOTO (MATZ)'
    check_swapcase_properties   'yUKIHIRO matsumoto (MAtz)', 'Yukihiro MATSUMOTO (maTZ)'
  end

  def test_ascii_8bit_case_mapping_all_bytes
    bytes = (0..255).to_a.pack("C*")
    upper_ascii = "A".ord.."Z".ord
    lower_ascii = "a".ord.."z".ord
    downcase_expected = (0..255).map {|byte| upper_ascii.cover?(byte) ? byte + 32 : byte }.pack("C*")
    upcase_expected = (0..255).map {|byte| lower_ascii.cover?(byte) ? byte - 32 : byte }.pack("C*")

    assert_equal Encoding::ASCII_8BIT, bytes.encoding
    assert_equal downcase_expected, bytes.downcase
    assert_equal downcase_expected, bytes.foldcase
    assert_equal upcase_expected, bytes.upcase

    downcased = bytes.dup
    assert_same downcased, downcased.downcase!
    assert_equal downcase_expected, downcased

    folded = bytes.dup
    assert_same folded, folded.foldcase!
    assert_equal downcase_expected, folded

    upcased = bytes.dup
    assert_same upcased, upcased.upcase!
    assert_equal upcase_expected, upcased
  end

  def test_invalid
    assert_raise(ArgumentError, "Should not be possible to upcase invalid string.") { "\xEB".dup.force_encoding('UTF-8').upcase }
    assert_raise(ArgumentError, "Should not be possible to downcase invalid string.") { "\xEB".dup.force_encoding('UTF-8').downcase }
    assert_raise(ArgumentError, "Should not be possible to capitalize invalid string.") { "\xEB".dup.force_encoding('UTF-8').capitalize }
    assert_raise(ArgumentError, "Should not be possible to swapcase invalid string.") { "\xEB".dup.force_encoding('UTF-8').swapcase }
  end

  def test_ignorecase_of_single_byte_encodings
    {
      "Windows-1251" => [[0x80, 0x90], [0x81, 0x83], [0x8a, 0x9a], [0xa1, 0xa2], [0xa3, 0xbc], [0xa5, 0xb4], [0xbd, 0xbe]],
      "Windows-1253" => [[0xa2, 0xdc]],
      "Windows-1254" => [[0x8a, 0x9a], [0x8c, 0x9c], [0x9f, 0xff]],
    }.each do |name, pairs|
      enc = Encoding.find(name)
      pairs.each do |a, b|
        x, y = a.chr.force_encoding(enc), b.chr.force_encoding(enc)
        [[x, y], [y, x]].each do |c, d|
          msg = format("%s %02x %02x", name, c.ord, d.ord)
          assert_match(Regexp.new(Regexp.escape(c), Regexp::IGNORECASE), "-".encode(enc) + d, msg)
          assert_match(Regexp.new("[" + Regexp.escape(c) + "]", Regexp::IGNORECASE), d, msg)
        end
      end
    end
    {
      "ISO-8859-16" => [[0xa4, 0xa5]], "Windows-1250" => [[0xd7, 0xf7]],
      "Windows-1252" => [[0xd7, 0xf7], [0xaf, 0xbf]], "Windows-1253" => [[0xb6, 0xdc]],
    }.each do |name, pairs|
      enc = Encoding.find(name)
      pairs.each do |a, b|
        x, y = a.chr.force_encoding(enc), b.chr.force_encoding(enc)
        [[x, y], [y, x]].each do |c, d|
          assert_no_match(Regexp.new("\\A" + Regexp.escape(c) + "\\z", Regexp::IGNORECASE), d, format("%s %02x %02x", name, c.ord, d.ord))
        end
      end
    end
    assert_no_match(Regexp.new("[[:upper:]]".encode("Windows-1253")), 0xb6.chr.force_encoding("Windows-1253"))
  end

  def test_general
    check_downcase_properties   'résumé dürst ĭñŧėřŋãţĳňőńæłĩżàťïōņ', 'RÉSUMÉ DÜRST ĬÑŦĖŘŊÃŢĲŇŐŃÆŁĨŻÀŤÏŌŅ'
    check_upcase_properties     'RÉSUMÉ DÜRST ĬÑŦĖŘŊÃŢĲŇŐŃÆŁĨŻÀŤÏŌŅ', 'résumé dürst ĭñŧėřŋãţĳňőńæłĩżàťïōņ'
    check_capitalize_suffixes   'résumé dürst ĭñŧėřŋãţĳňőńæłĩżàťïōņ', 'RÉSUMÉ DÜRST ĬÑŦĖŘŊÃŢĲŇŐŃÆŁĨŻÀŤÏŌŅ'
    check_swapcase_properties   'résumé DÜRST ĭñŧėřŊÃŢĲŇŐŃæłĩżàťïōņ', 'RÉSUMÉ dürst ĬÑŦĖŘŋãţĳňőńÆŁĨŻÀŤÏŌŅ'
  end

  def test_one_way_upcase
    check_upcase_properties     'ΜΜΜΜΜ', 'µµµµµ' # MICRO SIGN -> Greek Mu
    check_downcase_properties   'µµµµµ', 'µµµµµ' # MICRO SIGN -> Greek Mu
    check_capitalize_properties 'Μµµµµ', 'µµµµµ' # MICRO SIGN -> Greek Mu
    check_capitalize_properties 'Μµµµµ', 'µµµµµ', :turkic # MICRO SIGN -> Greek Mu
    check_capitalize_properties 'H̱ẖẖẖẖ', 'ẖẖẖẖẖ'
    check_capitalize_properties 'Βϐϐϐϐ', 'ϐϐϐϐϐ'
    check_capitalize_properties 'Θϑϑϑϑ', 'ϑϑϑϑϑ'
    check_capitalize_properties 'Φϕ', 'ϕϕ'
    check_capitalize_properties 'Πϖ', 'ϖϖ'
    check_capitalize_properties 'Κϰ', 'ϰϰ'
    check_capitalize_properties 'Ρϱϱ', 'ϱϱϱ'
    check_capitalize_properties 'Εϵ', 'ϵϵ'
    check_capitalize_properties 'Ιͅͅͅͅ', 'ͅͅͅͅͅ'
    check_capitalize_properties 'Sſſſſ', 'ſſſſſ'
  end

  def test_various
    check_upcase_properties     'Μ', 'µ' # MICRO SIGN -> Greek Mu
    check_downcase_properties   'µµµµµ', 'µµµµµ' # MICRO SIGN
    check_capitalize_properties 'Ss', 'ß'
    check_upcase_properties     'SS', 'ß'
  end

  def test_cherokee
    check_downcase_properties   "\uab70\uab71\uab72\uab73\uab74\uab75\uab76\uab77\uab78\uab79", 'ᎠᎡᎢᎣᎤᎥᎦᎧᎨᎩ'
    check_upcase_properties     'ᎠᎡᎢᎣᎤᎥᎦᎧᎨᎩ', "\uab70\uab71\uab72\uab73\uab74\uab75\uab76\uab77\uab78\uab79"
    check_capitalize_suffixes   "\uab70\uab71\uab72\uab73\uab74\uab75\uab76\uab77\uab78\uab79", 'ᎠᎡᎢᎣᎤᎥᎦᎧᎨᎩ'
    assert_equal                'ᎠᎡᎢᎣᎤᎥᎦᎧᎨᎩ', 'ᎠᎡᎢᎣᎤᎥᎦᎧᎨᎩ'.foldcase
    assert_equal                'ᎠᎡᎢᎣᎤᎥᎦᎧᎨᎩ', "\uab70\uab71\uab72\uab73\uab74\uab75\uab76\uab77\uab78\uab79".foldcase
  end

  def test_titlecase
    check_downcase_properties   'ǳ ǆ ǉ ǌ', 'ǲ ǅ ǈ ǋ'
    check_downcase_properties   'ǳ ǆ ǉ ǌ', 'Ǳ Ǆ Ǉ Ǌ'
    check_upcase_properties     'Ǳ Ǆ Ǉ Ǌ', 'ǲ ǅ ǈ ǋ'
    check_upcase_properties     'Ǳ Ǆ Ǉ Ǌ', 'ǳ ǆ ǉ ǌ'
    check_capitalize_properties 'ǲ', 'Ǳ'
    check_capitalize_properties 'ǅ', 'Ǆ'
    check_capitalize_properties 'ǈ', 'Ǉ'
    check_capitalize_properties 'ǋ', 'Ǌ'
    check_capitalize_properties 'ǲ', 'ǳ'
    check_capitalize_properties 'ǅ', 'ǆ'
    check_capitalize_properties 'ǈ', 'ǉ'
    check_capitalize_properties 'ǋ', 'ǌ'
  end

  def test_swapcase
    assert_equal                'dZ', 'ǲ'.swapcase
    assert_equal                'dŽ', 'ǅ'.swapcase
    assert_equal                'lJ', 'ǈ'.swapcase
    assert_equal                'nJ', 'ǋ'.swapcase
    assert_equal                'ἀΙ', 'ᾈ'.swapcase
    assert_equal                'ἣΙ', 'ᾛ'.swapcase
    assert_equal                'ὧΙ', 'ᾯ'.swapcase
    assert_equal                'αΙ', 'ᾼ'.swapcase
    assert_equal                'ηΙ', 'ῌ'.swapcase
    assert_equal                'ωΙ', 'ῼ'.swapcase
  end

  def test_ascii_option
    check_downcase_properties   'yukihiro matsumoto (matz)', 'Yukihiro MATSUMOTO (MATZ)', :ascii
    check_upcase_properties     'YUKIHIRO MATSUMOTO (MATZ)', 'yukihiro matsumoto (matz)', :ascii
    check_capitalize_properties 'Yukihiro matsumoto (matz)', 'yukihiro MATSUMOTO (MATZ)', :ascii
    check_swapcase_properties   'yUKIHIRO matsumoto (MAtz)', 'Yukihiro MATSUMOTO (maTZ)', :ascii
    check_downcase_properties   'yukİhİro matsumoto (matz)', 'YUKİHİRO MATSUMOTO (MATZ)', :ascii
    check_downcase_properties   'rÉsumÉ dÜrst ĬÑŦĖŘŊÃŢĲŇŐŃÆŁĨŻÀŤĬŌŅ', 'RÉSUMÉ DÜRST ĬÑŦĖŘŊÃŢĲŇŐŃÆŁĨŻÀŤĬŌŅ', :ascii
    check_swapcase_properties   'rÉsumÉ dÜrst ĬÑŦĖŘŊÃŢĲŇŐŃÆŁĨŻÀŤĬŌŅ', 'RÉSUMÉ DÜRST ĬÑŦĖŘŊÃŢĲŇŐŃÆŁĨŻÀŤĬŌŅ', :ascii
  end

  def test_fold_option
    check_foldcase_properties   'ss', 'ß'
    check_foldcase_properties   'fifl', 'ﬁﬂ'
    check_foldcase_properties   'σ', 'ς'
    check_foldcase_properties   'μ', 'µ' # MICRO SIGN -> Greek mu
  end

  def test_turcic
    check_downcase_properties   'yukihiro matsumoto (matz)', 'Yukihiro MATSUMOTO (MATZ)', :turkic
    check_upcase_properties     'YUKİHİRO MATSUMOTO (MATZ)', 'Yukihiro Matsumoto (matz)', :turkic
    check_downcase_properties   "yuki\u0307hi\u0307ro matsumoto (matz)", 'YUKİHİRO MATSUMOTO (MATZ)'
  end

  def test_greek
    check_downcase_properties   'αβγδεζηθικλμνξοπρστυφχψω', 'ΑΒΓΔΕΖΗΘΙΚΛΜΝΞΟΠΡΣΤΥΦΧΨΩ'
    check_upcase_properties     'ΑΒΓΔΕΖΗΘΙΚΛΜΝΞΟΠΡΣΤΥΦΧΨΩ', 'αβγδεζηθικλμνξοπρστυφχψω'
  end

  # This test checks against problems when changing the order of mapping results
  # in some of the entries of the unfolding table (related to
  # https://bugs.ruby-lang.org/issues/12990).
  def test_reorder_unfold
    # GREEK SMALL LETTER IOTA
    assert_equal 0, "\u03B9" =~ /\u0345/i
    assert_equal 0, "\u0345" =~ /\u03B9/i
    assert_equal 0, "\u03B9" =~ /\u0399/i
    assert_equal 0, "\u0399" =~ /\u03B9/i
    assert_equal 0, "\u03B9" =~ /\u1fbe/i
    assert_equal 0, "\u1fbe" =~ /\u03B9/i

    # GREEK SMALL LETTER MU
    assert_equal 0, "\u03BC" =~ /\u00B5/i
    assert_equal 0, "\u00B5" =~ /\u03BC/i
    assert_equal 0, "\u03BC" =~ /\u039C/i
    assert_equal 0, "\u039C" =~ /\u03BC/i

    # CYRILLIC SMALL LETTER MONOGRAPH UK
    assert_equal 0, "\uA64B" =~ /\u1c88/i
    assert_equal 0, "\u1c88" =~ /\uA64B/i
    assert_equal 0, "\uA64B" =~ /\ua64A/i
    assert_equal 0, "\ua64A" =~ /\uA64B/i
  end

  def test_georgian_canary
    message = "Reexamine implementation of Georgian in String#capitalize"
    assert_equal false, "\u1CBB".match?(/\p{assigned}/), message
    assert_equal false, "\u1CBC".match?(/\p{assigned}/), message
  end

  def test_georgian_unassigned
    message = "Unassigned codepoints should not be converted"
    assert_equal "\u1CBB", "\u1CBB".capitalize, message
    assert_equal "\u1CBC", "\u1CBC".capitalize, message
  end

  def test_georgian_capitalize
    assert_equal "\u10D0\u10D1\u10D2", "\u1C90\u1C91\u1C92".capitalize
    assert_equal "\u10D0\u10D1\u10D2", "\u1C90\u1C91\u10D2".capitalize
    assert_equal "\u10D0\u10D1\u10D2", "\u1C90\u10D1\u1C92".capitalize
    assert_equal "\u10D0\u10D1\u10D2", "\u1C90\u10D1\u10D2".capitalize
    assert_equal "\u10D0\u10D1\u10D2", "\u10D0\u1C91\u1C92".capitalize
    assert_equal "\u10D0\u10D1\u10D2", "\u10D0\u1C91\u10D2".capitalize
    assert_equal "\u10D0\u10D1\u10D2", "\u10D0\u10D1\u1C92".capitalize
    assert_equal "\u10D0\u10D1\u10D2", "\u10D0\u10D1\u10D2".capitalize
  end

  def test_shift_jis_downcase_ascii
    s = ("A".."Z").map {|c| "\x89#{c}"}.join("").force_encoding("Shift_JIS")
    assert_equal s, s.downcase(:ascii)
  end

  SHARP_S_SINGLE_BYTE_ENCODINGS = %w[
    ISO-8859-1 ISO-8859-2 ISO-8859-3 ISO-8859-4 ISO-8859-9 ISO-8859-10
    ISO-8859-13 ISO-8859-14 ISO-8859-15 ISO-8859-16
    Windows-1250 Windows-1252 Windows-1254 Windows-1257
  ]

  def test_single_byte_sharp_s_expansion
    SHARP_S_SINGLE_BYTE_ENCODINGS.each do |name|
      enc = Encoding.find(name)
      (1..64).each do |n|
        s = ("\xDF".b * n).force_encoding(enc)
        assert_equal "SS" * n, s.upcase, "#{name} upcase #{n}"
        assert_equal "ss" * n, s.foldcase, "#{name} foldcase #{n}"
        assert_equal "SS" * n, s.swapcase, "#{name} swapcase #{n}"
        assert_equal ("Ss" + "\xDF".b * (n - 1)).force_encoding(enc), s.capitalize, "#{name} capitalize #{n}"
        assert_equal "SS" * n, ("a".b + "\xDF".b * n).force_encoding(enc).upcase[1..], "#{name} upcase a+#{n}"
        assert_equal true, s.casecmp?(("ss" * n).force_encoding(enc)), "#{name} casecmp? #{n}"
      end
    end
  end

  def test_shift_jis_upcase_ascii
    s = ("a".."z").map {|c| "\x89#{c}"}.join("").force_encoding("Shift_JIS")
    assert_equal s, s.upcase(:ascii)
  end

  def test_unicode_consistent
    sjis = "ａｂｃ".encode("Shift_JIS")
    if Ruby::REGEXP_ENGINE == "naraku"
      assert_equal "ＡＢＣ".encode("Shift_JIS"), sjis.upcase(:unicode_consistent)
      assert_equal "Ａｂｃ".encode("Shift_JIS"), sjis.capitalize(:unicode_consistent)
      assert_equal "σασ σασ".encode("Shift_JIS"), "ΣΑΣ ΣΑΣ".encode("Shift_JIS").downcase(:unicode_consistent)
      assert_equal "İ".encode("EUC-JP"), "i".encode("EUC-JP").upcase(:unicode_consistent, :turkic)
      assert_equal "ＡＢＣ".encode("Shift_JIS").to_sym, sjis.to_sym.upcase(:unicode_consistent)
      s = sjis.dup
      assert_same s, s.upcase!(:unicode_consistent)
      assert_equal "ＡＢＣ".encode("Shift_JIS"), s
      assert_nil s.upcase!(:unicode_consistent)
    else
      assert_equal sjis, sjis.upcase(:unicode_consistent)
      assert_equal "I".encode("EUC-JP"), "i".encode("EUC-JP").upcase(:unicode_consistent, :turkic)
    end
    assert_equal sjis, sjis.upcase(:unicode_consistent, :ascii)
    assert_equal "STRASSE", "Straße".upcase(:unicode_consistent)
  end

  def test_casecmp_p_unicode_consistent
    lower = "ａｂｃ".encode("Shift_JIS")
    upper = "ＡＢＣ".encode("Shift_JIS")
    assert_equal false, lower.casecmp?(upper)
    assert_equal false, lower.casecmp?(upper, :unicode_consistent, :ascii)
    if Ruby::REGEXP_ENGINE == "naraku"
      assert_equal true, lower.casecmp?(upper, :unicode_consistent)
      assert_equal true, lower.to_sym.casecmp?(upper.to_sym, :unicode_consistent)
      assert_equal true, "I".encode("EUC-JP").casecmp?("ı".encode("EUC-JP"), :turkic, :unicode_consistent)
    else
      assert_equal false, lower.casecmp?(upper, :unicode_consistent)
    end
  end

  def test_foldcase
    assert_equal 'hello', 'HELLO'.foldcase
    assert_equal 'strasse', 'Straße'.foldcase
    assert_equal 'fifl', 'ﬁﬂ'.foldcase
    assert_equal 'σ', 'ς'.foldcase
    assert_equal 'ᎠᎡᎢ', "ꭰꭱꭲ".foldcase
    assert_equal 'ı', 'I'.foldcase(:turkic)
    assert_equal 'i', 'İ'.foldcase(:turkic)
    assert_equal 'İs', 'İS'.foldcase(:ascii)
    assert_equal 'ss', 'ß'.foldcase(:lithuanian)
    assert_equal 'ı', 'I'.foldcase(:ascii, :turkic)
    assert_equal 'iß', 'Iß'.foldcase(:turkic, :ascii)
    assert_equal 'ss', 'ß'.foldcase(:unicode_consistent)
    assert_equal :strasse, :Straße.foldcase
    assert_equal :ıö, :Iö.foldcase(:turkic)

    s = +'Straße'
    assert_same s, s.foldcase!
    assert_equal 'strasse', s
    assert_nil s.foldcase!

    sjis = "ＡＢＣ".encode("Shift_JIS")
    if Ruby::REGEXP_ENGINE == "naraku"
      assert_equal "ａｂｃ".encode("Shift_JIS"), sjis.foldcase(:unicode_consistent)
      assert_equal "ı".encode("EUC-JP"), "I".encode("EUC-JP").foldcase(:turkic, :unicode_consistent)
    else
      assert_equal sjis, sjis.foldcase(:unicode_consistent)
    end
  end

  def no_longer_a_test_buffer_allocations
    assert_equal 'TURKISH*ı'*10, ('I'*10).downcase(:turkic)
    assert_equal 'TURKISH*ı'*100, ('I'*100).downcase(:turkic)
    assert_equal 'TURKISH*ı'*1_000, ('I'*1_000).downcase(:turkic)
    assert_equal 'TURKISH*ı'*10_000, ('I'*10_000).downcase(:turkic)
    assert_equal 'TURKISH*ı'*100_000, ('I'*100_000).downcase(:turkic)
    assert_equal 'TURKISH*ı'*1_000_000, ('I'*1_000_000).downcase(:turkic)
  end
end
