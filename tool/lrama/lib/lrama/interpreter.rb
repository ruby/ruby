# rbs_inline: enabled
# frozen_string_literal: true

require_relative "interpreter/cst"
require_relative "interpreter/machine"
require_relative "interpreter/result"
require_relative "interpreter/sentence"

module Lrama
  class Interpreter
    autoload :Command, File.expand_path("interpreter/command", File.dirname(__FILE__))

    # @rbs (String path, ?define: Hash[String, String?]) -> Interpreter
    def self.load(path, define: {})
      pipeline = Pipeline.new(define: define)
      grammar = pipeline.build_grammar(File.read(path, encoding: "UTF-8"), path)
      states = pipeline.compute_states(grammar)
      new(grammar, states)
    end

    # @rbs (Grammar grammar, States states, ?Context? context) -> void
    def initialize(grammar, states, context = nil)
      # The CST and the trace need every reduction, including unit rules.
      if !context || grammar.eliminate_unit_rules?
        context = Context.new(states, preserve_unit_rules: true)
      end
      @sentence = Sentence.new(grammar)
      @machine = Machine.new(context, grammar)
    end

    # @rbs (Array[String] | String tokens, ?eof: bool, ?build_cst: bool, ?show_midrule: bool) ?{ (Event::t) -> void } -> Result
    def parse(tokens, eof: true, build_cst: true, show_midrule: false, &block)
      numbers = @sentence.token_numbers(tokens)
      if build_cst
        tree = CST.new(show_midrule: show_midrule)
        result = @machine.run(numbers, eof: eof) do |event|
          tree.record(event)
          block&.call(event)
        end
        root = tree.root if result.outcome == :accept
      else
        result = @machine.run(numbers, eof: eof, &block)
      end
      Result.new(result.outcome, root, result.position, result.lookahead, result.stack, result.expected)
    end
  end
end
