# frozen_string_literal: true

require_relative "../test_helper"

module Ruby::Prism
  class InspectTest < TestCase
    def setup
      @external = Encoding.default_external
      @internal = Encoding.default_internal
      ignore_warnings { Encoding.default_internal = nil }
    end

    def teardown
      ignore_warnings do
        Encoding.default_external = @external
        Encoding.default_internal = @internal
      end
    end

    def test_inspect_with_non_utf8_external_encoding
      encodings = [Encoding::EUC_JP]
      encodings << Encoding::Shift_JIS unless ENV["PRISM_BUILD_MINIMAL"]

      encodings.each do |encoding|
        ignore_warnings { Encoding.default_external = encoding }
        node = Ruby::Prism.parse_statement("# coding: #{encoding}\n\"あ\"".encode(encoding))
        tree = node.inspect

        assert_equal Encoding::UTF_8, tree.encoding
        assert_include tree, '├── content_loc: (2,1)-(2,3) = "あ"'
        assert_include tree, '└── unescaped: "あ"'
      end
    end

    def test_inspect_with_unmappable_euc_jp_bytes
      ignore_warnings { Encoding.default_external = Encoding::EUC_JP }
      node = Ruby::Prism.parse_statement("# coding: EUC-JP\n\"\xA4\xA2\xA2\xAF\"".b)

      assert_include node.inspect, '└── unescaped: "あ\xA2\xAF"'
    end

    if !ENV["PRISM_BUILD_MINIMAL"] && defined?(Encoding::EUC_TW)
      def test_inspect_euc_tw_without_a_utf8_converter
        ignore_warnings { Encoding.default_external = Encoding::EUC_TW }
        node = Ruby::Prism.parse_statement("# coding: EUC-TW\n\"\xA1\xA1\"".b)

        assert_equal Encoding::UTF_8, node.inspect.encoding
      end
    end
  end
end
