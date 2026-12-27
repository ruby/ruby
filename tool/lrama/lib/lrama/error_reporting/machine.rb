# rbs_inline: enabled
# frozen_string_literal: true

require_relative "grammar_view"
require_relative "automaton"
require_relative "dfa"
require_relative "machine/pattern"

module Lrama
  module ErrorReporting
    class Machine
      attr_reader :shifted_lengths #: Array[Hash[Integer, Integer]]?
      attr_reader :patterns #: Array[Array[Array[Pattern]]]

      # @rbs (GrammarView view, Syntax::Spec spec, String path, ?warnings: bool) -> void
      def initialize(view, spec, path, warnings: true)
        @warnings = warnings
        @view = view
        @all = [] #: Array[Pattern]
        @patterns = spec.rules.map do |rule|
          rule.clauses.map do |clause|
            # Only captures can expose which path won a shared action.
            captures = clause.patterns.any? { |pattern| pattern.expr.flatten.include?(:capture) }
            clause.patterns.map { |pattern| compile_pattern(pattern, path, captures) }
          end
        end
        if @all.all? { |pattern| pattern.captures.empty? }
          lengths = @all.map { |pattern| pattern.dfa.shifted_lengths }.compact
          @shifted_lengths = lengths if lengths.size == @all.size
        end
      end

      # @rbs (Pattern pattern, Array[Integer] stack, Integer lookahead) -> Array[Array[Integer]]?
      def match(pattern, stack, lookahead)
        run(pattern, stack, lookahead)&.[](1)
      end

      # @rbs (Array[Pattern] patterns, Array[Integer] stack, Integer lookahead) -> [Pattern, Array[Array[Integer]]]?
      def match_clause(patterns, stack, lookahead)
        shortest = nil #: Integer?
        selected = nil #: [Pattern, Array[Array[Integer]]]?
        patterns.each do |pattern|
          match = run(pattern, stack, lookahead)
          next unless match
          length, captures = match
          next if shortest && shortest <= length
          shortest = length
          selected = [pattern, captures]
          break if length.zero?
        end
        selected
      end

      # @rbs () -> String
      def render_c
        require_relative "codegen/tables"
        Codegen::Tables.new(@all, @view, @shifted_lengths).render
      end

      private

      # @rbs (Syntax::Pattern pattern, String path, bool captures) -> Pattern
      def compile_pattern(pattern, path, captures)
        graph = Automaton.new(@view)
        entry = graph.compile(pattern.expr)
        graph.warnings.uniq.each { |message| warn "#{path}:#{pattern.line}: warning: #{message}" } if @warnings
        lookahead = pattern.lookahead.flat_map do |kind, spelling|
          kind == :first ? @view.first(spelling) : [@view.terminal_number(spelling)]
        end
        tokens = lookahead.uniq unless pattern.lookahead.empty?
        choices = alternatives(pattern.expr) if graph.ordered && captures
        compiled = Pattern.new(@all.size, pattern.line, tokens, graph.captures,
                               graph.capture_symbols, bindings(pattern.expr), nil,
                               Dfa.new(graph, entry, @view))
        if choices && choices.size > 1
          compiled.variants = choices.map { |expr| compile_variant(compiled, graph, expr) }
        else
          @all << compiled
        end
        compiled
      rescue Error => e
        raise Error, "#{path}:#{pattern.line}: #{e.message}"
      end

      # @rbs (Pattern compiled, Automaton graph, Syntax::Parser::expression expr) -> Pattern
      def compile_variant(compiled, graph, expr)
        branch = Automaton.new(@view, [], graph.captures.dup, graph.capture_symbols.dup)
        start = branch.compile(expr)
        variant = compiled.dup
        variant.id = @all.size
        variant.dfa = Dfa.new(branch, start, @view)
        @all << variant
        variant
      end

      # @rbs (Pattern pattern, Array[Integer] stack, Integer lookahead) -> [Integer, Array[Array[Integer]]]?
      def run(pattern, stack, lookahead)
        return nil if pattern.lookahead && !pattern.lookahead.include?(lookahead)
        variants = pattern.variants
        return pattern.dfa.match(stack, pattern.captures.size) unless variants
        variants.map { |p| p.dfa.match(stack, p.captures.size) }.compact.min_by(&:first)
      end

      # An ordered repetition chooses its preferred length within one path.
      # Independent alternatives still compete on total length, including
      # when one of them contains a longest operator and another does not.
      # @rbs (Syntax::Parser::expression expr, ?bool ordered_sibling, ?fixed_suffix: bool) -> Array[Syntax::Parser::expression]
      def alternatives(expr, ordered_sibling = false, fixed_suffix: true)
        kind, a, b = expr #: Array[untyped]
        return [expr] unless ordered_sibling || greedy?(expr)
        case kind
        when :alt
          # Sharing is safe only when both ends of the choice are fixed relative to the stack top.
          return [expr] if fixed_suffix && fixed_width(expr)
          alternatives(a, ordered_sibling, fixed_suffix: fixed_suffix) |
            alternatives(b, ordered_sibling, fixed_suffix: fixed_suffix)
        when :seq
          left = alternatives(a, ordered_sibling || greedy?(b), fixed_suffix: fixed_suffix && !fixed_width(b).nil?)
          right = alternatives(b, ordered_sibling || greedy?(a), fixed_suffix: fixed_suffix)
          # Deduplicate as we go, before allocating the full product.
          paths = {} #: Hash[Syntax::Parser::expression, bool]
          left.each do |x|
            states = reachable_states(x)
            next if states&.empty?
            right.each do |y|
              next if reachable_states(y, states)&.empty?
              if x.first == :empty
                paths[y] = true
              elsif y.first == :empty
                paths[x] = true
              else
                paths[[:seq, x, y]] = true
              end
            end
          end
          paths.keys
        when :optional
          empty = [:empty] #: Syntax::Parser::expression
          [empty] | alternatives(a, ordered_sibling, fixed_suffix: fixed_suffix)
        else [expr]
        end
      end

      # @rbs (Syntax::Parser::expression expr) -> Integer?
      def fixed_width(expr)
        kind, a, b = expr #: Array[untyped]
        case kind
        when :symbol, :any then 1
        when :empty, :filter then 0
        when :capture then fixed_width(b)
        when :seq, :alt
          left = fixed_width(a)
          right = fixed_width(b)
          return unless left && right
          return left + right if kind == :seq
          left if left == right
        end
      end

      # Follow each run of named frames from bottom to top. A wildcard or
      # repetition breaks the run (nil), while an empty set rules out the path.
      # @rbs (Syntax::Parser::expression expr, ?Array[Integer]? states) -> Array[Integer]?
      def reachable_states(expr, states = nil)
        kind, a, b = expr #: Array[untyped]
        case kind
        when :symbol then @view.follow_symbol(states, @view.symbol_number(a))
        when :capture then reachable_states(b, states)
        when :empty, :filter then states
        when :seq
          middle = reachable_states(a, states)
          return middle if middle&.empty?
          reachable_states(b, middle)
        end
      end

      # @rbs (Syntax::Parser::expression expr) -> bool
      def greedy?(expr)
        nodes = expr.flatten
        nodes.include?(:longest_star) || nodes.include?(:longest_reduce)
      end

      # @rbs (Syntax::Parser::expression expr) -> Array[String]
      def bindings(expr)
        kind, a, b = expr #: Array[untyped]
        case kind
        when :capture then [a]
        when :seq then bindings(a) | bindings(b)
        when :alt then bindings(a) & bindings(b)
        else []
        end
      end
    end
  end
end
