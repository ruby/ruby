# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module Automaton
    module Diff
      # @rbs!
      #   type differences[T] = { added: Array[T], removed: Array[T] }
      #   type change = Hash[Symbol, untyped]
      #   type counts = Hash[Symbol, Integer]

      StateDiff = Struct.new(
        :old_id,     #: Integer?
        :new_id,     #: Integer?
        :status,     #: Symbol
        :match_kind, #: Symbol?
        :changes,    #: change
        keyword_init: true
      )

      Summary = Struct.new(
        :old_states,     #: Integer
        :new_states,     #: Integer
        :by_status,      #: counts
        :by_match_kind,  #: counts
        :old_conflicts,  #: counts
        :new_conflicts,  #: counts
        keyword_init: true
      )

      Result = Struct.new(
        :old_meta, #: Meta
        :new_meta, #: Meta
        :summary,  #: Summary
        :rules,    #: differences[String]
        :symbols,  #: differences[String]
        :states,   #: Array[StateDiff]
        keyword_init: true
      )

      class Result
        # @rbs () -> bool
        def differs?
          states.any? { |state| state.status != :unchanged } ||
            rules.values.any? { |list| !list.empty? } || symbols.values.any? { |list| !list.empty? }
        end
      end
    end
  end
end
