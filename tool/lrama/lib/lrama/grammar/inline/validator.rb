# rbs_inline: enabled
# frozen_string_literal: true

require "set"
require_relative "validator/recursive_inline_error"
require_relative "validator/start_symbol_inline_error"

module Lrama
  class Grammar
    class Inline
      # Validates inline rules according to Menhir specification.
      # Detects:
      # - Direct recursion (inline rule references itself)
      # - Mutual recursion (inline rules reference each other in a cycle)
      # - Start symbol declared as inline
      class Validator
        # @rbs (Lrama::Grammar::Parameterized::Resolver parameterized_resolver, Lexer::Token::Base? start_nterm) -> void
        def initialize(parameterized_resolver, start_nterm = nil)
          @parameterized_resolver = parameterized_resolver
          @start_nterm = start_nterm
        end

        # @rbs (?no_inline: bool) -> void
        def validate!(no_inline: false)
          inline_rules = @parameterized_resolver.rules.select(&:inline?)
          validate_no_start_symbol_inline(inline_rules)
          return if no_inline

          visiting = [] #: Array[Parameterized::Rule]
          used_parameters = {} #: Hash[Parameterized::Rule, Set[String]]
          inline_rules.each { |rule| check_recursion(rule, visiting, used_parameters) }
        end

        private

        # @rbs (Array[Lrama::Grammar::Parameterized::Rule] inline_rules) -> void
        def validate_no_start_symbol_inline(inline_rules)
          return unless @start_nterm

          start_symbol_name = @start_nterm.s_value
          if inline_rules.any? { |rule| rule.name == start_symbol_name && rule.parameters.empty? }
            message = "Start symbol '#{start_symbol_name}' cannot be declared as inline."
            raise StartSymbolInlineError, @start_nterm.location.generate_error_message(message)
          end
        end

        # @rbs (Parameterized::Rule rule, Array[Parameterized::Rule] visiting, Hash[Parameterized::Rule, Set[String]] used_parameters) -> Set[String]
        def check_recursion(rule, visiting, used_parameters)
          return used_parameters.fetch(rule) if used_parameters.key?(rule)

          visiting << rule
          parameters = Set.new #: Set[String]
          rule.rhs.each do |rhs|
            rhs.symbols.each { |symbol| parameters.merge(check_symbol(symbol, visiting, used_parameters)) }
          end
          visiting.pop
          used_parameters[rule] = parameters
        end

        # @rbs (Node::RuleRhs::value symbol, Array[Parameterized::Rule] visiting, Hash[Parameterized::Rule, Set[String]] used_parameters) -> Array[String]
        def check_symbol(symbol, visiting, used_parameters)
          caller = visiting.fetch(-1)
          if symbol.is_a?(Node::RuleRhs::Symbol) && caller.parameters.any? { |parameter| parameter.s_value == symbol.name }
            return [symbol.name]
          end

          referenced_rule = @parameterized_resolver.find_inline(symbol)
          return [] unless referenced_rule

          if visiting.include?(referenced_rule)
            path = visiting.map(&:name) + [referenced_rule.name]
            message = "Recursive inline definition detected: #{path.join(' -> ')}."
            raise RecursiveInlineError, symbol.location.generate_error_message(message)
          end

          parameters = check_recursion(referenced_rule, visiting, used_parameters)
          return [] unless symbol.is_a?(Node::RuleRhs::InstantiateRule)

          # An argument inherits its caller's scope and is expanded only if the callee substitutes it.
          referenced_rule.parameters.each_with_index.flat_map do |parameter, index|
            next [] unless parameters.include?(parameter.s_value)

            check_symbol(symbol.args.fetch(index), visiting, used_parameters)
          end
        end
      end
    end
  end
end
