# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class States
    class Splitter
      # Definitions 3.41 and 3.46. Bound propagation by the current transition in split_states.
      class LookaheadsRecomputed
        # @rbs!
        #   @lalr: LalrAutomaton
        #   @states: Array[State]
        #   @creators: Array[Integer]
        #   @main_state: Integer
        #   @main_sym: Integer
        #   @bounds: Array[Integer?]
        #   @bound_stamps: Array[Integer?]
        #   @stamp: Integer

        # @rbs (LalrAutomaton lalr) -> void
        def initialize(lalr)
          @lalr = lalr
          @states = lalr.states
          @creators = lalr.creators
          @bounds = []
          @bound_stamps = []
          @stamp = 0
        end

        # The bounds are valid for all recursive merges of this transition.
        #
        # @rbs (Integer state, Integer sym) -> void
        def advance(state, sym)
          @main_state = state
          @main_sym = sym
          @stamp += 1
        end

        # The smallest number of the symbols by which the state of LALR transits to a state
        # which the main loop of split_states has not reached, or nil if there is not.
        # Stop propagation at this transition (Definition 3.46, lines 13-14).
        #
        # @rbs (Integer lalr_isocore) -> Integer?
        def first_unrecomputed_symbol(lalr_isocore)
          main = @main_state
          return nil if lalr_isocore < main
          return @bounds[lalr_isocore] if @bound_stamps[lalr_isocore] == @stamp

          @bound_stamps[lalr_isocore] = @stamp
          state = @states[lalr_isocore]
          creators = @creators
          main_sym = @main_sym
          bound = nil #: Integer?
          # Both transition lists are in ascending symbol order. The first
          # unrecomputed kernel transition bounds the search in the shared closure.
          own_syms = @lalr.own_syms(state)
          own_dests = @lalr.own_dests(state)
          i = 0
          size = own_syms.size
          while i < size
            sym = own_syms[i]
            creator = creators[own_dests[i].id]
            if creator > main || (creator == main && sym > main_sym)
              bound = sym
              break
            end
            i += 1
          end
          if (sc = state.shared_closure)
            bound = first_unrecomputed_closure_symbol(sc, own_syms, bound)
          end
          @bounds[lalr_isocore] = bound
        end

        private

        # Definition 3.46 (merge_lookaheads), lines 13-14
        #
        # A shared transition only counts if a kernel item does not override it.
        #
        # @rbs (State::SharedClosure sc, Array[Integer] own_syms, Integer? bound) -> Integer?
        def first_unrecomputed_closure_symbol(sc, own_syms, bound)
          syms = sc.syms
          dests = sc.dests
          creators = @creators
          main = @main_state
          main_sym = @main_sym
          i = 0
          size = syms.size
          while i < size
            sym = syms[i]
            break if bound && sym >= bound
            dest = dests[i]
            i += 1
            next unless dest

            creator = creators[dest.id]
            next if creator < main || (creator == main && sym <= main_sym)
            return sym unless own_syms.include?(sym)
          end
          bound
        end
      end
    end
  end
end
