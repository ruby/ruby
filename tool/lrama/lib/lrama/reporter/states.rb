# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Reporter
    class States
      # @rbs (?itemsets: bool, ?lookaheads: bool, ?solved: bool, ?counterexamples: bool, ?verbose: bool, **bool _) -> void
      def initialize(itemsets: false, lookaheads: false, solved: false, counterexamples: false, verbose: false, **_)
        @itemsets = itemsets
        @lookaheads = lookaheads
        @solved = solved
        @counterexamples = counterexamples
        @verbose = verbose
      end

      # @rbs (IO io, Lrama::States states, ielr: bool) -> void
      def report(io, states, ielr: false)
        states.compute_la_sources_for_conflicted_states
        report_split_states(io, states) if ielr

        states.states.each do |state|
          report_state_header(io, state)
          report_items(io, state)
          report_conflicts(io, state)
          report_shifts(io, state)
          report_nonassoc_errors(io, state)
          report_reduces(io, state)
          report_nterm_transitions(io, state)
          report_conflict_resolutions(io, state) if @solved
          report_counterexamples(io, states.counterexamples_for(state)) if @counterexamples && state.has_conflicts?
          report_verbose_info(io, state, states) if @verbose
          # End of Report State
          io << "\n"
        end
      end

      private

      # @rbs (IO io, Lrama::States states) -> void
      def report_split_states(io, states)
        ss = states.states.select(&:split_state?)

        return if ss.empty?

        io << "Split States\n\n"

        ss.each do |state|
          core = state.lalr_isocore
          origin = states.include?(core) ? "state #{core.id}" : "an omitted LALR state"
          io << "    State #{state.id} is split from #{origin}\n"
        end

        io << "\n"
      end

      # @rbs (IO io, Lrama::State state) -> void
      def report_state_header(io, state)
        io << "State #{state.id}\n\n"
      end

      # @rbs (IO io, Lrama::State state) -> void
      def report_items(io, state)
        last_lhs = nil
        list = @itemsets ? state.items : state.kernels

        list.sort_by {|i| [i.rule_id, i.position] }.each do |item|
          r = item.empty_rule? ? "ε •" : item.rhs.map(&:display_name).insert(item.position, "•").join(" ")

          l = if item.lhs == last_lhs
            " " * item.lhs.name.length + "|"
          else
            item.lhs.name + ":"
          end

          la = ""
          if @lookaheads && item.end_of_rule?
            reduce = state.find_reduce_by_item!(item)
            look_ahead = reduce.selected_look_ahead
            unless look_ahead.empty?
              la = "  [#{look_ahead.compact.map(&:display_name).join(", ")}]"
            end
          end

          last_lhs = item.lhs
          io << sprintf("%5i %s %s%s", item.rule_id, l, r, la) << "\n"
        end

        io << "\n"
      end

      # @rbs (IO io, Lrama::State state) -> void
      def report_conflicts(io, state)
        return if state.conflicts.empty?

        state.conflicts.each do |conflict|
          syms = conflict.symbols.map { |sym| sym.display_name }
          io << "    Conflict on #{syms.join(", ")}. "

          case conflict.type
          when :shift_reduce
            # @type var conflict: Lrama::State::ShiftReduceConflict
            io << "shift/reduce(#{conflict.reduce.item.rule.lhs.display_name})\n"

            conflict.symbols.each do |token|
              conflict.reduce.look_ahead_sources&.dig(token)&.each do |goto|
                io << "      #{token.display_name} comes from state #{goto.from_state.id} goto by #{goto.next_sym.display_name}\n"
              end
            end
          when :reduce_reduce
            # @type var conflict: Lrama::State::ReduceReduceConflict
            io << "reduce(#{conflict.reduce1.item.rule.lhs.display_name})/reduce(#{conflict.reduce2.item.rule.lhs.display_name})\n"

            conflict.symbols.each do |token|
              conflict.reduce1.look_ahead_sources&.dig(token)&.each do |goto|
                io << "      #{token.display_name} comes from state #{goto.from_state.id} goto by #{goto.next_sym.display_name}\n"
              end

              conflict.reduce2.look_ahead_sources&.dig(token)&.each do |goto|
                io << "      #{token.display_name} comes from state #{goto.from_state.id} goto by #{goto.next_sym.display_name}\n"
              end
            end
          else
            raise "Unknown conflict type #{conflict.type}"
          end

          io << "\n"
        end

        io << "\n"
      end

      # @rbs (IO io, Lrama::State state) -> void
      def report_shifts(io, state)
        shifts = state.term_transitions.reject(&:not_selected)

        return if shifts.empty?

        next_syms = shifts.map(&:next_sym)
        max_len = next_syms.map(&:display_name).map(&:length).max
        shifts.each do |shift|
          io << "    #{shift.next_sym.display_name.ljust(max_len)}  shift, and go to state #{shift.to_state.id}\n"
        end

        io << "\n"
      end

      # @rbs (IO io, Lrama::State state) -> void
      def report_nonassoc_errors(io, state)
        error_symbols = state.nonassoc_error_symbols.map(&:display_name)

        return if error_symbols.empty?

        max_len = error_symbols.map(&:length).max
        error_symbols.each do |name|
          io << "    #{name.ljust(max_len)}  error (nonassociative)\n"
        end

        io << "\n"
      end

      # @rbs (IO io, Lrama::State state) -> void
      def report_reduces(io, state)
        reduce_pairs = [] #: Array[[Lrama::Grammar::Symbol, Lrama::State::Action::Reduce]]

        errors = state.nonassoc_error_symbols
        state.non_default_reduces.each do |reduce|
          (reduce.selected_look_ahead.compact - errors).each do |term|
            reduce_pairs << [term, reduce]
          end
        end

        return if reduce_pairs.empty? && !state.default_reduction_rule

        max_len = [
          reduce_pairs.map(&:first).map(&:display_name).map(&:length).max || 0,
          state.default_reduction_rule ? "$default".length : 0
        ].max

        reduce_pairs.sort_by { |term, _| term.number }.each do |term, reduce|
          rule = reduce.item.rule
          io << "    #{term.display_name.ljust(max_len)}  reduce using rule #{rule.id} (#{rule.lhs.display_name})\n"
        end

        if (r = state.default_reduction_rule)
          s = "$default".ljust(max_len)

          if r.initial_rule?
            io << "    #{s}  accept\n"
          else
            io << "    #{s}  reduce using rule #{r.id} (#{r.lhs.display_name})\n"
          end
        end

        io << "\n"
      end

      # @rbs (IO io, Lrama::State state) -> void
      def report_nterm_transitions(io, state)
        return if state.nterm_transitions.empty?

        goto_transitions = state.nterm_transitions.sort_by do |goto|
          goto.next_sym.number
        end

        max_len = goto_transitions.map(&:next_sym).map do |nterm|
          nterm.name.length
        end.max
        goto_transitions.each do |goto|
          io << "    #{goto.next_sym.name.ljust(max_len)}  go to state #{goto.to_state.id}\n"
        end

        io << "\n"
      end

      # @rbs (IO io, Lrama::State state) -> void
      def report_conflict_resolutions(io, state)
        return if state.resolved_conflicts.empty?

        state.resolved_conflicts.each do |resolved|
          io << "    #{resolved.report_message}\n"
        end

        io << "\n"
      end

      # @rbs (IO io, Array[Counterexamples::Example] examples) -> void
      def report_counterexamples(io, examples)
        examples.each do |example|
          is_shift_reduce = example.type == :shift_reduce
          items = if is_shift_reduce
            [example.path2_item, example.path1_item]
          else
            [example.path1_item, example.path2_item]
          end.uniq

          io << "    #{example.conflict_description}:\n"
          items.each do |item|
            io << "        #{item}\n"
          end
          example.each_line { |line| io << "      #{line}\n" }
        end
      end

      # @rbs (IO io, Lrama::State state, Lrama::States states) -> void
      def report_verbose_info(io, state, states)
        report_direct_read_sets(io, state, states)
        report_reads_relation(io, state, states)
        report_read_sets(io, state, states)
        report_includes_relation(io, state, states)
        report_lookback_relation(io, state, states)
        report_follow_sets(io, state, states)
        report_look_ahead_sets(io, state, states)
      end

      # @rbs (IO io, Lrama::State state, Lrama::States states) -> void
      def report_direct_read_sets(io, state, states)
        io << "  [Direct Read sets]\n"
        direct_read_sets = states.direct_read_sets

        state.nterm_transitions.each do |goto|
          terms = direct_read_sets[goto]
          next unless terms && !terms.empty?

          str = terms.map(&:name).join(", ")
          io << "    read #{goto.next_sym.name}  shift #{str}\n"
        end

        io << "\n"
      end

      # @rbs (IO io, Lrama::State state, Lrama::States states) -> void
      def report_reads_relation(io, state, states)
        io << "  [Reads Relation]\n"

        state.nterm_transitions.each do |goto|
          goto2 = states.reads_relation[goto]
          next unless goto2

          goto2.each do |goto2|
            next unless states.include?(goto2.from_state)
            io << "    (State #{goto2.from_state.id}, #{goto2.next_sym.name})\n"
          end
        end

        io << "\n"
      end

      # @rbs (IO io, Lrama::State state, Lrama::States states) -> void
      def report_read_sets(io, state, states)
        io << "  [Read sets]\n"
        read_sets = states.read_sets

        state.nterm_transitions.each do |goto|
          terms = read_sets[goto]
          next unless terms && !terms.empty?

          terms.each do |sym|
            io << "    #{sym.name}\n"
          end
        end

        io << "\n"
      end

      # @rbs (IO io, Lrama::State state, Lrama::States states) -> void
      def report_includes_relation(io, state, states)
        io << "  [Includes Relation]\n"

        state.nterm_transitions.each do |goto|
          gotos = states.includes_relation[goto]
          next unless gotos

          gotos.each do |goto2|
            next unless states.include?(goto2.from_state)
            io << "    (State #{state.id}, #{goto.next_sym.name}) -> (State #{goto2.from_state.id}, #{goto2.next_sym.name})\n"
          end
        end

        io << "\n"
      end

      # @rbs (IO io, Lrama::State state, Lrama::States states) -> void
      def report_lookback_relation(io, state, states)
        io << "  [Lookback Relation]\n"

        if (by_rule = states.lookback_relation[state.id])
          states.rules.each do |rule|
            gotos = by_rule[rule.id]
            next unless gotos

            gotos.each do |goto2|
              next unless states.include?(goto2.from_state)
              io << "    (Rule: #{rule.display_name}) -> (State #{goto2.from_state.id}, #{goto2.next_sym.name})\n"
            end
          end
        end

        io << "\n"
      end

      # @rbs (IO io, Lrama::State state, Lrama::States states) -> void
      def report_follow_sets(io, state, states)
        io << "  [Follow sets]\n"
        follow_sets = states.follow_sets

        state.nterm_transitions.each do |goto|
          terms = follow_sets[goto]
          next unless terms

          terms.each do |sym|
            io << "    #{goto.next_sym.name} -> #{sym.name}\n"
          end
        end

        io << "\n"
      end

      # @rbs (IO io, Lrama::State state, Lrama::States states) -> void
      def report_look_ahead_sets(io, state, states)
        io << "  [Look-Ahead Sets]\n"
        look_ahead_rules = [] #: Array[[Lrama::Grammar::Rule, Array[Lrama::Grammar::Symbol]]]

        if (by_rule = states.la[state.id])
          states.rules.each do |rule|
            syms = by_rule[rule.id]
            next unless syms

            look_ahead_rules << [rule, syms]
          end
        end

        return if look_ahead_rules.empty?

        max_len = look_ahead_rules.flat_map { |_, syms| syms.map { |s| s.name.length } }.max

        look_ahead_rules.each do |rule, syms|
          syms.each do |sym|
            io << "    #{sym.name.ljust(max_len)}  reduce using rule #{rule.id} (#{rule.lhs.name})\n"
          end
        end

        io << "\n"
      end
    end
  end
end
