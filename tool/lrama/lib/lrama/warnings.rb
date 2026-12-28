# rbs_inline: enabled
# frozen_string_literal: true

require_relative 'warnings/conflicts'
require_relative 'warnings/implicit_empty'
require_relative 'warnings/mixed_references'
require_relative 'warnings/name_conflicts'
require_relative 'warnings/redefined_rules'
require_relative 'warnings/required'
require_relative 'warnings/token_redeclarations'
require_relative 'warnings/useless_precedence'

module Lrama
  class Warnings
    # @rbs (Logger logger, bool warnings, ?Hash[Symbol, bool] warning_opts) -> void
    def initialize(logger, warnings, warning_opts = {})
      @logger = logger
      @warnings = warnings
      counterexamples = warning_opts[:counterexamples] || false
      conflict_warnings = warnings || (counterexamples && !warning_opts[:none])
      @conflicts = Conflicts.new(logger, conflict_warnings, counterexamples: counterexamples)
      @implicit_empty = ImplicitEmpty.new(logger, warnings)
      @mixed_references = MixedReferences.new(logger, warnings)
      @name_conflicts = NameConflicts.new(logger, warnings)
      @redefined_rules = RedefinedRules.new(logger, warnings)
      @required = Required.new(logger, warnings)
      @token_redeclarations = TokenRedeclarations.new(logger)
      @token_redeclarations_enabled = !warning_opts[:none]
      @useless_precedence = UselessPrecedence.new(logger, warnings)
    end

    # @rbs (Lrama::Grammar grammar, Lrama::States states) -> void
    def warn(grammar, states)
      @token_redeclarations.warn(grammar) if @token_redeclarations_enabled
      @conflicts.warn(states)
      @implicit_empty.warn(grammar)
      @mixed_references.warn(grammar)
      @name_conflicts.warn(grammar)
      @redefined_rules.warn(grammar)
      @required.warn(grammar)
      @useless_precedence.warn(grammar, states)
    end

    # @rbs (Lrama::Grammar grammar) -> void
    def warn_inline_midrules(grammar)
      return unless @warnings

      grammar.parameterized_resolver.inline_midrules.each do |location, name|
        message = "inline rule '#{name}' uses an additional reduction to provide a value or location to a midrule action"
        @logger.warn(location.generate_error_message(message).chomp)
      end
    end
  end
end
