# frozen_string_literal: true
begin
  require 'ripper'
  require 'stringio'
  require 'test/unit'
  ripper_test = true
  module TestRipper; end
rescue LoadError
end

class TestRipper::Ripper < Test::Unit::TestCase

  def setup
    @ripper = Ripper.new '1 + 1'
  end

  def test_new
    assert_separately(%w[-rripper], "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      assert_nil EnvUtil.under_gc_stress {Ripper.new("")}.state
    end;
  end

  def test_column
    assert_nil @ripper.column
  end

  def test_state
    assert_nil @ripper.state
  end

  def test_encoding
    assert_equal Encoding::UTF_8, @ripper.encoding
    ripper = Ripper.new('# coding: iso-8859-15')
    ripper.parse
    assert_equal Encoding::ISO_8859_15, ripper.encoding
    ripper = Ripper.new('# -*- coding: iso-8859-15 -*-')
    ripper.parse
    assert_equal Encoding::ISO_8859_15, ripper.encoding
  end

  def test_end_seen_eh
    @ripper.parse
    assert_not_predicate @ripper, :end_seen?
    ripper = Ripper.new('__END__')
    ripper.parse
    assert_predicate ripper, :end_seen?
  end

  def test_filename
    assert_equal '(ripper)', @ripper.filename
    filename = "ripper".dup
    ripper = Ripper.new("", filename)
    filename.clear
    assert_equal "ripper", ripper.filename
  end

  def test_mutable_source_string
    src = +"#{"a" * 200}\n#{"b" * 200}\n"
    ripper = Class.new(Ripper) do
      attr_reader :tokens

      def initialize(s)
        @src = s
        @tokens = []
        super(s)
      end

      def on_ident(tok)
        @tokens << tok
        if @tokens.size == 1
          @src.clear
          @src << "x" * 10
        end
        tok
      end
    end.new(src)

    ripper.parse
    assert_equal(["a" * 200, "b" * 200], ripper.tokens)

    src = +"foo\nbar\n"
    tokens = []
    ripper2 = Class.new(Ripper) do
      define_method(:on_ident) { |tok| tokens << tok; tok }
    end.new(src)
    src.clear
    ripper2.parse
    assert_equal(["foo", "bar"], tokens)
  end

  def test_lineno
    assert_nil @ripper.lineno
  end

  def test_parse
    2.times { assert_nil @ripper.parse }
  end

  def test_yydebug
    assert_not_predicate @ripper, :yydebug
  end

  def test_yydebug_equals
    @ripper.yydebug = true

    assert_predicate @ripper, :yydebug
  end

  def test_yydebug_ident
    out = StringIO.new
    ripper = Ripper.new 'test_xxxx'
    ripper.yydebug = true
    ripper.debug_output = out
    ripper.parse
    assert_include out.string[/.*"local variable or method".*/], 'test_xxxx'
  end

  def test_yydebug_string
    out = StringIO.new
    ripper = Ripper.new '"woot"'
    ripper.yydebug = true
    ripper.debug_output = out
    ripper.parse
    assert_include out.string[/.*"literal content".*/], '1.1-1.5'
  end

  def test_regexp_with_option
    bug11932 = '[ruby-core:72638] [Bug #11932]'
    src = '/[\xC0-\xF0]/u'.dup.force_encoding(Encoding::UTF_8)
    ripper = Ripper.new(src)
    ripper.parse
    assert_predicate(ripper, :error?)
    src = '/[\xC0-\xF0]/n'.dup.force_encoding(Encoding::UTF_8)
    ripper = Ripper.new(src)
    ripper.parse
    assert_not_predicate(ripper, :error?, bug11932)
  end

  def test_regexp_enc_error
    assert_separately(%w[-rripper], "#{<<-"begin;"}\n#{<<-"end;"}")
    begin;
      bug12651 = '[ruby-core:76397] [Bug #12651]'
      src = <<-END
<%- @title = '\u{5bff 9650 7121}' -%>
<%- content_for :foo, render(partial: 'bar', locals: {baz: 2}) -%>

<div class="dead beef">
  <h2 class="dead beef">\u{5bff 9650 7121}</h2>
</div>
<div class="dead beef">\u{5bff 9650 7121 3002}<br class="dead beef">\u{5bff 9650 7121 3002}</div>

<div class="dead beef">
  <div class="dead beef">
    <label class="dead beef">\u{5bff 9650 7121}</label>
    <div class="dead beef">
      <div class="dead beef"><%= @baz %></div>
    </div>
  </div>
</div>
      END
      assert_nil(Ripper.sexp(src), bug12651)
    end;
  end

  def test_incompatible_encoding_string_content
    src = "`\xF8\n\xC0\\u".b
    assert_nil(Ripper.sexp(src))
    ripper = Ripper.new(src)
    ripper.parse
    assert_predicate(ripper, :error?)
  end

  # https://bugs.jruby.org/4176
  def test_dedent_string
    col = Ripper.dedent_string '  hello'.dup, 0
    assert_equal 0, col
    col = Ripper.dedent_string '  hello'.dup, 2
    assert_equal 2, col
    col = Ripper.dedent_string '  hello'.dup, 4
    assert_equal 2, col

    # lexing a squiggly heredoc triggers Ripper#dedent_string use
    src = <<-END
puts <<~end
  hello
end
    END

    assert_nothing_raised { Ripper.lex src }
  end

  def test_assignable_in_regexp
    assert_separately(%w(-rripper), "", "#{<<~"begin;"}\n#{<<~'end;'}")
    begin;
      assert_nil(Ripper.parse('/(?<_1>)/ =~ s'))
    end;
  end

  def test_invalid_multibyte_character_in_regexp
    lex = Ripper::Lexer.new(%q[/#{"\xcd"}/]).scan.map(&:to_a)
    assert_equal([[1, 0], :on_regexp_beg, "/", state(:EXPR_BEG)], lex.shift)
    assert_equal([[1, 1], :on_embexpr_beg, "\#{", state(:EXPR_BEG)], lex.shift)
    assert_equal([[1, 3], :on_tstring_beg, "\"", state(:EXPR_BEG)], lex.shift)
    assert_equal([[1, 4], :on_tstring_content, "\\xcd", state(:EXPR_BEG)], lex.shift)
    assert_equal([[1, 8], :on_tstring_end, "\"", state(:EXPR_END)], lex.shift)
    assert_equal([[1, 9], :on_embexpr_end, "}", state(:EXPR_END)], lex.shift)
    assert_equal([[1, 10], :on_regexp_end, "/", state(:EXPR_BEG)], lex.shift)
    assert_empty(lex)
  end

  def test_empty_no_memory_leak
    assert_no_memory_leak(%w(-rripper), "", "#{<<-"{#"}\n#{<<-'};'}", rss: true, samples: 2..100)
    {#
      1000.times do
        Ripper.parse("")
      end
    };
  end

  def test_unclosed_class_no_memory_leak
    # [Bug #19835]
    assert_no_memory_leak(%w(-rripper), "", "#{<<-"{#"}\n#{<<-'};'}", rss: true, samples: 2..100)
    {#
      1000.times do
        Ripper.parse("class Foo")
      end
    };
  end

  def test_unclosed_lambda_no_memory_leak
    # [Bug #19836]
    assert_no_memory_leak(%w(-rripper), "", "#{<<-"{#"}\n#{<<-'};'}", rss: true, samples: 2..100)
    {#
      1000.times do
        Ripper.parse("-> {")
      end
    };
  end

  def test_lambda_it_no_memory_leak
    # [Bug #21004]
    assert_no_memory_leak(%w(-rripper), "", "#{<<-"{#"}\n#{<<-'};'}", rss: true, samples: 2..100)
    {#
      1000.times do
        Ripper.parse("-> do it end")
      end
    };
  end

  def test_sexp_no_memory_leak
    assert_no_memory_leak(%w(-rripper), "", "#{<<-"{#"}\n#{<<-'};'}", rss: true, samples: 2..100)
    {#
      1000.times do
        Ripper.sexp("")
      end
    };
  end

  def test_parse_after_exception_in_delayed_token_event
    # [Bug #22823]
    ripper = Class.new(Ripper) {
      def on_words_sep(tok)
        unless @raised
          @raised = true
          raise "boom"
        end
        tok
      end
    }.new("%w[a\nb]\n")
    assert_raise_with_message(RuntimeError, "boom") {ripper.parse}
    assert_nothing_raised {ripper.parse}
  end

  class TestInput < self
    Input = Struct.new(:lines) do
      def gets
        lines.shift
      end
    end

    def setup
      @ripper = Ripper.new(Input.new(["1 + 1"]))
    end

    def test_invalid_gets
      ripper = assert_nothing_raised {Ripper.new(Input.new([0]))}
      assert_raise(TypeError) {ripper.parse}
    end
  end

  def state(name)
    Ripper::Lexer::State.new(Ripper.const_get(name))
  end
end if ripper_test

class TestRipper::DSL < Test::Unit::TestCase
  def test_array_elements_are_values
    require_relative "../../ext/ripper/tools/dsl"

    code = DSL.line?("/*% ripper: [$:$, 0] %*/").generate
    assert_include(code, "rb_ary_new_from_args(2, (VALUE)0|(p->s_lvalue), (VALUE)0|(0))")
  end
end if ripper_test
