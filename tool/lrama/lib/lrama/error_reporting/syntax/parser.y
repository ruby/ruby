class Lrama::ErrorReporting::Syntax::Parser
  expect 0
  error_on_expect_mismatch

  token RULE NAME SYMBOL PARSE ERROR LITERAL ACTION SECTION PARTIAL PARAMS

rule
  spec: SECTION? rules SECTION?
        { result = Spec.new(val[0]&.text, val[1], val[2]&.text, val[0]&.line, val[2]&.line) }

  rules: rule_def
         { result = [val[0]] }
       | rules rule_def
         { result = val[0] << val[1] }

  rule_def: RULE ident PARAMS? "=" PARSE ERROR? start? clauses ";"?
            { result = Rule.new(val[1], val[2]&.text, val[6], val[7].compact, val[0].line) }

  start: "(" symbol ")" { result = val[1] }

  clauses: { result = [] }
         | clauses patterns PARTIAL? ACTION
           {
             code = val[3]
             if code.text.strip == "."
               warn "#{@lexer.path}:#{code.line}:#{code.column}: ignoring unreachable clause" if @warnings
             else
               clause = Clause.new(val[1], code.text, !val[2].nil?, val[1].first.line, code.line, val[0].size + 1)
             end
             result = val[0] << clause
           }

  patterns: "|" expr
            { result = [Pattern.new(val[1], [], val[0].line)] }
          | "|" expr lookahead
            { result = [Pattern.new(val[1], val[2], val[0].line)] }
          | "|" expr lookahead patterns
            { result = [Pattern.new(val[1], val[2], val[0].line)] + val[3] }

  lookahead: "@" constraints { result = val[1] }

  constraints: look_symbol { result = [val[0]] }
             | constraints "," look_symbol { result = val[0] << val[2] }

  look_symbol: symbol
               { result = val[0].start_with?("first(") ? [:first, val[0][6...-1]] : [:token, val[0]] }
             | "_" { result = [:token, "_"] }
             | "." { result = [:token, "."] }

  expr: empty_or_seq
      | expr "|" empty_or_seq { result = [:alt, val[0], val[2]] }

  empty_or_seq: { result = [:empty] }
              | sequence

  sequence: sequence_term
          | sequence ";" sequence_term { result = [:seq, val[0], val[2]] }
          | sequence filter   { result = [:seq, val[0], val[1]] }

  sequence_term: term | filter

  term: atom
      | atom "*"     { result = [:star, val[0]] }
      | atom "*" "*" { result = [:longest_star, val[0]] }
      | atom "?"     { result = [:optional, val[0]] }

  atom: "(" expr ")"    { result = val[1] }
      | capturable
      | ident "=" capturable { result = [:capture, val[0], val[2]] }

  capturable: symbol       { result = [:symbol, val[0]] }
            | "_"          { result = [:any] }
            | "[" expr "]" { result = val[1].first == :reduce ? [:longest_reduce, val[1][1]] : [:reduce, val[1]] }

  filter: "/" { result = [:filter, nil, []] }
        | "/" symbol ":" { result = [:filter, val[1], []] }
        | "/" "_" ":" { result = [:filter, nil, []] }
        | "/" filter_terms { result = [:filter, nil, val[1]] }
        | "/" symbol ":" filter_terms { result = [:filter, val[1], val[3]] }
        | "/" "_" ":" filter_terms { result = [:filter, nil, val[3]] }

  filter_terms: filter_term { result = [val[0]] }
              | filter_terms filter_term { result = val[0] << val[1] }

  filter_term: "."     { result = "." }
             | "_"     { result = "_" }
             | "_" "*" { result = "_*" }
             | symbol

  symbol: symbol_ident
        | LITERAL { result = val[0].text }
        | symbol_ident "(" arguments ")" { result = "#{val[0]}(#{val[2].join(',')})" }

  symbol_ident: ident | SYMBOL { result = val[0].text }

  arguments: symbol { result = [val[0]] }
           | arguments "," symbol { result = val[0] << val[2] }

  ident: NAME { result = val[0].text }
       | ERROR { result = val[0].text }
       | PARSE { result = val[0].text }
       | RULE { result = val[0].text }

end

---- header
require_relative "clause"
require_relative "lexer"
require_relative "pattern"
require_relative "rule"
require_relative "spec"

---- inner
def self.parse(source, path, warnings: true)
  new(source, path, warnings: warnings).do_parse
end

def initialize(source, path, warnings: true)
  @warnings = warnings
  @lexer = Lrama::ErrorReporting::Syntax::Lexer.new(source, path)
end

def next_token
  @lexer.next_token
end

def on_error(token_id, token, _stack)
  line, column = token ? [token.line, token.column] : @lexer.location
  unexpected = case token_to_str(token_id)
               when "ACTION" then "action"
               when "SECTION" then "C section"
               when "PARAMS" then "parameter list"
               else token ? token.text.inspect : "end of file"
               end
  raise Lrama::ErrorReporting::Syntax::Error, "#{@lexer.path}:#{line}:#{column}: unexpected #{unexpected}"
end
