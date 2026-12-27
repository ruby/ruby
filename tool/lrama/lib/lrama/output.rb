# frozen_string_literal: true

require_relative "tracer/duration"

module Lrama
  class Output
    include Tracer::Duration

    attr_reader :grammar_file_path, :quoted_grammar_file_path, :context, :grammar, :error_recovery, :include_header, :error_reporting

    # The following methods are delegated to the context.

    def yyfinal
      @context.yyfinal
    end

    def yylast
      @context.yylast
    end

    def yyntokens
      @context.yyntokens
    end

    def yynnts
      @context.yynnts
    end

    def yynrules
      @context.yynrules
    end

    def yynstates
      @context.yynstates
    end

    def yymaxutok
      @context.yymaxutok
    end

    def yypact_ninf
      @context.yypact_ninf
    end

    def yytable_ninf
      @context.yytable_ninf
    end

    # The following methods are delegated to the grammar.

    def eof_symbol
      @grammar.eof_symbol
    end

    def error_symbol
      @grammar.error_symbol
    end

    def undef_symbol
      @grammar.undef_symbol
    end

    def accept_symbol
      @grammar.accept_symbol
    end

    def api_token_raw?
      @grammar.api_token_raw?
    end

    def initialize(
      out:, output_file_path:, template_name:, grammar_file_path:,
      context:, grammar:, header_out: nil, header_file_path: nil, error_recovery: false, error_reporting: nil
    )
      @out = out
      @output_file_path = output_file_path
      @template_name = template_name
      @grammar_file_path = grammar_file_path
      @quoted_grammar_file_path = quote_filename(grammar_file_path)
      @header_out = header_out
      @header_file_path = header_file_path
      @context = context
      @grammar = grammar
      @error_recovery = error_recovery
      @error_reporting = error_reporting
      @include_header = header_file_path ? include_header_path(output_file_path, header_file_path) : nil
    end

    def parse_error_custom?
      @grammar.parse_error_custom? || !@error_reporting.nil?
    end

    def error_reporting_save_depths
      return unless @error_reporting

      depths = @context.yyr2
      @context.states.rules.each do |rule|
        next unless rule.token_code

        position = rule.position_in_original_rule_rhs || rule.rhs.length
        number = rule.id + 1
        rule.token_code.references.each do |ref|
          next if ref.name == "$"
          next unless (ref.type == :dollar && @error_reporting.needs_values?) ||
                      (ref.type == :at && @error_reporting.needs_locations?)

          depths[number] = [depths[number], position - ref.index + 1].max
        end
      end
      depths unless depths == @context.yyr2
    end

    if ERB.instance_method(:initialize).parameters.last.first == :key
      def self.erb(input)
        ERB.new(input, trim_mode: '-')
      end
    else
      def self.erb(input)
        ERB.new(input, nil, '-')
      end
    end

    def render_partial(file)
      ERB.render(partial_file(file), context: @context, output: self)
    end

    def render
      report_duration(:render) do
        tmp = eval_template(template_file, @output_file_path)
        @out << tmp

        if @header_file_path
          tmp = eval_template(header_template_file, @header_file_path)

          if @header_out
            @header_out << tmp
          else
            File.binwrite(@header_file_path, tmp)
          end
        end
      end
    end

    def api_prefix
      @grammar.define.fetch("api.prefix", "yy")
    end

    # A part of b4_token_enums
    def token_enums
      tokens = @context.yytokentype
      tokens.map.with_index do |(s_value, token_id, display_name), index|
        s_value = s_value.sub(/\AYY/, api_prefix.upcase) if %w[YYEMPTY YYEOF YYerror YYUNDEF].include?(s_value)
        s = sprintf("%s = %d%s", s_value, token_id, index == tokens.length - 1 ? "" : ",")

        if display_name
          sprintf("    %-30s /* %s  */\n", s, display_name)
        else
          sprintf("    %s\n", s)
        end
      end.join
    end

    # b4_symbol_enum
    def symbol_enum
      last_sym_number = @context.yysymbol_kind_t.last[1]
      @context.yysymbol_kind_t.map do |s_value, sym_number, display_name|
        s = sprintf("%s = %d%s", s_value, sym_number, (sym_number == last_sym_number) ? "" : ",")

        if display_name
          sprintf("  %-40s /* %s  */\n", s, display_name)
        else
          sprintf("  %s\n", s)
        end
      end.join
    end

    def yytranslate
      int_array_to_string(@context.yytranslate)
    end

    def yytranslate_inverted
      int_array_to_string(@context.yytranslate_inverted)
    end

    def yyrline
      int_array_to_string(@context.yyrline)
    end

    def yytname
      string_array_to_string(@context.yytname) + " YY_NULLPTR"
    end

    # b4_int_type_for
    def int_type_for(ary)
      min = ary.min
      max = ary.max

      case
      when (-127 <= min && min <= 127) && (-127 <= max && max <= 127)
        "yytype_int8"
      when (0 <= min && min <= 255) && (0 <= max && max <= 255)
        "yytype_uint8"
      when (-32767 <= min && min <= 32767) && (-32767 <= max && max <= 32767)
        "yytype_int16"
      when (0 <= min && min <= 65535) && (0 <= max && max <= 65535)
        "yytype_uint16"
      else
        "int"
      end
    end

    def symbol_actions_for_printer
      @grammar.symbols.map do |sym|
        next unless sym.printer

        <<-STR
    case #{sym.enum_name}: /* #{sym.comment}  */
