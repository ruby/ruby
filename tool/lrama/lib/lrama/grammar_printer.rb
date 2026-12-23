# rbs_inline: enabled
# frozen_string_literal: true

require_relative "grammar_printer/names"
require_relative "preprocessed_grammar_header"

module Lrama
  class GrammarPrinter
    SYMBOL_DIRECTIVES = {
      Grammar::Node::DestructorDecl => "%destructor",
      Grammar::Node::PrinterDecl => "%printer",
      Grammar::Node::ErrorTokenDecl => "%error-token"
    }.freeze #: Hash[Class, String]
    DEFINE_VALUE = /\A(?:#{Lexer::IDENTIFIER_PATTERN}|"(?:\\.|[^"\\\n])*")\z/.freeze #: Regexp

    # @rbs (Grammar grammar, mode: Symbol, source_path: String, ?logger: Logger?) -> void
    def initialize(grammar, mode:, source_path:, logger: nil)
      @grammar = grammar
      @symbol_names = grammar.symbols.flat_map { |symbol| [symbol.name, symbol.alias_name] }.compact.to_set
      @full = mode == :full
      @source_path = source_path
      @logger = logger
      @midrules = {} #: Hash[Grammar::Symbol, Grammar::Rule]
      grammar.rules.each { |rule| @midrules[rule.lhs] = rule if rule.lhs.midrule? }
      @shared = if @full
        occurrences = grammar.rules.flat_map(&:rhs).select(&:midrule?).group_by(&:itself)
        occurrences.select { |_symbol, uses| uses.size > 1 }.keys.to_set
      else
        Set.new
      end
      @names = Names.new(grammar, @shared)
    end

    # @rbs (IO | StringIO io) -> void
    def write(io)
      warn_about_rule_order if @full
      source = @grammar.nodes.first&.location&.grammar_file&.text || ""
      io.puts PreprocessedGrammarHeader.render(@source_path, @names.origins, source: source)
      @grammar.nodes.each do |node|
        text = declaration(node)
        io.puts text if text
      end
      print_expansion_declarations(io) if @full
      io.puts "%start #{@names.output(@grammar.rules.fetch(0).rhs.fetch(0).name)}", "", "%%"
      print_rules(io)
      epilogue = @grammar.nodes.last
      io.write("\n%%#{epilogue.code.s_value}") if @full && epilogue.is_a?(Grammar::Node::EpilogueDecl)
    end

    private

    # @rbs (Grammar::Node::Base node) -> String?
    def declaration(node)
      case node
      when Grammar::Node::TokenDecl, Grammar::Node::PrecedenceDecl, Grammar::Node::NoStdlibDecl
        source_text(node.location)
      when Grammar::Node::TypeDecl
        symbol_declaration("%type", node.symbols)
      when Grammar::Node::NtermDecl
        symbol_declaration("%nterm", node.symbols)
      else
        full_declaration(node) if @full
      end
    end

    # @rbs (Grammar::Node::Base node) -> String?
    def full_declaration(node)
      case node
      when Grammar::Node::Rule, Grammar::Node::ParameterizedRule, Grammar::Node::StartDecl, Grammar::Node::EpilogueDecl
        nil
      when Grammar::Node::PrologueDecl
        "%{#{node.code.s_value}%}"
      when Grammar::Node::UnionDecl
        "%union {#{node.code.s_value}}"
      when Grammar::Node::CodeDecl
        "%code #{node.id.s_value} {#{node.code.s_value}}"
      when Grammar::Node::InitialActionDecl
        "%initial-action {#{node.code.s_value}}"
      when Grammar::Node::ParamDecl
        "%param #{node.params.map { |param| "{#{param.s_value}}" }.join(" ")}"
      when Grammar::Node::LexParamDecl
        "%lex-param #{node.params.map { |param| "{#{param.s_value}}" }.join(" ")}"
      when Grammar::Node::ParseParamDecl
        "%parse-param #{node.params.map { |param| "{#{param.s_value}}" }.join(" ")}"
      when Grammar::Node::DestructorDecl, Grammar::Node::PrinterDecl, Grammar::Node::ErrorTokenDecl
        directive = SYMBOL_DIRECTIVES.fetch(node.class)
        symbols = node.ident_or_tags.map { |token| @names.output(token.s_value) }
        "#{directive} {#{node.code.s_value}} #{symbols.join(" ")}"
      else
        source_text(node.location)
      end
    end

    # @rbs (IO | StringIO io) -> void
    def print_expansion_declarations(io)
      includes_locations = @grammar.nodes.any? { |node| node.is_a?(Grammar::Node::LocationsDecl) }
      io.puts "%locations" if @grammar.locations && !includes_locations
      print_command_line_defines(io)
      print_generated_types(io)
    end

    # @rbs (IO | StringIO io) -> void
    def print_command_line_defines(io)
      declared_defines = @grammar.nodes.grep(Grammar::Node::DefineDecl).map(&:variable).to_set
      @grammar.define.each do |name, value|
        next if declared_defines.include?(name) || !Names::IDENTIFIER.match?(name)

        spelling = value && define_value(value)
        io.puts ["%define", name, spelling].compact.join(" ")
      end
    end

    # @rbs (String value) -> String
    def define_value(value)
      return value if DEFINE_VALUE.match?(value)

      escaped = value.gsub(/[\x00-\x1f\x7f"\\]/) do |character|
        character == '"' || character == "\\" ? "\\#{character}" : format("\\%03o", character.ord)
      end
      %("#{escaped}")
    end

    # @rbs (IO | StringIO io) -> void
    def print_generated_types(io)
      declared_types = @grammar.types.map { |type| type.id.name }.to_set
      generated = @grammar.parameterized_resolver.instantiations
      @grammar.nterms.each do |symbol|
        if (tag = symbol.tag) && !declared_types.include?(symbol.name) && (generated.key?(symbol.name) || @shared.include?(symbol))
          io.puts "%type #{tag.s_value} #{@names.output(symbol.name)}"
        end
      end
    end

    # @rbs () -> void
    def warn_about_rule_order
      return unless (logger = @logger)

      @grammar.rules.slice_after { |rule| printable_rule?(rule) }.each do |group|
        parent = group.last
        moved = group.find do |rule|
          rule.lhs.midrule? && !printable_rule?(rule) && !rule.original_rule.equal?(parent)
        end
        next unless moved

        logger.warn("preprocessing changes rule order for a midrule action in #{moved.original_rule.lhs.name} at line #{moved.lineno}; reduce/reduce resolution may change")
        break
      end
    end

    # @rbs (Lexer::Location loc) -> String
    def source_text(loc)
      lines = loc.grammar_file.lines
      first = loc.first_line - 1
      last = loc.last_line - 1
      if first == last
        lines.fetch(first)[loc.first_column...loc.last_column] || ""
      else
        [lines.fetch(first)[loc.first_column..-1], *lines[(first + 1)...last], lines.fetch(last)[0...loc.last_column]].join("\n")
      end
    end

    # @rbs (String directive, Array[Grammar::Node::Symbol] symbols) -> String?
    def symbol_declaration(directive, symbols)
      # Inline expansion can remove nonterminals named in type declarations.
      symbols = symbols.select { |symbol| @symbol_names.include?(symbol.id.s_value) }
      return if symbols.empty?

      parts = [directive]
      symbols.slice_when { |left, right| left.tag&.s_value != right.tag&.s_value }.each do |group|
        tag = group.fetch(0).tag&.s_value
        parts << tag if tag
        parts.concat(group.map { |symbol| @names.output(symbol.id.s_value) })
      end
      parts.join(" ")
    end

    # @rbs (IO | StringIO io) -> void
    def print_rules(io)
      rules = @grammar.rules.select { |rule| printable_rule?(rule) }
      rules.chunk(&:lhs).each do |lhs, alternatives|
        io.puts "", @names.output(lhs.name)
        alternatives.each_with_index do |rule, i|
          io.puts "    #{i.zero? ? ':' : '|'} #{rule_rhs(rule)}"
        end
        io.puts "    ;"
      end
    end

    # @rbs (Grammar::Rule rule) -> bool
    def printable_rule?(rule)
      !rule.initial_rule? && (!rule.lhs.midrule? || @shared.include?(rule.lhs))
    end

    # @rbs (Grammar::Rule rule) -> String
    def rule_rhs(rule)
      parts = rule.rhs.map { |symbol| rhs_part(symbol) }.compact
      parts << "%empty" if parts.empty?
      if (precedence = rule.precedence_sym) && precedence != rule.rhs.reverse.find(&:term?)
        parts << "%prec #{@names.output(precedence.name)}"
      end
      final_action = trailing_action(rule) if @full
      parts << final_action if final_action
      parts.join(" ")
    end

    # @rbs (Grammar::Symbol symbol) -> String?
    def rhs_part(symbol)
      return @names.output(symbol.name) if !symbol.midrule? || @shared.include?(symbol)
      return unless @full

      midrule = @midrules.fetch(symbol)
      "#{action(midrule)}#{midrule.lhs_tag&.s_value}"
    end

    # @rbs (Grammar::Rule rule) -> String?
    def trailing_action(rule)
      if @shared.include?(rule.lhs)
        # The shared rule reduces at the same stack position as the midrule action.
        return "{#{rule.translated_code(@grammar)}}"
      end
      code = action(rule)
      return code if code

      last = rule.rhs.last
      "{}" if last&.midrule? && !@shared.include?(last)
    end

    # @rbs (Grammar::Rule rule) -> String?
    def action(rule)
      return unless (token_code = rule.token_code)

      code = Grammar::Code::RuleAction.new(type: :rule_action, token_code: token_code, rule: rule, grammar: @grammar)
      "{#{code.normalized_source}}"
    end
  end
end
