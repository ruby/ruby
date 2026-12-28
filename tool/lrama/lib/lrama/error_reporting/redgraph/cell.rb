# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    class Redgraph
      Cell = Struct.new(
        :targets,    #: Hash[Integer, Integer]
        :reductions  #: Array[[Integer, Integer, Integer]]
      )
    end
  end
end
