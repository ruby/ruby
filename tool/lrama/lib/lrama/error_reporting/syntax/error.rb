# rbs_inline: enabled
# frozen_string_literal: true

require_relative "../error"

module Lrama
  module ErrorReporting
    module Syntax
      class Error < ErrorReporting::Error; end
    end
  end
end
