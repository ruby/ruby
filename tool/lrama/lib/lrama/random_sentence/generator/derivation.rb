# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module RandomSentence
    class Generator
      Derivation = Struct.new(
        :tokens, #: Array[Grammar::Symbol]
        :rules   #: Array[Grammar::Rule]
      )
    end
  end
end
