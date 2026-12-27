# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module Automaton
    module Diff
      require_relative "diff/matcher"
      require_relative "diff/result"
      require_relative "diff/comparator"
      require_relative "diff/formatter/text"
      require_relative "diff/formatter/json"
      require_relative "diff/formatter/dot"
      require_relative "diff/option_parser"
      require_relative "diff/command"
    end
  end
end
