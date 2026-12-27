# rbs_inline: enabled
# frozen_string_literal: true

require_relative "../preprocessed_grammar_header"

module Lrama
  module Automaton
    class Normalizer
      # @rbs (Grammar grammar) -> void
      def initialize(grammar)
        source = grammar.nodes&.first&.location&.grammar_file&.text
        @symbol_names = PreprocessedGrammarHeader.original_names(source || "")
        @midrule_keys = {} #: Hash[Integer, String]
        @rule_keys = {} #: Hash[Integer, String]
        @duplicate_suffixes = {} #: Hash[Integer, String]
        rules = Hash.new(0) #: Hash[String, Integer]

        index_midrule_keys(grammar.rules)
        grammar.rules.sort_by(&:id).each do |rule|
          rhs = rule.empty_rule? ? "ε" : rule.rhs.map { |sym| symbol_key(sym) }.join(" ")
          base = "#{symbol_key(rule.lhs)}: #{rhs}"
          rules[base] += 1
          @duplicate_suffixes[rule.id] = "##{rules[base]}" if rules[base] > 1
          @rule_keys[rule.id] = "#{base}#{@duplicate_suffixes[rule.id]}"
        end
      end

      # @rbs (Grammar::Symbol symbol) -> String
      def symbol_key(symbol)
        @midrule_keys[symbol.number] || @symbol_names.fetch(symbol.name, symbol.name)
      end

      # @rbs (Grammar::Rule rule) -> String
      def rule_key(rule)
        @rule_keys.fetch(rule.id)
      end

      # @rbs (State::Item item) -> String
      def item_key(item)
        dotted = if item.empty_rule?
          "ε •"
        else
          item.rhs.map { |sym| symbol_key(sym) }.insert(item.position, "•").join(" ")
        end
        "#{symbol_key(item.lhs)}: #{dotted}#{@duplicate_suffixes[item.rule_id]}"
      end

      private

      # @rbs (Array[Grammar::Rule] rules) -> void
      def index_midrule_keys(rules)
        midrules = rules.select { |rule| rule.lhs.midrule? }
        by_prefix = midrules.group_by do |rule|
          parent = rule.original_rule
          prefix = parent.rhs.take(rule.position_in_original_rule_rhs).map { |sym| unnumbered_name(sym) }
          "#{unnumbered_name(rule.lhs)}{#{["#{symbol_key(parent.lhs)}:", *prefix].join(' ')}}"
        end
        by_prefix.each do |key, group|
          if group.size > 1
            group.sort_by! do |rule|
              suffix = rule.original_rule.rhs.drop(rule.position_in_original_rule_rhs + 1)
              [suffix.map { |sym| unnumbered_name(sym) }, rule.id]
            end
          end
          group.each_with_index do |rule, i|
            @midrule_keys[rule.lhs.number] = i.zero? ? key : "#{key}##{i + 1}"
          end
        end
      end

      # The marker's position in the parent production identifies the action.
      # @rbs (Grammar::Symbol symbol) -> String
      def unnumbered_name(symbol)
        return symbol.name.delete("0-9") if symbol.midrule?

        key = symbol_key(symbol)
        key[/\A(\$?@)\{/, 1] || key
      end
    end
  end
end
