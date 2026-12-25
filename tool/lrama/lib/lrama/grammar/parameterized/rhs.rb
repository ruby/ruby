# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Grammar
    class Parameterized
      class Rhs
        attr_accessor :location #: Lexer::Location?
        attr_accessor :explicit_empty #: bool
        attr_reader :rhs #: Array[Node::RuleRhs::value | Node::RuleRhs::Action]
        attr_accessor :action #: Node::RuleRhs::Action?
        attr_accessor :precedence_sym #: Grammar::Symbol?

        # @rbs () -> void
        def initialize
          @rhs = []
          @action = nil
          @precedence_sym = nil
          @explicit_empty = false
        end

        # @rbs () -> Array[Node::RuleRhs::value]
        def symbols
          rhs.map { |node| node unless node.is_a?(Node::RuleRhs::Action) }.compact
        end

        # @rbs (Grammar::Binding bindings, Node::RuleRhs::Action action) -> Node::RuleRhs::Action
        def resolve_action(bindings, action)
          resolved_code = Lexer::Token::UserCode.new(s_value: action.code.s_value, location: action.code.location)
          var_to_arg = {} #: Hash[String, String]
          symbols.each do |sym|
            resolved_sym = bindings.resolve_symbol(sym)
            if resolved_sym != sym
              var_to_arg[sym.name] = resolved_sym.name
            end
          end

          var_to_arg.each do |var, arg|
            resolved_code.references.each do |ref|
              if ref.name == var
                ref.name = arg
              end
            end
          end

          Node::RuleRhs::Action.new(
            code: resolved_code,
            alias_name: action.alias_name,
            tag: action.tag,
            location: action.location
          )
        end
      end
    end
  end
end
