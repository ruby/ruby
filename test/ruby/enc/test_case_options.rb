# Copyright © 2016 Kimihito Matsui (松井 仁人) and Martin J. Dürst (duerst@it.aoyama.ac.jp)

require "test/unit"

class TestCaseOptions < Test::Unit::TestCase
  def assert_raise_functional_operations(arg, *options)
    assert_raise(ArgumentError) { arg.upcase(*options) }
    assert_raise(ArgumentError) { arg.downcase(*options) }
    assert_raise(ArgumentError) { arg.capitalize(*options) }
    assert_raise(ArgumentError) { arg.swapcase(*options) }
    assert_raise(ArgumentError) { arg.foldcase(*options) }
  end

  def assert_raise_bang_operations(arg, *options)
    assert_raise(ArgumentError) { arg.upcase!(*options) }
    assert_raise(ArgumentError) { arg.downcase!(*options) }
    assert_raise(ArgumentError) { arg.capitalize!(*options) }
    assert_raise(ArgumentError) { arg.swapcase!(*options) }
    assert_raise(ArgumentError) { arg.foldcase!(*options) }
  end

  def assert_raise_both_types(*options)
    assert_raise_functional_operations 'a', *options
    assert_raise_bang_operations(+'a', *options)
    assert_raise_functional_operations :a, *options
  end

  def test_option_errors
    assert_raise_both_types :invalid
    assert_raise_both_types :turkic, :invalid
    assert_raise_both_types :invalid, :ascii
    assert_raise_both_types 'turkic'
  end

  def assert_okay_functional_operations(arg, *options)
    assert_nothing_raised { arg.upcase(*options) }
    assert_nothing_raised { arg.downcase(*options) }
    assert_nothing_raised { arg.capitalize(*options) }
    assert_nothing_raised { arg.swapcase(*options) }
    assert_nothing_raised { arg.foldcase(*options) }
  end

  def assert_okay_bang_operations(arg, *options)
    assert_nothing_raised { arg.upcase!(*options) }
    assert_nothing_raised { arg.downcase!(*options) }
    assert_nothing_raised { arg.capitalize!(*options) }
    assert_nothing_raised { arg.swapcase!(*options) }
    assert_nothing_raised { arg.foldcase!(*options) }
  end

  def assert_okay_both_types(*options)
    assert_okay_functional_operations 'a', *options
    assert_okay_bang_operations(+'a', *options)
    assert_okay_functional_operations :a, *options
  end

  def test_options_okay
    assert_okay_both_types
    assert_okay_both_types :ascii
    assert_okay_both_types :turkic
    assert_okay_both_types :lithuanian
    assert_okay_both_types :turkic, :lithuanian
    assert_okay_both_types :lithuanian, :turkic
    assert_okay_both_types :ascii, :turkic
    assert_okay_both_types :turkic, :ascii
    assert_okay_both_types :ascii, :lithuanian
    assert_okay_both_types :lithuanian, :ascii
    assert_okay_both_types :turkic, :turkic
    assert_okay_both_types :ascii, :turkic, :lithuanian
    assert_okay_both_types :unicode_consistent
    assert_okay_both_types :unicode_consistent, :turkic
    assert_okay_both_types :ascii, :unicode_consistent, :unicode_consistent
  end

  def test_last_tailoring_wins
    assert_equal 'I', 'i'.upcase(:turkic, :lithuanian)
    assert_equal 'İ', 'i'.upcase(:lithuanian, :turkic)
    assert_equal 'İ', 'i'.upcase(:ascii, :turkic)
    assert_equal 'Iß', 'iß'.upcase(:turkic, :ascii)
    assert_equal 'İ', 'i'.upcase(:turkic, :turkic)
    assert_equal 'Isa', 'iSa'.capitalize(:turkic, :lithuanian)
    assert_equal 'AIs', 'aiS'.swapcase(:turkic, :ascii)
    assert_equal 'İs', 'İS'.downcase(:turkic, :ascii)
    assert_equal :I, :i.upcase(:turkic, :lithuanian)
    s = +'i'
    assert_same s, s.upcase!(:turkic, :lithuanian)
    assert_equal 'I', s
  end

  def test_fold_with_tailoring
    assert_deprecated_warning(/foldcase/) do
      assert_equal 'ı', 'I'.downcase(:fold, :turkic)
      assert_equal 'ı', 'I'.downcase(:turkic, :fold)
      assert_equal 'i', 'İ'.downcase(:fold, :turkic)
      assert_equal 'İs', 'İS'.downcase(:fold, :ascii)
      assert_equal 'ss', 'ß'.downcase(:fold, :lithuanian)
      assert_equal 'ss', 'ß'.downcase(:fold, :fold)
      assert_equal 'ı', 'I'.downcase(:lithuanian, :turkic, :fold)
      assert_equal :ıö, :Iö.downcase(:fold, :turkic)
      s = +'I'
      assert_same s, s.downcase!(:fold, :turkic)
      assert_equal 'ı', s
    end
  end

  def test_downcase_fold_deprecated
    assert_deprecated_warning(/\bdowncase\(:fold\) is deprecated; use foldcase instead$/) do
      assert_equal 'ss', 'ß'.downcase(:fold)
    end
    assert_deprecated_warning(/foldcase/) { assert_equal 'ss', (+'ß').downcase!(:fold) }
    assert_deprecated_warning(/foldcase/) { assert_equal :ss, :ß.downcase(:fold) }
    assert_deprecated_warning('') do
      assert_equal 'ss', 'ß'.foldcase
      assert_equal 'ß', 'ß'.downcase
      assert_equal true, 'ß'.casecmp?('SS')
    end

    deprecated = Warning[:deprecated]
    Warning[:deprecated] = false
    assert_warning('') { assert_equal 'ss', 'ß'.downcase(:fold) }
  ensure
    Warning[:deprecated] = deprecated
  end

  def test_operation_specific   # :fold option only allowed on downcase
    assert_deprecated_warning(/foldcase/) { 'a'.downcase :fold }
    assert_raise(ArgumentError) { 'a'.upcase :fold }
    assert_raise(ArgumentError) { 'a'.capitalize :fold }
    assert_raise(ArgumentError) { 'a'.swapcase :fold }
    assert_raise(ArgumentError) { 'a'.foldcase :fold }
    assert_deprecated_warning(/foldcase/) { 'a'.dup.downcase! :fold }
    assert_raise(ArgumentError) { 'a'.dup.upcase! :fold }
    assert_raise(ArgumentError) { 'a'.dup.capitalize! :fold }
    assert_raise(ArgumentError) { 'a'.dup.swapcase! :fold }
    assert_raise(ArgumentError) { 'a'.dup.foldcase! :fold }
    assert_deprecated_warning(/foldcase/) { :a.downcase :fold }
    assert_raise(ArgumentError) { :a.upcase :fold }
    assert_raise(ArgumentError) { :a.capitalize :fold }
    assert_raise(ArgumentError) { :a.swapcase :fold }
    assert_raise(ArgumentError) { :a.foldcase :fold }
  end

  def test_casecmp_p_options
    assert_equal false, 'I'.casecmp?('ı')
    assert_equal true, 'I'.casecmp?('ı', :turkic)
    assert_equal false, 'I'.casecmp?('i', :turkic)
    assert_equal true, 'I'.casecmp?('i', :turkic, :ascii)
    assert_equal true, 'I'.casecmp?('ı', :ascii, :turkic)
    assert_equal true, 'İ'.casecmp?('i', :turkic)
    assert_equal true, 'ß'.casecmp?('SS', :lithuanian)
    assert_equal false, 'ß'.casecmp?('SS', :ascii)
    assert_equal true, 'Straße'.casecmp?('STRASSE', :unicode_consistent)
    assert_equal true, 'Iö'.casecmp?('ıÖ', :unicode_consistent, :turkic)

    assert_equal true, :Iö.casecmp?(:ıÖ, :turkic)
    assert_equal false, :Iö.casecmp?(:ıÖ)
    assert_equal false, :ß.casecmp?(:SS, :ascii)

    assert_nil 'a'.casecmp?(1, :turkic)
    assert_nil 'äöü'.encode('ISO-8859-1').casecmp?('ÄÖÜ', :turkic)
    assert_nil :a.casecmp?('a', :turkic)

    assert_raise(ArgumentError) { 'a'.casecmp?('A', :fold) }
    assert_raise(ArgumentError) { 'a'.casecmp?('A', :invalid) }
    assert_raise(ArgumentError) { 'a'.casecmp?(1, :invalid) }
    assert_raise(ArgumentError) { :a.casecmp?(:A, :fold) }
    assert_raise(ArgumentError) { 'a'.casecmp? }
    assert_raise(ArgumentError) { :a.casecmp? }
  end
end
