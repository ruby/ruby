# frozen_string_literal: true

require_relative "lrama/bitmap"
require_relative "lrama/command"
require_relative "lrama/context"
require_relative "lrama/digraph"
require_relative "lrama/erb"
require_relative "lrama/grammar"
require_relative "lrama/lexer"
require_relative "lrama/logger"
require_relative "lrama/option_parser"
require_relative "lrama/options"
require_relative "lrama/output"
require_relative "lrama/parser"
require_relative "lrama/state"
require_relative "lrama/states"
require_relative "lrama/tracer"
require_relative "lrama/version"
require_relative "lrama/warnings"

module Lrama
  autoload :Automaton, File.expand_path("lrama/automaton", File.dirname(__FILE__))
  autoload :Counterexamples, File.expand_path("lrama/counterexamples", File.dirname(__FILE__))
  autoload :Diagram, File.expand_path("lrama/diagram", File.dirname(__FILE__))
  autoload :ErrorReporting, File.expand_path("lrama/error_reporting", File.dirname(__FILE__))
  autoload :GrammarPrinter, File.expand_path("lrama/grammar_printer", File.dirname(__FILE__))
  autoload :Interpreter, File.expand_path("lrama/interpreter", File.dirname(__FILE__))
  autoload :RandomSentence, File.expand_path("lrama/random_sentence", File.dirname(__FILE__))
  autoload :Reporter, File.expand_path("lrama/reporter", File.dirname(__FILE__))
end
