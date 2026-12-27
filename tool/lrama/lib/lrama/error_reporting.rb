# rbs_inline: enabled
# frozen_string_literal: true

require_relative "error_reporting/error"

module Lrama
  module ErrorReporting
    autoload :Command, File.expand_path("error_reporting/command", File.dirname(__FILE__))
    autoload :Coverage, File.expand_path("error_reporting/coverage", File.dirname(__FILE__))
    autoload :GrammarView, File.expand_path("error_reporting/grammar_view", File.dirname(__FILE__))
    autoload :ReportFormatter, File.expand_path("error_reporting/report_formatter", File.dirname(__FILE__))

    DEFAULT_TIMEOUT = 30

    # @rbs (String text) -> Float
    def self.parse_timeout(text)
      return Float::INFINITY if text == "unlimited"

      seconds = Float(text)
      raise Error, "--timeout must be finite and nonnegative" unless seconds.finite? && seconds >= 0

      seconds
    rescue ArgumentError
      raise Error, "--timeout expects seconds or unlimited, got #{text.inspect}"
    end

    # @rbs (String path, Grammar grammar, GrammarView view, ?warnings: bool) -> Codegen::C
    def self.compile(path, grammar, view, warnings: true)
      spec, machine, program = prepare(path, grammar, view, warnings: warnings)
      Coverage.new(view).warn_uncovered(spec, machine, path) if warnings
      program
    end

    # @rbs (String? path, Grammar grammar, GrammarView view, timeout: Numeric, ?warnings: bool) -> [Codegen::C?, Coverage::Report]
    def self.analyze(path, grammar, view, timeout:, warnings: true)
      spec, machine, program = prepare(path, grammar, view, warnings: warnings) if path
      [program, Coverage.new(view).analyze(spec, machine, timeout: timeout)]
    end

    # @rbs (String path, Grammar grammar, GrammarView view, warnings: bool) -> [Syntax::Spec, Machine, Codegen::C]
    def self.prepare(path, grammar, view, warnings:)
      require_relative "error_reporting/syntax/parser"
      require_relative "error_reporting/machine"
      require_relative "error_reporting/codegen/c"

      if grammar.define.key?("parse.error") && !grammar.parse_error_custom?
        raise Error, "#{path}: --error-messages requires parse.error custom"
      end

      source = File.read(path, encoding: "UTF-8")
      raise Error, "#{path}: invalid UTF-8" unless source.valid_encoding?

      spec = Syntax::Parser.parse(source, path, warnings: warnings)
      machine = Machine.new(view, spec, path, warnings: warnings)
      program = Codegen::C.new(spec, machine, view, grammar.locations, path)
      [spec, machine, program]
    rescue SystemCallError => e
      raise Error, e.message
    end
    private_class_method :prepare
  end
end
