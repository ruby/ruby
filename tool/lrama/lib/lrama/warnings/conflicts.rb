# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Warnings
    class Conflicts
      # @rbs (Lrama::Logger logger, bool warnings, ?counterexamples: bool) -> void
      def initialize(logger, warnings, counterexamples: false)
        @logger = logger
        @warnings = warnings
        @counterexamples = counterexamples
      end

      # @rbs (Lrama::States states) -> void
      def warn(states)
        return unless @warnings || @counterexamples

        sr = states.sr_conflicts_count
        rr = states.rr_conflicts_count
        return if sr.zero? && rr.zero?

        if @warnings
          @logger.warn("shift/reduce conflicts: #{sr} found") if sr.positive?
          @logger.warn("reduce/reduce conflicts: #{rr} found") if rr.positive?
        end

        if @counterexamples
          warn_counterexamples(states)
        else
          @logger.note("rerun with option '-Wcounterexamples' to generate conflict counterexamples")
        end
      end

      private

      # @rbs (Lrama::States states) -> void
      def warn_counterexamples(states)
        first = true

        states.states.each do |state|
          next unless state.has_conflicts?

          states.counterexamples_for(state).each do |example|
            @logger.line_break if first
            first = false
            @logger.warn("#{example.conflict_description} [-Wcounterexamples]")
            example.each_line { |line| @logger.trace("  #{line}") }
          end
        end
      end
    end
  end
end
