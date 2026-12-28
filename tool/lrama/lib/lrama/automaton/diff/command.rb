# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  module Automaton
    module Diff
      class Command
        class InputError < StandardError; end

        # @rbs (Array[String] argv) -> void
        def initialize(argv)
          @options = OptionParser.new(argv)
        rescue ::OptionParser::ParseError => e
          warn "lrama diff: #{e.message}"
          exit 2
        end

        # @rbs () -> void
        def run
          old_graph = load_graph(@options.old_path, "OLD", @options.old_defines, @options.old_lr_type)
          new_graph = load_graph(@options.new_path, "NEW", @options.new_defines, @options.new_lr_type)
          matching = Matcher.new(old_graph, new_graph, stages: @options.stages, similarity: @options.similarity).match
          result = Comparator.new(old_graph, new_graph, matching, lookaheads: @options.lookaheads).compare
          write_report(render(result, old_graph, new_graph))
          exit 1 if @options.exit_code && result.differs?
        rescue InputError, SystemCallError, IOError, EncodingError, JSON::GeneratorError => e
          warn "lrama diff: #{e.message}"
          exit 2
        end

        private

        # @rbs (String report) -> void
        def write_report(report)
          output = @options.output
          io = output ? File.open(output, "w") : $stdout.dup
          io.binmode unless @options.format == "text"
          io.write(report)
        ensure
          io&.close
        end

        # @rbs (String path, String side, Hash[String, String?] side_defines, String? lr_type) -> Graph
        def load_graph(path, side, side_defines, lr_type)
          text = File.binread(path)
          if path.end_with?(".json") || text.lstrip.start_with?("{")
            warn "lrama diff: #{side}: ignoring --#{side.downcase}-lr-type for snapshot '#{path}'" if lr_type
            warn "lrama diff: #{side}: ignoring --#{side.downcase}-define for snapshot '#{path}'" unless side_defines.empty?
            return Snapshot.load(text.force_encoding(Encoding::UTF_8))
          end

          text.force_encoding(Encoding.default_external)
          internal = Encoding.default_internal
          text.encode!(internal) if internal && text.encoding != Encoding::BINARY
          defines = @options.defines.merge(side_defines)
          pipeline = Pipeline.new(define: defines)
          grammar = pipeline.build_grammar(text, path)
          ielr = lr_type ? lr_type == "ielr" : grammar.ielr_defined?
          states = pipeline.compute_states(grammar, ielr: ielr)
          GraphBuilder.build(states, grammar, lr_type: ielr ? :ielr : :lalr, grammar_file: path, defines: defines)
        rescue StandardError => e
          raise InputError, "#{side}: #{path}: #{e.message}"
        end

        # @rbs (Result result, Graph old_graph, Graph new_graph) -> String
        def render(result, old_graph, new_graph)
          case @options.format
          when "json" then return Formatter::Json.new(result, old_graph, new_graph).render
          when "dot" then return Formatter::Dot.new(result, old_graph, new_graph, context: @options.context).render
          end

          color = @options.color
          color = @options.output.nil? && $stdout.tty? if color.nil?
          Formatter::Text.new(result, old_graph, new_graph, color: color).render
        end
      end
    end
  end
end
