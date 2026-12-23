# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class States
    class Splitter
      # Find tokens common to every context of a kernel item.
      class AlwaysLookaheads
        # @rbs!
        #   @states: Array[State]
        #   @lookaheads: Lookaheads
        #   @rules: Array[Grammar::Rule]
        #   @term_count: Integer
        #   @always_stack: Array[Integer]
        #   @always_known: Array[Array[Bitmap::bitmap?]?]
        #   @always_lookaheads: Array[Array[Bitmap::bitmap?]?]
        #   @always_seconds: Array[Hash[Array[State], Array[Bitmap::bitmap]]?]
        #   @predecessor_always_follows: Array[Hash[Integer, Array[Bitmap::bitmap]]?]
        #   @leading_nterms: Array[Bitmap::bitmap?]
        #   @closure_bits: Array[Bitmap::bitmap]
        #   @closure_follows: Array[Bitmap::bitmap?]
        #   @first_terms: Array[Bitmap::bitmap?]
        #   @lalr: LalrAutomaton

        attr_reader :constants #: Array[Array[Bitmap::bitmap]?]

        # @rbs (LalrAutomaton lalr) -> void
        def initialize(lalr)
          @lalr = lalr
          @states = lalr.states
          @lookaheads = lalr.lookaheads
          @closure_bits = lalr.closure_bits
          @closure_follows = []
          @first_terms = []
          @leading_nterms = []
          @rules = lalr.grammar.rules
          @term_count = lalr.grammar.terms.size
          @constants = []
          @always_stack = []
          @always_known = []
          @always_lookaheads = []
          @always_seconds = []
          @predecessor_always_follows = []
        end

        # A lane ends here for tokens present in every context. Keep them for Phase 3.
        #
        # @rbs (Integer state_id, Integer index, Bitmap::bitmap tokens) -> Bitmap::bitmap
        def variable_tokens(state_id, index, tokens)
          constants = @constants[state_id]
          tokens &= ~constants[index] if constants
          return 0 if tokens == 0

          constant = always_lookaheads(state_id, index, tokens)
          if constant != 0
            constants ||= @constants[state_id] = Array.new(@states[state_id].kernels.size, 0)
            constants[index] |= constant
          end
          tokens ^ constant
        end

        private

        # The tokens which are in the lookahead set of the kernel item in every context:
        # the lookahead sets of all isocores of the state have them, when the state
        # has an annotation for which they matter. always_follows(p, A) is the one of
        # the IELR paper.
        #
        #   always(q, B: X . b)   = AND { always_follows(p, B)                     | p in pred(q) }
        #   always(q, B: a X . b) = AND { always(p, B: a . X b) & L(p, B: a . X b) | p in pred(q) }   (a is not empty)
        #
        # In the second case the kernel item of a predecessor gets the annotation only
        # for the tokens of its lookahead set L of LALR. The sets are computed only
        # for the tokens which are asked.
        #
        # @rbs (Integer state_id, Integer index, Bitmap::bitmap tokens) -> Bitmap::bitmap
        def always_lookaheads(state_id, index, tokens)
          state = @states[state_id]
          kernel = state.kernels[index]
          position = kernel.position
          return 0 if position < 1

          case position
          when 1
            return predecessor_always_follows(state, kernel.lhs_num, tokens)
          when 2
            return always_second_lookaheads(state_id, kernel, tokens)
          end

          # Rules can be long, so visit the items before the dot with a stack.
          stack = @always_stack
          stack << state_id << index
          until stack.empty?
            id = stack[-2]
            item_index = stack[-1]
            depth = stack.size
            known = (@always_known[id] ||= [])
            covered = known[item_index] || 0
            if (covered & tokens) != tokens
              value = predecessor_always_lookaheads(id, item_index, tokens, stack)
              # Pending predecessors can only shrink the intersection.
              next if value != 0 && stack.size > depth

              values = (@always_lookaheads[id] ||= [])
              known[item_index] = covered | tokens
              values[item_index] = (values[item_index] || 0) & ~tokens | value
            end
            while stack.size >= depth
              stack.pop
              stack.pop
            end
          end
          value = (@always_lookaheads[state_id] || raise)[index] #: Bitmap::bitmap
          value & tokens
        end

        # Intersect known predecessors and schedule those whose earlier item is
        # still needed. A missing item makes the intersection empty.
        #
        # @rbs (Integer id, Integer index, Bitmap::bitmap tokens, Array[Integer] stack) -> Bitmap::bitmap
        def predecessor_always_lookaheads(id, index, tokens, stack)
          preds = @lalr.kernel_preds[id]
          return 0 unless preds

          kernel = @states[id].kernels[index]
          value = tokens
          preds.each do |pred|
            pred_index = @lalr.previous_item_index(pred, kernel)
            return 0 unless pred_index

            if kernel.position == 3
              value &= always_second_lookaheads(pred.id, pred.kernels[pred_index], value)
            elsif ((@always_known.dig(pred.id, pred_index) || 0) & tokens) == tokens
              known = (@always_lookaheads[pred.id] || raise)[pred_index] #: Bitmap::bitmap
              value &= known
            else
              stack << pred.id << pred_index
              next
            end
            value &= @lookaheads.value(@lookaheads.kernel_node(pred, pred_index))
            return 0 if value == 0
          end
          value
        end

        # always_lookaheads of a kernel item after the second symbol of a rule.
        # The kernel items of the predecessors are after the first symbol. Such
        # items of the same left-hand side in a state have the same lookahead set,
        # so the result is shared by the states which have the same predecessors.
        #
        # @rbs (Integer state_id, State::Item kernel, Bitmap::bitmap tokens) -> Bitmap::bitmap
        def always_second_lookaheads(state_id, kernel, tokens)
          preds = @lalr.kernel_preds[state_id]
          return 0 unless preds

          nterm = kernel.lhs_num
          memo = ((@always_seconds[nterm] ||= {})[preds] ||= [0, 0])
          unknown = tokens & ~memo[0]
          if unknown != 0
            lookaheads = @lookaheads
            value = unknown
            preds.each do |pred|
              pred_index = @lalr.previous_item_index(pred, kernel)
              unless pred_index
                value = 0
                break
              end
              value &= lookaheads.value(lookaheads.kernel_node(pred, pred_index))
              break if value == 0
              value = predecessor_always_follows(pred, nterm, value)
              break if value == 0
            end
            memo[0] |= unknown
            memo[1] |= value
          end
          memo[1] & tokens
        end

        # The tokens which always follow the transition by the nonterminal in every predecessor of the state.
        #
        # @rbs (State state, Integer nterm, Bitmap::bitmap tokens) -> Bitmap::bitmap
        def predecessor_always_follows(state, nterm, tokens)
          id = state.id
          return 0 if id == 0

          cache = (@predecessor_always_follows[id] ||= {})
          memo = (cache[nterm] ||= [0, 0])
          unknown = tokens & ~memo[0]
          return memo[1] & tokens if unknown == 0

          # Every predecessor comes to the state by the accessing symbol X, and what
          # can be read in the state follows X there. It also follows the nonterminal
          # when X derives the nonterminal at the beginning of X.
          value = unknown & (@closure_follows[nterm] ||= closure_follows(nterm))
          if value != unknown
            accessing = state.accessing_symbol.number
            if nterm == accessing || (accessing >= @term_count && (@leading_nterms[accessing] ||= leading_nterms(accessing))[nterm] == 1)
              value |= unknown & @lookaheads.read_set(state)
            end
          end
          if value != unknown
            value = unknown
            (@lalr.kernel_preds[id] || EMPTY).each do |pred|
              value &= @lalr.goto_dependencies(pred, nterm)[0]
              break if value == 0
            end
            if value != 0 && (list = @lalr.closure_preds[id])
              value = closure_predecessor_always_follows(list, nterm, value)
            end
          end
          memo[0] |= unknown
          memo[1] |= value
          memo[1] & tokens
        end

        # Intersect always_follows over the predecessors sharing each closure.
        #
        # @rbs (Array[untyped] list, Integer nterm, Bitmap::bitmap value) -> Bitmap::bitmap
        def closure_predecessor_always_follows(list, nterm, value)
          i = 0
          size = list.size
          while i < size
            sc = list[i] #: State::SharedClosure
            ci = list[i + 1] #: Integer
            i += 2
            info = @lalr.cached_goto_follows(sc, nterm)
            unless info
              # closure_reads follows the transition in all states of the closure.
              next if value & ~@lookaheads.closure_reads(sc, nterm) == 0
              info = @lalr.goto_follows(sc, nterm)
            end
            if sc.impure[ci]
              value = impure_closure_always_follows(sc, sc.syms[ci], info, value)
            else
              value &= info.always_follows
            end
            return 0 if value == 0
          end
          value
        end

        # Exclude states whose kernel transitions override the shared transition.
        #
        # @rbs (State::SharedClosure sc, Integer sym, GotoFollows info, Bitmap::bitmap value) -> Bitmap::bitmap
        def impure_closure_always_follows(sc, sym, info, value)
          rest = sc.states.size
          info.dependencies.each do |id, (follows, _)|
            next if @lalr.own_syms(@lalr.states[id]).include?(sym)

            value &= follows
            return 0 if value == 0
            rest -= 1
          end
          # States without dependencies contribute only closure_reads.
          rest -= sc.states.count { |pred| @lalr.own_syms(pred).include?(sym) }
          rest > 0 ? value & info.closure_reads : value
        end

        # Terms which can be read after the transition by the nonterminal from any
        # state: the ones after the nonterminal in the rules of its own closure, like
        # `t` of a left recursive rule `A: A t ...`. A closure with a rule of the
        # nonterminal has all of these rules.
        #
        # @rbs (Integer nterm) -> Bitmap::bitmap
        def closure_follows(nterm)
          rules = @rules
          value = 0
          # Scan from the lowest bit so each index is a rule id.
          str = (@closure_bits[nterm] || 0).to_s(2).reverse!
          i = -1
          while (i = str.index("1", i + 1))
            rhs = rules[i].rhs
            next unless rhs.size > 1 && rhs[0].number == nterm

            following = rhs[1]
            if following.term
              value |= 1 << following.number
            else
              value |= (@first_terms[following.number] ||= first_terms(following.number))
            end
          end
          value
        end

        # Terms at the beginning of the rules in the closure of the nonterminal.
        # They can be shifted where the dot is before the nonterminal.
        #
        # @rbs (Integer nterm) -> Bitmap::bitmap
        def first_terms(nterm)
          rules = @rules
          value = 0
          str = (@closure_bits[nterm] || 0).to_s(2).reverse!
          i = -1
          while (i = str.index("1", i + 1))
            first = rules[i].rhs[0]
            value |= 1 << first.number if first && first.term
          end
          value
        end

        # Nonterminals which the nonterminal derives at its beginning followed only by
        # nullable symbols, as a bitmap of symbol numbers. What follows the nonterminal
        # follows them too, in every state which has the rules of the nonterminal in
        # its closure.
        #
        # @rbs (Integer nterm) -> Bitmap::bitmap
        def leading_nterms(nterm)
          rules = @rules
          # The rules of the closure whose right-hand side is a nonterminal and nullable symbols.
          edges = {} #: Hash[Integer, Array[Integer]]
          str = (@closure_bits[nterm] || 0).to_s(2).reverse!
          i = -1
          while (i = str.index("1", i + 1))
            rule = rules[i]
            rhs = rule.rhs
            first = rhs[0]
            next unless first && !first.term

            j = 1
            size = rhs.size
            j += 1 while j < size && rhs[j].nullable
            (edges[rule.lhs.number] ||= []) << first.number if j == size
          end
          value = 0
          stack = [nterm]
          while (from = stack.pop)
            list = edges[from]
            next unless list

            list.each do |to|
              next if value[to] == 1
              value |= 1 << to
              stack << to
            end
          end
          value
        end
      end
    end
  end
end
