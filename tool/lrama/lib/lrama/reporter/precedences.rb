# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  class Reporter
    class Precedences
      # @rbs (IO io, Lrama::States states) -> void
      def report(io, states)
        printed = false
        states.precedences.each do |precedence|
          next unless precedence.used_by?

          groups = {} #: Hash[String, Array[State::ResolvedConflict]]
          groups["LALR"] = precedence.used_by_lalr if precedence.used_by_lalr?
          groups["IELR"] = precedence.used_by_ielr if precedence.used_by_ielr?
          groups.transform_values! { |conflicts| conflicts.select { |c| states.include?(c.state) } }
          groups.delete_if { |_, conflicts| conflicts.empty? }
          next if groups.empty?

          io << "Precedences\n\n" unless printed
          printed = true
          io << "  precedence on #{precedence.symbol.display_name} is used to resolve conflict on\n"
          groups.each do |type, conflicts|
            io << "    #{type}\n"
            conflicts.uniq.sort_by { |c| c.state.id }.each do |conflict|
              io << "      state #{conflict.state.id}. #{conflict.report_precedences_message}\n"
            end
            io << "\n"
          end
        end
        io << "\n" if printed
      end
    end
  end
end
