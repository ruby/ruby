<%# b4_shared_declarations -%>
<%- prefix = output.api_prefix -%>
<%- upper = prefix.upcase -%>
  <%-# b4_cpp_guard_open([b4_spec_mapped_header_file]) -%>
    <%- if output.spec_mapped_header_file -%>
#ifndef <%= output.b4_cpp_guard__b4_spec_mapped_header_file %>
# define <%= output.b4_cpp_guard__b4_spec_mapped_header_file %>
    <%- end -%>
  <%-# b4_declare_yydebug & b4_YYDEBUG_define -%>
/* Debug traces.  */
#ifndef <%= upper %>DEBUG
<%- if upper == "YY" -%>
# define YYDEBUG 0
<%- else -%>
# if defined YYDEBUG && YYDEBUG
#  define <%= upper %>DEBUG 1
# else
#  define <%= upper %>DEBUG 0
# endif
<%- end -%>
#endif
#if <%= upper %>DEBUG && !defined(<%= prefix %>debug)
extern int <%= prefix %>debug;
#endif
<%= output.percent_code("requires") %>

  <%-# b4_token_enums_defines -%>
/* Token kinds.  */
#ifndef <%= upper %>TOKENTYPE
# define <%= upper %>TOKENTYPE
  enum <%= prefix %>tokentype
  {
<%= output.token_enums -%>
  };
  typedef enum <%= prefix %>tokentype <%= prefix %>token_kind_t;
#endif

  <%-# b4_declare_yylstype -%>
    <%-# b4_value_type_define -%>
/* Value type.  */
<% if output.grammar.union %>
#if ! defined <%= upper %>STYPE && ! defined <%= upper %>STYPE_IS_DECLARED
union <%= upper %>STYPE
{
<%= output.union_members -%>

};
typedef union <%= upper %>STYPE <%= upper %>STYPE;
# define <%= upper %>STYPE_IS_TRIVIAL 1
# define <%= upper %>STYPE_IS_DECLARED 1
#endif
<% else %>
#if ! defined <%= upper %>STYPE && ! defined <%= upper %>STYPE_IS_DECLARED
typedef int <%= upper %>STYPE;
# define <%= upper %>STYPE_IS_TRIVIAL 1
# define <%= upper %>STYPE_IS_DECLARED 1
#endif
<% end %>

    <%-# b4_location_type_define -%>
/* Location type.  */
#if ! defined <%= upper %>LTYPE && ! defined <%= upper %>LTYPE_IS_DECLARED
typedef struct <%= upper %>LTYPE <%= upper %>LTYPE;
struct <%= upper %>LTYPE
{
  int first_line;
  int first_column;
  int last_line;
  int last_column;
};
# define <%= upper %>LTYPE_IS_DECLARED 1
# define <%= upper %>LTYPE_IS_TRIVIAL 1
#endif




  <%-# b4_declare_yyerror_and_yylex. Not supported -%>
  <%-# b4_declare_yyparse -%>
int <%= prefix %>parse (<%= output.parse_param %>);


<%= output.percent_code("provides") %>
  <%-# b4_cpp_guard_close([b4_spec_mapped_header_file]) -%>
    <%- if output.spec_mapped_header_file -%>
#endif /* !<%= output.b4_cpp_guard__b4_spec_mapped_header_file %>  */
    <%- end -%>
