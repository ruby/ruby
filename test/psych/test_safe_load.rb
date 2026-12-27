# frozen_string_literal: true
require 'psych/helper'

module Psych
  class TestSafeLoad < TestCase
    def setup
      @orig_verbose, $VERBOSE = $VERBOSE, nil
    end

    def teardown
      $VERBOSE = @orig_verbose
    end

    class Foo; end

    [1, 2.2, {}, [], "foo"].each do |obj|
      define_method(:"test_basic_#{obj.class}") do
        assert_safe_cycle obj
      end
    end

    def test_raises_when_alias_found_if_alias_parsing_not_enabled
      yaml_with_aliases = <<~YAML
        ---
        a: &ABC
          k1: v1
          k2: v2
        b: *ABC
      YAML

      assert_raise(Psych::AliasesNotEnabled) do
        Psych.safe_load(yaml_with_aliases)
      end
    end

    def test_aliases_are_parsed_when_alias_parsing_is_enabled
      yaml_with_aliases = <<~YAML
        ---
        a: &ABC
          k1: v1
          k2: v2
        b: *ABC
      YAML

      result = Psych.safe_load(yaml_with_aliases, aliases: true)
      assert_same result.fetch("a"), result.fetch("b")
    end

    def test_permitted_symbol
      yml = Psych.dump :foo
      assert_raise(Psych::DisallowedClass) do
        Psych.safe_load yml
      end
      assert_equal(
        :foo,
        Psych.safe_load(
          yml,
          permitted_classes: [Symbol],
          permitted_symbols: [:foo]
        )
      )
    end

    def test_symbol
      assert_raise(Psych::DisallowedClass) do
        assert_safe_cycle :foo
      end
      assert_raise(Psych::DisallowedClass) do
        Psych.safe_load '--- !ruby/symbol foo', permitted_classes: []
      end

      assert_safe_cycle :foo, permitted_classes: [Symbol]
      assert_safe_cycle :foo, permitted_classes: %w{ Symbol }
      assert_equal :foo, Psych.safe_load('--- !ruby/symbol foo', permitted_classes: [Symbol])
    end

    def test_encoding
      yaml = "--- !ruby/encoding UTF-8\n"
      assert_raise(Psych::DisallowedClass) do
        Psych.safe_load yaml
      end
      assert_raise(Psych::DisallowedClass) do
        Psych.safe_load yaml, permitted_classes: []
      end

      assert_equal Encoding::UTF_8, Psych.safe_load(yaml, permitted_classes: [Encoding])
      assert_equal Encoding::UTF_8, Psych.safe_load(yaml, permitted_classes: %w{ Encoding })
    end

    def test_foo
      assert_raise(Psych::DisallowedClass) do
        Psych.safe_load '--- !ruby/object:Foo {}', permitted_classes: [Foo]
      end

      assert_raise(Psych::DisallowedClass) do
        assert_safe_cycle Foo.new
      end
      assert_kind_of(Foo, Psych.safe_load(Psych.dump(Foo.new), permitted_classes: [Foo]))
    end

    X = Struct.new(:x)
    def test_struct_depends_on_sym
      assert_safe_cycle(X.new, permitted_classes: [X, Symbol])
      assert_raise(Psych::DisallowedClass) do
        cycle X.new, permitted_classes: [X]
      end
    end

    def test_anon_struct
      assert Psych.safe_load(<<-eoyml, permitted_classes: [Struct, Symbol])
--- !ruby/struct
  foo: bar
                      eoyml

      assert_raise(Psych::DisallowedClass) do
        Psych.safe_load(<<-eoyml, permitted_classes: [Struct])
--- !ruby/struct
  foo: bar
                      eoyml
      end

      assert_raise(Psych::DisallowedClass) do
        Psych.safe_load(<<-eoyml, permitted_classes: [Symbol])
--- !ruby/struct
  foo: bar
                      eoyml
      end
    end

    D = Data.define(:d) unless RUBY_VERSION < "3.2"

    def test_data_depends_on_sym
      omit "Data requires ruby >= 3.2" if RUBY_VERSION < "3.2"
      assert_safe_cycle(D.new(nil), permitted_classes: [D, Symbol])
      assert_raise(Psych::DisallowedClass) do
        cycle D.new(nil), permitted_classes: [D]
      end
    end

    def test_anon_data
      omit "Data requires ruby >= 3.2" if RUBY_VERSION < "3.2"
      assert Psych.safe_load(<<-eoyml, permitted_classes: [Data, Symbol])
--- !ruby/data
  foo: bar
      eoyml

      assert_raise(Psych::DisallowedClass) do
        Psych.safe_load(<<-eoyml, permitted_classes: [Data])
--- !ruby/data
  foo: bar
        eoyml
      end

      assert_raise(Psych::DisallowedClass) do
        Psych.safe_load(<<-eoyml, permitted_classes: [Symbol])
