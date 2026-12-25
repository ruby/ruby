# rbs_inline: enabled
# frozen_string_literal: true

# TODO: Validate position is not over rule rhs

module Lrama
  class State
    class Item < Struct.new(:rule, :position, keyword_init: true)
      # @rbs!
      #   attr_accessor rule: Grammar::Rule
      #   attr_accessor position: Integer
      #
      #   def initialize: (?rule: Grammar::Rule, ?position: Integer) -> void
      #
      #   @uid: Integer?
      #   @next_num: Integer?
      #   @rest_nullable: bool?

      # Sequential number of the item in the grammar. It is assigned only to
      # the canonical items which States creates with `Item.chain`.
      attr_reader :uid #: Integer?

      # Creates the items of all positions of a rule at once and links them, so
      # that `new_by_next_position` returns the same objects for every state.
      # `uid` is the number of the item at position 0.
      #
      # @rbs (Grammar::Rule rule, Integer uid) -> Item
      def self.chain(rule, uid)
        rhs = rule.rhs
        first = item = allocate
        item.rule = rule
        item.position = 0
        item.setup_chained(uid, rhs[0])
        position = 1
        size = rhs.size
        while position <= size
          following = allocate
          following.rule = rule
          following.position = position
          following.setup_chained(uid + position, rhs[position])
          item.link(following)
          item = following
          position += 1
        end
        first
      end

      # @rbs (Integer uid, Grammar::Symbol? next_sym) -> void
      def setup_chained(uid, next_sym)
        @uid = uid
        @next_num = next_sym ? next_sym.number : -1
      end

      # @rbs () -> Integer
      def lhs_num
        @lhs_num ||= rule.lhs.number
      end

      # @rbs (Item following) -> void
      def link(following)
        @next_item = following
      end

      # Plain methods instead of Forwardable: def_delegators allocates an
      # argument array on every call, and these are called millions of times.
      #
      # @rbs () -> Grammar::Symbol
      def lhs
        rule.lhs
      end

      # @rbs () -> Array[Grammar::Symbol]
      def rhs
        rule.rhs
      end

      # Optimization for States#setup_state
      #
      # @rbs () -> Integer
      def hash
        @hash ||= [rule_id, position].hash
      end

      # @rbs () -> Integer
      def rule_id
        rule.id
      end

      # @rbs () -> bool
      def empty_rule?
        rule.empty_rule?
      end

      # @rbs () -> Integer
      def number_of_rest_symbols
        @number_of_rest_symbols ||= rhs.count - position
      end

      # @rbs () -> Grammar::Symbol
      def next_sym
        rhs[position]
      end

      # Number of the symbol after the dot, or -1 at the end of the rule.
      #
      # @rbs () -> Integer
      def next_num
        @next_num ||= begin
          sym = rule.rhs[position]
          sym ? sym.number : -1
        end
      end

      # Whether all symbols after the symbol next to the dot are nullable.
      #
      # @rbs () -> bool
      def rest_nullable?
        value = @rest_nullable
        if value.nil?
          rhs = rule.rhs
          i = position + 1
          size = rhs.size
          i += 1 while i < size && rhs[i].nullable
          value = @rest_nullable = i >= size
        end
        value
      end

      # @rbs () -> Grammar::Symbol
      def next_next_sym
        @next_next_sym ||= rhs[position + 1]
      end

      # @rbs () -> Grammar::Symbol
      def previous_sym
        rhs[position - 1]
      end

      # @rbs () -> bool
      def end_of_rule?
        rhs.count == position
      end

      # @rbs () -> bool
      def beginning_of_rule?
        position == 0
      end

      # @rbs () -> bool
      def start_item?
        rule.initial_rule? && beginning_of_rule?
      end

      # @rbs () -> State::Item
      def new_by_next_position
        @next_item ||= Item.new(rule: rule, position: position + 1)
      end

      # @rbs () -> Array[Grammar::Symbol]
      def symbols_before_dot # steep:ignore
        rhs[0...position]
      end

      # @rbs () -> Array[Grammar::Symbol]
      def symbols_after_dot # steep:ignore
        rhs[position..-1]
      end

      # @rbs () -> ::String
      def to_s
        "#{lhs.name}: #{display_name}"
      end

      # @rbs () -> ::String
      def display_name
        r = rhs.map(&:display_name).insert(position, "•").join(" ")
        "#{r}  (rule #{rule_id})"
      end

      # Right after position
      #
      # @rbs () -> ::String
      def display_rest
        r = symbols_after_dot.map(&:display_name).join(" ")
        ". #{r}  (rule #{rule_id})"
      end

      # @rbs (State::Item other_item) -> bool
      def predecessor_item_of?(other_item)
        rule == other_item.rule && position == other_item.position - 1
      end
    end
  end
end
