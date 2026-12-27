# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    class Coverage
      Redundancy = Struct.new(
        :rule,       #: String
        :clause,     #: Integer
        :line,       #: Integer
        :covered_by, #: Array[Integer]
      )
    end
  end
end
