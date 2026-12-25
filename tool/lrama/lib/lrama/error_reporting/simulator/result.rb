# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    class Simulator
      Result = Struct.new(
        :accepted?, #: bool
        :stack,     #: Array[Integer]
        :lookahead, #: Integer
        :position,  #: Integer
      )
    end
  end
end
