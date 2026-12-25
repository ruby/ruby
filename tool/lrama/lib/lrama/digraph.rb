# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  # Digraph Algorithm of https://dl.acm.org/doi/pdf/10.1145/69622.357187 (P. 625)
  #
  # Digraph is an algorithm for graph data structure.
  # The algorithm efficiently traverses SCC (Strongly Connected Component) of graph
  # and merges nodes attributes within the same SCC.
  #
  # `compute_read_sets` and `compute_follow_sets` have the same structure.
  # Graph of gotos and attributes of gotos are given then compute propagated attributes for each node.
  #
  # In the case of `compute_read_sets`:
  #
  # * Set of gotos is nodes of graph
  # * `reads_relation` is edges of graph
  # * `direct_read_sets` is nodes attributes
  #
  # In the case of `compute_follow_sets`:
  #
  # * Set of gotos is nodes of graph
  # * `includes_relation` is edges of graph
  # * `read_sets` is nodes attributes
  #
  #
  # @rbs generic X < Object -- Type of a node
  # @rbs generic Y < _Or    -- Type of attribute sets assigned to a node which should support merge operation (#| method)
  class Digraph
    # TODO: rbs-inline 0.11.0 doesn't support instance variables.
    #       Move these type declarations above instance variable definitions, once it's supported.
    #       see: https://github.com/soutaro/rbs-inline/pull/149
    #
    # @rbs!
    #   interface _Or
    #     def |: (self) -> self
    #   end
    #   @sets: Array[X]
    #   @relation: Hash[X, Array[X]]
    #   @base_function: Hash[X, Y]
    #   @stack: Array[X]
    #   @h: Hash[X, (Integer|Float)?]
    #   @result: Hash[X, Y]

    # The same algorithm for graphs whose nodes are numbered from 0 and whose
    # attributes are bitmaps. See Bitmaps.
    #
    # @rbs relation: Array[Array[Integer]?] -- Edges of each node
    # @rbs values: Array[Integer] -- Attributes of nodes. They are overwritten by the results.
    # @rbs roots: Array[Integer] | Range[Integer] -- Nodes to start traversals from
    # @rbs return: Array[Integer]
    def self.compute_bitmaps(relation, values, roots)
      Bitmaps.new(relation, values).solve(roots)
      values
    end

    # Digraph for nodes which are numbered from 0. Edges and attributes are
    # held in arrays indexed by the node number, and the attribute of a node
    # is an Integer used as a bitmap.
    #
    # The graph can be solved incrementally. `solve` computes only the nodes
    # which are reachable from the given nodes and not solved yet, so nodes
    # can be added after other nodes are solved as long as no solved node
    # gets a new edge.
    class Bitmaps
      INFINITY = 1 << 60 #: Integer

      attr_reader :relation #: Array[Array[Integer]?]
      attr_reader :values #: Array[Integer]

      # @rbs relation: Array[Array[Integer]?] -- R in the paper. Edges of each node.
      # @rbs values: Array[Integer] -- F' in the paper. Overwritten by F of solved nodes.
      # @rbs return: void
      def initialize(relation = [], values = [])
        @relation = relation
        @values = values
        # N in the paper. 0 or nil for unvisited nodes.
        @h = [] #: Array[Integer?]
        # S in the paper
        @stack = [] #: Array[Integer]
      end

      # @rbs (Integer value, Array[Integer]? successors) -> Integer
      def add(value, successors)
        @values << value
        @relation << successors
        @values.size - 1
      end

      # @rbs (Integer node) -> bool
      def solved?(node)
        @h[node] == INFINITY
      end

      # @rbs (Array[Integer] | Range[Integer] roots) -> void
      def solve(roots)
        relation = @relation
        values = @values
        h = @h
        stack = @stack
        infinity = INFINITY
        # Traversal frames: node, its depth and the index of the next successor.
        nodes = [] #: Array[Integer]
        depths = [] #: Array[Integer]
        indexes = [] #: Array[Integer]

        roots.each do |root|
          next if h[root]

          unless relation[root]
            h[root] = infinity
            next
          end

          stack << root
          h[root] = stack.size
          nodes << root
          depths << stack.size
          indexes << 0

          until nodes.empty?
            x = nodes[-1]
            successors = relation[x] #: Array[Integer]
            i = indexes[-1]
            if i < successors.size
              indexes[-1] = i + 1
              y = successors[i]
              hy = h[y]
              if hy.nil?
                if relation[y]
                  stack << y
                  h[y] = stack.size
                  nodes << y
                  depths << stack.size
                  indexes << 0
                  next
                end
                # A node without successors is a SCC by itself.
                h[y] = infinity
              elsif hy < h[x]
                h[x] = hy
              end
              values[x] |= values[y] # F x = F x + F y
            else
              nodes.pop
              indexes.pop
              d = depths.pop
              hx = h[x] #: Integer
              if hx == d
                value = values[x]
                while true
                  z = stack.pop #: Integer
                  h[z] = infinity
                  break if z == x
                  values[z] = value # F (Top of S) = F x
                end
              end
              unless nodes.empty?
                parent = nodes[-1]
                h[parent] = hx if hx < h[parent]
                values[parent] |= values[x]
              end
            end
          end
        end
      end
    end

    # @rbs sets: Array[X] -- Nodes of graph
    # @rbs relation: Hash[X, Array[X]] -- Edges of graph
    # @rbs base_function: Hash[X, Y] -- Attributes of nodes
    # @rbs return: void
    def initialize(sets, relation, base_function)

      # X in the paper
      @sets = sets

      # R in the paper
      @relation = relation

      # F' in the paper
      @base_function = base_function

      # S in the paper
      @stack = []

      # N in the paper
      @h = Hash.new(0)

      # F in the paper
      @result = {}

      # Use the same node equality for traversal and attribute lookup.
      if base_function.compare_by_identity?
        @h.compare_by_identity
        @result.compare_by_identity
      end
    end

    # @rbs () -> Hash[X, Y]
    def compute
      @sets.each do |x|
        next if @h[x] != 0
        traverse(x)
      end

      return @result
    end

    private

    # @rbs (X x) -> void
    def traverse(x)
      # Keep traversal frames separate from the stack of unfinished SCCs.
      frames = [[x, 0, 0]] #: Array[[X, Integer, Integer]]

      while (frame = frames.last)
        # @type var index: Integer
        x, d, index = frame
        if d == 0
          @stack.push(x)
          frame[1] = d = @stack.count
          @h[x] = d
          @result[x] = @base_function[x] # F x = F' x
        end

        successors = @relation[x]
        if successors && index < successors.length
          y = successors[index]
          if @h[y] == 0
            frames << [y, 0, 0]
            next
          end

          @h[x] = [@h[x], @h[y]].min
          @result[x] |= @result[y] # F x = F x + F y
          frame[2] = index + 1
        else
          if @h[x] == d
            while (z = @stack.pop) do
              @h[z] = Float::INFINITY
              break if z.equal?(x)
              @result[z] = @result[x] # F (Top of S) = F x
            end
          end

          frames.pop
        end
      end
    end
  end
end
