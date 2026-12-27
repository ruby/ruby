# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    class Coverage
      Report = Struct.new(
        :complete,   #: bool
        :uncovered,  #: Array[Gap]
        :redundant,  #: Array[Redundancy]
      )
    end
  end
end
