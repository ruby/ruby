# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class State
    # The closure of a state depends only on the set of nonterminals after the
    # dot of its kernel items, so many states have exactly the same closure.
    # The items of the closure and everything derived only from them, such as
    # the transitions which no kernel item takes part in, are computed once
    # and shared by these states.
    class SharedClosure
      # Items at position 0 in rule id order.
      attr_reader :items #: Array[Item]
      # Items of empty rules.
      attr_reader :empty_items #: Array[Item]
      # Numbers of the symbols which closure items transit by, in ascending order.
      attr_reader :syms #: Array[Integer]
      # Kernel items of the destination of each symbol, when no kernel item of
      # a state transits by the symbol.
      attr_reader :to_items #: Array[Array[Item]]
      # Keys of to_items for the lookup of existing states.
      attr_reader :keys #: Array[Integer]
      # Destination state of each symbol. An entry is nil until a state whose
      # kernel items do not transit by the symbol is found.
      attr_reader :dests #: Array[State?]
      # Symbol number to the index of syms.
      attr_reader :index #: Hash[Integer, Integer]
      # Symbols whose destination is not created yet, in ascending order.
      attr_accessor :unresolved #: Array[Integer]
      # The number of terminal symbols in syms. They are placed first.
      attr_reader :term_count #: Integer

      # The following ones are used by States::Lookaheads.

      # Nonterminals which have a node: left-hand sides of closure items in
      # the order of items, then the other nonterminals after the dot.
      attr_reader :nterms #: Array[Integer]
      # Nonterminal number to the index of nterms.
      attr_reader :nterm_index #: Hash[Integer, Integer]
      # Pairs of indexes of nterms `[A, B, ...]` for each closure item
      # `B: • A γ` where γ is nullable: what follows B also follows A.
      attr_reader :internal #: Array[Integer]
      # Indexes of syms which are nullable nonterminals.
      attr_reader :nullable_indexes #: Array[Integer]

      # The following ones depend on the automaton, and are reset for each Lookaheads.

      attr_reader :owner #: Object?
      # States which have this closure.
      attr_reader :states #: Array[State]
      # Whether a kernel item of some state transits by the symbol of syms.
      attr_reader :impure #: Array[bool]
      # The first node of nterms.
      attr_accessor :node #: Integer
      # For each of nterms, the bitmap of symbol numbers of nterms which it reaches by `internal`.
      attr_accessor :reach #: Array[Bitmap::bitmap]?
      # For each of nterms, the union of the read sets of dests of the reachable nterms.
      attr_accessor :reads #: Array[Bitmap::bitmap]?

      # @rbs (Array[Item] items, Array[Item] empty_items, Array[Integer] syms, Array[Array[Item]] to_items, Array[Integer] keys, Integer term_count) -> void
      def initialize(items, empty_items, syms, to_items, keys, term_count)
        @items = items
        @empty_items = empty_items
        @syms = syms
        @to_items = to_items
        @keys = keys
        @term_count = term_count
        @dests = Array.new(syms.size)
        @unresolved = syms
        index = {} #: Hash[Integer, Integer]
        i = -1
        syms.each { |sym| index[sym] = (i += 1) }
        @index = index
      end

      # @rbs (Object owner, Integer term_count, Array[bool] nullable) -> void
      def prepare_look_ahead(owner, term_count, nullable)
        @owner = owner
        @states = []
        @impure = Array.new(@syms.size, false)
        @reach = nil
        @reads = nil
        @nullable_dests = nil
        return if @nterms

        nterms = [] #: Array[Integer]
        nterm_index = {} #: Hash[Integer, Integer]
        @items.each do |item|
          lhs = item.lhs_num
          next if nterm_index[lhs]
          nterm_index[lhs] = nterms.size
          nterms << lhs
        end
        nullable_indexes = [] #: Array[Integer]
        i = @term_count
        size = @syms.size
        while i < size
          sym = @syms[i]
          unless nterm_index[sym]
            nterm_index[sym] = nterms.size
            nterms << sym
          end
          nullable_indexes << i if nullable[sym]
          i += 1
        end

        internal = [] #: Array[Integer]
        seen = {} #: Hash[Integer, bool]
        count = nterms.size
        @items.each do |item|
          n = item.next_num
          next if n < term_count || !item.rest_nullable?
          from = nterm_index[n] #: Integer
          to = nterm_index[item.lhs_num] #: Integer
          key = from * count + to
          next if from == to || seen[key]
          seen[key] = true
          internal << from << to
        end

        @nterms = nterms
        @nterm_index = nterm_index
        @internal = internal
        @nullable_indexes = nullable_indexes
      end

      # IDs of the destinations of nullable nonterminals. All of them must be resolved.
      #
      # @rbs () -> Array[Integer]
      def nullable_dests
        @nullable_dests ||= @nullable_indexes.map { |i| (@dests[i] || raise).id }.freeze
      end

      # Bitmap of the terminal symbols which closure items shift.
      #
      # @rbs () -> Bitmap::bitmap
      def term_bits
        @term_bits ||= begin
          bits = 0
          i = 0
          while i < @term_count
            bits |= 1 << @syms[i]
            i += 1
          end
          bits
        end
      end
    end
  end
end
