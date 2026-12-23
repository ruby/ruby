# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module ErrorReporting
    module Syntax
      Rule = Struct.new(
        :name,    #: String
        :params,  #: String?
        :start,   #: String?
        :clauses, #: Array[Clause]
        :line     #: Integer
      )
    end
  end
end
