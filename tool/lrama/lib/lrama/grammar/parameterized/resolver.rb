# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Grammar
    class Parameterized
      class Resolver
        attr_reader :inline_counter #: Counter
        attr_accessor :locations #: bool
        attr_accessor :union_defined #: bool
        attr_accessor :inline_tags #: Hash[String, Lexer::Token::Tag?]
        attr_reader :inline_midrules #: Hash[Lexer::Location, String]
        attr_reader :inline_stack_builders #: Hash[Inline::Action::StackAction, RuleBuilder]
        attr_reader :rules #: Array[Rule]
        attr_reader :instantiations #: Hash[String, Node::RuleRhs::InstantiateRule]
        attr_reader :reserved_names #: Set[String]

        # @rbs!
        #   @created_lhs: Hash[String, Grammar::Symbol::Id]
        #   @inline_rules: Hash[String, Hash[Integer, Rule]]?

        # @rbs () -> void
        def initialize
          @inline_counter = Counter.new(1)
          @locations = false
          @union_defined = false
          @inline_tags = {}
          @inline_midrules = {}
          @inline_stack_builders = {}
          @rules = []
          @instantiations = {}
          @reserved_names = Set.new
          @created_lhs = {}
        end

        # @rbs (Rule rule) -> Array[Rule]
        def add_rule(rule)
          @inline_rules = nil
          @rules << rule
        end

        # @rbs (Array[Rule] rules) -> Array[Rule]
        def rules=(rules)
          @inline_rules = nil
          @rules = rules
        end

        # @rbs (Node::RuleRhs::InstantiateRule instantiate_rule) -> Rule?
        def find_rule(instantiate_rule)
          select_rules(@rules, instantiate_rule).last
        end

        # @rbs (Node::RuleRhs::value node) -> Rule?
        def find_inline(node)
          index = @inline_rules ||= begin
            by_name = {} #: Hash[String, Hash[Integer, Rule]]
            @rules.each do |rule|
              next unless rule.inline?
              (by_name[rule.name] ||= {})[rule.required_parameters_count] = rule
            end
            by_name
          end
          arity = node.is_a?(Node::RuleRhs::InstantiateRule) ? node.args.length : 0
          index.dig(node.name, arity)
        end

        # @rbs (Node::RuleRhs::InstantiateRule node) -> Grammar::Symbol::Id?
        def created_lhs(node)
          @created_lhs[node.expression]
        end

        # @rbs (Node::RuleRhs::InstantiateRule node, String base) -> Grammar::Symbol::Id
        def create_lhs(node, base)
          name = base
          suffix = 2
          while @reserved_names.include?(name) || @instantiations.key?(name)
            name = "#{base}_#{suffix}"
            suffix += 1
          end
          @instantiations[name] = node
          @created_lhs[node.expression] = Grammar::Symbol::Id.new(name: name, kind: :ident)
        end

        # @rbs () -> Array[Rule]
        def redefined_rules
          @rules.select { |rule| @rules.count { |r| r.name == rule.name && r.required_parameters_count == rule.required_parameters_count } > 1 }
        end

        private

        # @rbs (Array[Rule] rules, Node::RuleRhs::InstantiateRule instantiate_rule) -> Array[Rule]
        def select_rules(rules, instantiate_rule)
          rules = reject_inline_rules(rules)
          rules = select_rules_by_name(rules, instantiate_rule.name)
          rules = rules.select { |rule| rule.required_parameters_count == instantiate_rule.args.count }
          if rules.empty?
            raise "Invalid number of arguments. `#{instantiate_rule.name}`"
          else
            rules
          end
        end

        # @rbs (Array[Rule] rules) -> Array[Rule]
        def reject_inline_rules(rules)
          rules.reject(&:inline?)
        end

        # @rbs (Array[Rule] rules, String rule_name) -> Array[Rule]
        def select_rules_by_name(rules, rule_name)
          rules = rules.select { |rule| rule.name == rule_name }
          if rules.empty?
            raise "Parameterized rule does not exist. `#{rule_name}`"
          else
            rules
          end
        end
      end
    end
  end
end
