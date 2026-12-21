# frozen_string_literal: false
require 'test/unit'
require '-test-/regexp'

class Test_RegexpOnigMatch < Test::Unit::TestCase
  def test_onig_search
    assert_equal(1, Bug::Regexp.onig_search(/b/, "ab"))
    assert_equal(-1, Bug::Regexp.onig_search(/c/, "ab"))
  end

  def test_timeout
    re = Regexp.new("(?:(a)|aa)*\\1\\z(?<=b)", timeout: 0.01)
    assert_raise(Regexp::TimeoutError) { Bug::Regexp.onig_search(re, "a" * 2000) }
  end

  def test_interrupt
    re = Regexp.new("(?:(a)|aa)*\\1\\z(?<=b)", timeout: 10)
    q = Thread::Queue.new
    th = Thread.new { q << 1; Bug::Regexp.onig_search(re, "a" * 2000) }
    th.report_on_exception = false
    q.pop
    th.raise(IOError)
    assert_raise(IOError) { th.join }
  end
end
