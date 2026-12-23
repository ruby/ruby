# rbs_inline: enabled
# frozen_string_literal: true

require "optparse"

require_relative "simulator"

module Lrama
  module ErrorReporting
    class Command
      # @rbs (String command, Array[String] argv) -> void
      def initialize(command, argv)
        @command = command
        @argv = argv
        @defines = {} #: Hash[String, String?]
        @path = nil #: String?
        @locations = false
        @format = nil #: String?
        @sentences = false
        @strict = false
        @timeout = nil #: Float?
      end

      # @rbs () -> void
      def run
        grammar_file = parse_options
        pipeline = Lrama::Pipeline.new(define: @defines, locations: @locations)
        text = File.open(grammar_file) { |file| Pipeline.read_input(file) }
        grammar = pipeline.build_grammar(text, grammar_file)
        states = pipeline.compute_states(grammar)
        states.validate!(Lrama::Logger.new(STDERR))
        context = Lrama::Context.new(states, preserve_unit_rules: true)
        view = GrammarView.new(grammar, states, context)
        if @command == "interpret-error"
          program = ErrorReporting.compile(@path, grammar, view) if @path
          interpret(view, program, Interpreter::Sentence.new(grammar))
        else
          _, report = ErrorReporting.analyze(@path, grammar, view, timeout: @timeout || DEFAULT_TIMEOUT)
          report_coverage(report, grammar_file)
        end
      rescue Errno::EPIPE
        # The reader has closed the output pipe.
        exit 0
      rescue StandardError => e
        warn "lrama #{@command}: #{e.message}"
        exit 2
      end

      private

      # @rbs () -> String
      def parse_options
        parser = ::OptionParser.new do |o|
          spec = @command == "check-errors" ? " -s FILE" : ""
          o.banner = "Usage: lrama #{@command}#{spec} [options] GRAMMAR"
          o.on("-s FILE", "--error-messages=FILE", "read error patterns from FILE") { |v| @path = v }
          o.on("-DNAME[=VALUE]", "--define=NAME[=VALUE]", "define a grammar variable") do |v|
            key, value = v.split("=", 2)
            @defines[key] = value
          end
          o.on("--locations", "enable location support") { @locations = true }
          if @command == "list-errors"
            o.on("--sentences", "include a witness token sequence for each gap") { @sentences = true }
            o.on("--format=FORMAT", %w[markdown json], "enumeration format (markdown or json)") { |v| @format = v }
          end
          if @command != "interpret-error"
            o.on("--strict", "fail if coverage is incomplete or a clause is redundant") { @strict = true }
            o.on("--timeout=SECONDS", "coverage time limit in seconds or unlimited (default #{DEFAULT_TIMEOUT}s)") do |v|
              @timeout = ErrorReporting.parse_timeout(v)
            end
          end
          o.on("-h", "--help", "show this help") { puts o; exit }
        end
        parser.permute!(@argv)
        raise Error, parser.banner unless @argv.size == 1
        raise Error, "missing -s FILE" if @command == "check-errors" && !@path

        @argv.fetch(0)
      end

      # @rbs (Coverage::Report report, String grammar_file) -> void
      def report_coverage(report, grammar_file)
        formatter = ReportFormatter.new(report)
        if @command == "list-errors"
          if @format == "json"
            formatter.write_json($stdout, sentences: @sentences)
          else
            print formatter.markdown(sentences: @sentences)
          end
          return unless @strict
        end
        messages = formatter.diagnostics
        messages.each { |message| warn "#{@path || grammar_file}: #{message}" }
        exit 1 if @strict && !messages.empty?
      end

      # @rbs (GrammarView view, Codegen::C? program, Interpreter::Sentence sentence) -> void
      def interpret(view, program, sentence)
        $stdin.each_line do |line|
          result = view.simulator.parse(sentence.token_numbers(line))
          if result.accepted?
            puts "accepted"
            next
          end

          puts "token #{result.position + 1}: unexpected #{view.symbol_name(result.lookahead)}"
          puts "stack: #{result.stack.join(' ')}"
          puts program.matches(result.stack, result.lookahead) if program
        end
      end
    end
  end
end