#line #{sym.printer.lineno} #{@quoted_grammar_file_path}
         {#{sym.printer.translated_code(sym.tag)}}
#line [@oline@] [@ofile@]
        break;

        STR
      end.join
    end

    def symbol_actions_for_destructor
      @grammar.symbols.map do |sym|
        next unless sym.destructor

        <<-STR
    case #{sym.enum_name}: /* #{sym.comment}  */
#line #{sym.destructor.lineno} #{@quoted_grammar_file_path}
         {#{sym.destructor.translated_code(sym.tag)}}
#line [@oline@] [@ofile@]
        break;

        STR
      end.join
    end

    # b4_user_initial_action
    def user_initial_action(comment = "")
      return "" unless @grammar.initial_action

      <<-STR
        #{comment}
#line #{@grammar.initial_action.line} #{@quoted_grammar_file_path}
        {#{@grammar.initial_action.translated_code}}
      STR
    end

    def after_shift_function(comment = "")
      return "" unless @grammar.after_shift

      <<-STR
        #{comment}
#line #{@grammar.after_shift.line} #{@quoted_grammar_file_path}
        {#{@grammar.after_shift.s_value}(#{parse_param_name});}
#line [@oline@] [@ofile@]
      STR
    end

    def before_reduce_function(comment = "")
      return "" unless @grammar.before_reduce

      <<-STR
        #{comment}
#line #{@grammar.before_reduce.line} #{@quoted_grammar_file_path}
        {#{@grammar.before_reduce.s_value}(yylen#{user_args});}
#line [@oline@] [@ofile@]
      STR
    end

    def after_reduce_function(comment = "")
      return "" unless @grammar.after_reduce

      <<-STR
        #{comment}
#line #{@grammar.after_reduce.line} #{@quoted_grammar_file_path}
        {#{@grammar.after_reduce.s_value}(yylen#{user_args});}
#line [@oline@] [@ofile@]
      STR
    end

    def after_shift_error_token_function(comment = "")
      return "" unless @grammar.after_shift_error_token

      <<-STR
        #{comment}
#line #{@grammar.after_shift_error_token.line} #{@quoted_grammar_file_path}
        {#{@grammar.after_shift_error_token.s_value}(#{parse_param_name});}
#line [@oline@] [@ofile@]
      STR
    end

    def after_pop_stack_function(len, comment = "")
      return "" unless @grammar.after_pop_stack

      <<-STR
        #{comment}
#line #{@grammar.after_pop_stack.line} #{@quoted_grammar_file_path}
        {#{@grammar.after_pop_stack.s_value}(#{len}#{user_args});}
#line [@oline@] [@ofile@]
      STR
    end

    def symbol_actions_for_error_token
      @grammar.symbols.map do |sym|
        next unless sym.error_token

        <<-STR
    case #{sym.enum_name}: /* #{sym.comment}  */
#line #{sym.error_token.lineno} #{@quoted_grammar_file_path}
         {#{sym.error_token.translated_code(sym.tag)}}
#line [@oline@] [@ofile@]
        break;

        STR
      end.join
    end

    # @rbs () -> bool
    def eliminate_unit_rules?
      !@error_reporting && @grammar.eliminate_unit_rules?
    end

    # b4_user_actions
    def user_actions
      action = @context.states.rules.map do |rule|
        next unless rule.token_code

        code = rule.token_code
        spaces = " " * (code.column - 1)

        <<-STR
  case #{rule.id + 1}: /* #{rule.as_comment}  */
#line #{code.line} #{@quoted_grammar_file_path}
#{spaces}{#{rule.translated_code(@grammar)}}
#line [@oline@] [@ofile@]
    break;

        STR
      end.join

      action + <<-STR

#line [@oline@] [@ofile@]
      STR
    end

    def omit_blanks(param)
      param.strip
    end

    # b4_parse_param
    def parse_param
      @grammar.parse_params.map { |param| omit_blanks(param) }.join(", ")
    end

    def lex_param
      @grammar.lex_params.map { |param| omit_blanks(param) }.join(", ")
    end

    # b4_user_formals
    def user_formals
      if @grammar.parse_params.any?
        ", #{parse_param}"
      else
        ""
      end
    end

    # b4_user_args
    def user_args
      if @grammar.parse_params.any?
        ", #{parse_param_name}"
      else
        ""
      end
    end

    def extract_param_name(param)
      param[/\b([a-zA-Z0-9_]+)(?=\s*\z)/]
    end

    def parse_param_name
      @grammar.parse_params.map { |param| extract_param_name(param) }.join(", ")
    end

    def lex_param_name
      @grammar.lex_params.map { |param| extract_param_name(param) }.join(", ")
    end

    # b4_parse_param_use
    def parse_param_use(val, loc)
      str = <<-STR.dup
  YY_USE (#{val});
  YY_USE (#{loc});
      STR

      str << @grammar.parse_params.map { |param| "  YY_USE (#{extract_param_name(param)});" }.join("\n")

      str
    end

    # b4_yylex_formals
    def yylex_formals
      ary = ["&yylval"]
      ary << "&yylloc" if @grammar.locations

      if @grammar.lex_params.any?
        ary << lex_param_name
      end

      "(#{ary.join(', ')})"
    end

    # b4_table_value_equals
    def table_value_equals(table, value, literal, symbol)
      if literal < table.min || table.max < literal
        "0"
      else
        "((#{value}) == #{symbol})"
      end
    end

    # b4_yyerror_args
    def yyerror_args
      ary = ["&yylloc"]

      if @grammar.parse_params.any?
        ary << parse_param_name
      end

      "#{ary.join(', ')}"
    end

    def template_basename
      File.basename(template_file)
    end

    def aux
      @grammar.aux
    end

    INT_ARRAY_LINE_FORMATS = (0..10).map { |n| ("  " + (["%6d"] * n).join(",")).freeze }.freeze
    # Lines of integers which are formatted at once.
    INT_ARRAY_LINES = 50
    INT_ARRAY_BLOCK_FORMAT = ([INT_ARRAY_LINE_FORMATS[10]] * INT_ARRAY_LINES).join(",\n").freeze

    def int_array_to_string(ary)
      block_size = 10 * INT_ARRAY_LINES
      return int_array_lines_to_string(ary) if ary.size < block_size

      blocks = [] #: Array[String]
      offset = 0
      while offset + block_size <= ary.size
        blocks << format(INT_ARRAY_BLOCK_FORMAT, *ary[offset, block_size])
        offset += block_size
      end
      blocks << int_array_lines_to_string(ary[offset..-1]) if offset < ary.size
      blocks.join(",\n")
    end

    def int_array_lines_to_string(ary)
      ary.each_slice(10).map do |slice|
        format(INT_ARRAY_LINE_FORMATS[slice.size], *slice)
      end.join(",\n")
    end

    def spec_mapped_header_file
      @header_file_path
    end

    def b4_cpp_guard__b4_spec_mapped_header_file
      if @header_file_path
        "YY_#{api_prefix.upcase}_" + @header_file_path.gsub(/[^a-zA-Z_0-9]+/, "_").upcase + "_INCLUDED"
      else
        ""
      end
    end

    def prologue(after_union: false)
      nodes = @grammar.nodes
      split = nodes.index { |node| node.is_a?(Grammar::Node::UnionDecl) } || nodes.size
      declarations = after_union ? nodes.drop(split) : nodes.take(split)
      source_blocks(declarations.grep(Grammar::Node::PrologueDecl))
    end

    def union_members
      source_blocks(@grammar.nodes.grep(Grammar::Node::UnionDecl))
    end

    # b4_percent_code_get
    def percent_code(name)
      source_blocks(@grammar.nodes.grep(Grammar::Node::CodeDecl).select { |node| node.id.s_value == name })
    end

    def quote_filename(path)
      escaped = path.gsub(/["\\\r\n]/) { |char| char.dump[1...-1] }
      %("#{escaped}")
    end

    private

    def source_blocks(nodes)
      return "" if nodes.empty?

      nodes.map do |node|
        %Q(#line #{node.code.first_line} #{@quoted_grammar_file_path}\n#{node.code.s_value}\n)
      end.join + "#line [@oline@] [@ofile@]\n"
    end

    def include_header_path(output_file_path, header_file_path)
      if File.identical?(File.dirname(output_file_path), File.dirname(header_file_path))
        File.basename(header_file_path)
      else
        header_file_path.sub(/\A\.\//, "")
      end
    end

    def eval_template(file, path)
      tmp = ERB.render(file, context: @context, output: self)
      replace_special_variables(tmp, path)
    end

    def template_file
      File.join(template_dir, @template_name)
    end

    def header_template_file
      File.join(template_dir, "bison/yacc.h")
    end

    def partial_file(file)
      File.join(template_dir, file)
    end

    def template_dir
      File.expand_path('../../template', __dir__)
    end

    def string_array_to_string(ary)
      result = ""
      tmp = " "

      ary.each do |s|
        replaced = s.gsub('\\', '\\\\\\\\').gsub('"', '\\"')
        if (tmp + replaced + " \"\",").length > 75
          result = "#{result}#{tmp}\n"
          tmp = "  \"#{replaced}\","
        else
          tmp = "#{tmp} \"#{replaced}\","
        end
      end

      result + tmp
    end

    # Replaces "[@oline@]" with the number of the next line of the output and
    # "[@ofile@]" with the name of the output file.
    def replace_special_variables(str, ofile)
      quoted_ofile = quote_filename(ofile).b
      # Bytes are searched so that a search does not depend on characters before it.
      source = str.b
      result = String.new(capacity: source.bytesize + 4096)
      position = 0
      line = 1
      while (found = source.index("[@o", position))
        marker = source.byteslice(found, 9)
        if marker == "[@oline@]" || marker == "[@ofile@]"
          text = source.byteslice(position, found - position) #: String
          line += text.count("\n")
          result << text << (marker == "[@oline@]" ? (line + 1).to_s : quoted_ofile)
          position = found + 9
        else
          text = source.byteslice(position, found + 3 - position) #: String
          line += text.count("\n")
          result << text
          position = found + 3
        end
      end
      result << source.byteslice(position, source.bytesize - position)
      result.force_encoding(str.encoding)
    end
  end
end
