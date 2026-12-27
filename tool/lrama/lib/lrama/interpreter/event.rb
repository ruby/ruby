# rbs_inline: enabled
# frozen_string_literal: true

require_relative "event/accept"
require_relative "event/reduce"
require_relative "event/reject"
require_relative "event/shift"

module Lrama
  class Interpreter
    module Event
      # @rbs!
      #   type t = Shift | Reduce | Accept | Reject
    end
  end
end
