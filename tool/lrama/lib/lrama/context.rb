# frozen_string_literal: true

require_relative "tracer/duration"

module Lrama
  # This is passed to a template
  class Context
    include Tracer::Duration

    ErrorActionNumber = -Float::INFINITY
    BaseMin = -Float::INFINITY

    # TODO: It might be better to pass `states` to Output directly?
    attr_reader :states, :yylast, :yypact_ninf, :yytable_ninf, :yydefact, :yydefgoto

    def initialize(states, preserve_unit_rules: false)
      @states = states
      @eliminate_unit_rules = states.eliminate_unit_rules? && !preserve_unit_rules
      @yydefact = nil
      @yydefgoto = nil
      @eliminable_unit_rules = {}
      # Array of array
      @_actions = []

      compute_tables
    end

    # enum yytokentype
    def yytokentype
      @states.terms.select(&:c_identifier?).map do |term|
        [term.name, term.token_id, term.display_name]
      end.unshift(["YYEMPTY", -2, nil])
    end

    # enum yysymbol_kind_t
    def yysymbol_kind_t
      @states.symbols.map do |sym|
        [sym.enum_name, sym.number, sym.comment]
      end.unshift(["YYSYMBOL_YYEMPTY", -2, nil])
    end

    # State number of final (accepted) state
    def yyfinal
      # The item of the accept rule at the end is always a kernel item.
      @states.states.find do |state|
        state.kernels.find do |item|
          item.end_of_rule? && item.lhs.accept_symbol?
        end
      end.id
    end

    # Number of terms
    def yyntokens
      @states.terms.count
    end

    # Number of nterms
    def yynnts
      @states.nterms.count
    end

    # Number of rules
    def yynrules
      @states.rules.count
    end

    # Number of states
    def yynstates
      @states.states.count
    end

    # Last token number
    def yymaxutok
      @states.terms.map(&:token_id).max
    end

    # YYTRANSLATE
    #
    # yytranslate is a mapping from token id to symbol number
    def yytranslate
      # 2 is YYSYMBOL_YYUNDEF
      a = Array.new(yymaxutok, 2)

      @states.terms.each do |term|
        a[term.token_id] = term.number
      end

      return a
    end

    def yytranslate_inverted
      a = Array.new(@states.symbols.count, @states.undef_symbol.token_id)

      @states.terms.each do |term|
        a[term.number] = term.token_id
      end

      return a
    end

    # Mapping from rule number to line number of the rule is defined.
    # Dummy rule is appended as the first element whose value is 0
    # because 0 means error in yydefact.
    def yyrline
      a = [0]

      @states.rules.each do |rule|
        a << rule.lineno
      end

      return a
    end

    # Mapping from symbol number to its name
    def yytname
      @states.symbols.sort_by(&:number).map do |sym|
        sym.display_name
      end
    end

    def yypact
      @base[0...yynstates]
    end

    def yypgoto
      @base[yynstates..-1]
    end

    def yytable
      @table
    end

    def yycheck
      @check
    end

    def yystos
      @states.states.map do |state|
        state.accessing_symbol.number
      end
    end

    # Mapping from rule number to symbol number of LHS.
    # Dummy rule is appended as the first element whose value is 0
    # because 0 means error in yydefact.
    def yyr1
      a = [0]

      @states.rules.each do |rule|
        a << rule.lhs.number
      end

      return a
    end

    # Mapping from rule number to length of RHS.
    # Dummy rule is appended as the first element whose value is 0
    # because 0 means error in yydefact.
    def yyr2
      a = [0]

      @states.rules.each do |rule|
        a << rule.rhs.count
      end

      return a
    end

    # Mapping from rule number to YYPGOTO of LHS, the base of the gotos
    # after a reduction by the rule.
    # Dummy rule is appended as the first element.
    def yyrbase
      @yyrbase ||= begin
        pgoto = yypgoto
        [0] + @states.rules.map { |rule| pgoto[nterm_number_to_sequence_number(rule.lhs.number)] }
      end
    end

    # Mapping from rule number to YYDEFGOTO of LHS.
    # Dummy rule is appended as the first element.
    def yyrgoto
      @yyrgoto ||= [0] + @states.rules.map { |rule| yydefgoto[nterm_number_to_sequence_number(rule.lhs.number)] }
    end

    # Mapping from state number to YYR2 of its default reduction rule.
    #
    # The default reduction is the most frequent action of a parser. With
    # this, YYDBASE and YYDGOTO, the parser does not need to wait for the rule
    # number to know what the reduction pops and where it goes to.
    def yydlen
      @yydlen ||= begin
        lengths = yyr2
        yydefact.map { |rule_number| lengths[rule_number] }
      end
    end

    # Mapping from state number to YYRBASE of its default reduction rule.
    def yydbase
      @yydbase ||= yydefact.map { |rule_number| yyrbase[rule_number] }
    end

    # Mapping from state number to YYRGOTO of its default reduction rule.
    def yydgoto
      @yydgoto ||= yydefact.map { |rule_number| yyrgoto[rule_number] }
    end

    # Mapping from rule number to whether the rule is a unit rule without
    # semantic action.
    def yyunit
      a = [0]

      @states.rules.each do |rule|
        a << (unit_rule_without_action?(rule) ? 1 : 0)
      end

      return a
    end

    private

    # Compute these
    #
    # See also: "src/tables.c" of Bison.
    #
    # * yydefact
    # * yydefgoto
    # * yypact and yypgoto
    # * yytable
    # * yycheck
    # * yypact_ninf
    # * yytable_ninf
    def compute_tables
      report_duration(:compute_yydefact) { compute_yydefact }
      report_duration(:compute_yydefgoto) { compute_yydefgoto }
      report_duration(:sort_actions) { sort_actions }
      # debug_sorted_actions
      report_duration(:compute_packed_table) { compute_packed_table }
    end

    def vectors_count
      @states.states.count + @states.nterms.count
    end

    # In compressed table, rule 0 is appended as an error case
    # and reduce is represented as minus number.
    def rule_id_to_action_number(rule_id)
      (rule_id + 1) * -1
    end

    # Symbol number is assigned to term first then nterm.
    # This method calculates sequence_number for nterm.
    def nterm_number_to_sequence_number(nterm_number)
      nterm_number - @states.terms.count
    end

    # Vector is states + nterms
    def nterm_number_to_vector_number(nterm_number)
      @states.states.count + (nterm_number - @states.terms.count)
    end

    # @rbs (Grammar::Rule rule) -> bool
    def unit_rule_without_action?(rule)
      rule.rhs.count == 1 && rule.token_code.nil? && !rule.initial_rule?
    end

    # Returns `A: X`, a unit rule without semantic action, if reducing by it
    # is the only action of the state. Then a transition by X into the state
    # can go directly to the destination of A from the same state.
    #
    # @rbs (State state) -> Grammar::Rule?
    def eliminable_unit_rule(state)
      return nil unless @eliminate_unit_rules
      return @eliminable_unit_rules[state.id] if @eliminable_unit_rules.key?(state.id)

      rule = state.default_reduction_rule
      @eliminable_unit_rules[state.id] =
        if rule && unit_rule_without_action?(rule) &&
           state.term_transitions.empty? && state.nterm_transitions.empty? && state.reduces.count == 1
          rule
        end
    end

    # @rbs (State from_state, State to_state) -> State
    def follow_eliminated_unit_rules(from_state, to_state)
      while (rule = eliminable_unit_rule(to_state))
        to_state = from_state.transition(rule.lhs)
      end
      to_state
    end

    def terms_count
      @terms_count ||= @states.terms.count
    end

    # Entry of @_actions is an array of
    #
    # * Vector number: state id, or the number of nterm as a vector
    # * Flat array of pairs `from, to, from, to, ...` in ascending order of from.
    #   For a state, from is term number and to is action.
    #   For a nterm, from is state number and to is state number.
    # * The number of pairs used by sort_actions
    # * "width" used by sort_actions
    def add_action_vector(vector, row)
      @_actions << [vector, row, row.size / 2, row[-2] - row[0] + 1]
    end

    def compute_yydefact
      # Default action (shift/reduce/error) for each state.
      # Index is state id, value is `rule id + 1` of a default reduction.
      @yydefact = Array.new(@states.states.count, 0)
      term_count = terms_count
      # Rows of the states which only shift by the transitions shared in a closure.
      shared_rows = {}.compare_by_identity
      # Mapping from nterm sequence number to transitions [from_state ids, to_state ids]
      @goto_froms = Array.new(@states.nterms.count)
      @goto_tos = Array.new(@states.nterms.count)

      @states.states.each do |state|
        default_rule = state.default_reduction_rule
        @yydefact[state.id] = default_rule ? default_rule.id + 1 : 0

        # Action number means
        #
        # * number = 0, default action
        # * number = -Float::INFINITY, error by %nonassoc
        # * number > 0, shift then move to state "number"
        # * number < 0, reduce by "-number" rule. Rule "number" is already added by 1.
        #
        # If default_reduction_rule, entries equal to it are dropped (default action).
        # If no default_reduction_rule, default behavior is an error, so
        # ErrorActionNumber entries are dropped instead.
        entries = reduce_and_error_entries(state, default_rule)

        if @eliminate_unit_rules
          row = [] #: Array[Integer]
          # Shift is selected when S/R conflict exists.
          state.selected_term_transitions.each do |shift|
            row << shift.next_sym.number << follow_eliminated_unit_rules(state, shift.to_state).id
          end
          state.nterm_transitions.each do |goto|
            k = nterm_number_to_sequence_number(goto.next_sym.number)
            (@goto_froms[k] ||= []) << state.id
            (@goto_tos[k] ||= []) << follow_eliminated_unit_rules(state, goto.to_state).id
          end
        else
          sc = state.shared_closure
          own_syms = state.own_syms
          collect_core_gotos(state, sc, own_syms, term_count)
          if sc && entries.nil? && state.not_selected_shifts == 0 && (own_syms.empty? || own_syms[0] >= term_count)
            row = (shared_rows[sc] ||= core_shift_row(state, sc, own_syms, term_count))
          else
            row = core_shift_row(state, sc, own_syms, term_count)
          end
        end

        row = merge_entries(row, entries) if entries
        add_action_vector(state.id, row) unless row.empty?
      end
    end

    # Reductions by the rules other than the default reduction and errors by
    # %nonassoc, as pairs of term number and action in ascending order of
    # term numbers. Shift is selected when S/R conflict exists, and the rule
    # defined first is selected when R/R conflict exists.
    def reduce_and_error_entries(state, default_rule)
      reduces = state.reduces
      return nil if reduces.empty?

      errors = 0
      if state.resolved_conflicts?
        state.resolved_conflicts.each do |conflict|
          errors |= 1 << conflict.symbol.number if conflict.which == :error
        end
      end
      claimed = (state.term_bits & ~state.not_selected_shifts) | errors
      reduces = reduces.sort_by { |reduce| reduce.rule.id } if reduces.size > 1
      default_id = default_rule&.id
      entries = nil
      reduces.each do |reduce|
        bits = reduce.selected_look_ahead_bits & ~claimed
        next if bits == 0
        claimed |= bits
        id = reduce.rule.id
        next if id == default_id
        action = rule_id_to_action_number(id)
        entries ||= []
        while bits != 0
          bit = bits & -bits
          bits ^= bit
          entries << [bit.bit_length - 1, action]
        end
      end
      if errors != 0 && default_rule
        entries ||= []
        while errors != 0
          bit = errors & -errors
          errors ^= bit
          entries << [bit.bit_length - 1, ErrorActionNumber]
        end
      end
      entries&.sort_by!(&:first)
      entries
    end

    # Selected shifts of the state as a flat array of term number and state id.
    def core_shift_row(state, sc, own_syms, term_count)
      row = [] #: Array[Integer]
      disabled = state.not_selected_shifts
      own_dests = state.own_dests
      j = 0
      own_size = own_syms.size
      if sc
        c_syms = sc.syms
        c_dests = sc.dests
        i = 0
        size = sc.term_count
        while i < size
          n = c_syms[i]
          while j < own_size && (k = own_syms[j]) < n
            row << k << own_dests[j].id unless disabled[k] == 1
            j += 1
          end
          if j < own_size && own_syms[j] == n
            row << n << own_dests[j].id unless disabled[n] == 1
            j += 1
          else
            row << n << c_dests[i].id unless disabled[n] == 1
          end
          i += 1
        end
      end
      while j < own_size && (k = own_syms[j]) < term_count
        row << k << own_dests[j].id unless disabled[k] == 1
        j += 1
      end
      row
    end

    def collect_core_gotos(state, sc, own_syms, term_count)
      goto_froms = @goto_froms
      tos = @goto_tos
      id = state.id
      own_dests = state.own_dests
      own_size = own_syms.size
      # Skip terms. They are placed first.
      j = 0
      j += 1 while j < own_size && own_syms[j] < term_count
      if sc
        c_syms = sc.syms
        c_dests = sc.dests
        i = sc.term_count
        size = c_syms.size
        if j == own_size
          while i < size
            k = c_syms[i] - term_count
            (goto_froms[k] ||= []) << id
            (tos[k] ||= []) << c_dests[i].id
            i += 1
          end
          return
        end
        while i < size
          n = c_syms[i]
          while j < own_size && (k = own_syms[j]) < n
            (goto_froms[k - term_count] ||= []) << id
            (tos[k - term_count] ||= []) << own_dests[j].id
            j += 1
          end
          k = n - term_count
          (goto_froms[k] ||= []) << id
          if j < own_size && own_syms[j] == n
            (tos[k] ||= []) << own_dests[j].id
            j += 1
          else
            (tos[k] ||= []) << c_dests[i].id
          end
          i += 1
        end
      end
      while j < own_size
        k = own_syms[j] - term_count
        (goto_froms[k] ||= []) << id
        (tos[k] ||= []) << own_dests[j].id
        j += 1
      end
    end

    # Merges pairs of term number and action into the flat array of shifts.
    def merge_entries(row, entries)
      return entries.flatten(1) if row.empty?

      merged = [] #: Array[Integer]
      i = 0
      size = row.size
      entries.each do |term, action|
        while i < size && row[i] < term
          merged << row[i] << row[i + 1]
          i += 2
        end
        merged << term << action
      end
      while i < size
        merged << row[i] << row[i + 1]
        i += 2
      end
      merged
    end

    def compute_yydefgoto
      # Default GOTO (nterm transition) for each nterm.
      # Index is sequence number of nterm, value is state id
      # of a default nterm transition destination.
      @yydefgoto = Array.new(@states.nterms.count, 0)

      @states.nterms.each do |nterm|
        k = nterm_number_to_sequence_number(nterm.number)
        goto_froms = @goto_froms[k]
        next unless goto_froms

        tos = @goto_tos[k]
        # The most frequent destination is the default. The first one wins a tie.
        counts = {} #: Hash[Integer, Integer]
        tos.each { |to| counts[to] = (counts[to] || 0) + 1 }
        default_goto = 0
        max = 0
        counts.each do |to, count|
          if count > max
            max = count
            default_goto = to
          end
        end
        @yydefgoto[k] = default_goto

        row = [] #: Array[Integer]
        i = 0
        size = goto_froms.size
        while i < size
          to = tos[i]
          row << goto_froms[i] << to unless to == default_goto
          i += 1
        end
        add_action_vector(nterm_number_to_vector_number(nterm.number), row) unless row.empty?
      end
    end

    def sort_actions
      # Wider vectors first, then vectors of more entries.
      # Preserve insertion order when width and count tie, since it affects table placement.
      size = @_actions.size
      max_count = @_actions.map { |action| action[2] }.max.to_i + 1
      @sorted_actions = @_actions.each_with_index.sort_by do |(_, _, count, width), index|
        index - (width * max_count + count) * size
      end.map(&:first)
    end

    def debug_sorted_actions
      ary = Array.new
      @sorted_actions.each do |state_id, froms_and_tos, count, width|
        ary[state_id] = [state_id, froms_and_tos, count, width]
      end

      print sprintf("table_print:\n\n")

      print sprintf("order [\n")
      vectors_count.times do |i|
        print sprintf("%d, ", @sorted_actions[i] ? @sorted_actions[i][0] : 0)
        print "\n" if i % 10 == 9
      end
      print sprintf("]\n\n")

      print sprintf("width [\n")
      vectors_count.times do |i|
        print sprintf("%d, ", ary[i] ? ary[i][3] : 0)
        print "\n" if i % 10 == 9
      end
      print sprintf("]\n\n")

      print sprintf("tally [\n")
      vectors_count.times do |i|
        print sprintf("%d, ", ary[i] ? ary[i][2] : 0)
        print "\n" if i % 10 == 9
      end
      print sprintf("]\n\n")
    end

    # Slots of the table examined at once to place a row.
    PACK_WINDOW = 4096
    # Bits of an Integer which is not a bignum on any platform.
    PACK_WORD = 30

    # Returns the first offset where all entries of the row are placed on free slots.
    # The offset is the smallest one which is not less than `offset - row[0]` and is
    # not used by other rows, like the first fit of Bison.
    #
    # Bit p of `candidates` is set if all slots at p + (from - from0) are free.
    # Consecutive entries are checked at once with a bitset of free runs: bit p
    # of it is set if slots p...(p + length) are all free.
    def find_table_offset(occupied, used_res, offset, row)
      from0 = row[0]

      if row.size == 2
        position = offset
        position += 1 while occupied[position] == 1 || used_res[position - from0]
        return position - from0
      end

      span = row[-2] - from0
      runs = entry_runs(row)
      rest = occupied >> offset
      window_mask = (1 << PACK_WINDOW) - 1
      free_mask = (1 << (PACK_WINDOW + span)) - 1

      while true
        free = ~rest & free_mask
        free_runs = nil
        candidates = window_mask
        runs.each do |distance, length|
          run = length == 1 ? free : ((free_runs ||= {})[length] ||= free_runs_of(free, length, free_runs))
          candidates &= distance == 0 ? run : run >> distance
          break if candidates == 0
        end
        while candidates != 0
          lowest = candidates & -candidates
          res = lowest.bit_length - 1 + offset - from0
          return res unless used_res[res]
          candidates ^= lowest
        end
        offset += PACK_WINDOW
        rest >>= PACK_WINDOW
      end
    end

    # Runs of consecutive entries of a row as [distance from the first entry, length].
    # Longer runs come first because they leave fewer candidates.
    def entry_runs(row)
      from0 = row[0]
      size = row.size
      runs = []
      start = 0
      length = 1
      i = 2
      while i < size
        if row[i] == row[i - 2] + 1
          length += 1
        else
          runs << [row[start] - from0, length]
          start = i
          length = 1
        end
        i += 2
      end
      runs << [row[start] - from0, length]
      runs.sort_by! { |_, l| -l } if runs.size > 1
      runs
    end

    # Bit p of the result is set if bits p...(p + length) of `free` are all set.
    # Results for powers of two are shared through `cache`.
    def free_runs_of(free, length, cache)
      power = 1
      run = free
      while power * 2 <= length
        run = (cache[power * 2] ||= run & (run >> power))
        power *= 2
      end
      power == length ? run : run & (run >> (length - power))
    end

    # Bitset of the entries of a row. Bit 0 is the first entry.
    def entry_pattern(row)
      from0 = row[0]
      size = row.size
      pattern = 0
      current = 0
      word = 0
      i = 0
      while i < size
        distance = row[i] - from0
        w = distance / PACK_WORD
        if w != word
          pattern |= current << (word * PACK_WORD) if current != 0
          current = 0
          word = w
        end
        current |= 1 << (distance - w * PACK_WORD)
        i += 2
      end
      pattern | (current << (word * PACK_WORD))
    end

    def compute_packed_table
      # yypact and yypgoto
      @base = Array.new(vectors_count, BaseMin)
      # yytable
      @table = []
      # yycheck
      @check = []
      # Key is froms_and_tos, value is index position
      pushed = {}
      used_res = {}
      lowzero = 0
      high = 0
      # Occupied slots of @table as a bitset. ~occupied has infinite ones past the end.
      occupied = 0

      @sorted_actions.each do |state_id, row, _, _|
        if (res = pushed[row])
          @base[state_id] = res
          next
        end

        res = find_table_offset(occupied, used_res, lowzero, row)
        loc = 0
        i = 0
        size = row.size
        while i < size
          from = row[i]
          loc = res + from

          @table[loc] = row[i + 1]
          @check[loc] = from
          i += 2
        end
        occupied |= entry_pattern(row) << (res + row[0])

        while (@table[lowzero]) do
          lowzero += 1
        end

        high = loc if high < loc

        @base[state_id] = res
        pushed[row] = res
        used_res[res] = true
      end

      @yylast = high

      # replace_ninf
      @yypact_ninf = (@base.reject {|i| i == BaseMin } + [0]).min - 1
      @base.map! do |i|
        case i
        when BaseMin
          @yypact_ninf
        else
          i
        end
      end

      @yytable_ninf = (@table.compact.reject {|i| i == ErrorActionNumber } + [0]).min - 1
      @table.map! do |i|
        case i
        when nil
          0
        when ErrorActionNumber
          @yytable_ninf
        else
          i
        end
      end

      @check.map! do |i|
        case i
        when nil
          -1
        else
          i
        end
      end
    end
  end
end
