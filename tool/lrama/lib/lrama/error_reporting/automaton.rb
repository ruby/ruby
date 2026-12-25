# rbs_inline: enabled
# frozen_string_literal: true

require_relative "reductions"

module Lrama
  module ErrorReporting
    # The graph reads the stack top first. Guards inspect a state without popping it.
    class Automaton
      # @rbs!
      #   type writes = Hash[Integer, Integer]
      #   type op = [:accept] | [:consume, Integer?, Integer] | [:guard | :save, Integer, Integer]
      #           | [:copy, writes, Integer] | [:split, Array[Integer]] | [:dispatch, Hash[Integer, Array[Integer]]]

      attr_reader :ordered #: bool
      attr_reader :register_count #: Integer
      attr_reader :ops #: Array[op]
      attr_reader :warnings #: Array[String]
      attr_reader :captures #: Hash[String, Integer]
      attr_reader :capture_symbols #: Hash[String, Array[Integer]?]

      # @rbs (GrammarView view, ?Array[String] warnings, ?Hash[String, Integer] captures,
      #       ?Hash[String, Array[Integer]?] capture_symbols) -> void
      def initialize(view, warnings = [], captures = {}, capture_symbols = {})
        @warnings = warnings
        @ordered = false
        @prepared = false
        @register_count = 2 * captures.size
        @view = view
        @ops = [[:accept]]
        @captures = captures
        @capture_symbols = capture_symbols
      end

      # @rbs (:consume, Integer?, Integer) -> Integer
      #    | (:guard | :save, Integer, Integer) -> Integer
      #    | (:copy, writes, Integer) -> Integer
      #    | (:split, Array[Integer]) -> Integer
      #    | (:dispatch, Hash[Integer, Array[Integer]]) -> Integer
      def add(*op)
        instruction = op #: op
        @ops << instruction
        @ops.size - 1
      end

      # @rbs (Syntax::Parser::expression expr, ?Integer tail, ?bool in_reduction) -> Integer
      def compile(expr, tail = 0, in_reduction = false)
        unless @prepared
          nodes = expr.flatten
          @ordered = nodes.include?(:longest_star) || nodes.include?(:longest_reduce)
          @register_count = [@register_count, 2 * nodes.count(:capture)].max || 0
          @prepared = true
        end
        kind, a, b = expr #: Array[untyped]
        case kind
        when :empty then tail
        when :symbol
          states = @view.symbol_states(@view.symbol_number(a))
          add(:consume, Bitmap.from_array(states), tail)
        when :any then add(:consume, nil, tail)
        when :seq then compile(b, compile(a, tail, in_reduction), in_reduction)
        when :alt then add(:split, [compile(a, tail, in_reduction), compile(b, tail, in_reduction)])
        when :optional then add(:split, [tail, compile(a, tail, in_reduction)])
        when :star, :longest_star
          compile_repetition(a, tail, in_reduction, kind == :longest_star)
        when :filter
          compile_filter(a, b, tail)
        when :capture
          raise Error, "captures are not allowed inside a reduction" if in_reduction
          compile_capture(a, b, tail)
        when :reduce, :longest_reduce
          raise Error, "reductions cannot be nested" if in_reduction
          if @ordered
            ranked(reduction(a), tail, [], kind == :longest_reduce)
          else
            Reductions.new(@view, self, a, tail).build
          end
        else raise ArgumentError, "unknown stack expression #{kind}"
        end
      end

      # Merge equivalent reductions on their own first. Determinizing all of them
      # and merging the result takes much longer on large grammars.
      # @rbs (Syntax::Parser::expression expr) -> Integer
      def reduction(expr)
        graph = Automaton.new(@view, @warnings)
        entry = graph.compact(Reductions.new(@view, graph, expr, 0).build)
        base = @ops.size
        graph.ops.each do |instruction|
          op, arg, target = instruction #: Array[untyped]
          case op
          when :accept then add(:split, [0])
          when :dispatch then add(op, arg.transform_values { |pcs| pcs.map { |pc| base + pc } })
          else add(op, arg, base + target)
          end
        end
        base + entry
      end

      # Determinize the operand before comparing lengths. Otherwise a shorter
      # path through a choice (or a different hypothetical lookahead) can hide
      # a longer match. Each live inner thread keeps its own capture endpoints.
      # @rbs (Integer entry, Integer tail, Array[Integer] tags, bool longest) -> Integer
      def ranked(entry, tail, tags, longest)
        classes = alphabet(@view.state_count).map { |bits| Bitmap.to_array(bits) }
        queue = [] #: Array[[Array[Integer], Hash[Integer, Array[Integer]]]]
        states = {} #: Hash[Array[Integer], Integer]
        dispatch = lambda do |threads|
          states[threads] ||= begin
            by_state = {} #: Hash[Integer, Array[Integer]]
            queue << [threads, by_state]
            add(:dispatch, by_state)
          end
        end
        # Classes often continue in the same way, so they share instructions.
        shared = {} #: Hash[op, Integer]
        emit = lambda do |op|
          shared[op] ||= begin
            @ops << op
            @ops.size - 1
          end
        end
        slots = [] #: Array[writes]
        allocate = lambda do |n|
          while slots.size < n
            bank = {} #: writes
            tags.each do |tag|
              bank[tag] = @register_count
              @register_count += 1
            end
            slots << bank
          end
        end
        allocate.call(1)
        start = dispatch.call([entry])
        queue.each do |threads, by_state|
          classes.each do |members|
            next_threads = [] #: Array[Integer]
            continuing = {} #: writes
            exiting = nil #: writes?
            step(threads, members.fetch(0)) do |pc, source, writes|
              next if pc ? next_threads.include?(pc) : exiting
              values = {} #: writes
              tags.each do |tag|
                value = writes.fetch(tag, tag)
                values[tag] = value < 0 ? value : slots.fetch(source).fetch(value)
              end
              if pc
                next_threads << pc
                allocate.call(next_threads.size)
                destination = slots.fetch(next_threads.size - 1)
                values.each { |tag, value| continuing[destination.fetch(tag)] = value }
              else
                exiting = values
              end
            end
            choices = [] #: Array[Integer]
            unless next_threads.empty?
              consume = emit.call([:consume, nil, dispatch.call(next_threads)])
              choices << (continuing.empty? ? consume : emit.call([:copy, continuing, consume]))
            end
            if exiting
              finish = exiting.empty? ? tail : emit.call([:copy, exiting, tail])
              longest ? choices.push(finish) : choices.unshift(finish)
            end
            members.each { |s| by_state[s] = choices } unless choices.empty?
          end
        end
        tags.empty? ? start : add(:copy, slots.fetch(0).invert, start)
      end

      # Each yielded edge carries the register writes made on its epsilon path.
      # @rbs (Array[Integer] threads, Integer state) { (Integer?, Integer, writes) -> void } -> void
      def step(threads, state)
        seen = {} #: Hash[Integer, bool]
        work = [] #: Array[[Integer, Integer, writes]]
        threads.each_with_index { |pc, i| work << [pc, i, {}] }
        work.reverse!
        while (item = work.pop)
          pc, source, tags = item
          next if seen[pc]
          seen[pc] = true
          op, arg, target = @ops.fetch(pc) #: Array[untyped]
          case op
          when :accept then yield(nil, source, tags)
          when :consume
            yield(target, source, tags) if state != 0 && (!arg || arg[state] == 1)
          when :guard then work << [target, source, tags] if arg[state] == 1
          when :split then arg.reverse_each { |child| work << [child, source, tags] }
          when :save then work << [target, source, tags.merge(arg => (arg.even? ? -2 : -1))]
          when :copy
            copied = arg.transform_values { |from| from < 0 ? from : tags.fetch(from, from) }
            work << [target, source, tags.merge(copied)]
          when :dispatch
            children = arg[state]
            children.reverse_each { |child| work << [child, source, tags] } if children
          end
        end
      end

      # After selecting reduction targets, different lookahead domains often
      # leave identical continuations. Merge these before subset construction.
      # @rbs (Integer entry) -> Integer
      def compact(entry)
        return entry unless @ops.any? { |op| op.first == :dispatch }

        # Compare a dispatch by its branches, which are far fewer than the states.
        branches = @ops.map do |instruction|
          op, arg = instruction #: Array[untyped]
          grouped = Hash.new(0) #: Hash[Array[Integer], Integer]
          arg.each { |state, pcs| grouped[pcs] |= 1 << state } if op == :dispatch
          grouped
        end
        classes = Array.new(@ops.length, 0)
        loop do
          ids = {} #: Hash[op, Integer]
          merged = [] #: Array[op]
          groups = @ops.map.with_index do |instruction, i|
            op, arg, tail = instruction #: Array[untyped]
            signature = case op
                        when :dispatch
                          targets = Hash.new(0) #: Hash[Array[Integer], Integer]
                          branches.fetch(i).each { |pcs, states| targets[pcs.map { |pc| classes.fetch(pc) }.uniq] |= states }
                          [op, targets]
                        when :split then [op, arg.map { |pc| classes.fetch(pc) }.uniq]
                        when :accept then [op]
                        else [op, arg, classes.fetch(tail)]
                        end
            signature = signature #: op
            ids[signature] ||= begin
              merged << signature
              merged.size - 1
            end
          end
          if groups == classes
            @ops = merged.map do |instruction|
              op, arg = instruction #: Array[untyped]
              next instruction unless op == :dispatch
              [op, arg.flat_map { |pcs, states| Bitmap.to_array(states).map { |state| [state, pcs] } }.to_h]
            end
            return classes.fetch(entry)
          end
          classes = groups
        end
      end

      # States that satisfy the same guards have identical transitions.
      # @rbs (Integer count) -> Array[Integer]
      def alphabet(count)
        predicates = { 1 => true }
        @ops.each do |instruction|
          op, arg, _ = instruction #: Array[untyped]
          case op
          when :guard, :consume then predicates[arg] = true if arg
          when :dispatch
            arg.group_by { |_, children| children }.each_value do |pairs|
              predicates[Bitmap.from_array(pairs.map(&:first))] = true
            end
          end
        end
        classes = [(1 << count) - 1]
        predicates.each_key do |mask|
          classes = classes.flat_map { |bits| [bits & mask, bits & ~mask] }.reject(&:zero?)
        end
        classes
      end

      # Compare reduction targets by the guards they satisfy. Many targets
      # differ only in LR state numbers that this particular expression ignores.
      # @rbs (Integer entry, Array[Array[Redgraph::frame]] stacks) -> Array[bool]
      def exact_matches(entry, stacks)
        classes = Array.new(@view.state_count, 0)
        groups = alphabet(@view.state_count)
        groups.each_with_index do |members, group|
          Bitmap.to_array(members).each { |state| classes[state] = group }
        end
        bits = groups.size.bit_length
        matches = {} #: Hash[Integer, bool]
        stacks.map do |stack|
          states = stack.grep(Integer) #: Array[Integer]
          next exact?(entry, stack) if states.size < stack.size
          key = 1
          states.each { |state| key = (key << bits) | classes.fetch(state) }
          matches.fetch(key) { matches[key] = exact?(entry, stack) }
        end
      end

      # @rbs (Integer entry, Array[Redgraph::frame] stack) -> bool
      def exact?(entry, stack)
        threads = stack.drop(1).reverse.inject([entry]) do |pcs, frame|
          frame.is_a?(Array) ? repeat(pcs, frame) : advance(pcs, frame)
        end
        bottom = stack.fetch(0) #: Integer
        step(threads, bottom) { |pc, _, _| return true unless pc }
        false
      end

      private

      # @rbs (Array[Integer] threads, Integer state) -> Array[Integer]
      def advance(threads, state)
        following = [] #: Array[Integer]
        step(threads, state) { |pc, _, _| following << pc if pc }
        following.uniq
      end

      # Follow zero or more copies of the group.
      # @rbs (Array[Integer] threads, Array[Integer] group) -> Array[Integer]
      def repeat(threads, group)
        reached = threads.dup
        reached.each do |pc|
          reached.concat(group.reverse.inject([pc]) { |pcs, state| advance(pcs, state) } - reached)
        end
      end

      # @rbs (String? lhs, Array[String] parts, Integer tail) -> Integer
      def compile_filter(lhs, parts, tail)
        states = @view.filter(lhs, parts)
        if states.empty?
          spelling = ["/", ("#{lhs}:" if lhs), *parts].compact.join(" ")
          @warnings << "item filter #{spelling} matches no parser states"
        end
        add(:guard, Bitmap.from_array(states), tail)
      end

      # @rbs (String name, Syntax::Parser::expression expr, Integer tail) -> Integer
      def compile_capture(name, expr, tail)
        kind, operand = expr #: Array[untyped]
        symbols = case kind
                  when :symbol then [@view.symbol_number(operand)]
                  when :any then @view.symbol_numbers
                  when :reduce, :longest_reduce then nil
                  else raise Error, "cannot capture #{kind}"
                  end
        if @captures.key?(name)
          previous = @capture_symbols[name]
          if previous.nil? != symbols.nil?
            raise Error, "#{name} captures both a reduction and a symbol"
          end
          @capture_symbols[name] = previous | symbols if previous && symbols
        else
          @capture_symbols[name] = symbols
        end
        slot = @captures[name] ||= @captures.size
        first = add(:save, 2 * slot, tail)
        add(:save, 2 * slot + 1, compile(expr, first))
      end

      # @rbs (Syntax::Parser::expression expr, Integer tail, bool in_reduction, bool longest) -> Integer
      def compile_repetition(expr, tail, in_reduction, longest)
        first = @ops.size
        branches = [@ordered ? 0 : tail]
        pc = add(:split, branches)
        branches << compile(expr, pc, in_reduction)
        return pc unless @ordered
        tags = @ops.drop(first).flat_map do |instruction|
          op, arg = instruction #: Array[untyped]
          case op
          when :save then [arg]
          when :copy then arg.keys
          else []
          end
        end.uniq
        ranked(pc, tail, tags, longest)
      end
    end
  end
end
