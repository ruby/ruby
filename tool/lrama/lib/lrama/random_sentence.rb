# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module RandomSentence
    autoload :Command, File.expand_path("random_sentence/command", File.dirname(__FILE__))
  end
end

require_relative "random_sentence/concretizer"
require_relative "random_sentence/generator"
require_relative "random_sentence/validator"
