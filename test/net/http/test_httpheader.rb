# frozen_string_literal: false
require 'net/http'
require 'test/unit'

class HTTPHeaderTest < Test::Unit::TestCase

  class C
    include Net::HTTPHeader
    def initialize
      initialize_http_header({})
    end
    attr_accessor :body
  end

  def setup
    @c = C.new
  end

  def test_initialize
    @c.initialize_http_header("foo"=>"abc")
    assert_equal "abc", @c["foo"]
    @c.initialize_http_header("foo"=>"abc", "bar"=>"xyz")
    assert_equal "xyz", @c["bar"]
    @c.initialize_http_header([["foo", "abc"]])
    assert_equal "abc", @c["foo"]
    @c.initialize_http_header([["foo", "abc"], ["bar","xyz"]])
    assert_equal "xyz", @c["bar"]
    assert_raise(NoMethodError){ @c.initialize_http_header("foo"=>[]) }
    assert_raise(ArgumentError){ @c.initialize_http_header("foo"=>"a\nb") }
    assert_raise(ArgumentError){ @c.initialize_http_header("foo"=>"a\rb") }
  end

  def test_invalid_field_name
    assert_raise(ArgumentError){ @c.initialize_http_header("foo\nbar"=>"abc") }
    assert_raise(ArgumentError){ @c.initialize_http_header("foo\rbar"=>"abc") }
    assert_raise(ArgumentError){ @c.initialize_http_header("foo:bar"=>"abc") }
    assert_raise(ArgumentError){ @c.initialize_http_header("foo\x00bar"=>"abc") }
    assert_raise(ArgumentError){ @c['foo'.b << 0x0a << 'bar'] = 'abc' }
    assert_raise(ArgumentError){ @c["foo\rbar"] = 'abc' }
    assert_raise(ArgumentError){ @c["foo:bar"] = 'abc' }
    assert_raise(ArgumentError){ @c["foo\x7fbar"] = 'abc' }
    assert_raise(ArgumentError){ @c.add_field "foo\nbar", 'abc' }
    assert_raise(ArgumentError){ @c.add_field "foo\nbar", ['abc'] }
  end

  def test_initialize_with_broken_coderange
    error = RUBY_VERSION >= "3.2" ? Encoding::CompatibilityError : ArgumentError
    assert_raise(error){ @c.initialize_http_header("foo"=>"a\xff") }
  end

  def test_initialize_with_symbol
    @c.initialize_http_header(foo: "abc")
    assert_equal "abc", @c["foo"]
  end

  def test_size
    assert_equal 0, @c.size
    @c['a'] = 'a'
    assert_equal 1, @c.size
    @c['b'] = 'b'
    assert_equal 2, @c.size
    @c['b'] = 'b'
    assert_equal 2, @c.size
    @c['c'] = 'c'
    assert_equal 3, @c.size
  end

  def test_ASET
    @c['My-Header'] = 'test string'
    @c['my-Header'] = 'test string'
    @c['My-header'] = 'test string'
    @c['my-header'] = 'test string'
    @c['MY-HEADER'] = 'test string'
    assert_equal 1, @c.size

    @c['AaA'] = 'aaa'
    @c['aaA'] = 'aaa'
    @c['AAa'] = 'aaa'
    assert_equal 2, @c.length

    @c['aaa'] = ['aaa', ['bbb', [3]]]
    assert_equal 2, @c.length
    assert_equal ['aaa', 'bbb', '3'], @c.get_fields('aaa')

    @c['aaa'] = "aaa\xff"
    assert_equal 2, @c.length

    assert_raise(ArgumentError){ @c['foo'] = "a\nb" }
    assert_raise(ArgumentError){ @c['foo'] = ["a\nb"] }
  end

  def test_set_field_too_long_key
    assert_raise(ArgumentError){ @c['x' * (Net::HTTPHeader::MAX_KEY_LENGTH + 1)] = 'a' }
    assert_nothing_raised{ @c['x' * Net::HTTPHeader::MAX_KEY_LENGTH] = 'a' }
  end

  def test_set_field_too_long_value
    long = 'a' * (Net::HTTPHeader::MAX_FIELD_LENGTH + 1)
    assert_raise(ArgumentError){ @c['foo'] = long }
    assert_raise(ArgumentError){ @c['foo'] = [long] }
    assert_raise(ArgumentError){ @c.add_field 'foo', long }

    # the error message names the key and the limit on every path
    @c['foo'] = 'ok'
    e = assert_raise(ArgumentError){ @c.add_field 'foo', long }
    assert_match(/foo/, e.message)
    assert_match(/#{Net::HTTPHeader::MAX_FIELD_LENGTH}/, e.message)
  end

  def test_AREF
    @c['My-Header'] = 'test string'
    assert_equal 'test string', @c['my-header']
    assert_equal 'test string', @c['MY-header']
    assert_equal 'test string', @c['my-HEADER']

    @c['Next-Header'] = 'next string'
    assert_equal 'next string', @c['next-header']
  end

  def test_add_field
    @c.add_field 'My-Header', 'a'
    assert_equal 'a', @c['My-Header']
    assert_equal ['a'], @c.get_fields('My-Header')
    @c.add_field 'My-Header', 'b'
    assert_equal 'a, b', @c['My-Header']
    assert_equal ['a', 'b'], @c.get_fields('My-Header')
    @c.add_field 'My-Header', 'c'
    assert_equal 'a, b, c', @c['My-Header']
    assert_equal ['a', 'b', 'c'], @c.get_fields('My-Header')
    @c.add_field 'My-Header', 'd, d'
    assert_equal 'a, b, c, d, d', @c['My-Header']
    assert_equal ['a', 'b', 'c', 'd, d'], @c.get_fields('My-Header')
    assert_raise(ArgumentError){ @c.add_field 'My-Header', "d\nd" }
    @c.add_field 'My-Header', ['e', ["\xff", 7]]
    assert_equal "a, b, c, d, d, e, \xff, 7", @c['My-Header']
    assert_equal ['a', 'b', 'c', 'd, d', 'e', "\xff", '7'], @c.get_fields('My-Header')
  end

  def test_get_fields
    @c['My-Header'] = 'test string'
    assert_equal ['test string'], @c.get_fields('my-header')
    assert_equal ['test string'], @c.get_fields('My-header')
    assert_equal ['test string'], @c.get_fields('my-Header')

    assert_nil @c.get_fields('not-found')
    assert_nil @c.get_fields('Not-Found')

    @c.get_fields('my-header').push 'junk'
    assert_equal ['test string'], @c.get_fields('my-header')
    @c.get_fields('my-header').clear
    assert_equal ['test string'], @c.get_fields('my-header')
  end

  class D; include Net::HTTPHeader; end

  def test_nil_variable_header
    assert_nothing_raised do
      assert_warning("#{__FILE__}:#{__LINE__+1}: warning: net/http: nil HTTP header: Authorization\n") do
        D.new.initialize_http_header({Authorization: nil})
      end
    end
  end

  def test_duplicated_variable_header
    assert_nothing_raised do
      assert_warning("#{__FILE__}:#{__LINE__+1}: warning: net/http: duplicated HTTP header: Authorization\n") do
        D.new.initialize_http_header({"AUTHORIZATION": "yes", "Authorization": "no"})
      end
    end
  end

  def test_delete
    @c['My-Header'] = 'test'
    assert_equal 'test', @c['My-Header']
    assert_nil @c['not-found']
    @c.delete 'My-Header'
    assert_nil @c['My-Header']
    assert_nil @c['not-found']
    @c.delete 'My-Header'
    @c.delete 'My-Header'
    assert_nil @c['My-Header']
    assert_nil @c['not-found']
  end

  def test_each
    @c['My-Header'] = 'test'
    @c.each do |k, v|
      assert_equal 'my-header', k
      assert_equal 'test', v
    end
    @c.each do |k, v|
      assert_equal 'my-header', k
      assert_equal 'test', v
    end
    e = @c.each
    assert_equal 1, e.size
    e.each do |k, v|
      assert_equal 'my-header', k
      assert_equal 'test', v
    end
  end

  def test_each_key
    @c['My-Header'] = 'test'
    @c.each_key do |k|
      assert_equal 'my-header', k
    end
    @c.each_key do |k|
      assert_equal 'my-header', k
    end
    e = @c.each_key
    assert_equal 1, e.size
    e.each do |k|
      assert_equal 'my-header', k
    end
  end

  def test_each_capitalized_name
    @c['my-header'] = 'test'
    @c.each_capitalized_name do |k|
      assert_equal 'My-Header', k
    end
    @c.each_capitalized_name do |k|
      assert_equal 'My-Header', k
    end
    e = @c.each_capitalized_name
    assert_equal 1, e.size
    e.each do |k|
      assert_equal 'My-Header', k
    end
  end

  def test_each_value
    @c['My-Header'] = 'test'
    @c.each_value do |v|
      assert_equal 'test', v
    end
    @c.each_value do |v|
      assert_equal 'test', v
    end
    e = @c.each_value
    assert_equal 1, e.size
    e.each do |v|
      assert_equal 'test', v
    end
  end

  def test_canonical_each
    @c['my-header'] = ['a', 'b']
    @c.canonical_each do |k,v|
      assert_equal 'My-Header', k
      assert_equal 'a, b', v
    end
    e = @c.canonical_each
    assert_equal 1, e.size
    e.each do |k,v|
      assert_equal 'My-Header', k
      assert_equal 'a, b', v
    end
  end

  def test_each_capitalized
    @c['my-header'] = ['a', 'b']
    @c.each_capitalized do |k,v|
      assert_equal 'My-Header', k
      assert_equal 'a, b', v
    end
    e = @c.each_capitalized
    assert_equal 1, e.size
    e.each do |k,v|
      assert_equal 'My-Header', k
      assert_equal 'a, b', v
    end
  end

  def test_each_capitalized_with_symbol
    @c[:my_header] = ['a', 'b']
    @c.each_capitalized do |k,v|
      assert_equal "My_header", k
      assert_equal 'a, b', v
    end
    e = @c.each_capitalized
    assert_equal 1, e.size
    e.each do |k,v|
      assert_equal 'My_header', k
      assert_equal 'a, b', v
    end
  end

  def test_each_capitalized_with_trailing_hyphens
    @c['transfer-encoding-'] = 'a'
    @c['-'] = 'b'
    @c['--'] = 'c'
    assert_equal [['Transfer-Encoding-', 'a'], ['-', 'b'], ['--', 'c']], @c.each_capitalized.to_a
  end

  def test_each_capitalized_with_non_ascii
    @c["\u017fet-cookie"] = 'a'
    assert_equal [["\u017fet-Cookie", 'a']], @c.each_capitalized.to_a
  end

  def test_key?
    @c['My-Header'] = 'test'
    assert_equal true, @c.key?('My-Header')
    assert_equal true, @c.key?('my-header')
    assert_equal false, @c.key?('Not-Found')
    assert_equal false, @c.key?('not-found')
    assert_equal false, @c.key?('')
    assert_equal false, @c.key?('x' * 1024)
  end

  def test_to_hash
  end

  def test_range
    try_range([1..5],     '1-5')
    try_invalid_range('5-1')
    try_range([234..567], '234-567')
    try_range([-5..-1],   '-5')
    try_invalid_range('-0')
    try_range([1..-1],    '1-')
    try_range([0..0,-1..-1],    '0-0,-1')
    try_range([1..2, 3..4], '1-2,3-4')
    try_range([1..2, 3..4], '1-2 , 3-4')
    try_range([1..2, 1..4], '1-2,1-4')

    try_invalid_range('invalid')
    try_invalid_range(' 12-')
    try_invalid_range('12- ')
    try_invalid_range('123-abc')
    try_invalid_range('abc-123')
  end

  def try_range(r, s)
    @c['range'] = "bytes=#{s}"
    assert_equal r, @c.range
  end

  def try_invalid_range(s)
    @c['range'] = "bytes=#{s}"
    assert_raise(Net::HTTPHeaderSyntaxError, s){ @c.range }
  end

  def test_range=
    @c.range = 0..499
    assert_equal 'bytes=0-499', @c['range']
    @c.range = 0...500
    assert_equal 'bytes=0-499', @c['range']
    @c.range = 300
    assert_equal 'bytes=0-299', @c['range']
    @c.range = -400
    assert_equal 'bytes=-400', @c['range']
    @c.set_range 0, 500
    assert_equal 'bytes=0-499', @c['range']
  end

  def test_content_range
    @c['Content-Range'] = "bytes 0-499/1000"
    assert_equal 0..499, @c.content_range
    @c['Content-Range'] = "bytes 1-500/1000"
    assert_equal 1..500, @c.content_range
    @c['Content-Range'] = "bytes 1-1/1000"
    assert_equal 1..1, @c.content_range
    @c['Content-Range'] = "tokens 1-1/1000"
    assert_equal nil, @c.content_range

    try_invalid_content_range "invalid"
    try_invalid_content_range "bytes 123-abc"
    try_invalid_content_range "bytes abc-123"
  end

  def test_range_length
    @c['Content-Range'] = "bytes 0-499/1000"
    assert_equal 500, @c.range_length
    @c['Content-Range'] = "bytes 1-500/1000"
    assert_equal 500, @c.range_length
    @c['Content-Range'] = "bytes 1-1/1000"
    assert_equal 1, @c.range_length
    @c['Content-Range'] = "tokens 1-1/1000"
    assert_equal nil, @c.range_length

    try_invalid_content_range "bytes 1-1/abc"
  end

  def try_invalid_content_range(s)
    @c['Content-Range'] = "#{s}"
    assert_raise(Net::HTTPHeaderSyntaxError, s){ @c.content_range }
  end

  def test_chunked?
    try_chunked true, 'chunked'
    try_chunked true, '  chunked  '
    try_chunked true, '(OK)chunked'

    try_chunked false, 'not-chunked'
    try_chunked false, 'chunked-but-not-chunked'
  end

  def test_chunked_final_transfer_coding
    try_chunked true, 'gzip, chunked'
    try_chunked true, 'chunked,'
    try_chunked true, 'gzip , chunked , '

    try_chunked false, 'chunked, gzip'
    try_chunked false, 'chunked, identity'
    try_chunked false, 'gzip'
  end

  def test_chunked_not_a_list_member
    try_chunked false, 'identity chunked'
    try_chunked false, 'gzip;param=chunked'
    try_chunked false, 'x/chunked'
  end

  def try_chunked(bool, str)
    @c['transfer-encoding'] = str
    assert_equal bool, @c.chunked?
  end

  def test_content_length
    @c.delete('content-length')
    assert_nil @c['content-length']

    try_content_length 500, '500'
    try_content_length 10000_0000_0000, '1000000000000'
    try_content_length 123, '  123'

    # Same values in one Content-Length field are accepted.
    # See: https://www.rfc-editor.org/rfc/rfc9110.html#section-8.6-13
    try_content_length 5, '5, 5'

    # Same values in multiple Content-Length fields are accepted.
    # See: https://www.rfc-editor.org/rfc/rfc9110.html#section-8.6-13
    @c.delete('content-length')
    @c.add_field('content-length', '7')
    @c.add_field('content-length', '7')
    assert_equal 7, @c.content_length
  end

  def try_content_length(len, str)
    @c['content-length'] = str
    assert_equal len, @c.content_length
  end

  def test_content_length_invalid
    try_invalid_content_length ''
    try_invalid_content_length '1 23'
    try_invalid_content_length '(OK)500'
    try_invalid_content_length 'no digit'
    try_invalid_content_length 'abc5'
    try_invalid_content_length '5abc'
    try_invalid_content_length '5, 6'

    @c.delete('content-length')
    @c.add_field('content-length', '7')
    @c.add_field('content-length', '8')
    assert_raise(Net::HTTPHeaderSyntaxError) {
      @c.content_length
    }

    @c.delete('content-length')
    @c.add_field('content-length', '5')
    @c.add_field('content-length', '')
    assert_raise(Net::HTTPHeaderSyntaxError) {
      @c.content_length
    }
  end

  def try_invalid_content_length(str)
    @c['content-length'] = str
    assert_raise(Net::HTTPHeaderSyntaxError, str) {
      @c.content_length
    }
  end

  def test_content_length=
    @c.content_length = 0
    assert_equal 0, @c.content_length
    @c.content_length = 1
    assert_equal 1, @c.content_length
    @c.content_length = 999
    assert_equal 999, @c.content_length
    @c.content_length = 10000000000000
    assert_equal 10000000000000, @c.content_length
  end

  def test_content_type
    assert_nil @c.content_type
    @c.content_type = 'text/html'
    assert_equal 'text/html', @c.content_type
    @c.content_type = 'application/pdf'
    assert_equal 'application/pdf', @c.content_type
    @c.set_content_type 'text/html', {'charset' => 'iso-2022-jp'}
    assert_equal 'text/html', @c.content_type
    @c.content_type = 'text'
    assert_equal 'text', @c.content_type
  end

  def test_main_type
    assert_nil @c.main_type
    @c.content_type = 'text/html'
    assert_equal 'text', @c.main_type
    @c.content_type = 'application/pdf'
    assert_equal 'application', @c.main_type
    @c.set_content_type 'text/html', {'charset' => 'iso-2022-jp'}
    assert_equal 'text', @c.main_type
    @c.content_type = 'text'
    assert_equal 'text', @c.main_type
  end

  def test_sub_type
    assert_nil @c.sub_type
    @c.content_type = 'text/html'
    assert_equal 'html', @c.sub_type
    @c.content_type = 'application/pdf'
    assert_equal 'pdf', @c.sub_type
    @c.set_content_type 'text/html', {'charset' => 'iso-2022-jp'}
    assert_equal 'html', @c.sub_type
    @c.content_type = 'text'
    assert_nil @c.sub_type
  end

  def test_type_params
    assert_equal({}, @c.type_params)
    @c.content_type = 'text/html'
    assert_equal({}, @c.type_params)
    @c.content_type = 'application/pdf'
    assert_equal({}, @c.type_params)
    @c.set_content_type 'text/html', {'charset' => 'iso-2022-jp'}
    assert_equal({'charset' => 'iso-2022-jp'}, @c.type_params)
    @c.content_type = 'text'
    assert_equal({}, @c.type_params)
  end

  def test_set_content_type
    @c.set_content_type 'text/html', {'charset' => 'utf-8'}
    assert_equal 'text/html; charset=utf-8', @c['content-type']
    assert_raise(ArgumentError){ @c.set_content_type "text/html\r\nFoo: bar" }
    assert_raise(ArgumentError){ @c.set_content_type 'text/html', {'charset' => "x\r\nFoo: bar"} }
    assert_raise(ArgumentError){ @c.set_content_type 'text/html', {"x\nFoo: bar" => 'utf-8'} }
  end

  def test_form_data=
    @c.form_data = {"cmd"=>"search", "q"=>"ruby", "max"=>"50"}
    assert_equal 'application/x-www-form-urlencoded', @c.content_type
    assert_equal %w( cmd=search max=50 q=ruby ), @c.body.split('&').sort
  end

  def test_set_form_data
    @c.set_form_data "cmd"=>"search", "q"=>"ruby", "max"=>"50"
    assert_equal 'application/x-www-form-urlencoded', @c.content_type
    assert_equal %w( cmd=search max=50 q=ruby ), @c.body.split('&').sort

    @c.set_form_data "cmd"=>"search", "q"=>"ruby", "max"=>50
    assert_equal 'application/x-www-form-urlencoded', @c.content_type
    assert_equal %w( cmd=search max=50 q=ruby ), @c.body.split('&').sort

    @c.set_form_data({"cmd"=>"search", "q"=>"ruby", "max"=>"50"}, ';')
    assert_equal 'application/x-www-form-urlencoded', @c.content_type
    assert_equal %w( cmd=search max=50 q=ruby ), @c.body.split(';').sort
  end

  def test_basic_auth
  end

  def test_proxy_basic_auth
  end

end
