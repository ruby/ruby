# rbs_inline: enabled
# frozen_string_literal: true

require "json"

module Lrama
  module ErrorReporting
    class ReportFormatter
      # @rbs (Coverage::Report report) -> void
      def initialize(report)
        @report = report
      end

      # @rbs () -> Array[String]
      def diagnostics
        messages = [] #: Array[String]
        messages << "coverage analysis incomplete (time limit reached)" unless @report.complete
        unless @report.uncovered.empty?
          messages << "#{@report.uncovered.size} uncovered error situations. Run lrama list-errors --sentences for examples"
        end
        @report.redundant.each do |entry|
          reason = if entry.covered_by.empty?
            "cannot match a reachable syntax error"
          else
            "covered by earlier clauses #{entry.covered_by.join(', ')}"
          end
          messages << "line #{entry.line}: rule #{entry.rule}, clause #{entry.clause} is redundant (#{reason})"
        end
        messages
      end

      # Write each gap as it is formatted so large reports do not need a second copy.
      # @rbs (IO out, sentences: bool) -> void
      def write_json(out, sentences:)
        out.puts "{", "  \"complete\": #{@report.complete},"
        out.print '  "uncovered": ['
        @report.uncovered.each_with_index do |gap, i|
          fields = gap.to_h
          fields.delete(:sentence) unless sentences
          out.print "," unless i.zero?
          out.print "\n    ", JSON.pretty_generate(fields, depth: 2)
        end
        out.print "\n  " unless @report.uncovered.empty?
        out.puts "],"
        out.puts '  "redundant": ' + JSON.pretty_generate(@report.redundant.map(&:to_h), depth: 1), "}"
      end

      # @rbs (sentences: bool) -> String
      def markdown(sentences:)
        lines = ["# Syntax error coverage", "", @report.complete ? "Analysis complete." : "Analysis incomplete (time limit reached)."]
        lines.concat(["", "## Uncovered error situations", ""])
        if @report.uncovered.empty?
          lines << (@report.complete ? "All reachable syntax errors are covered." : "No uncovered error found before the time limit.")
        end
        @report.uncovered.each do |gap|
          label = gap.rule ? "#{gap.rule}, state #{gap.state}" : "State #{gap.state}"
          lines << "- #{label}, lookahead #{code(gap.lookahead)}. Suggested pattern: #{code(gap.pattern)}."
          lines << "  A partial action may handle this input." if gap.conditional
          lines << "  Token sequence: #{code(gap.sentence.join(' '))}." if sentences
        end
        unless @report.redundant.empty?
          lines.concat(["", "## Redundant clauses", ""])
          @report.redundant.each do |entry|
            reason = entry.covered_by.empty? ? "unreachable" : "covered by #{entry.covered_by.join(', ')}"
            lines << "- #{entry.rule}, clause #{entry.clause} (line #{entry.line}): #{reason}."
          end
        end
        lines.join("\n") + "\n"
      end

      private

      # @rbs (String text) -> String
      def code(text)
        fence = "`" * ((text.scan(/`+/).map(&:size).max || 0) + 1)
        "#{fence} #{text} #{fence}"
      end
    end
  end
end
