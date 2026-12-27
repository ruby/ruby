# rbs_inline: enabled
# frozen_string_literal: true

require "json"

module Lrama
  class Interpreter
    class Formatter
      # @rbs (format: String, show_cst: bool) -> void
      def initialize(format:, show_cst:)
        @format = format
        @show_cst = show_cst
      end

      # @rbs (Result result, Integer line) -> String
      def render(result, line)
        tree = result.cst if @show_cst
        return render_json(result, line, tree) if @format == "json"
        return render_rejection(result) if result.outcome == :reject
        return "ACCEPT\n#{text_tree(tree)}" if tree

        result.outcome.to_s.upcase
      end

      # @rbs (Event::t event) -> String?
      def trace(event)
        case event
        when Event::Shift
          "state #{event.from_state}: shift #{event.token.display_name} -> #{event.to_state}"
        when Event::Reduce
          rule = event.rule
          rhs = rule.rhs.empty? ? "%empty" : rule.rhs.map(&:display_name).join(" ")
          "state #{event.from_state}: reduce #{rule.lhs.display_name}: #{rhs} -> goto #{event.goto_state}"
        end
      end

      private

      # @rbs (Result result, Integer line, CST::Node? tree) -> String
      def render_json(result, line, tree)
        response = { line: line, outcome: result.outcome } #: Hash[Symbol, untyped]
        response[:cst] = json_tree(tree) if tree
        if result.outcome == :reject
          response[:position] = result.position
          response[:lookahead] = result.lookahead&.display_name
          response[:stack] = result.stack
          response[:expected] = result.expected.map(&:display_name)
        end
        JSON.generate(response, max_nesting: false)
      end

      # @rbs (Result result) -> String
      def render_rejection(result)
        description = "REJECT at token #{result.position}"
        description += ": unexpected #{result.lookahead.display_name}" if result.lookahead
        <<~MESSAGE.chomp
          #{description}
            stack: #{result.stack.join(" ")}
            expected: #{result.expected.map(&:display_name).join(" ")}
        MESSAGE
      end

      # @rbs (CST::Node tree) -> String
      def text_tree(tree)
        text = +""
        pending = [tree] #: Array[CST::element | String]
        until pending.empty?
          part = pending.pop
          case part
          when String then text << part
          when CST::Leaf then text << part.symbol.display_name
          when CST::Node
            text << "[#{part.symbol.display_name}:"
            pending << "]"
            part.children.reverse_each { |child| pending << child << " " }
          end
        end
        text
      end

      # @rbs (CST::Node tree) -> Hash[Symbol, untyped]
      def json_tree(tree)
        root = {} #: Hash[Symbol, untyped]
        pending = [[tree, root]] #: Array[[CST::element, Hash[Symbol, untyped]]]
        until pending.empty?
          node, object = pending.fetch(-1)
          pending.pop
          object[:symbol] = node.symbol.display_name
          case node
          when CST::Node
            object[:children] = node.children.map do |child|
              child_object = {} #: Hash[Symbol, untyped]
              pending << [child, child_object]
              child_object
            end
          when CST::Leaf
            object[:position] = node.position
          end
        end
        root
      end
    end
  end
end
