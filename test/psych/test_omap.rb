# frozen_string_literal: true
require_relative 'helper'

module Psych
  class TestOmap < TestCase
    def test_parse_as_map
      o = Psych.unsafe_load "--- !!omap\na: 1\nb: 2"
      assert_kind_of Psych::Omap, o
      assert_equal 1, o['a']
      assert_equal 2, o['b']
    end

    def test_self_referential
      map = Psych::Omap.new
      map['foo'] = 'bar'
      map['self'] = map
      assert_equal(map, Psych.unsafe_load(Psych.dump(map)))
    end

    def test_keys
      map = Psych::Omap.new
      map['foo'] = 'bar'
      assert_equal 'bar', map['foo']
    end

    def test_order
      map = Psych::Omap.new
      map['a'] = 'b'
      map['b'] = 'c'
      assert_equal [%w{a b}, %w{b c}], map.to_a
    end

    def test_square
      list = [["a", "b"], ["b", "c"]]
      map = Psych::Omap[*list.flatten]
      assert_equal list, map.to_a
      assert_equal 'b', map['a']
      assert_equal 'c', map['b']
    end

    def test_dump
      omit 'libfyaml emits the verbose tag !<tag:yaml.org,2002:omap>' if libfyaml?
      map = Psych::Omap['a', 'b', 'c', 'd']
      yaml = Psych.dump(map)
      assert_match('!omap', yaml)
      assert_match('- a: b', yaml)
      assert_match('- c: d', yaml)
    end

    def test_round_trip
      list = [["a", "b"], ["b", "c"]]
      map = Psych::Omap[*list.flatten]
      assert_cycle(map)
    end

    def test_load
      list = [["a", "b"], ["c", "d"]]
      map = Psych.load(<<-eoyml, permitted_classes: [Psych::Omap])
--- !omap
- a: b
- c: d
      eoyml
      assert_equal list, map.to_a
    end

    # NOTE: This test will not work with Syck
    def test_load_shorthand
      list = [["a", "b"], ["c", "d"]]
      map = Psych.load(<<-eoyml, permitted_classes: [Psych::Omap])
--- !!omap
- a: b
- c: d
      eoyml
      assert_equal list, map.to_a
    end

    def test_load_flow_pairs
      map = Psych.load("--- !!omap [[a, b], [c, d]]", permitted_classes: [Psych::Omap])
      assert_equal [%w{a b}, %w{c d}], map.to_a
    end

    def test_sequence_requires_permitted_class
      yaml = "--- !!omap\n- a: b\n"
      assert_raise(Psych::DisallowedClass) { Psych.safe_load(yaml) }
      assert_raise(Psych::DisallowedClass) { Psych.load(yaml) }
      assert_kind_of Psych::Omap, Psych.safe_load(yaml, permitted_classes: [Psych::Omap])
      assert_kind_of Psych::Omap, Psych.unsafe_load(yaml)
    end

    def test_entry_must_be_a_single_pair
      [
        "--- !!omap [a]",
        "--- !!omap [[]]",
        "--- !!omap [[a]]",
        "--- !!omap [[a, b, c]]",
        "--- !!omap\n- {a: b, c: d}\n",
      ].each do |yaml|
        assert_raise(TypeError) { Psych.unsafe_load(yaml) }
        assert_raise(TypeError) { Psych.safe_load(yaml, permitted_classes: [Psych::Omap]) }
      end
    end

    def test_nested_single_element_entries_are_not_expanded
      depth = 64
      yaml = "--- " + ("!!omap [[" * depth) + "a" + ("]]" * depth) + "\n"
      assert_raise(TypeError) { Psych.safe_load(yaml, permitted_classes: [Psych::Omap]) }
      assert_raise(TypeError) { Psych.unsafe_load(yaml) }
    end
  end
end
