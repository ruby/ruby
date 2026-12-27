# rbs_inline: enabled
# frozen_string_literal: true

require_relative "simulator"
require_relative "reachability/incomplete"
require_relative "reachability/word"

module Lrama
  module ErrorReporting
    # Paths back to START represent reachable LR stacks. Goto nodes keep their
    # pending lookaheads together until the parser chooses different actions.
    # A link carries the shortest terminal sequence deriving its stack frame.
    class Reachability
      # @rbs!
      #   type node = [Integer, Integer]
      #   type cursor = [Integer, Integer, Integer]
      #   type outcome = Integer | cursor
      #   type search_state = [node, outcome, Array[Integer]]
      #   type parents = Hash[search_state, Array[[search_state, Word, Integer]]]
      #   type witness = [search_state, Integer, Array[Integer], Word, Integer]

      EMPTY_WORD = Word.new(nil) #: Word
      FRESH = -1
      NO_ERROR = -3
      # A read lookahead is represented by the token mask on the edge.
      READ = 0
      START = [0, FRESH].freeze #: node
      BEFORE_READ = [Simulator::EMPTY, -1, 0].freeze #: cursor

      # @rbs (GrammarView view, Numeric timeout) -> void
      def initialize(view, timeout)
        @parser = view.simulator.parser
        @deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + timeout
        @tokens = (0...view.term_count).to_a - [view.terminal_number("YYerror")]
        @all = Bitmap.from_array(@tokens)
        @outcomes = {} #: Hash[[Integer, cursor], Hash[outcome, Integer]]
        @words = @tokens.map { |t| [t, Word.new(t)] }.to_h
        @actions = {} #: Hash[Integer, Hash[Integer, Integer]]
        @covered = {} #: Hash[node, Hash[Integer, Hash[Integer, Integer]]]
        @pops = {} #: Hash[node, Hash[cursor, Word]]
        @reductions = [] #: Array[[node, cursor, Word]]
        @queue = [] #: Array[[node, node, Word]]
        @links = {START => {}} #: Hash[node, Hash[node, Word]]
      end

      # @rbs () -> void
      def check_time
        raise Incomplete if Process.clock_gettime(Process::CLOCK_MONOTONIC) >= @deadline
      end

      # Saturate the graph with the parser's resolved shifts and reductions.
      # A reduction replaces exactly its RHS links while retaining their yield.
      # @rbs () -> void
      def build
        expand(START)
        until @queue.empty? && @reductions.empty?
          check_time
          if (reduction = @reductions.pop)
            node, cursor, suffix = reduction
            pop(node, cursor, suffix)
          else
            top, base, word = (@queue.shift or raise)
            link(top, base, word)
          end
        end
      end

      # @rbs (Array[Machine::Pattern] patterns) { (Integer, Integer, Array[Integer], Word) -> void } -> void
      def errors(patterns, &emit)
        @prefixes ||= shortest_prefixes
        tops = @links.keys.select { |node| node.last == FRESH }
        walk(tops, patterns, &emit)
      end

      private

      # @rbs (Integer state) -> Hash[Integer, Integer]
      def actions(state)
        @actions[state] ||= begin
          masks = Hash.new(0) #: Hash[Integer, Integer]
          @tokens.each do |token|
            action = @parser.action(state, token)
            masks[action] |= 1 << token
          end
          masks
        end
      end

      # @rbs (node top) -> void
      def expand(top)
        state, lookaheads = top
        actions(state).each do |action, mask|
          tokens = mask & lookaheads
          next if tokens.zero? || action.zero? || action == @parser.final
          if action > 0
            # Every shift destination has one accessing terminal.
            @queue << [[action, FRESH], top, @words.fetch(tokens.bit_length - 1)]
          else
            rule = @parser.rule(-action)
            @reductions << [top, [tokens, rule.lhs.number, rule.rhs.size], EMPTY_WORD]
          end
        end
      end

      # @rbs (node top, node base, Word word) -> void
      def link(top, base, word)
        edges = @links[top] ||= Hash.new
        previous = edges[base]
        return if previous && previous.length <= word.length
        expand(top) if edges.empty?
        edges[base] = word
        @pops[top]&.each do |cursor, suffix|
          @reductions << [base, cursor, word.append(suffix)]
        end
      end

      # Only propagate tokens for which this path improves the shortest word.
      # @rbs (Hash[Integer, Integer] lengths, Integer size, Integer tokens) -> Integer
      def improved_tokens(lengths, size, tokens)
        lengths.each do |length, seen|
          tokens &= ~seen if length <= size
          return 0 if tokens.zero?
        end
        lengths[size] = lengths.fetch(size, 0) | tokens
        tokens
      end

      # Save unfinished reductions so that each new link can resume them.
      # @rbs (node top, cursor reduction, Word suffix) -> void
      def pop(top, reduction, suffix)
        tokens, lhs, count = reduction
        if count.zero?
          by_lhs = @covered[top] ||= Hash.new
          lengths = by_lhs[lhs] ||= Hash.new
          tokens = improved_tokens(lengths, suffix.length, tokens)
          return if tokens.zero?
          @queue << [[@parser.goto(top.first, lhs), tokens], top, suffix]
          return
        end
        rest = [tokens, lhs, count - 1] #: cursor
        pending = @pops[top] ||= Hash.new
        previous = pending[rest]
        return if previous && previous.length <= suffix.length
        pending[rest] = suffix
        @links.fetch(top).each do |base, word|
          check_time
          @reductions << [base, rest, word.append(suffix)]
        end
      end

      # Once both the parser and all matchers have stopped, the remaining
      # frames cannot affect the diagnosis. Reuse their shortest derivation.
      # @rbs () -> Hash[node, Word]
      def shortest_prefixes
        prefixes = { START => EMPTY_WORD } #: Hash[node, Word]
        loop do
          changed = false
          @links.each do |top, edges|
            check_time
            edges.each do |base, word|
              prefix = prefixes[base]
              next unless prefix
              previous = prefixes[top]
              next if previous && previous.length <= prefix.length + word.length
              prefixes[top] = prefix.append(word)
              changed = true
            end
          end
          break unless changed
        end
        prefixes
      end

      # Read original stack frames top first. The product tracks the rule patterns and
      # reductions on the actual lookahead, which can expose a different error state.
      # @rbs (Array[node] tops, Array[Machine::Pattern] patterns) { (Integer, Integer, Array[Integer], Word) -> void } -> void
      def walk(tops, patterns, &emit)
        rows = Array.new(patterns.size, 0)
        queue = tops.map { |top| [top, BEFORE_READ, rows] } #: Array[search_state]
        parents = {} #: parents
        queue.each { |key| parents[key] = [] }
        results = [] #: Array[witness]
        queue.each do |key|
          check_time
          node, cursor, rows = key
          state = node.first
          unless rows.all?(&:negative?)
            rows = patterns.each_with_index.map do |pattern, i|
              row = rows.fetch(i)
              next row if row < 0
              destination, accepted = pattern.dfa.advance(row, state)
              accepted ? -2 : destination
            end
          end
          outcomes = cursor.is_a?(Integer) ? { cursor => @all } : steps(state, cursor)
          outcomes.each do |result, mask|
            if result.is_a?(Integer) && (node == START || rows.all?(&:negative?))
              results << [key, result, rows, @prefixes.fetch(node), mask]
            else
              @links.fetch(node).each do |base, word|
                next_key = [base, result, rows] #: search_state
                unless parents.key?(next_key)
                  parents[next_key] = []
                  queue << next_key
                end
                parents.fetch(next_key) << [key, word, mask]
              end
            end
          end
        end
        propagate(parents, results, patterns, &emit)
      end

      # Work back from each error to the last shifts that can reach it.
      # Each edge restricts which lookaheads can follow the path.
      # @rbs (parents parents, Array[witness] results, Array[Machine::Pattern] patterns) { (Integer, Integer, Array[Integer], Word) -> void } -> void
      def propagate(parents, results, patterns)
        best = {} #: Hash[[search_state, Integer, Array[Integer]], Hash[Integer, Integer]]
        until results.empty?
          check_time
          key, result, rows, prefix, mask = (results.shift or raise)
          id = [key, result, rows] #: [search_state, Integer, Array[Integer]]
          lengths = best[id] ||= Hash.new
          mask = improved_tokens(lengths, prefix.length, mask)
          next if mask.zero?
          if key[1] == BEFORE_READ
            tokens = result == Simulator::EMPTY ? [result] : Bitmap.to_array(mask)
            tokens.each do |token|
              matched = [] #: Array[Integer]
              patterns.each_with_index do |pattern, i|
                matched << pattern.id if rows.fetch(i) == -2 && (!pattern.lookahead || pattern.lookahead.include?(token))
              end
              yield key.first.first, token, matched, prefix
            end
          end
          parents.fetch(key).each do |parent, word, allowed|
            common = mask & allowed
            results << [parent, result, rows, prefix.append(word), common] unless common.zero?
          end
        end
      end

      # Probe one token and retain all others taking the same parser actions,
      # including any nullable reductions within this frame.
      # @rbs (Integer state, cursor initial) -> Hash[outcome, Integer]
      def steps(state, initial)
        @outcomes[[state, initial]] ||= begin
          groups = Hash.new(0) #: Hash[outcome, Integer]
          remaining = @all
          until remaining.zero?
            @compatible = remaining
            value = step(state, remaining.bit_length - 1, initial)
            groups[value] |= @compatible unless value == NO_ERROR
            remaining &= ~@compatible
          end
          groups
        end
      end

      # Summarize the reduction-only parser on one original frame. An integer is a
      # shift/error outcome; a cursor says how many more frames a reduction must pop.
      # @rbs (Integer state, Integer token, cursor initial) -> outcome
      def step(state, token, initial)
        first = [state, initial] #: [Integer, cursor]
        steps = {} #: Hash[[Integer, cursor], outcome]
        # Explicit continuations also handle long chains of nullable productions.
        todo = [[:enter, first]] #: Array[[Symbol, [Integer, cursor]]]
        active = {} #: Hash[[Integer, cursor], bool]
        value = NO_ERROR #: outcome
        until todo.empty?
          check_time
          task, key = (todo.pop or raise)
          if task == :save
            steps[key] = value
            active.delete(key)
          elsif task == :resume
            todo << [:enter, [key.first, value]] unless value.is_a?(Integer)
          elsif (known = steps[key])
            value = known
          elsif active[key]
            # Re-entering a pending summary repeats reductions without reading a token or exposing a lower frame.
            value = NO_ERROR
          else
            active[key] = true
            todo << [:save, key]
            current, control = key
            lookahead, lhs, count = control
            if lhs < 0
              lookahead = READ if @parser.reads_lookahead?(current)
              action = @parser.action(current, token)
              @compatible &= actions(current).fetch(action)
              if action >= 0
                value = action.zero? ? lookahead : NO_ERROR
                next
              end
              rule = @parser.rule(-action)
              lhs = rule.lhs.number
              count = rule.rhs.size
            end
            if count > 0
              value = [lookahead, lhs, count - 1]
            else
              todo << [:resume, key]
              todo << [:enter, [@parser.goto(current, lhs), [lookahead, -1, 0]]]
            end
          end
        end
        value
      end
    end
  end
end
