# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Grammar
    class Inline
      class Action
        class ExpandedAction < Node::RuleRhs::Action
          attr_reader :prefixes #: Array[prefix]
          attr_reader :body #: String
          attr_reader :initial_value #: String?
          attr_reader :default_location #: Lexer::Token::UserCode?

          # @rbs (Array[prefix] prefixes, String body, Node::RuleRhs::Action origin, String? initial_value, Lexer::Token::UserCode? default_location) -> void
          def initialize(prefixes, body, origin, initial_value, default_location)
            @prefixes = prefixes
            @body = body
            @initial_value = initial_value
            @default_location = default_location
            text = prefixes.map { |_last, code| code.s_value }.join
            text << " yyval = #{initial_value}; " if initial_value
            text << default_location.s_value if default_location
            text << body
            code = Lexer::Token::UserCode.new(s_value: text, location: origin.code.location)
            super(code: code, alias_name: origin.alias_name, tag: origin.tag, location: origin.location)
          end
        end
      end
    end
  end
end
