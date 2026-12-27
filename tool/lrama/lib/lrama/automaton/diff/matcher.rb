# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module Automaton
    module Diff
      Matching = Struct.new(
        :pairs,         #: Hash[Integer, Integer]
        :kinds,         #: Hash[Integer, Symbol]
        :split,         #: Array[Integer]
        :merged,        #: Array[Integer]
        :unmatched_old, #: Array[Integer]
        :unmatched_new, #: Array[Integer]
        keyword_init: true
      )

      class Matcher
        STAGES = [:kernel, :isocore, :path, :similar].freeze #: Array[Symbol]
        CANDIDATE_LIMIT = 1_000_000

        # @rbs!
        #   type nodes = Hash[Integer, Node]
        #   type paths = Hash[Integer, Integer]
        #   type path_ids = Hash[[Integer, String], Integer]
        #   type candidate = [Float, Integer, Integer]
        #   @paths: [paths, paths]?

        # @rbs (Graph old_graph, Graph new_graph, ?stages: Array[Symbol], ?similarity: Float) -> void
        def initialize(old_graph, new_graph, stages: STAGES, similarity: 0.5)
          @old_nodes = old_graph.states_by_id
          @new_nodes = new_graph.states_by_id
          @stages = stages
          @similarity = similarity
        end

        # @rbs () -> Matching
        def match
          @old = @old_nodes.dup
          @new = @new_nodes.dup
          @pairs = {} #: Hash[Integer, Integer]
          @kinds = {} #: Hash[Integer, Symbol]
          @split = [] #: Array[Integer]
          @merged = [] #: Array[Integer]

          pair(0, 0, :initial)
          match_kernels if @stages.include?(:kernel) || @stages.include?(:isocore)
          if !@old.empty? && !@new.empty?
            match_paths(@old.values, @new.values, :path) if @stages.include?(:path)
            match_similar if @stages.include?(:similar)
          end
          Matching.new(pairs: @pairs, kinds: @kinds, split: @split.sort, merged: @merged.sort,
                       unmatched_old: @old.keys.sort, unmatched_new: @new.keys.sort)
        end

        private

        # @rbs (Integer old_id, Integer new_id, Symbol kind) -> void
        def pair(old_id, new_id, kind)
          @pairs[old_id] = new_id
          @kinds[old_id] = kind
          @old.delete(old_id)
          @new.delete(new_id)
        end

        # @rbs () -> void
        def match_kernels
          new_groups = @new.values.group_by(&:kernel)
          @old.values.group_by(&:kernel).each do |kernel, old_group|
            new_group = new_groups[kernel]
            next unless new_group
            if old_group.one? && new_group.one?
              pair(old_group.fetch(0).id, new_group.fetch(0).id, :kernel) if @stages.include?(:kernel)
            elsif @stages.include?(:isocore)
              match_isocores(old_group, new_group)
            end
          end
        end

        # @rbs (nodes nodes, path_ids ids) -> paths
        def access_paths(nodes, ids)
          paths = { 0 => 0 } #: paths
          queue = [0]
          queue.each do |id|
            nodes.fetch(id).transitions.sort_by(&:symbol).each do |transition|
              next if paths.key?(transition.to)
              paths[transition.to] = ids[[paths.fetch(id), transition.symbol]]
              queue << transition.to
            end
          end
          paths
        end

        # @rbs (Array[Node] old_group, Array[Node] new_group, Symbol kind) -> void
        def match_paths(old_group, new_group, kind)
          old_paths, new_paths = @paths ||= begin
            # Share IDs so the same symbol sequence has one identity in both automata.
            ids = Hash.new { |table, step| table[step] = table.size + 1 } #: path_ids
            [access_paths(@old_nodes, ids), access_paths(@new_nodes, ids)]
          end
          by_path = {} #: Hash[Integer, Integer]
          new_group.each do |node|
            path = new_paths[node.id]
            by_path[path] = node.id if path
          end
          old_group.each do |node|
            path = old_paths[node.id]
            next unless path
            new_id = by_path[path]
            pair(node.id, new_id, kind) if new_id
          end
        end

        # @rbs (Array[Node] old_group, Array[Node] new_group) -> void
        def match_isocores(old_group, new_group)
          match_paths(old_group, new_group, :isocore)
          remaining_old = old_group.select { |node| @old.key?(node.id) }
          remaining_new = new_group.select { |node| @new.key?(node.id) }
          new_lookaheads = remaining_new.map { |node| [node.id, lookaheads(node)] }.to_h
          candidates = [] #: Array[candidate]
          remaining_old.each do |old_node|
            tokens = lookaheads(old_node)
            new_lookaheads.each do |new_id, new_tokens|
              candidates << [-jaccard(tokens, new_tokens), old_node.id, new_id]
            end
          end
          pair_candidates(candidates, :isocore)
          remaining_new.each { |node| @split << node.id if @new.delete(node.id) }
          remaining_old.each { |node| @merged << node.id if @old.delete(node.id) }
        end

        # @rbs (Node node) -> Array[[String, String]]
        def lookaheads(node)
          node.reductions.flat_map do |reduce|
            Array(reduce.lookahead).map { |symbol| [reduce.rule, symbol] }
          end
        end

        # @rbs [T] (Array[T] left, Array[T] right) -> Float
        def jaccard(left, right)
          union = left | right
          union.empty? ? 1.0 : (left & right).size.fdiv(union.size)
        end

        # @rbs () -> void
        def match_similar
          by_item = Hash.new { |hash, key| hash[key] = [] } #: Hash[String, Array[Integer]]
          if @similarity.zero?
            return warn_candidate_limit if @old.size * @new.size > CANDIDATE_LIMIT
            all_ids = @new.keys
          else
            @new.each_value do |node|
              node.kernel.each { |item| by_item[item] << node.id }
            end
          end
          candidates = [] #: Array[candidate]
          count = 0
          @old.each_value do |node|
            ids = all_ids || node.kernel.flat_map { |item| by_item.fetch(item, []) }.uniq
            count += ids.size
            return warn_candidate_limit if count > CANDIDATE_LIMIT
            ids.each do |new_id|
              score = jaccard(node.kernel, @new.fetch(new_id).kernel)
              candidates << [-score, node.id, new_id] if score >= @similarity
            end
          end
          pair_candidates(candidates, :similar)
        end

        # @rbs () -> void
        def warn_candidate_limit
          warn "lrama diff: skipping similarity matching (candidate limit #{CANDIDATE_LIMIT} exceeded)"
        end

        # @rbs (Array[candidate] candidates, Symbol kind) -> void
        def pair_candidates(candidates, kind)
          candidates.sort.each do |_, old_id, new_id|
            pair(old_id, new_id, kind) if @old.key?(old_id) && @new.key?(new_id)
          end
        end
      end
    end
  end
end
