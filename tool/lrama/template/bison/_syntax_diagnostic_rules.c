<%- if multiple -%>
<%# Class scope makes later rules visible in C++ without repeating default arguments. -%>
#ifdef __cplusplus
<%- rules.each do |rule| -%>
#define yysyntax_diagnostic_<%= rule[:name] %> yysyntaxdiag_rules::yysyntaxdiag_rule_<%= rule[:name] %>
<%- end -%>
#define YYSYNTAXDIAG_RULE(name) yysyntaxdiag_rule_##name
namespace {
struct yysyntaxdiag_rules {
#else
#define YYSYNTAXDIAG_RULE(name) yysyntax_diagnostic_##name
<%- rules.each do |rule| -%>
static int yysyntax_diagnostic_<%= rule[:name] %> (<%= rule[:formals] %>);
<%- end -%>
#endif
<%- end -%>
<%- rules.each do |rule| -%>
YY_ATTRIBUTE_UNUSED
static int <%= rule[:function] %> (<%= rule[:formals] %>)
{
<%- rule[:clauses].each_with_index do |clause, i| -%>
<%- if clause[:partial] -%>
#define YYSYNTAX_DIAGNOSTIC_REJECT goto yysyntaxdiag_next_clause_<%= i %>
<%- end -%>
  {
    yysyntaxdiag_capture yysyntaxdiag_caps[<%= clause[:capture_count] %>];
<%- if clause[:count] > 1 -%>
    yysyntaxdiag_capture yysyntaxdiag_candidate[<%= clause[:capture_count] %>];
<%- end -%>
<%- scratch = clause[:count] > 1 ? "yysyntaxdiag_candidate" : "yysyntaxdiag_caps" -%>
    int yysyntaxdiag_pattern = yysyntaxdiag_choose (yyctx, <%= clause[:first_id] %>, <%= clause[:count] %>, yysyntaxdiag_caps, <%= scratch %>);
    if (yysyntaxdiag_pattern == YYENOMEM) return YYENOMEM;
    if (yysyntaxdiag_pattern)
      {
<%- clause[:declarations].each do |declaration| -%>
<%= declaration %>
<%- end -%>
<%- clause[:locations].each do |loc| -%>
<%- if loc[:condition] -%>
if (<%= loc[:condition] %>)
  {
<%- end -%>
<%= "    " if loc[:condition] %>{
  YYPTRDIFF_T yysyntaxdiag_first = yysyntaxdiag_caps[<%= loc[:index] %>].first;
  YYPTRDIFF_T yysyntaxdiag_last = yysyntaxdiag_caps[<%= loc[:index] %>].last;
  YYLTYPE yysyntaxdiag_rhs[3];
  yysyntaxdiag_rhs[0] = *yysyntaxdiag_location (yyctx, yysyntaxdiag_first > 0 ? yysyntaxdiag_first - 1 : 0);
  if (yysyntaxdiag_first <= yysyntaxdiag_last)
    {
      yysyntaxdiag_rhs[1] = *yysyntaxdiag_location (yyctx, yysyntaxdiag_first);
      yysyntaxdiag_rhs[2] = *yysyntaxdiag_location (yyctx, yysyntaxdiag_last);
      YYLLOC_DEFAULT (<%= loc[:range] %>, yysyntaxdiag_rhs, 2);
    }
  else
    {
      YYLLOC_DEFAULT (<%= loc[:range] %>, yysyntaxdiag_rhs, 0);
    }
}

<%- if loc[:condition] -%>
    <%= loc[:variable] %> = &<%= loc[:range] %>;
  }
else
  <%= loc[:variable] %> = <%= loc[:pointer] %>;

<%- end -%>
<%- end -%>
#line <%= clause[:line] %> <%= path %>
{<%= clause[:code] %>}
#line [@oline@] [@ofile@]
        return 1;
      }
  }
<%- if clause[:partial] -%>
#undef YYSYNTAX_DIAGNOSTIC_REJECT
  goto yysyntaxdiag_next_clause_<%= i %>;
yysyntaxdiag_next_clause_<%= i %>: ;
<%- end -%>
<%- end -%>

  return 0;
}

<%- end -%>
<%- if multiple -%>
#ifdef __cplusplus
};
}
#endif
#undef YYSYNTAXDIAG_RULE
<%- end -%>
