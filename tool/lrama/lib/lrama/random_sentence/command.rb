# rbs_inline: enabled
# frozen_string_literal: true

require "json"
require "optparse"

require_relative "command/input_error"

module Lrama
  module RandomSentence
    class Command
      # @rbs (Array[String] argv) -> void
      def initialize(argv)
        @argv = argv
        @defines = {} #: Hash[String, String?]
        @start = nil #: String?
        @length = 10
        @count = 1
        @seed = nil #: Integer?
        @concrete = false
        @token_map = nil #: String?
        @validate = true
        @keep_rejected = false
        @max_attempts = nil #: Integer?
      end

      # @rbs () -> Integer
      def run
        grammar = load_grammar(parse_options)
        start = start_symbol(grammar)
        seed = @seed || Random.new_seed
        random = Random.new(seed)
        generator = Generator.new(grammar, random: random)
        raise InputError, "#{start.name} derives no sentence" unless generator.generatable?(start)

        concretizer = build_concretizer(generator.terminals(start), random) if @concrete
        validator = build_validator(grammar, start)
        label = start == grammar_start(grammar) ? "" : "#{start.name}: "

        generated, printed = generate(generator, start, validator) do |symbols, accepted|
          print_sentence(symbols, label, concretizer, accepted)
        end

        report(seed, generated, validator)
        return 0 if printed == @count

        warn "lrama random-sentence: gave up after #{generated} attempts"
        1
      rescue InputError, ArgumentError, ::OptionParser::ParseError, SystemCallError, JSON::ParserError, Interpreter::Machine::TableError => e
        warn "lrama random-sentence: #{e.message}"
        2
      end

      private

      # @rbs (Generator generator, Grammar::Symbol start, Validator? validator) { (Array[Grammar::Symbol], bool) -> void } -> [Integer, Integer]
      def generate(generator, start, validator)
        max_attempts = @max_attempts || @count * 10
        generated = printed = 0
        while printed < @count && generated < max_attempts
          symbols = generator.generate(start, length: @length)
          generated += 1
          accepted = validator.nil? || validator.accept?(symbols)
          next unless accepted || @keep_rejected

          yield symbols, accepted
          printed += 1
        end
        [generated, printed]
      end

      # @rbs () -> String
      def parse_options
        parser = ::OptionParser.new do |o|
          o.banner = "Usage: lrama random-sentence [options] GRAMMAR"
          o.on("--start=SYMBOL", "nonterminal to generate from") { |v| @start = v }
          o.on("--length=N", Integer, "target maximum number of tokens (default: 10)") { |v| @length = non_negative(v) }
          o.on("--count=N", Integer, "number of sentences (default: 1)") { |v| @count = non_negative(v) }
          o.on("--seed=N", Integer, "random seed") { |v| @seed = v }
          o.on("--concrete", "spell tokens with aliases, characters, or --token-map") { @concrete = true }
          o.on("--token-map=FILE", "JSON object mapping token names to spellings") { |v| @token_map = v }
          o.on("--no-validate", "skip checking sentences with the parser tables") { @validate = false }
          o.on("--keep-rejected", "print rejected sentences with a comment") { @keep_rejected = true }
          o.on("--max-attempts=N", Integer, "maximum sentences to generate (default: count * 10)") { |v| @max_attempts = non_negative(v) }
          o.on("-D", "--define=NAME[=VALUE]", "set a grammar define") do |argument|
            key, value = argument.split("=", 2)
            raise ::OptionParser::InvalidArgument, argument if !key || key.empty?
            @defines[key] = value
          end
          o.on("-h", "--help", "show this help") { puts o; exit 0 }
        end
        paths = parser.parse(@argv)
        raise ::OptionParser::InvalidArgument, parser.banner unless paths.size == 1
        paths.fetch(0)
      end

      # @rbs (Integer value) -> Integer
      def non_negative(value)
        raise ::OptionParser::InvalidArgument, value.to_s if value.negative?
        value
      end

      # @rbs (String path) -> Grammar
      def load_grammar(path)
        @pipeline = Pipeline.new(define: @defines)
        @pipeline.build_grammar(File.read(path, encoding: "UTF-8"), path)
      rescue StandardError => e
        raise InputError, "#{path}: #{e.message}"
      end

      # @rbs (Grammar grammar) -> Grammar::Symbol
      def grammar_start(grammar)
        grammar.rules.fetch(0).rhs.fetch(0)
      end

      # @rbs (Grammar grammar) -> Grammar::Symbol
      def start_symbol(grammar)
        return grammar_start(grammar) unless (name = @start)

        symbol = grammar.symbols.find { |sym| sym.name == name }
        raise InputError, "unknown symbol #{name}" unless symbol
        raise InputError, "#{name} is not a nonterminal" if symbol.term? || symbol.accept_symbol?
        symbol
      end

      # @rbs (Grammar grammar, Grammar::Symbol start) -> Validator?
      def build_validator(grammar, start)
        return nil unless @validate
        if start != grammar_start(grammar)
          warn "lrama random-sentence: not validating sentences of #{start.name}; the parser accepts only #{grammar_start(grammar).name}"
          return nil
        end

        states = (@pipeline || raise).compute_states(grammar)
        Validator.new(Interpreter::Machine.new(Context.new(states), grammar))
      end

      # @rbs (Array[Grammar::Symbol] terminals, Random random) -> Concretizer
      def build_concretizer(terminals, random)
        token_map = @token_map ? JSON.parse(File.read(@token_map, encoding: "UTF-8")) : {} #: untyped
        raise InputError, "#{@token_map}: expected a JSON object" unless token_map.is_a?(Hash)

        concretizer = Concretizer.new(token_map, random: random)
        missing = concretizer.unspellable(terminals)
        raise InputError, "no spelling for #{missing.map(&:name).join(", ")}; add them to --token-map" unless missing.empty?
        concretizer
      end

      # @rbs (Array[Grammar::Symbol] symbols, String label, Concretizer? concretizer, bool accepted) -> void
      def print_sentence(symbols, label, concretizer, accepted)
        sentence = if concretizer
          concretizer.concretize(symbols)
        elsif symbols.empty?
          "%empty"
        else
          symbols.map(&:name).join(" ")
        end
        suffix = accepted ? "" : "    # rejected"
        $stdout.puts("#{label}#{sentence}#{suffix}")
      end

      # @rbs (Integer seed, Integer generated, Validator? validator) -> void
      def report(seed, generated, validator)
        $stderr.puts "seed: #{seed}"
        unless validator
          $stderr.puts "generated: #{generated}"
          return
        end

        rejected = validator.rejections.values.sum
        $stderr.puts "generated: #{generated}, accepted: #{generated - rejected}, rejected: #{rejected}"
        return if rejected.zero?

        $stderr.puts "rejections:"
        validator.rejections.sort_by { |(state, _), count| [-count, state] }.each do |(state, lookahead), count|
          $stderr.puts "  state #{state}, lookahead #{lookahead&.name || "(none)"}: #{count}"
        end
      end
    end
  end
end
