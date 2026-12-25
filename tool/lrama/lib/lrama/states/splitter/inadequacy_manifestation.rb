# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class States
    class Splitter
      # Definition 3.27 (inadequacy_lists)
      #
      # A manifestation description for annotations that retain the entire
      # contribution matrix (Definition 3.28). The ID identifies the state/token
      # pair. Rows follow action order, with the shift first when present.
      class InadequacyManifestation
        attr_reader :id #: Integer
        # Token number of the inadequacy.
        attr_reader :token #: Integer

        # @rbs (Integer id, Integer token, Grammar::Precedence? shift_precedence, bool shift, Array[Grammar::Rule] rules) -> void
        def initialize(id, token, shift_precedence, shift, rules)
          @id = id
          @token = token
          @shift_precedence = shift_precedence
          @shift = shift
          # Rules of the reductions, in the order of actions. The shift is the first action.
          @rules = rules
          @size = rules.size + (shift ? 1 : 0)
          @resolved_actions = {} #: Hash[Integer, Integer]
        end

        # The action which the parser takes when the actions of the bitmap are possible:
        # the index of the action, or -1 for a syntax error by %nonassoc.
        #
        # @rbs (Integer mask) -> Integer
        def resolve_conflict(mask)
          @resolved_actions[mask] ||= compute_resolved_action(mask)
        end

        # Definition 3.35 (Split-Stable Dominant Contribution)
        #
        # A row of -1 denotes an always contribution, 0 a never contribution.
        # Every other row is a bitmap of contributing kernel items.
        #
        # @rbs (contribution_matrix contribution_matrix) -> bool
        def split_stable_dominance?(contribution_matrix)
          always = 0
          i = 0
          size = contribution_matrix.size
          while i < size
            always |= 1 << i if contribution_matrix[i] == -1
            i += 1
          end
          return contribution_matrix.all? { |bits| bits == 0 } if always == 0

          dominant = resolve_conflict(always)
          i = 0
          while i < size
            return false if contribution_matrix[i] > 0 && resolve_conflict(always | 1 << i) != dominant
            i += 1
          end
          true
        end

        # Definition 3.42 (dominant_contribution)
        #
        # Returns nil if no action is possible.
        #
        # @rbs (contribution_matrix contribution_matrix, Array[Bitmap::bitmap] item_lookahead_sets) -> Integer?
        def dominant_contribution(contribution_matrix, item_lookahead_sets)
          mask = 0
          i = 0
          size = contribution_matrix.size
          token = @token
          while i < size
            bits = contribution_matrix[i]
            if bits == -1 || Bitmap.any?(bits) { |index| item_lookahead_sets[index][token] == 1 }
              mask |= 1 << i
            end
            i += 1
          end
          mask == 0 ? nil : resolve_conflict(mask)
        end

        private

        # @rbs (Integer mask) -> Integer
        def compute_resolved_action(mask)
          # A single action.
          return mask.bit_length - 1 if mask & (mask - 1) == 0

          offset = @shift ? 1 : 0
          rules = @rules
          reduces = [] #: Array[Integer]
          i = offset
          while i < @size
            reduces << i if mask[i] == 1
            i += 1
          end
          reduces.sort_by! { |index| rules[index - offset].id } if reduces.size > 1
          return reduces[0] unless offset == 1 && mask & 1 == 1

          shift_prec = @shift_precedence
          return 0 unless shift_prec

          # If a later rule discards the shift, the earliest unresolved reduction wins.
          first_unresolved = nil #: Integer?
          reduces.each do |index|
            reduce_prec = rules[index - offset].precedence
            unless reduce_prec
              first_unresolved ||= index
              next
            end

            return first_unresolved || index if shift_prec < reduce_prec
            next if shift_prec > reduce_prec

            case shift_prec.type
            when :precedence
              first_unresolved ||= index
            when :right
              next
            when :left
              return first_unresolved || index
            when :nonassoc
              return -1
            else
              raise "Unknown precedence type. #{shift_prec.type}"
            end
          end
          0
        end
      end
    end
  end
end
