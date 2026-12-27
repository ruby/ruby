# frozen_string_literal: true

require_relative "../test_helper"

module Ruby::Prism
  class ParseTest < TestCase
    def test_parse_result
      result = Ruby::Prism.parse("")
      assert_kind_of ParseResult, result

      result = Ruby::Prism.parse_file(__FILE__)
      assert_kind_of ParseResult, result
    end

    def test_parse_empty_string
      result = Ruby::Prism.parse("")
      assert_equal [], result.value.statements.body
    end

    def test_statements_leading_semicolon
      assert_predicate Ruby::Prism.parse(";x").value.statements, :leading_semicolon?
      assert_predicate Ruby::Prism.parse_statement('"#{;x}"').parts.first.statements, :leading_semicolon?
      assert_predicate Ruby::Prism.parse_statement("begin; x end").statements, :leading_semicolon?
      refute_predicate Ruby::Prism.parse_statement("begin x; end").statements, :leading_semicolon?

      # The first semicolon terminates the condition.
      refute_predicate Ruby::Prism.parse_statement("if x; y end").statements, :leading_semicolon?
      assert_predicate Ruby::Prism.parse_statement("if x;; y end").statements, :leading_semicolon?
    end

    def test_parenthesized_statements_leading_semicolon
      ["(;x)", "(\n; x; y)"].each do |source|
        group = Ruby::Prism.parse_statement(source)
        assert_predicate group, :multiple_statements?, source
        assert_predicate group.body, :leading_semicolon?, source
      end

      ["(x;)", "(x; y)"].each do |source|
        group = Ruby::Prism.parse_statement(source)
        assert_predicate group, :multiple_statements?, source
        refute_predicate group.body, :leading_semicolon?, source
      end

      refute_predicate Ruby::Prism.parse_statement("(\nx\n)").body, :leading_semicolon?
    end

    def test_parenthesized_multiple_assignment_targets
      result = Ruby::Prism.parse("x, (a, b), (obj).c = values")
      assert_predicate result, :success?
      _, nested, field = result.statement.lefts
      assert_instance_of MultiTargetNode, nested
      assert_equal [:a, :b], nested.lefts.map(&:name)
      assert_instance_of CallTargetNode, field
      assert_equal "(obj)", field.receiver.slice

      assert Ruby::Prism.parse_success?("for ((a, b), c) in values; end")
      assert Ruby::Prism.parse_success?("(x, (a, b)\n) = values")
      assert Ruby::Prism.parse_success?("x, *(obj)[0] = values")
      assert Ruby::Prism.parse_success?("(; a, b = values).c, x = values")
    end

    def test_loop_modifier_inside_an_endless_method
      %w[break next redo].product(%w[while until]).each do |jump, modifier|
        assert Ruby::Prism.parse_success?("def f = (#{jump} #{modifier} x)")
      end
    end

    def test_loop_modifier_around_a_class_header
      %w[break next redo].product(%w[while until]).each do |jump, modifier|
        assert Ruby::Prism.parse_success?("class << (#{jump} if x); end #{modifier} y")
        assert Ruby::Prism.parse_success?("class C < (#{jump} if x); end #{modifier} y")
      end
    end

    def test_beginless_range_predicate_and_argument_forwarding
      result = Ruby::Prism.parse("def f(...); g(...x ? h(...) : b, ...); end")
      assert_predicate result, :success?
      conditional, forwarding = result.statement.body.body.first.arguments.arguments
      assert_instance_of FlipFlopNode, conditional.predicate
      assert_instance_of ForwardingArgumentsNode, conditional.statements.body.first.arguments.arguments.first
      assert_instance_of ForwardingArgumentsNode, forwarding
    end

    def test_parse_takes_file_path
      filepath = "filepath.rb"
      result = Ruby::Prism.parse("def foo; __FILE__; end", filepath: filepath)

      assert_equal filepath, find_source_file_node(result.value).filepath
    end

    def test_parse_preserves_embedded_nul_in_filepath
      filepath = "a\0b.rb"
      assert_equal filepath, Ruby::Prism.parse_statement("__FILE__", filepath: filepath).filepath
    end

    def test_filepath_reflects_changes_during_option_conversion
      filepath = +""
      line = Object.new
      line.define_singleton_method(:to_int) do
        filepath << "test.rb"
        7
      end

      [{ filepath: filepath, line: line }, { line: line, filepath: filepath }].each do |options|
        filepath.clear
        node = Ruby::Prism.parse_statement("__FILE__", **options)
        assert_equal "test.rb", node.filepath
        assert_equal 7, node.location.start_line
      end
    end

    def test_parse_takes_line
      line = 4
      result = Ruby::Prism.parse("def foo\n __FILE__\nend", line: line)

      assert_equal line, result.value.location.start_line
      assert_equal line + 1, find_source_file_node(result.value).location.start_line

      result = Ruby::Prism.parse_lex("def foo\n __FILE__\nend", line: line)
      assert_equal line, result.value.first.location.start_line
    end

    def test_encoding_conversion_observes_earlier_options
      name = +"US-ASCII"
      calls = []
      encoding = Object.new
      encoding.define_singleton_method(:to_str) do
        calls << :to_str
        name
      end
      line = Object.new
      line.define_singleton_method(:to_int) do
        calls << :to_int
        name.replace("UTF-8")
        1
      end

      assert_equal Encoding::US_ASCII, Ruby::Prism.parse("1", encoding: encoding, line: line).source.source.encoding
      assert_equal [:to_str, :to_int], calls

      calls.clear
      name.replace("US-ASCII")
      assert_equal Encoding::UTF_8, Ruby::Prism.parse("1", line: line, encoding: encoding).source.source.encoding
      assert_equal [:to_int, :to_str], calls
    end

    def test_unset_default_internal_encoding_name
      default_internal = Encoding.default_internal
      Encoding.default_internal = nil

      error = assert_raise(ArgumentError) { Ruby::Prism.parse("1", encoding: "internal") }
      assert_equal "unknown encoding name - internal", error.message
    ensure
      Encoding.default_internal = default_internal
    end

    def test_non_ascii_compatible_explicit_encoding
      [Encoding::UTF_16LE, Encoding::UTF_32BE].each do |encoding|
        [encoding, encoding.name].each do |option|
          error = assert_raise(ArgumentError) { Ruby::Prism.parse("1".encode(encoding), encoding: option) }
          assert_equal "invalid source encoding", error.message
        end
      end
    end

    def test_invalid_keyword_stops_option_conversion
      calls = 0
      line = Object.new
      line.define_singleton_method(:to_int) { calls += 1 }

      assert_raise(ArgumentError) { Ruby::Prism.parse("1", unknown: nil, line: line) }
      assert_equal 0, calls
      assert_raise(ArgumentError) { Ruby::Prism.parse("1", line: line, unknown: nil) }
      assert_equal 1, calls
    end

    def test_positional_source_is_read_after_option_conversion
      source = +"1"
      line = Object.new
      line.define_singleton_method(:to_int) do
        source.replace("2")
        1
      end

      assert_equal 2, Ruby::Prism.parse_statement(source, line: line).value
    end

    def test_line_conversion_checks_the_signed_32_bit_range
      line = Object.new
      line.define_singleton_method(:to_int) { 2**31 }
      assert_raise(RangeError) { Ruby::Prism.parse("1", line: line) }
      assert_raise(TypeError) { Ruby::Prism.parse("1", line: "7") }
      assert_equal 1, Ruby::Prism.parse("1", line: nil).value.location.start_line
    end

    def test_file_options_are_checked_before_opening_the_file
      Dir.mktmpdir do |dir|
        missing = File.join(dir, "missing.rb")
        assert_raise(TypeError) { Ruby::Prism.parse_file(missing, filepath: 42) }
      end
    end

    def test_parse_takes_negative_lines
      line = -2
      result = Ruby::Prism.parse("def foo\n __FILE__\nend", line: line)

      assert_equal line, result.value.location.start_line
      assert_equal line + 1, find_source_file_node(result.value).location.start_line

      result = Ruby::Prism.parse_lex("def foo\n __FILE__\nend", line: line)
      assert_equal line, result.value.first.location.start_line
    end

    def test_parse_file
      node = Ruby::Prism.parse_file(__FILE__).value
      assert_kind_of ProgramNode, node

      error = assert_raise Errno::ENOENT do
        Ruby::Prism.parse_file("idontexist.rb")
      end

      assert_equal "No such file or directory - idontexist.rb", error.message

      assert_raise TypeError do
        Ruby::Prism.parse_file(nil)
      end
    end

    def test_parse_file_null_byte
      Dir.mktmpdir do |dir|
        path = File.join(dir, "target.txt")
        File.write(path, "# secret")
        assert_raise(ArgumentError) { Ruby::Prism.parse_file("#{path}\0.rb") }
      end
    end

    def test_parse_tempfile
      Tempfile.create(["test_parse_tempfile", ".rb"]) do |t|
        t.puts ["begin\n", " end\n"]
        t.flush
        Ruby::Prism.parse_file(t.path)
      end
    end

    def test_parse_pathname
      pathname = Pathname.new(__FILE__)
      node = Ruby::Prism.parse_file(pathname).value
      assert_kind_of ProgramNode, node
    end

    if RUBY_ENGINE != "truffleruby"
      def test_parse_nonascii
        Dir.mktmpdir do |dir|
          path = File.join(dir, "\u{3042 3044 3046 3048 304a}.rb".encode(Encoding::Windows_31J))
          File.write(path, "ok")
          Ruby::Prism.parse_file(path)
        end
      end
    end

    def test_parse_directory
      error = nil

      begin
        Ruby::Prism.parse_file(__dir__)
      rescue SystemCallError => error
      end

      assert_kind_of Errno::EISDIR, error
    end

    def test_nested_index_writes
      result = Ruby::Prism.parse("self[k] = other[j] += y")
      assert_predicate result, :success?
      assert_predicate result.statement, :attribute_write?
      assert_kind_of IndexOperatorWriteNode, result.statement.arguments.arguments.last

      result = Ruby::Prism.parse("(self[k] = x..)[j] += y")
      assert_predicate result, :success?
      assert_kind_of IndexOperatorWriteNode, result.statement
      assert_predicate result.statement.receiver.body.body.first, :attribute_write?
    end

    def test_end_block_jumps_by_version
      ["break", "break 1", "next", "next 1", "redo"].each do |jump|
        %w[while until].each do |modifier|
          source = "END { #{jump} } #{modifier} ready"
          %w[3.3 3.4 4.0].each { |version| assert Ruby::Prism.parse_success?(source, version: version), source }

          [
            "END { #{jump} #{modifier} ready }",
            "END { begin; #{jump}; work; end #{modifier} ready }"
          ].each { |source| assert Ruby::Prism.parse_success?(source, version: "4.1"), source }
        end

        [
          "defined?(m { END { #{jump} } })",
          "END { for obj[(#{jump} if ready)] in items; end }"
        ].each { |source| assert Ruby::Prism.parse_success?(source, version: "4.1"), source }
      end
    end

    def test_retry_in_the_enclosing_rescue_handler
      [
        "f { x rescue retry }",
        "-> do; work; rescue; retry; end",
        "x rescue (while b; retry; end)",
        "x rescue (for i in (retry if b); end)",
        "x rescue (begin; work; rescue; x; else; retry; end)",
        "f { begin; work; rescue (retry if b); end }",
        "begin; work; rescue StandardError => obj[(retry if b)]; end",
        "defined?(f { retry })"
      ].each { |source| assert Ruby::Prism.parse_success?(source), source }
    end

    def test_partial_script
      assert Ruby::Prism.parse_failure?("break")
      assert Ruby::Prism.parse_success?("break", partial_script: true)

      assert Ruby::Prism.parse_failure?("next")
      assert Ruby::Prism.parse_success?("next", partial_script: true)

      assert Ruby::Prism.parse_failure?("redo")
      assert Ruby::Prism.parse_success?("redo", partial_script: true)

      assert Ruby::Prism.parse_failure?("yield")
      assert Ruby::Prism.parse_success?("yield", partial_script: true)
    end

    def test_attach_comments
      assert Ruby::Prism.parse_success?("foo # comment", attach_comments: true)
      assert Ruby::Prism.parse_success?("foo # comment", attach_comments: false)

      # The serialized options are positional, so the scopes that follow
      # attach_comments must still be read correctly.
      assert_kind_of Ruby::Prism::LocalVariableReadNode, Ruby::Prism.parse_statement("foo", attach_comments: true, scopes: [[:foo]])
    end

    def test_unicode_constants_by_version
      # Garay was added in Unicode 16, and Latin capital letter barred A in 18.
      source = "\u{10D50} = 1\n\u{1DF40} = 2"
      {
        "3.3" => [LocalVariableWriteNode, LocalVariableWriteNode],
        "3.4" => [LocalVariableWriteNode, LocalVariableWriteNode],
        "4.0" => [ConstantWriteNode, LocalVariableWriteNode],
        "4.1" => [ConstantWriteNode, ConstantWriteNode],
        "latest" => [ConstantWriteNode, ConstantWriteNode]
      }.each do |version, expected|
        result = Ruby::Prism.parse(source, version: version)
        assert_empty result.errors
        assert_equal expected, result.value.statements.body.map(&:class), version
      end
    end

    def test_version
      assert Ruby::Prism.parse_success?("1 + 1", version: "3.3")
      assert Ruby::Prism.parse_success?("1 + 1", version: "3.3.0")
      assert Ruby::Prism.parse_success?("1 + 1", version: "3.3.1")
      assert Ruby::Prism.parse_success?("1 + 1", version: "3.3.9")
      assert Ruby::Prism.parse_success?("1 + 1", version: "3.3.10")

      assert Ruby::Prism.parse_success?("1 + 1", version: "3.4")
      assert Ruby::Prism.parse_success?("1 + 1", version: "3.4.0")
      assert Ruby::Prism.parse_success?("1 + 1", version: "3.4.9")
      assert Ruby::Prism.parse_success?("1 + 1", version: "3.4.10")

      assert Ruby::Prism.parse_success?("1 + 1", version: "3.5")
      assert Ruby::Prism.parse_success?("1 + 1", version: "3.5.0")

      assert Ruby::Prism.parse_success?("1 + 1", version: "4.0")
      assert Ruby::Prism.parse_success?("1 + 1", version: "4.0.0")
      assert Ruby::Prism.parse_success?("1 + 1", version: "4.0.10")

      assert Ruby::Prism.parse_success?("1 + 1", version: "4.1")
      assert Ruby::Prism.parse_success?("1 + 1", version: "4.1.0")

      assert Ruby::Prism.parse_success?("1 + 1", version: "4.2")
      assert Ruby::Prism.parse_success?("1 + 1", version: "4.2.0")
      assert Ruby::Prism.parse_success?("1 + 1", version: "4.2.10")

      assert Ruby::Prism.parse_success?("1 + 1", version: "latest")

      # Test edge case
      error = assert_raise(ArgumentError) { Ruby::Prism.parse("1 + 1", version: "latest2") }
      assert_equal "invalid version: latest2", error.message

      ["3.3.a", "4.0.", "4.0.a", "4.0.1a"].each do |version|
        error = assert_raise(ArgumentError) { Ruby::Prism.parse("1 + 1", version: version) }
        assert_equal "invalid version: #{version}", error.message
      end

      assert_raise(ArgumentError) { Ruby::Prism.parse("1 + 1", version: "4.0.1\0") }

      # Not supported version (too old)
      assert_raise ArgumentError do
        Ruby::Prism.parse("1 + 1", version: "3.2.0")
      end

      # Not supported version (too new)
      assert_raise ArgumentError do
        Ruby::Prism.parse("1 + 1", version: "3.6.0")
      end
    end

    def test_version_current
      if RUBY_VERSION >= "3.3"
        assert Ruby::Prism.parse_success?("1 + 1", version: "current")
      else
        assert_raise(CurrentVersionError) { Ruby::Prism.parse_success?("1 + 1", version: "current") }
      end
    end

    def test_nearest
      assert Ruby::Prism.parse_success?("1 + 1", version: "nearest")
    end

    def test_version_default
      # Trailing commas in method parameters are only valid as of Ruby 4.1.
      source = "def foo(a,); end"
      expected = RUBY_VERSION >= "4.1"

      assert_equal expected, Ruby::Prism.parse_success?(source)
      assert_equal expected, Ruby::Prism.parse_success?(source, version: nil)
      assert_equal expected, Ruby::Prism.parse_success?(source, version: "nearest")
      assert Ruby::Prism.parse_success?(source, version: "latest")
    end

    def test_scopes
      assert_kind_of Ruby::Prism::CallNode, Ruby::Prism.parse_statement("foo")
      assert_kind_of Ruby::Prism::LocalVariableReadNode, Ruby::Prism.parse_statement("foo", scopes: [[:foo]])
      assert_kind_of Ruby::Prism::LocalVariableReadNode, Ruby::Prism.parse_statement("foo", scopes: [Ruby::Prism.scope(locals: [:foo])])

      assert Ruby::Prism.parse_failure?("foo(*)")
      assert Ruby::Prism.parse_success?("foo(*)", scopes: [Ruby::Prism.scope(forwarding: [:*])])

      assert Ruby::Prism.parse_failure?("foo(**)")
      assert Ruby::Prism.parse_success?("foo(**)", scopes: [Ruby::Prism.scope(forwarding: [:**])])

      assert Ruby::Prism.parse_failure?("foo(&)")
      assert Ruby::Prism.parse_success?("foo(&)", scopes: [Ruby::Prism.scope(forwarding: [:&])])

      assert Ruby::Prism.parse_failure?("foo(...)")
      assert Ruby::Prism.parse_success?("foo(...)", scopes: [Ruby::Prism.scope(forwarding: [:"..."])])
    end

    def test_scope_local_with_embedded_nul
      local = :"foo\0bar"
      program = Ruby::Prism.parse("foo", scopes: [[local]]).value

      assert_equal [local], program.locals
      assert_kind_of Ruby::Prism::CallNode, program.statements.body.first
    end

    def test_repeated_escape_prefixes
      count = 100_000

      # A repeated prefix ends its escape, so each pair of prefixes is one
      # malformed escape, and a character literal ends after the first one.
      assert_repeated_escape_prefixes("\"#{"\\M-" * count}a\"", "meta cannot be repeated", count / 2)
      assert_repeated_escape_prefixes("?#{"\\C-" * count}a", "control cannot be repeated", 1)
      assert_repeated_escape_prefixes("/#{"\\c" * count}a/", "control cannot be repeated", count / 2)
    end

    def test_malformed_escapes
      assert_equal "\x80-a".b, Ruby::Prism.parse_statement('"\M-\M-a"').unescaped.b
      assert_equal "\x00a", Ruby::Prism.parse_statement('"\C-\C-a"').unescaped
      assert_equal "\x00", Ruby::Prism.parse_statement('"\Mx"').unescaped
    end

    def test_control_character_escape_in_meta_and_control_escapes
      assert Ruby::Prism.parse_success?("\"\\M-\\\x01\"")
      assert_equal "\x81".b, Ruby::Prism.parse_statement("\"\\M-\\\x01\"").unescaped.b
      assert_equal "\x1F", Ruby::Prism.parse_statement("\"\\c\\\x7F\"").unescaped
    end

    private

    def assert_repeated_escape_prefixes(source, message, expected)
      messages = Ruby::Prism.parse(source).errors.map(&:message)
      assert_equal expected, messages.count { |m| m.end_with?(message) }
    end

    def find_source_file_node(program)
      queue = [program]
      while (node = queue.shift)
        return node if node.is_a?(SourceFileNode)
        queue.concat(node.compact_child_nodes)
      end
    end
  end
end
