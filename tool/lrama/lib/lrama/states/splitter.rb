# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class States
    # IELR(1) state splitting on compact LALR(1) states. Definition numbers refer to
    # Denny and Malloy, "The IELR(1) algorithm for generating minimal LR(1) parser
    # tables for non-LR(1) grammars with conflict resolution", Sections 3.3-3.6.
    # https://doi.org/10.1016/j.scico.2009.08.001
    class Splitter
      # @rbs!
      #   type contribution_matrix = Array[Integer]
      #   @lalr: LalrAutomaton
      #   @isocores: Isocores?

      EMPTY = [] #: Array[untyped]
      EMPTY.freeze

      require_relative "splitter/inadequacy_manifestation"
      require_relative "splitter/goto_follows"
      require_relative "splitter/lalr_automaton"
      require_relative "splitter/always_lookaheads"
      require_relative "splitter/lanes"
      require_relative "splitter/annotation_lists"
      autoload :LookaheadSetFilters, File.expand_path("splitter/lookahead_set_filters", File.dirname(__FILE__))
      autoload :Transitions, File.expand_path("splitter/transitions", File.dirname(__FILE__))
      autoload :LookaheadsRecomputed, File.expand_path("splitter/lookaheads_recomputed", File.dirname(__FILE__))
      autoload :Isocores, File.expand_path("splitter/isocores", File.dirname(__FILE__))
      autoload :ReductionLookaheads, File.expand_path("splitter/reduction_lookaheads", File.dirname(__FILE__))

      # Definition 3.27 (inadequacy_lists). Only reductions can lose lookaheads
      # during splitting. Keep one copy per reduction, not one per token.
      attr_reader :lalr_reductions #: Hash[State, Array[State::Action::Reduce]]

      # State IDs in redirect order, for the predecessor lists in IELR reports.
      attr_reader :redirects #: Array[[Integer, Integer]]

      # Section 3.8.1 (Phase 3 orphans). A redirect does not retract tokens
      # that have already reached the previous isocore.
      attr_reader :phase_3_lookaheads #: Array[[Array[Bitmap::bitmap], Array[Bitmap::bitmap]]?]

      # Lookahead sets of the reductions of the states which have isocores, after
      # states are split: for the ID of a state, the bitmaps of its reductions in
      # the order of State#reduces. The lookahead sets of the other states are the
      # same as the ones of LALR.
      attr_reader :look_aheads #: Hash[Integer, Array[Bitmap::bitmap]]

      # States must be numbered by their position in creation order and have the
      # compact form, and lookaheads must be the ones of the states.
      # `creators[id]` is the ID of the state whose transition created the state.
      #
      # `closure_bits[nterm]` is the bitmap of the IDs of the rules in the closure of
      # an item whose dot is before the nonterminal.
      #
      # @rbs (Array[State] states, Lookaheads lookaheads, Grammar grammar, Array[Integer] creators, Array[Bitmap::bitmap] closure_bits) -> void
      def initialize(states, lookaheads, grammar, creators, closure_bits)
        @lalr = LalrAutomaton.new(states, lookaheads, grammar, creators, closure_bits)
        @lalr_reductions = {}
        @redirects = []
        @phase_3_lookaheads = []
        @look_aheads = {}
      end

      # Sections 3.4-3.6 (Phases 2-4)
      #
      # Splits states and appends the new states to `states`. Returns false if no state is split.
      #
      # @rbs () -> bool
      def split
        annotations = AnnotationLists.new(@lalr)
        @lalr_reductions = annotations.lalr_reductions
        return false unless annotations.compute

        filters = LookaheadSetFilters.new(@lalr)
        return false unless filters.compute(annotations)

        isocores = @isocores = Isocores.new(@lalr, filters)
        return false unless isocores.split_states

        isocores.apply
        @look_aheads = ReductionLookaheads.new(@lalr, isocores).compute
        @redirects = isocores.transitions.redirects
        @phase_3_lookaheads = isocores.phase_3_lookaheads
        true
      end

      # @rbs (Integer id) -> bool
      def split_state?(id)
        isocores = @isocores
        isocores ? isocores.split_state?(id) : false
      end
    end
  end
end
