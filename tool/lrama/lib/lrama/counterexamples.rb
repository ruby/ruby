# rbs_inline: enabled
# frozen_string_literal: true

require "set"
require "timeout"

require_relative "counterexamples/derivation"
require_relative "counterexamples/example"
require_relative "counterexamples/node"
require_relative "counterexamples/path"
require_relative "counterexamples/state_item"
require_relative "counterexamples/triple"

module Lrama
  # See: https://www.cs.cornell.edu/andru/papers/cupex/cupex.pdf
  #      4. Constructing Nonunifying Counterexamples
  class Counterexamples
    PathSearchTimeLimit = 10 # 10 sec
    CumulativeTimeLimit = 120 # 120 sec

    Search = Struct.new(
      :queue,      #: Array[[Triple, Path]]
      :reachable,  #: Set[StateItem]
      :visited,    #: Hash[Triple, bool]
      :expanded,   #: Hash[Set[StateItem], Set[Bitmap::bitmap]]
      :paths,      #: Hash[Integer, Array[StateItem]]
      keyword_init: true
    )

    # @rbs!
    #   @searches: Hash[StateItem, Search]
    #   @terminal_productions: Hash[StateItem, Hash[Grammar::Symbol, StateItem]]
    #   @states: States
    #   @iterate_count: Integer
    #   @total_duration: Float
    #   @exceed_cumulative_time_limit: bool
    #   @state_items: Hash[[State, State::Item], StateItem]
    #   @triples: Hash[Integer, Triple]
    #   @transitions: Hash[[StateItem, Grammar::Symbol], StateItem]
    #   @reverse_transitions: Hash[[StateItem, Grammar::Symbol], Set[StateItem]]
    #   @productions: Hash[StateItem, Set[StateItem]]
    #   @reverse_productions: Hash[[State, Grammar::Symbol], Set[StateItem]] # Grammar::Symbol is nterm
    #   @state_item_shift: Integer

    attr_reader :transitions #: Hash[[StateItem, Grammar::Symbol], StateItem]
    attr_reader :productions #: Hash[StateItem, Set[StateItem]]

    # @rbs (States states) -> void
    def initialize(states)
      @states = states
      @iterate_count = 0
      @total_duration = 0
      @exceed_cumulative_time_limit = false
      @terminal_productions = {}
      @searches = {}
      @triples = {}
      setup_state_items
      setup_transitions
      setup_productions
    end

    # @rbs (Grammar::Symbol symbol) -> String
    def self.symbol_name(symbol)
      name = symbol.display_name
      name == '"end of file"' ? "$end" : name
    end

    # @rbs (StateItem item, Grammar::Symbol symbol) -> StateItem?
    def terminal_production(item, symbol)
      # A direct terminal is always a shortest expansion. Preserve grammar order on ties.
      by_token = @terminal_productions[item] ||= @productions.fetch(item).each_with_object(Hash.new) do |si, index|
        first = si.item.next_sym
        index[first] ||= si if first&.term?
      end
      by_token[symbol]
    end

    # @rbs () -> "#<Counterexamples>"
    def to_s
      "#<Counterexamples>"
    end
    alias :inspect :to_s

    # @rbs (State conflict_state) -> Array[Example]
    def compute(conflict_state)
      conflict_state.conflicts.flat_map do |conflict|
        conflict_examples(conflict_state, conflict)
      end
    ensure
      @searches.clear
    end

    private

    # @rbs (State conflict_state, State::conflict conflict) -> Array[Example]
    def conflict_examples(conflict_state, conflict)
      examples = [] #: Array[Example]
      conflict.symbols.each do |conflict_symbol|
        # Complete both paths for one lookahead before checking the budget.
        break if @exceed_cumulative_time_limit

        example = if conflict.is_a?(State::ShiftReduceConflict)
          shift_reduce_example(conflict_state, conflict, conflict_symbol)
        else
          reduce_reduce_example(conflict_state, conflict, conflict_symbol)
        end
        examples << example if example
      rescue Timeout::Error => e
        STDERR.puts "Counterexamples calculation for state #{conflict_state.id} #{e.message} with #{@iterate_count} iteration"
        @searches.clear
      end

      examples.size > 1 ? merge_examples(examples) : examples
    end

    # @rbs (Array[Example]) -> Array[Example]
    def merge_examples(examples)
      examples.group_by(&:merge_key).values.map do |group|
        first = group.first #: Example
        group.drop(1).each { |other| first.conflict_symbols << other.conflict_symbol }
        first
      end
    end

    # @rbs (State state, State::Item item) -> StateItem
    def get_state_item(state, item)
      @state_items[[state, item]]
    end

    # For optimization, create all StateItem in advance
    # and use them by fetching an instance from `@state_items`.
    # Do not create new StateItem instance in the shortest path search process
    # to avoid miss hash lookup.
    #
    # @rbs () -> void
    def setup_state_items
      @state_items = {}
      count = 0

      @states.states.each do |state|
        state.items.each do |item|
          @state_items[[state, item]] = StateItem.new(count, state, item)
          count += 1
        end
      end

      @state_item_shift = Math.log(count, 2).ceil
    end

    # @rbs () -> void
    def setup_transitions
      @transitions = {}
      @reverse_transitions = {}

      @states.states.each do |src_state|
        trans = {} #: Hash[Grammar::Symbol, State]

        src_state.selected_transitions.each do |transition|
          trans[transition.next_sym] = transition.to_state
        end

        src_state.items.each do |src_item|
          next if src_item.end_of_rule?
          sym = src_item.next_sym
          dest_state = trans[sym]
          next unless dest_state

          dest_state.kernels.each do |dest_item|
            next unless (src_item.rule_id == dest_item.rule_id) && (src_item.position + 1 == dest_item.position)
            src_state_item = get_state_item(src_state, src_item)
            dest_state_item = get_state_item(dest_state, dest_item)

            @transitions[[src_state_item, sym]] = dest_state_item

            # @type var key: [StateItem, Grammar::Symbol]
            key = [dest_state_item, sym]
            @reverse_transitions[key] ||= Set.new
            @reverse_transitions[key] << src_state_item
          end
        end
      end
    end

    # @rbs () -> void
    def setup_productions
      @productions = {}
      @reverse_productions = {}

      @states.states.each do |state|
        # Grammar::Symbol is LHS
        h = {} #: Hash[Grammar::Symbol, Set[StateItem]]

        state.closure.each do |item|
          sym = item.lhs

          h[sym] ||= Set.new
          h[sym] << get_state_item(state, item)
        end

        state.items.each do |item|
          next if item.end_of_rule?
          next if item.next_sym.term?

          sym = item.next_sym
          state_item = get_state_item(state, item)
          @productions[state_item] = h[sym]

          # @type var key: [State, Grammar::Symbol]
          key = [state, sym]
          @reverse_productions[key] ||= Set.new
          @reverse_productions[key] << state_item
        end
      end
    end

    # For optimization, use same Triple if it's already created.
    # Do not create new Triple instance anywhere else
    # to avoid miss hash lookup.
    #
    # @rbs (StateItem state_item, Bitmap::bitmap precise_lookahead_set) -> Triple
    def get_triple(state_item, precise_lookahead_set)
      key = (precise_lookahead_set << @state_item_shift) | state_item.id
      @triples[key] ||= Triple.new(state_item, precise_lookahead_set)
    end

    # @rbs (State conflict_state, State::ShiftReduceConflict conflict, Grammar::Symbol conflict_symbol) -> Example?
    def shift_reduce_example(conflict_state, conflict, conflict_symbol)
      # @type var shift_conflict_item: ::Lrama::State::Item
      shift_conflict_item = conflict_state.items.find { |item| item.next_sym == conflict_symbol }
      path2 = shortest_path(conflict_state, conflict.reduce.item, conflict_symbol)
      return unless path2

      path1 = with_timeout("find_shift_conflict_shortest_path") do
        find_shift_conflict_shortest_path(path2, conflict_state, shift_conflict_item)
      end
      unless path1
        STDERR.puts "Counterexamples calculation for state #{conflict_state.id}: no matching shift path"
        return nil
      end

      Example.new(path1, path2, conflict, conflict_symbol, self)
    end

    # @rbs (State conflict_state, State::ReduceReduceConflict conflict, Grammar::Symbol conflict_symbol) -> Example?
    def reduce_reduce_example(conflict_state, conflict, conflict_symbol)
      # A merged state may have lookaheads contributed only by disabled shifts.
      path1 = shortest_path(conflict_state, conflict.reduce1.item, conflict_symbol)
      return unless path1

      path2 = shortest_path(conflict_state, conflict.reduce2.item, conflict_symbol)
      return unless path2

      Example.new(path1, path2, conflict, conflict_symbol, self)
    end

    # @rbs (Array[StateItem]? reduce_state_items, State conflict_state, State::Item conflict_item) -> Array[StateItem]?
    def find_shift_conflict_shortest_path(reduce_state_items, conflict_state, conflict_item)
      target_state_item = get_state_item(conflict_state, conflict_item)
      result = [target_state_item]
      # An empty reduction starts with productions in the conflict state. Find the transition into it.
      reversed_state_items = reduce_state_items.to_a.reverse.drop_while { |si| si.type == :production }
      # Index for state_item
      i = 0

      while (state_item = reversed_state_items[i])
        if target_state_item == state_item
          result.concat(
            reversed_state_items[(i + 1)..-1] #: Array[StateItem]
          )
          break
        end
        break if target_state_item.item.start_item?

        j = i + 1
        j += 1 while reversed_state_items[j]&.type == :production
        prev_state_item = reversed_state_items[j]

        previous_i = i
        if target_state_item.type == :production
          visited = { target_state_item => true }.compare_by_identity
          queue = [] #: Array[Node[StateItem]]
          queue << Node.new(target_state_item, nil)

          # Find reverse production
          while (sis = queue.shift)
            @iterate_count += 1
            si = sis.elem

            # Reach to start state
            if si.item.start_item?
              a = Node.to_a(sis).reverse
              a.shift
              result.concat(a)
              target_state_item = si
              break
            end

            if si.type == :production
              # @type var key: [State, Grammar::Symbol]
              key = [si.state, si.item.lhs]
              @reverse_productions[key].each do |state_item|
                next if visited[state_item]
                visited[state_item] = true
                queue << Node.new(state_item, sis)
              end
            else
              # @type var key: [StateItem, Grammar::Symbol]
              key = [si, si.item.previous_sym]
              @reverse_transitions.fetch(key, []).each do |prev_target_state_item|
                next if prev_target_state_item.state != prev_state_item&.state
                a = Node.to_a(sis).reverse
                a.shift
                result.concat(a)
                result << prev_target_state_item
                target_state_item = prev_target_state_item
                i = j
                queue.clear
                break
              end
            end
          end
        else
          # Find reverse transition
          # @type var key: [StateItem, Grammar::Symbol]
          key = [target_state_item, target_state_item.item.previous_sym]
          @reverse_transitions.fetch(key, []).each do |prev_target_state_item|
            next if prev_target_state_item.state != prev_state_item&.state
            result << prev_target_state_item
            target_state_item = prev_target_state_item
            i = j
            break
          end
        end

        # Retrying the same reduction position would explore the same paths.
        return nil if i == previous_i && !target_state_item.item.start_item?
      end

      result.reverse
    end

    # @rbs (StateItem target) -> Set[StateItem]
    def reachable_state_items(target)
      result = Set.new
      queue = [target]

      while (state_item = queue.shift)
        next if result.include?(state_item)
        result << state_item

        @reverse_transitions[[state_item, state_item.item.previous_sym]]&.each do |prev_state_item|
          queue << prev_state_item
        end

        if state_item.item.beginning_of_rule?
          @reverse_productions[[state_item.state, state_item.item.lhs]]&.each do |si|
            queue << si
          end
        end
      end

      result
    end

    # @rbs (StateItem target) -> Search
    def start_search(target)
      state = @states.states.first #: Lrama::State
      raise "BUG: Start state should be just one kernel." unless state.kernels.one?
      start = get_triple(get_state_item(state, state.kernels.first), @states.eof_symbol.number_bitmap)
      Search.new(
        queue: [[start, Path.new(start.state_item, nil)]],
        reachable: reachable_state_items(target),
        visited: { start => true }.compare_by_identity,
        expanded: Hash.new.compare_by_identity,
        paths: {}
      )
    end

    # @rbs (State conflict_state, State::Item conflict_reduce_item, Grammar::Symbol conflict_term) -> Array[StateItem]?
    def shortest_path(conflict_state, conflict_reduce_item, conflict_term)
      with_timeout("shortest_path") do
        target = get_state_item(conflict_state, conflict_reduce_item)
        search = @searches[target] ||= start_search(target)
        search.paths[conflict_term.number] || search_until(search, target, conflict_term.number)
      end
    end

    # @rbs (Search search, StateItem target, Integer token) -> Array[StateItem]?
    def search_until(search, target, token)
      while (triple, path = search.queue.shift)
        @iterate_count += 1
        if triple.state_item == target
          # BFS reaches each lookahead on its shortest path. Resume here for other tokens.
          items = [path.state_item]
          while (path = path.parent)
            items << path.state_item
          end
          items.reverse!
          Bitmap.to_array(triple.l).each { |number| search.paths[number] ||= items }
          return items if triple.l[token] == 1
          next
        end

        successor = @transitions[[triple.state_item, triple.item.next_sym]]
        enqueue(search, successor, triple.l, path) if successor

        productions = @productions[triple.state_item]
        next unless productions

        lookahead = follow_l(triple.item, triple.l)
        # All items before the same nonterminal in a state share its productions.
        expanded = search.expanded[productions] ||= Set.new
        next unless expanded.add?(lookahead)

        productions.each { |item| enqueue(search, item, lookahead, path) }
      end
      nil
    end

    # @rbs (Search search, StateItem item, Bitmap::bitmap lookahead, Path path) -> void
    def enqueue(search, item, lookahead, path)
      return unless search.reachable.include?(item)
      triple = get_triple(item, lookahead)
      return if search.visited[triple]

      search.visited[triple] = true
      search.queue << [triple, Path.new(item, path)]
    end

    # @rbs (State::Item item, Bitmap::bitmap current_l) -> Bitmap::bitmap
    def follow_l(item, current_l)
      # 1. follow_L (A -> X1 ... Xn-1 • Xn) = L
      # 2. follow_L (A -> X1 ... Xk • Xk+1 Xk+2 ... Xn) = {Xk+2} if Xk+2 is a terminal
      # 3. follow_L (A -> X1 ... Xk • Xk+1 Xk+2 ... Xn) = FIRST(Xk+2) if Xk+2 is a nonnullable nonterminal
      # 4. follow_L (A -> X1 ... Xk • Xk+1 Xk+2 ... Xn) = FIRST(Xk+2) + follow_L (A -> X1 ... Xk+1 • Xk+2 ... Xn) if Xk+2 is a nullable nonterminal
      case
      when item.number_of_rest_symbols == 1
        current_l
      when item.next_next_sym.term?
        item.next_next_sym.number_bitmap
      when !item.next_next_sym.nullable
        item.next_next_sym.first_set_bitmap
      else
        item.next_next_sym.first_set_bitmap | follow_l(item.new_by_next_position, current_l)
      end
    end

    # @rbs [T] (String name) { -> T } -> T
    def with_timeout(name)
      @iterate_count = 0
      started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      begin
        Timeout.timeout(PathSearchTimeLimit, Timeout::Error, "##{name}: timeout of #{PathSearchTimeLimit} sec exceeded") do
          yield
        end
      ensure
        duration = Process.clock_gettime(Process::CLOCK_MONOTONIC) - started
        increment_total_duration(duration)
        if Tracer::Duration.enabled?
          STDERR.puts sprintf("  %s %10.5f s", "#{name} #{@iterate_count} iteration", duration)
        end
      end
    end

    # @rbs (Float|Integer duration) -> void
    def increment_total_duration(duration)
      @total_duration += duration

      if !@exceed_cumulative_time_limit && @total_duration > CumulativeTimeLimit
        @exceed_cumulative_time_limit = true
        STDERR.puts "CumulativeTimeLimit #{CumulativeTimeLimit} sec exceeded then skip following Counterexamples calculation"
      end
    end
  end
end
