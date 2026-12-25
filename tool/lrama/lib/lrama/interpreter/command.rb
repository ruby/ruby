# rbs_inline: enabled
# frozen_string_literal: true

require "optparse"

require_relative "command/input_error"
require_relative "formatter"

module Lrama
  class Interpreter
    class Command
      EXPECTATIONS = { "+" => :accept, "-" => :reject, "~" => :incomplete }.freeze #: Hash[String, Symbol]

      # @rbs (Array[String] argv) -> void
      def initialize(argv)
        @argv = argv
        @defines = {} #: Hash[String, String?]
        @format = "text"
        @show_cst = false
        @show_midrule = false
        @trace = false
        @eof = true
        @assert_mode = false
      end

      # @rbs () -> Integer
      def run
        grammar, path = parse_options
        interpreter = load_grammar(grammar)
        formatter = Formatter.new(format: @format, show_cst: @show_cst)
        if path
          File.open(path, "r:UTF-8") { |input| interpret(input, interpreter, formatter) }
        else
          interpret($stdin, interpreter, formatter)
        end
      rescue InputError, ::OptionParser::ParseError, SystemCallError, IOError, EncodingError, JSON::GeneratorError => e
        warn "lrama interpret: #{e.message}"
        2
      end

      private

      # @rbs () -> [String, String?]
      def parse_options
        parser = ::OptionParser.new do |o|
          o.banner = "Usage: lrama interpret [options] GRAMMAR [SENTENCE_FILE]"
          o.on("-D", "--define=NAME[=VALUE]", "set a grammar define") do |argument|
            key, value = argument.split("=", 2)
            raise ::OptionParser::InvalidArgument, argument if !key || key.empty?
            @defines[key] = value
          end
          o.on("--show-cst", "show the concrete syntax tree for accepted input") { @show_cst = true }
          o.on("--show-midrule", "keep midrule actions in the syntax tree") { @show_midrule = true }
          o.on("--trace", "trace shifts and reductions on standard error") { @trace = true }
          o.on("--no-eof", "distinguish unfinished input from rejection") { @eof = false }
          o.on("--format=FORMAT", %w[text json], "output format (text or json)") { |v| @format = v }
          o.on("--assert", "check each sentence against its expected outcome") { @assert_mode = true }
          o.on("-h", "--help", "show this help") { puts o; exit 0 }
        end
        paths = parser.parse(@argv)
        raise ::OptionParser::InvalidArgument, parser.banner unless (1..2).cover?(paths.size)
        [paths.fetch(0), paths[1]]
      end

      # @rbs (String path) -> Interpreter
      def load_grammar(path)
        Interpreter.load(path, define: @defines)
      rescue StandardError => e
        raise InputError, "#{path}: #{e.message}"
      end

      # @rbs (IO input, Interpreter interpreter, Formatter formatter) -> Integer
      def interpret(input, interpreter, formatter)
        total = failed = 0
        assertion_output = @format == "json" ? $stderr : $stdout
        trace = trace_handler(formatter) if @trace

        each_sentence(input) do |line, sentence, expected|
          result = interpreter.parse(sentence, eof: @eof, build_cst: @show_cst, show_midrule: @show_midrule, &trace)
          print_result(formatter, result, line)
          next unless expected

          total += 1
          next if expected == result.outcome

          failed += 1
          assertion_output.puts("line #{line}: expected #{expected.to_s.upcase}, got #{result.outcome.to_s.upcase}")
        end

        return 0 unless @assert_mode
        assertion_output.puts("#{total} sentences, #{total - failed} passed, #{failed} failed")
        failed.zero? ? 0 : 1
      end

      # @rbs (Formatter formatter, Result result, Integer line) -> void
      def print_result(formatter, result, line)
        return if @assert_mode && @format == "text" && !result.cst

        $stdout.puts(formatter.render(result, line))
      end

      # @rbs (IO input) { (Integer, String, Symbol?) -> void } -> void
      def each_sentence(input)
        input.each_line.with_index(1) do |raw, line|
          sentence = raw.force_encoding(Encoding::UTF_8).strip
          next if sentence.empty? || sentence.start_with?("#")

          expected, sentence = expectation(sentence) if @assert_mode
          yield line, sentence, expected
        rescue ArgumentError, Machine::TableError => e
          raise InputError, "line #{line}: #{e.message}"
        end
      end

      # @rbs (Formatter formatter) -> ^(Event::t) -> void
      def trace_handler(formatter)
        ->(event) do
          message = formatter.trace(event)
          $stderr.puts(message) if message
        end
      end

      # @rbs (String sentence) -> [Symbol, String]
      def expectation(sentence)
        mark, tokens = sentence.split(/\s+/, 2)
        expected = mark && EXPECTATIONS[mark]
        raise ArgumentError, "expected +, -, or ~ at the start of the sentence" unless expected
        raise ArgumentError, "~ requires --no-eof" if expected == :incomplete && @eof
        [expected, tokens || ""]
      end
    end
  end
end
