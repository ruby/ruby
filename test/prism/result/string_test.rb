# frozen_string_literal: true

require_relative "../test_helper"

module Ruby::Prism
  class StringTest < TestCase
    def test_regular_expression_node_unescaped_frozen
      node = Ruby::Prism.parse_statement("/foo/")
      assert_predicate node.unescaped, :frozen?
    end

    def test_source_file_node_filepath_frozen
      node = Ruby::Prism.parse_statement("__FILE__")
      assert_predicate node.filepath, :frozen?
    end

    def test_source_file_node_filepath_encoding
      source = "# encoding: US-ASCII\n__FILE__"
      ["\xE9.rb".b.force_encoding("ISO-8859-1"), "a.rb".encode("UTF-16LE"), "".b].each do |filepath|
        result = Ruby::Prism.parse(source, filepath: filepath)
        lexed = Ruby::Prism.parse_lex(source, filepath: filepath)
        paths = [result.statement.filepath, lexed.value.first.statements.body.first.filepath]
        paths << Ruby::Prism.parse_stream(StringIO.new(source), filepath: filepath).statement.filepath
        unless ENV["PRISM_BUILD_MINIMAL"]
          paths << Ruby::Prism.load(source, Ruby::Prism.dump(source, filepath: filepath)).statement.filepath
        end

        paths.each do |path|
          assert_equal filepath.bytes, path.bytes
          assert_equal filepath.encoding, path.encoding
          assert_predicate path, :frozen?
        end
        assert_equal Encoding::US_ASCII, result.source.source.encoding
      end
    end

    def test_source_file_node_uses_original_filesystem_path
      Dir.mktmpdir do |directory|
        Dir.chdir(directory) do
          filepath = "\xE9.rb".b.force_encoding("ISO-8859-1")
          expected = File.path(filepath)
          source = "# encoding: US-ASCII\n__FILE__"
          File.binwrite(filepath, source)

          paths = [Ruby::Prism.parse_file(filepath).statement.filepath]
          unless ENV["PRISM_BUILD_MINIMAL"]
            paths << Ruby::Prism.load(source, Ruby::Prism.dump_file(filepath)).statement.filepath
          end
          paths.each do |path|
            assert_equal expected.bytes, path.bytes
            assert_equal expected.encoding, path.encoding
          end
        end
      end
    end

    def test_source_file_node_with_unconvertible_filepath
      Dir.mktmpdir do |directory|
        path = File.join(directory, "é.rb")
        File.binwrite(path, "__FILE__")
        filepath = path.b.force_encoding(Encoding::US_ASCII)

        parsed = Ruby::Prism.parse_file(filepath).statement.filepath
        assert_equal filepath.bytes, parsed.bytes
        assert_equal filepath.encoding, parsed.encoding
      end
    end

    def test_string_node_unescaped_frozen
      node = Ruby::Prism.parse_statement('"foo"')
      assert_predicate node.unescaped, :frozen?
    end

    def test_symbol_node_unescaped_frozen
      node = Ruby::Prism.parse_statement(":foo")
      assert_predicate node.unescaped, :frozen?
    end

    def test_xstring_node_unescaped_frozen
      node = Ruby::Prism.parse_statement("`foo`")
      assert_predicate node.unescaped, :frozen?
    end
  end
end
