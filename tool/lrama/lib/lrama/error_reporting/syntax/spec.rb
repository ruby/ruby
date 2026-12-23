# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    module Syntax
      Spec = Struct.new(
        :prologue, #: String?
        :rules,    #: Array[Rule]
        :epilogue, #: String?
        :prologue_line, #: Integer?
        :epilogue_line  #: Integer?
      )
    end
  end
end