--- !ruby/data
  foo: bar
        eoyml
      end
    end

    def test_safe_load_default_fallback
      assert_nil Psych.safe_load("")
    end

    def test_safe_load
      assert_equal %w[a b], Psych.safe_load("- a\n- b")
    end

    def test_safe_load_raises_on_bad_input
      assert_raise(Psych::SyntaxError) { Psych.safe_load("--- `") }
    end

    class Marshalable
      attr_reader :data

      def marshal_load data
        @data = data
      end
    end

    def test_marshalable_tag_is_refused
      yaml = "--- !ruby/marshalable:#{Marshalable}\n1: true\n"

      assert_raise(Psych::DisallowedClass) { Psych.safe_load(yaml) }
      assert_raise(Psych::DisallowedMarshalable) { Psych.safe_load(yaml, permitted_classes: [Marshalable]) }
      assert_raise(Psych::DisallowedMarshalable) { Psych.load(yaml, permitted_classes: [Marshalable]) }
      assert_equal [1, true], Psych.unsafe_load(yaml).data
    end

    def test_no_ivars_on_hash
      yaml = "--- !ruby/hash-with-ivars\nelements: {a: 1}\nivars: {\"@x\": 1}\n"
      assert_raise(Psych::DisallowedInstanceVariables) { Psych.safe_load(yaml) }
      assert_equal 1, Psych.safe_load(yaml, permitted_classes: [Hash]).instance_variable_get(:@x)
    end

    def test_no_ivars_on_string
      yaml = "--- !str\nstr: foo\n\"@x\": 1\n"
      assert_raise(Psych::DisallowedInstanceVariables) { Psych.safe_load(yaml) }
      assert_equal 1, Psych.safe_load(yaml, permitted_classes: [String]).instance_variable_get(:@x)
    end

    def test_no_ivars_on_class_named_by_str_value
      klass = Class.new
      Psych.const_set(:SafeLoadIvarProbe, klass)
      yaml = "--- !str\nstr: !ruby/class Psych::SafeLoadIvarProbe\nx: 1\n"

      assert_raise(TypeError) { Psych.safe_load(yaml, permitted_classes: [klass]) }
      assert_raise(TypeError) { Psych.unsafe_load(yaml) }
      assert_empty klass.instance_variables
    ensure
      Psych.send(:remove_const, :SafeLoadIvarProbe) if Psych.const_defined?(:SafeLoadIvarProbe, false)
    end

    def test_str_value_must_be_a_string
      assert_raise(TypeError) { Psych.unsafe_load("--- !str\nstr: [a]\n") }
      assert_raise(TypeError) { Psych.unsafe_load("--- !str\nstr: 1\n") }
      assert_equal "1", Psych.unsafe_load("--- !str\nstr: '1'\n")
    end

    def test_str_without_str_key
      name = "@psych_test_str_without_str_key"
      assert_raise(TypeError) { Psych.safe_load("--- !str\n\"#{name}\": 1\n") }
      assert_not_include Symbol.all_symbols.map(&:to_s), name
    end

    def test_data_with_ivars_without_members
      omit "Data requires ruby >= 3.2" if RUBY_VERSION < "3.2"
      name = "@psych_test_data_with_ivars_without_members"
      yaml = "--- !ruby/data-with-ivars\nivars: {\"#{name}\": 1}\n"
      assert_raise(Psych::DisallowedClass) { Psych.safe_load(yaml) }
      assert_not_include Symbol.all_symbols.map(&:to_s), name
      assert_equal 1, Psych.unsafe_load(yaml).instance_variable_get(name)
    end

    def test_ivars_on_permitted_array
      yaml = "--- !ruby/array:Array\ninternal: [1]\nivars: {\"@x\": 1}\n"
      assert_raise(Psych::DisallowedClass) { Psych.safe_load(yaml) }
      assert_equal 1, Psych.safe_load(yaml, permitted_classes: [Array]).instance_variable_get(:@x)
    end

    def test_ivars_allowed_on_permitted_subclass
      klass = Class.new(String)
      Psych.const_set(:SafeLoadStringSubclass, klass)
      yaml = "--- !ruby/string:Psych::SafeLoadStringSubclass\nstr: foo\nx: 1\n"
      str = Psych.safe_load(yaml, permitted_classes: [klass])
      assert_equal "foo", str
      assert_equal 1, str.instance_variable_get(:@x)
    ensure
      Psych.send(:remove_const, :SafeLoadStringSubclass) if Psych.const_defined?(:SafeLoadStringSubclass, false)
    end

    private

    def cycle object, permitted_classes: []
      Psych.safe_load(Psych.dump(object), permitted_classes: permitted_classes)
    end

    def assert_safe_cycle object, permitted_classes: []
      other = cycle object, permitted_classes: permitted_classes
      assert_equal object, other
    end
  end
end
