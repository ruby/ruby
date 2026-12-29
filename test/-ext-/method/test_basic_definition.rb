# frozen_string_literal: true
require 'test/unit'

class Test_Method < Test::Unit::TestCase
  class TestBasicDefinition < Test::Unit::TestCase
    # Looking up a callable method entry directly on a module gives the module
    # its own callable method table, which compaction can move.
    def test_module_callable_method_table_survives_compaction
      omit "GC compaction not supported on this platform" unless GC.respond_to?(:verify_compaction_references)

      assert_separately(%w[-r-test-/method], <<~'RUBY')
        assert_equal(true, Bug::Method.basic_definition_p(Enumerable, :map))
        3.times { GC.verify_compaction_references(expand_heap: true, toward: :empty) }
        assert_equal(true, Bug::Method.basic_definition_p(Enumerable, :map))
      RUBY
    end
  end
end
