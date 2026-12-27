# rbs_inline: enabled
# frozen_string_literal: true

require_relative "../../erb"

module Lrama
  module ErrorReporting
    module Codegen
      class C
        # @rbs!
        #   type location = { range: String, index: String, condition: String?, variable: String, pointer: String }
        #   type clause = { partial: bool, first_id: Integer, count: Integer, capture_count: Integer,
        #                   declarations: Array[String], locations: Array[location], line: Integer, code: String }
        #   interface _ParserOutput
        #     def parse_param: () -> String
        #     def quote_filename: (String path) -> String
        #   end

        # @rbs (Syntax::Spec spec, Machine machine, GrammarView view, bool locations, String path) -> void
        def initialize(spec, machine, view, locations, path)
          @spec = spec
          @machine = machine
          @view = view
          @locations = locations
          @path = path
          @needs_values = @needs_locations = false
          names = {} #: Hash[String, bool]
          @clauses = @spec.rules.map.with_index do |rule, r|
            error(rule.line, "duplicate rule #{rule.name}") if names[rule.name]
            names[rule.name] = true
            check_start(rule.start, rule.line) if rule.start
            rule.clauses.map.with_index do |clause, c|
              patterns = @machine.patterns[r][c].flat_map { |pattern| pattern.variants || [pattern] }
              prepare_clause(clause, patterns)
            end
          end
        end

        # @rbs () -> bool
        def shifted_state_only?
          !@machine.shifted_lengths.nil?
        end

        # @rbs () -> bool
        def needs_values?
          @needs_values
        end

        # @rbs () -> bool
        def needs_locations?
          @needs_locations
        end

        # @rbs (_ParserOutput output) -> String
        def render(output)
          multiple = @spec.rules.size > 1
          rules = @spec.rules.map.with_index do |rule, i|
            params = [output.parse_param, rule.params].compact.map(&:strip).reject { |p| p.empty? || p == "void" }
            formals = (["const yypcontext_t *yyctx"] + params).join(", ")
            function = multiple ? "YYSYNTAXDIAG_RULE(#{rule.name})" : "yysyntax_diagnostic_#{rule.name}"
            { name: rule.name, function: function, formals: formals, clauses: @clauses.fetch(i) }
          end
          file = File.expand_path("../../../../template/bison/_syntax_diagnostic_rules.c", File.dirname(__FILE__))
          functions = ERB.render(file, rules: rules, multiple: multiple, path: output.quote_filename(@path))
          [section(output, @spec.prologue, @spec.prologue_line), @machine.render_c, functions.chomp,
           section(output, @spec.epilogue, @spec.epilogue_line)].compact.join("\n")
        end

        # @rbs (Array[Integer] stack, Integer lookahead) -> Array[String]
        def matches(stack, lookahead)
          matches = [] #: Array[String]
          @spec.rules.each_with_index do |rule, r|
            rule.clauses.each_with_index do |clause, c|
              match = @machine.match_clause(@machine.patterns[r][c], stack, lookahead)
              next unless match
              pattern, captures = match
              frames = pattern.captures.map do |name, slot|
                first, last = captures.fetch(slot)
                "#{name}=#{first}..#{last}" if first && first >= 0
              end.compact
              matches << (["#{rule.name} clause #{clause.number}"] + frames).join(" ")
            end
          end
          matches
        end

        private

        # @rbs (_ParserOutput output, String? code, Integer? line) -> String?
        def section(output, code, line)
          return unless code && line

          "#line #{line} #{output.quote_filename(@path)}\n#{code}\n#line [@oline@] [@ofile@]"
        end

        # @rbs (Integer line, String message) -> bot
        def error(line, message)
          raise Error, "#{@path}:#{line}: #{message}"
        end

        # @rbs (String start, Integer line) -> void
        def check_start(start, line)
          return if @view.symbol_number(start) == @view.symbol_number(@view.start_name)
          raise Error, "start symbol is #{@view.start_name}, got #{start}"
        rescue Error => e
          error(line, e.message)
        end

        # @rbs (Syntax::Clause clause, Array[Machine::Pattern] patterns) -> clause
        def prepare_clause(clause, patterns)
          declarations = {} #: Hash[String, String]
          locations = {} #: Hash[String, location]
          code = Syntax::Lexer.rewrite_references(clause.action) do |kind, name, explicit_tag|
            unless patterns.all? { |pattern| pattern.guaranteed_captures.include?(name) }
              error(clause.line, "capture #{name} is not bound on every alternative")
            end
            index = capture_index(name, patterns, declarations)
            reduced = patterns.select { |pattern| pattern.capture_symbols[name].nil? }.map { |pattern| pattern.id + 1 }
            if kind == :location
              error(clause.line, "@#{name} requires %locations") unless @locations
              @needs_locations = true
              location_reference(name, index, reduced, patterns.size, declarations, locations)
            else
              error(clause.line, "reduction capture #{name} has only a location") unless reduced.empty?
              @needs_values = true
              tag = explicit_tag || inferred_tag(patterns, name, clause)
              "((*yysyntaxdiag_value (yyctx, yysyntaxdiag_caps[#{index}].last))#{".#{tag}" if tag})"
            end
          end
          {
            partial: clause.partial, first_id: patterns.fetch(0).id, count: patterns.size,
            capture_count: [1, *patterns.map { |p| p.captures.size }].max || 1,
            declarations: declarations.values, locations: locations.values,
            line: clause.action_line, code: code,
          }
        end

        # @rbs (String name, Array[Machine::Pattern] patterns, Hash[String, String] declarations) -> String
        def capture_index(name, patterns, declarations)
          slots = patterns.map { |pattern| pattern.captures.fetch(name) }
          return slots.fetch(0).to_s if slots.uniq.size == 1
          table = "yysyntaxdiag_slots_#{name}"
          declarations[table] = "static const int #{table}[] = {#{slots.join(', ')}};"
          "#{table}[yysyntaxdiag_pattern - #{patterns.fetch(0).id + 1}]"
        end

        # @rbs (String name, String index, Array[Integer] reduced, Integer count,
        #       Hash[String, String] declarations, Hash[String, location] locations) -> String
        def location_reference(name, index, reduced, count, declarations, locations)
          pointer = "yysyntaxdiag_location (yyctx, yysyntaxdiag_caps[#{index}].last)"
          return "(*#{pointer})" if reduced.empty?

          range = "yysyntaxdiag_range_#{name}"
          declarations[range] = "YYLTYPE #{range};"
          variable = "yysyntaxdiag_loc_#{name}"
          if reduced.size < count
            declarations[variable] = "const YYLTYPE *#{variable};"
            condition = reduced.map { |id| "yysyntaxdiag_pattern == #{id}" }.join(" || ")
          end
          locations[name] = { range: range, index: index, condition: condition, variable: variable, pointer: pointer }
          condition ? "(*#{variable})" : range
        end

        # @rbs (Array[Machine::Pattern] patterns, String name, Syntax::Clause clause) -> String?
        def inferred_tag(patterns, name, clause)
          tags = patterns.flat_map { |p| Array(p.capture_symbols[name]) }.uniq.map { |n| @view.symbol_tag(n) }.uniq
          error(clause.line, "ambiguous type for $#{name}; use an explicit tag") if tags.size > 1
          tags.first
        end
      end
    end
  end
end
