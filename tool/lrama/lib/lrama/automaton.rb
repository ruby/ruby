# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module Automaton
    autoload :Diff, File.expand_path("automaton/diff", File.dirname(__FILE__))

    require_relative "automaton/graph"
    require_relative "automaton/normalizer"
    require_relative "automaton/graph_builder"
    require_relative "automaton/snapshot"
  end
end
