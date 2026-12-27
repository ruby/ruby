<%# b4_generated_by -%>
/* A Bison parser, made by Lrama <%= Lrama::VERSION %>.  */

<%# b4_copyright -%>
/* Bison implementation for Yacc-like parsers in C

   Copyright (C) 1984, 1989-1990, 2000-2015, 2018-2021 Free Software Foundation,
   Inc.

   This program is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
   (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program.  If not, see <https://www.gnu.org/licenses/>.  */

/* As a special exception, you may create a larger work that contains
   part or all of the Bison parser skeleton and distribute that work
   under terms of your choice, so long as that work isn't itself a
   parser generator using the skeleton or a modified version thereof
   as a parser skeleton.  Alternatively, if you modify or redistribute
   the parser skeleton itself, you may (at your option) remove this
   special exception, which will cause the skeleton and the resulting
   Bison output files to be licensed under the GNU General Public
   License without this special exception.

   This special exception was added by the Free Software Foundation in
   version 2.2 of Bison.  */

/* C LALR(1) parser skeleton written by Richard Stallman, by
   simplifying the original so-called "semantic" parser.  */

<%# b4_disclaimer -%>
/* DO NOT RELY ON FEATURES THAT ARE NOT DOCUMENTED in the manual,
   especially those whose name start with YY_ or yy_.  They are
   private implementation details that can be changed or removed.  */

/* All symbols defined below should begin with yy or YY, to avoid
   infringing on user name space.  This should be done even for local
   variables, as they might otherwise be expanded by user macros.
   There are some unavoidable exceptions within include files to
   define necessary library symbols; they are noted "INFRINGES ON
   USER NAME SPACE" below.  */

<%# b4_identification -%>
/* Identify Bison output, and Bison version.  */
#define YYBISON 30802

/* Bison version string.  */
#define YYBISON_VERSION "3.8.2"

/* Skeleton name.  */
#define YYSKELETON_NAME "<%= output.template_basename %>"

/* Pure parsers.  */
#define YYPURE 1

<%- shifted_state_only = output.error_reporting && output.error_reporting.shifted_state_only? -%>
<%- journal = output.error_reporting && !shifted_state_only -%>
<%- if output.error_reporting -%>
#define YYSYNTAX_DIAGNOSTIC_ENABLED 1

<%- end -%>
/* Push parsers.  */
#define YYPUSH 0

/* Pull parsers.  */
#define YYPULL 1
<%- prefix = output.api_prefix -%>
<%- upper = prefix.upcase -%>
<%- if prefix != "yy" -%>
<%- %w[parse lex error debug nerrs lval char lloc].each do |name| -%>
#define yy<%= name %> <%= prefix %><%= name %>
<%- end -%>
<%- end -%>
<%- if upper != "YY" -%>
<%- %w[STYPE LTYPE EMPTY EOF error UNDEF].each do |name| -%>
#define YY<%= name %> <%= upper %><%= name %>
<%- end -%>
<%- end -%>


<%= output.percent_code("top") -%>
<%# b4_user_pre_prologue -%>
<%= output.prologue -%>

<%# b4_cast_define -%>
# ifndef YY_CAST
#  ifdef __cplusplus
#   define YY_CAST(Type, Val) static_cast<Type> (Val)
#   define YY_REINTERPRET_CAST(Type, Val) reinterpret_cast<Type> (Val)
#  else
#   define YY_CAST(Type, Val) ((Type) (Val))
#   define YY_REINTERPRET_CAST(Type, Val) ((Type) (Val))
#  endif
# endif
<%# b4_null_define -%>
# ifndef YY_NULLPTR
#  if defined __cplusplus
#   if 201103L <= __cplusplus
#    define YY_NULLPTR nullptr
#   else
#    define YY_NULLPTR 0
#   endif
#  else
#   define YY_NULLPTR ((void*)0)
#  endif
# endif

<%# b4_header_include_if -%>
<%- if output.include_header -%>
#include "<%= output.include_header %>"
<%- else -%>
/* Use api.header.include to #include this header
   instead of duplicating it here.  */
<%= output.render_partial("bison/_yacc.h") %>
<%- end -%>
<%# b4_declare_symbol_enum -%>
/* Symbol kind.  */
enum yysymbol_kind_t
{
<%= output.symbol_enum -%>
};
typedef enum yysymbol_kind_t yysymbol_kind_t;




<%# b4_user_post_prologue -%>
<%= output.prologue(after_union: true) -%>
<%# b4_c99_int_type_define -%>
#ifdef short
# undef short
#endif

/* On compilers that do not define __PTRDIFF_MAX__ etc., make sure
   <limits.h> and (if available) <stdint.h> are included
   so that the code can choose integer types of a good width.  */

#ifndef __PTRDIFF_MAX__
# include <limits.h> /* INFRINGES ON USER NAME SPACE */
# if defined __STDC_VERSION__ && 199901 <= __STDC_VERSION__
#  include <stdint.h> /* INFRINGES ON USER NAME SPACE */
#  define YY_STDINT_H
# endif
#endif

/* Narrow types that promote to a signed type and that can represent a
   signed or unsigned integer of at least N bits.  In tables they can
   save space and decrease cache pressure.  Promoting to a signed type
   helps avoid bugs in integer arithmetic.  */

#ifdef __INT_LEAST8_MAX__
typedef __INT_LEAST8_TYPE__ yytype_int8;
#elif defined YY_STDINT_H
typedef int_least8_t yytype_int8;
#else
typedef signed char yytype_int8;
#endif

#ifdef __INT_LEAST16_MAX__
typedef __INT_LEAST16_TYPE__ yytype_int16;
#elif defined YY_STDINT_H
typedef int_least16_t yytype_int16;
#else
typedef short yytype_int16;
#endif

/* Work around bug in HP-UX 11.23, which defines these macros
   incorrectly for preprocessor constants.  This workaround can likely
   be removed in 2023, as HPE has promised support for HP-UX 11.23
   (aka HP-UX 11i v2) only through the end of 2022; see Table 2 of
   <https://h20195.www2.hpe.com/V2/getpdf.aspx/4AA4-7673ENW.pdf>.  */
#ifdef __hpux
# undef UINT_LEAST8_MAX
# undef UINT_LEAST16_MAX
# define UINT_LEAST8_MAX 255
# define UINT_LEAST16_MAX 65535
#endif

#if defined __UINT_LEAST8_MAX__ && __UINT_LEAST8_MAX__ <= __INT_MAX__
typedef __UINT_LEAST8_TYPE__ yytype_uint8;
#elif (!defined __UINT_LEAST8_MAX__ && defined YY_STDINT_H \
       && UINT_LEAST8_MAX <= INT_MAX)
typedef uint_least8_t yytype_uint8;
#elif !defined __UINT_LEAST8_MAX__ && UCHAR_MAX <= INT_MAX
typedef unsigned char yytype_uint8;
#else
typedef short yytype_uint8;
#endif

#if defined __UINT_LEAST16_MAX__ && __UINT_LEAST16_MAX__ <= __INT_MAX__
typedef __UINT_LEAST16_TYPE__ yytype_uint16;
#elif (!defined __UINT_LEAST16_MAX__ && defined YY_STDINT_H \
       && UINT_LEAST16_MAX <= INT_MAX)
typedef uint_least16_t yytype_uint16;
#elif !defined __UINT_LEAST16_MAX__ && USHRT_MAX <= INT_MAX
typedef unsigned short yytype_uint16;
#else
typedef int yytype_uint16;
#endif

<%# b4_sizes_types_define -%>
#ifndef YYPTRDIFF_T
# if defined __PTRDIFF_TYPE__ && defined __PTRDIFF_MAX__
#  define YYPTRDIFF_T __PTRDIFF_TYPE__
#  define YYPTRDIFF_MAXIMUM __PTRDIFF_MAX__
# elif defined PTRDIFF_MAX
#  ifndef ptrdiff_t
#   include <stddef.h> /* INFRINGES ON USER NAME SPACE */
#  endif
#  define YYPTRDIFF_T ptrdiff_t
#  define YYPTRDIFF_MAXIMUM PTRDIFF_MAX
# else
#  define YYPTRDIFF_T long
#  define YYPTRDIFF_MAXIMUM LONG_MAX
# endif
#endif

#ifndef YYSIZE_T
# ifdef __SIZE_TYPE__
#  define YYSIZE_T __SIZE_TYPE__
# elif defined size_t
#  define YYSIZE_T size_t
# elif defined __STDC_VERSION__ && 199901 <= __STDC_VERSION__
#  include <stddef.h> /* INFRINGES ON USER NAME SPACE */
#  define YYSIZE_T size_t
# else
#  define YYSIZE_T unsigned
# endif
#endif

#define YYSIZE_MAXIMUM                                  \
  YY_CAST (YYPTRDIFF_T,                                 \
           (YYPTRDIFF_MAXIMUM < YY_CAST (YYSIZE_T, -1)  \
            ? YYPTRDIFF_MAXIMUM                         \
            : YY_CAST (YYSIZE_T, -1)))

#define YYSIZEOF(X) YY_CAST (YYPTRDIFF_T, sizeof (X))


/* Stored state numbers (used for stacks). */
typedef <%= output.int_type_for([output.yynstates - 1]) %> yy_state_t;

/* State numbers in computations.  */
typedef int yy_state_fast_t;

#ifndef YY_
# if defined YYENABLE_NLS && YYENABLE_NLS
#  if ENABLE_NLS
#   include <libintl.h> /* INFRINGES ON USER NAME SPACE */
#   define YY_(Msgid) dgettext ("bison-runtime", Msgid)
#  endif
# endif
# ifndef YY_
#  define YY_(Msgid) Msgid
# endif
#endif


<%# b4_attribute_define -%>
#ifndef YY_ATTRIBUTE_PURE
# if defined __GNUC__ && 2 < __GNUC__ + (96 <= __GNUC_MINOR__)
#  define YY_ATTRIBUTE_PURE __attribute__ ((__pure__))
# else
#  define YY_ATTRIBUTE_PURE
# endif
#endif

#ifndef YY_ATTRIBUTE_UNUSED
# if defined __GNUC__ && 2 < __GNUC__ + (7 <= __GNUC_MINOR__)
#  define YY_ATTRIBUTE_UNUSED __attribute__ ((__unused__))
# else
#  define YY_ATTRIBUTE_UNUSED
# endif
#endif

/* Tell the compiler that EXPR is rarely true, so that the code for it is
   kept out of the hot path.  */
#ifndef YY_UNLIKELY
# if defined __GNUC__ || defined __clang__
#  define YY_UNLIKELY(Expr) __builtin_expect (!!(Expr), 0)
# elif defined __has_builtin
#  if __has_builtin (__builtin_expect)
#   define YY_UNLIKELY(Expr) __builtin_expect (!!(Expr), 0)
#  endif
# endif
#endif
#ifndef YY_UNLIKELY
# define YY_UNLIKELY(Expr) (Expr)
#endif

/* Suppress unused-variable warnings by "using" E.  */
#if ! defined lint || defined __GNUC__
# define YY_USE(E) ((void) (E))
#else
# define YY_USE(E) /* empty */
#endif

/* Suppress an incorrect diagnostic about yylval being uninitialized.  */
#if defined __GNUC__ && ! defined __ICC && 406 <= __GNUC__ * 100 + __GNUC_MINOR__
# if __GNUC__ * 100 + __GNUC_MINOR__ < 407
#  define YY_IGNORE_MAYBE_UNINITIALIZED_BEGIN                           \
    _Pragma ("GCC diagnostic push")                                     \
    _Pragma ("GCC diagnostic ignored \"-Wuninitialized\"")
# else
#  define YY_IGNORE_MAYBE_UNINITIALIZED_BEGIN                           \
    _Pragma ("GCC diagnostic push")                                     \
    _Pragma ("GCC diagnostic ignored \"-Wuninitialized\"")              \
    _Pragma ("GCC diagnostic ignored \"-Wmaybe-uninitialized\"")
# endif
# define YY_IGNORE_MAYBE_UNINITIALIZED_END      \
    _Pragma ("GCC diagnostic pop")
#else
# define YY_INITIAL_VALUE(Value) Value
#endif
#ifndef YY_IGNORE_MAYBE_UNINITIALIZED_BEGIN
# define YY_IGNORE_MAYBE_UNINITIALIZED_BEGIN
# define YY_IGNORE_MAYBE_UNINITIALIZED_END
#endif
#ifndef YY_INITIAL_VALUE
# define YY_INITIAL_VALUE(Value) /* Nothing. */
#endif

#if defined __cplusplus && defined __GNUC__ && ! defined __ICC && 6 <= __GNUC__
# define YY_IGNORE_USELESS_CAST_BEGIN                          \
    _Pragma ("GCC diagnostic push")                            \
    _Pragma ("GCC diagnostic ignored \"-Wuseless-cast\"")
# define YY_IGNORE_USELESS_CAST_END            \
    _Pragma ("GCC diagnostic pop")
#endif
#ifndef YY_IGNORE_USELESS_CAST_BEGIN
# define YY_IGNORE_USELESS_CAST_BEGIN
# define YY_IGNORE_USELESS_CAST_END
#endif


#define YY_ASSERT(E) ((void) (0 && (E)))

#if 1

/* The parser invokes alloca or malloc; define the necessary symbols.  */

# ifdef YYSTACK_USE_ALLOCA
#  if YYSTACK_USE_ALLOCA
#   ifdef __GNUC__
#    define YYSTACK_ALLOC __builtin_alloca
#   elif defined __BUILTIN_VA_ARG_INCR
#    include <alloca.h> /* INFRINGES ON USER NAME SPACE */
#   elif defined _AIX
#    define YYSTACK_ALLOC __alloca
#   elif defined _MSC_VER
#    include <malloc.h> /* INFRINGES ON USER NAME SPACE */
#    define alloca _alloca
#   else
#    define YYSTACK_ALLOC alloca
#    if ! defined _ALLOCA_H && ! defined EXIT_SUCCESS
#     include <stdlib.h> /* INFRINGES ON USER NAME SPACE */
      /* Use EXIT_SUCCESS as a witness for stdlib.h.  */
#     ifndef EXIT_SUCCESS
#      define EXIT_SUCCESS 0
#     endif
#    endif
#   endif
#  endif
# endif

# ifdef YYSTACK_ALLOC
   /* Pacify GCC's 'empty if-body' warning.  */
#  define YYSTACK_FREE(Ptr) do { /* empty */; } while (0)
#  ifndef YYSTACK_ALLOC_MAXIMUM
    /* The OS might guarantee only one guard page at the bottom of the stack,
       and a page size can be as small as 4096 bytes.  So we cannot safely
       invoke alloca (N) if N exceeds 4096.  Use a slightly smaller number
       to allow for a few compiler-allocated temporary stack slots.  */
#   define YYSTACK_ALLOC_MAXIMUM 4032 /* reasonable circa 2006 */
#  endif
# else
#  define YYSTACK_ALLOC YYMALLOC
#  define YYSTACK_FREE YYFREE
#  ifndef YYSTACK_ALLOC_MAXIMUM
#   define YYSTACK_ALLOC_MAXIMUM YYSIZE_MAXIMUM
#  endif
#  if (defined __cplusplus && ! defined EXIT_SUCCESS \
       && ! ((defined YYMALLOC || defined malloc) \
             && (defined YYFREE || defined free)))
#   include <stdlib.h> /* INFRINGES ON USER NAME SPACE */
#   ifndef EXIT_SUCCESS
#    define EXIT_SUCCESS 0
#   endif
#  endif
#  ifndef YYMALLOC
#   define YYMALLOC malloc
#   if ! defined malloc && ! defined EXIT_SUCCESS
void *malloc (YYSIZE_T); /* INFRINGES ON USER NAME SPACE */
#   endif
#  endif
#  ifndef YYFREE
#   define YYFREE free
#   if ! defined free && ! defined EXIT_SUCCESS
void free (void *); /* INFRINGES ON USER NAME SPACE */
#   endif
#  endif
# endif
#endif /* 1 */

#if (! defined yyoverflow \
     && (! defined __cplusplus \
         || (defined <%= upper %>LTYPE_IS_TRIVIAL && <%= upper %>LTYPE_IS_TRIVIAL \
             && defined <%= upper %>STYPE_IS_TRIVIAL && <%= upper %>STYPE_IS_TRIVIAL)))

/* A type that is properly aligned for any stack member.  */
union yyalloc
{
  yy_state_t yyss_alloc;
  YYSTYPE yyvs_alloc;
  YYLTYPE yyls_alloc;
};

/* The size of the maximum gap between one aligned stack and the next.  */
# define YYSTACK_GAP_MAXIMUM (YYSIZEOF (union yyalloc) - 1)

/* The size of an array large to enough to hold all stacks, each with
   N elements.  */
# define YYSTACK_BYTES(N) \
     ((N) * (YYSIZEOF (yy_state_t) + YYSIZEOF (YYSTYPE) \
             + YYSIZEOF (YYLTYPE)) \
      + 2 * YYSTACK_GAP_MAXIMUM)

# define YYCOPY_NEEDED 1

/* Relocate STACK from its old location to the new one.  The
   local variables YYSIZE and YYSTACKSIZE give the old and new number of
   elements in the stack, and YYPTR gives the new location of the
   stack.  Advance YYPTR to a properly aligned location for the next
   stack.  */
# define YYSTACK_RELOCATE(Stack_alloc, Stack)                           \
    do                                                                  \
      {                                                                 \
        YYPTRDIFF_T yynewbytes;                                         \
        YYCOPY (&yyptr->Stack_alloc, Stack, yysize);                    \
        Stack = &yyptr->Stack_alloc;                                    \
        yynewbytes = yystacksize * YYSIZEOF (*Stack) + YYSTACK_GAP_MAXIMUM; \
        yyptr += yynewbytes / YYSIZEOF (*yyptr);                        \
      }                                                                 \
    while (0)

#endif

<%- if output.error_recovery -%>
# define YYCOPY_NEEDED 1
<%- end -%>
#if defined YYCOPY_NEEDED && YYCOPY_NEEDED
/* Copy COUNT objects from SRC to DST.  The source and destination do
   not overlap.  */
# ifndef YYCOPY
#  if defined __GNUC__ && 1 < __GNUC__
#   define YYCOPY(Dst, Src, Count) \
      __builtin_memcpy (Dst, Src, YY_CAST (YYSIZE_T, (Count)) * sizeof (*(Src)))
#  else
#   define YYCOPY(Dst, Src, Count)              \
      do                                        \
        {                                       \
          YYPTRDIFF_T yyi;                      \
          for (yyi = 0; yyi < (Count); yyi++)   \
            (Dst)[yyi] = (Src)[yyi];            \
        }                                       \
      while (0)
#  endif
# endif
#endif /* !YYCOPY_NEEDED */

/* YYFINAL -- State number of the termination state.  */
#define YYFINAL  <%= output.yyfinal %>
/* YYLAST -- Last index in YYTABLE.  */
#define YYLAST   <%= output.yylast %>

/* YYNTOKENS -- Number of terminals.  */
#define YYNTOKENS  <%= output.yyntokens %>
/* YYNNTS -- Number of nonterminals.  */
#define YYNNTS  <%= output.yynnts %>
/* YYNRULES -- Number of rules.  */
#define YYNRULES  <%= output.yynrules %>
/* YYNSTATES -- Number of states.  */
#define YYNSTATES  <%= output.yynstates %>

/* YYMAXUTOK -- Last valid token kind.  */
#define YYMAXUTOK   <%= output.yymaxutok %>


<%- if output.api_token_raw? -%>
/* api.token.raw: Token numbers match symbol numbers.  */
#define YYTRANSLATE(YYX)                                \
  (0 <= (YYX) && (YYX) < YYNTOKENS                       \
   ? YY_CAST (yysymbol_kind_t, (YYX))                    \
   : YYSYMBOL_YYUNDEF)
<%- else -%>
/* YYTRANSLATE(TOKEN-NUM) -- Symbol number corresponding to TOKEN-NUM
   as returned by yylex, with out-of-bounds checking.  */
#define YYTRANSLATE(YYX)                                \
  (0 <= (YYX) && (YYX) <= YYMAXUTOK                     \
   ? YY_CAST (yysymbol_kind_t, yytranslate[YYX])        \
   : YYSYMBOL_YYUNDEF)

/* YYTRANSLATE[TOKEN-NUM] -- Symbol number corresponding to TOKEN-NUM
   as returned by yylex.  */
static const <%= output.int_type_for(output.context.yytranslate) %> yytranslate[] =
{
<%= output.yytranslate %>
};
<%- end -%>

<%- if output.error_recovery -%>
/* YYTRANSLATE_INVERTED[SYMBOL-NUM] -- Token number corresponding to SYMBOL-NUM */
static const <%= output.int_type_for(output.context.yytranslate_inverted) %> yytranslate_inverted[] =
{
<%= output.yytranslate_inverted %>
};
<%- end -%>
#if <%= upper %>DEBUG
/* YYRLINE[YYN] -- Source line where rule number YYN was defined.  */
static const <%= output.int_type_for(output.context.yyrline) %> yyrline[] =
{
<%= output.yyrline %>
};
#endif

/** Accessing symbol of state STATE.  */
#define YY_ACCESSING_SYMBOL(State) YY_CAST (yysymbol_kind_t, yystos[State])

#if 1
/* The user-facing name of the symbol whose (internal) number is
   YYSYMBOL.  No bounds checking.  */
static const char *yysymbol_name (yysymbol_kind_t yysymbol) YY_ATTRIBUTE_UNUSED;

/* YYTNAME[SYMBOL-NUM] -- String name of the symbol SYMBOL-NUM.
   First, the terminals, then, starting at YYNTOKENS, nonterminals.  */
static const char *const yytname[] =
{
<%= output.yytname %>
};

static const char *
yysymbol_name (yysymbol_kind_t yysymbol)
{
  return yytname[yysymbol];
}
#endif

#define YYPACT_NINF (<%= output.yypact_ninf %>)

#define yypact_value_is_default(Yyn) \
  <%= output.table_value_equals(output.context.yypact, "Yyn", output.yypact_ninf, "YYPACT_NINF") %>

#define YYTABLE_NINF (<%= output.yytable_ninf %>)

#define yytable_value_is_error(Yyn) \
  <%= output.table_value_equals(output.context.yytable, "Yyn", output.yytable_ninf, "YYTABLE_NINF") %>

<%# b4_parser_tables_define -%>
/* YYPACT[STATE-NUM] -- Index in YYTABLE of the portion describing
   STATE-NUM.  */
static const <%= output.int_type_for(output.context.yypact) %> yypact[] =
{
<%= output.int_array_to_string(output.context.yypact) %>
};

/* YYDEFACT[STATE-NUM] -- Default reduction number in state STATE-NUM.
   Performed when YYTABLE does not specify something else to do.  Zero
   means the default is an error.  */
static const <%= output.int_type_for(output.context.yydefact) %> yydefact[] =
{
<%= output.int_array_to_string(output.context.yydefact) %>
};

/* YYTABLE[YYPACT[STATE-NUM]] -- What to do in state STATE-NUM.  If
   positive, shift that token.  If negative, reduce the rule whose
   number is the opposite.  If YYTABLE_NINF, syntax error.  */
static const <%= output.int_type_for(output.context.yytable) %> yytable[] =
{
<%= output.int_array_to_string(output.context.yytable) %>
};

static const <%= output.int_type_for(output.context.yycheck) %> yycheck[] =
{
<%= output.int_array_to_string(output.context.yycheck) %>
};

/* YYSTOS[STATE-NUM] -- The symbol kind of the accessing symbol of
   state STATE-NUM.  */
static const <%= output.int_type_for(output.context.yystos) %> yystos[] =
{
<%= output.int_array_to_string(output.context.yystos) %>
};

#if <%= upper %>DEBUG
/* YYR1[RULE-NUM] -- Symbol kind of the left-hand side of rule RULE-NUM.  */
static const <%= output.int_type_for(output.context.yyr1) %> yyr1[] =
{
<%= output.int_array_to_string(output.context.yyr1) %>
};
#endif

/* YYR2[RULE-NUM] -- Number of symbols on the right-hand side of rule RULE-NUM.  */
static const <%= output.int_type_for(output.context.yyr2) %> yyr2[] =
{
<%= output.int_array_to_string(output.context.yyr2) %>
};

/* The state to go to after a reduction is looked up by the rule, not by
   its left-hand side symbol, which would need to be looked up first.
   YYRBASE and YYRGOTO are what Bison calls YYPGOTO and YYDEFGOTO, repeated
   for each rule of a symbol.  */

/* YYRBASE[RULE-NUM] -- Index in YYTABLE of the portion for the gotos on
   the left-hand side symbol of rule RULE-NUM.  */
static const <%= output.int_type_for(output.context.yyrbase) %> yyrbase[] =
{
<%= output.int_array_to_string(output.context.yyrbase) %>
};

/* YYRGOTO[RULE-NUM] -- Default goto on the left-hand side symbol of rule
   RULE-NUM, taken when YYTABLE does not specify something else.  */
static const <%= output.int_type_for(output.context.yyrgoto) %> yyrgoto[] =
{
<%= output.int_array_to_string(output.context.yyrgoto) %>
};

/* YYDLEN[STATE-NUM] -- YYR2 of the default reduction rule of state
   STATE-NUM.  A default reduction reads this, YYDBASE and YYDGOTO along
   with YYDEFACT, so that it does not wait for the rule number to know
   what to pop and where to go.  */
static const <%= output.int_type_for(output.context.yydlen) %> yydlen[] =
{
<%= output.int_array_to_string(output.context.yydlen) %>
};

/* YYDBASE[STATE-NUM] -- YYRBASE of the default reduction rule of state
   STATE-NUM.  */
static const <%= output.int_type_for(output.context.yydbase) %> yydbase[] =
{
<%= output.int_array_to_string(output.context.yydbase) %>
};

/* YYDGOTO[STATE-NUM] -- YYRGOTO of the default reduction rule of state
   STATE-NUM.  */
static const <%= output.int_type_for(output.context.yydgoto) %> yydgoto[] =
{
<%= output.int_array_to_string(output.context.yydgoto) %>
};
<%- if output.eliminate_unit_rules? -%>

/* YYUNIT[RULE-NUM] -- Whether RULE-NUM is a unit rule without semantic action.  */
static const <%= output.int_type_for(output.context.yyunit) %> yyunit[] =
{
<%= output.int_array_to_string(output.context.yyunit) %>
};
<%- end -%>

<%- save_depths = output.error_reporting_save_depths -%>
<%- snapshot_aliases = save_depths && output.grammar.snapshot_aliases? -%>
<%- if save_depths -%>
/* A midrule or inherited reference can modify frames below the reduced RHS.  */
static const <%= output.int_type_for(save_depths) %> yysyntaxdiag_depth[] =
{
<%= output.int_array_to_string(save_depths) %>
};

<%- end -%>

enum { YYENOMEM = -2 };

#define yyerrok         (yyerrstatus = 0)
#define yyclearin       (yychar = YYEMPTY)

#define YYACCEPT        goto yyacceptlab
#define YYABORT         goto yyabortlab
#define YYERROR         goto yyerrorlab
#define YYNOMEM         goto yyexhaustedlab


#define YYRECOVERING()  (!!yyerrstatus)

#define YYBACKUP(Token, Value)                                    \
  do                                                              \
    if (yychar == YYEMPTY)                                        \
      {                                                           \
        yychar = (Token);                                         \
        yylval = (Value);                                         \
        YYPOPSTACK (yylen);                                       \
        yystate = *yyssp;                                         \
        goto yybackup;                                            \
      }                                                           \
    else                                                          \
      {                                                           \
        yyerror (<%= output.yyerror_args %>, YY_("syntax error: cannot back up")); \
        YYERROR;                                                  \
      }                                                           \
  while (0)

/* Backward compatibility with an undocumented macro.
   Use YYerror or YYUNDEF. */
#define YYERRCODE YYUNDEF

<%# b4_yylloc_default_define -%>
/* YYLLOC_DEFAULT -- Set CURRENT to span from RHS[1] to RHS[N].
   If N is 0, then set CURRENT to the empty location which ends
   the previous symbol: RHS[0] (always defined).  */

#ifndef YYLLOC_DEFAULT
# define YYLLOC_DEFAULT(Current, Rhs, N)                                \
    do                                                                  \
      if (N)                                                            \
        {                                                               \
          (Current).first_line   = YYRHSLOC (Rhs, 1).first_line;        \
          (Current).first_column = YYRHSLOC (Rhs, 1).first_column;      \
          (Current).last_line    = YYRHSLOC (Rhs, N).last_line;         \
          (Current).last_column  = YYRHSLOC (Rhs, N).last_column;       \
        }                                                               \
      else                                                              \
        {                                                               \
          (Current).first_line   = (Current).last_line   =              \
            YYRHSLOC (Rhs, 0).last_line;                                \
          (Current).first_column = (Current).last_column =              \
            YYRHSLOC (Rhs, 0).last_column;                              \
        }                                                               \
    while (0)
#endif

#define YYRHSLOC(Rhs, K) ((Rhs)[K])


/* Enable debugging if requested.  */
#if <%= upper %>DEBUG

# ifndef YYFPRINTF
#  include <stdio.h> /* INFRINGES ON USER NAME SPACE */
#  define YYFPRINTF fprintf
# endif

# define YYDPRINTF(Args)                        \
do {                                            \
  if (YY_UNLIKELY (yydebug))                    \
    YYFPRINTF Args;                             \
} while (0)


<%# b4_yylocation_print_define -%>
/* YYLOCATION_PRINT -- Print the location on the stream.
   This macro was not mandated originally: define only if we know
   we won't break user code: when these are the locations we know.  */

# ifndef YYLOCATION_PRINT

#  if defined YY_LOCATION_PRINT

   /* Temporary convenience wrapper in case some people defined the
      undocumented and private YY_LOCATION_PRINT macros.  */
#   define YYLOCATION_PRINT(File, Loc<%= output.user_args %>)  YY_LOCATION_PRINT(File, *(Loc)<%= output.user_args %>)

#  elif defined <%= upper %>LTYPE_IS_TRIVIAL && <%= upper %>LTYPE_IS_TRIVIAL

/* Print *YYLOCP on YYO.  Private, do not rely on its existence. */

YY_ATTRIBUTE_UNUSED
static int
yy_location_print_ (FILE *yyo, YYLTYPE const * const yylocp)
{
  int res = 0;
  int end_col = 0 != yylocp->last_column ? yylocp->last_column - 1 : 0;
  if (0 <= yylocp->first_line)
    {
      res += YYFPRINTF (yyo, "%d", yylocp->first_line);
      if (0 <= yylocp->first_column)
        res += YYFPRINTF (yyo, ".%d", yylocp->first_column);
    }
  if (0 <= yylocp->last_line)
    {
      if (yylocp->first_line < yylocp->last_line)
        {
          res += YYFPRINTF (yyo, "-%d", yylocp->last_line);
          if (0 <= end_col)
            res += YYFPRINTF (yyo, ".%d", end_col);
        }
      else if (0 <= end_col && yylocp->first_column < end_col)
        res += YYFPRINTF (yyo, "-%d", end_col);
    }
  return res;
}

#   define YYLOCATION_PRINT(File, Loc<%= output.user_args %>)  yy_location_print_ (File, Loc)

    /* Temporary convenience wrapper in case some people defined the
       undocumented and private YY_LOCATION_PRINT macros.  */
#   define YY_LOCATION_PRINT(File, Loc<%= output.user_args %>)  YYLOCATION_PRINT(File, &(Loc)<%= output.user_args %>)

#  else

#   define YYLOCATION_PRINT(File, Loc<%= output.user_args %>) ((void) 0)
    /* Temporary convenience wrapper in case some people defined the
       undocumented and private YY_LOCATION_PRINT macros.  */
#   define YY_LOCATION_PRINT  YYLOCATION_PRINT

#  endif
# endif /* !defined YYLOCATION_PRINT */


# define YY_SYMBOL_PRINT(Title, Kind, Value, Location<%= output.user_args %>) \
do {                                                                      \
  if (YY_UNLIKELY (yydebug))                                              \
    {                                                                     \
      YYFPRINTF (stderr, "%s ", Title);                                   \
      yy_symbol_print (stderr,                                            \
                  Kind, Value, Location<%= output.user_args %>);          \
      YYFPRINTF (stderr, "\n");                                           \
    }                                                                     \
} while (0)


<%# b4_yy_symbol_print_define -%>
/*-----------------------------------.
| Print this symbol's value on YYO.  |
`-----------------------------------*/

static void
yy_symbol_value_print (FILE *yyo,
                       yysymbol_kind_t yykind, YYSTYPE const * const yyvaluep, YYLTYPE const * const yylocationp<%= output.user_formals %>)
{
  FILE *yyoutput = yyo;
<%= output.parse_param_use("yyoutput", "yylocationp") %>
  if (!yyvaluep)
    return;
  YY_IGNORE_MAYBE_UNINITIALIZED_BEGIN
<%# b4_symbol_actions(printer) -%>
switch (yykind)
    {
<%= output.symbol_actions_for_printer -%>
      default:
        break;
    }
  YY_IGNORE_MAYBE_UNINITIALIZED_END
}


/*---------------------------.
| Print this symbol on YYO.  |
`---------------------------*/

static void
yy_symbol_print (FILE *yyo,
                 yysymbol_kind_t yykind, YYSTYPE const * const yyvaluep, YYLTYPE const * const yylocationp<%= output.user_formals %>)
{
  YYFPRINTF (yyo, "%s %s (",
             yykind < YYNTOKENS ? "token" : "nterm", yysymbol_name (yykind));

  YYLOCATION_PRINT (yyo, yylocationp<%= output.user_args %>);
  YYFPRINTF (yyo, ": ");
  yy_symbol_value_print (yyo, yykind, yyvaluep, yylocationp<%= output.user_args %>);
  YYFPRINTF (yyo, ")");
}

/*------------------------------------------------------------------.
| yy_stack_print -- Print the state stack from its BOTTOM up to its |
| TOP (included).                                                   |
`------------------------------------------------------------------*/

static void
yy_stack_print (yy_state_t *yybottom, yy_state_t *yytop<%= output.user_formals %>)
{
  YYFPRINTF (stderr, "Stack now");
  for (; yybottom <= yytop; yybottom++)
    {
      int yybot = *yybottom;
      YYFPRINTF (stderr, " %d", yybot);
    }
  YYFPRINTF (stderr, "\n");
}

# define YY_STACK_PRINT(Bottom, Top<%= output.user_args %>)     \
do {                                                            \
  if (YY_UNLIKELY (yydebug))                                    \
    yy_stack_print ((Bottom), (Top)<%= output.user_args %>);    \
} while (0)


/*------------------------------------------------.
| Report that the YYRULE is going to be reduced.  |
`------------------------------------------------*/

static void
yy_reduce_print (yy_state_t *yyssp, YYSTYPE *yyvsp, YYLTYPE *yylsp,
                 int yyrule<%= output.user_formals %>)
{
  int yylno = yyrline[yyrule];
  int yynrhs = yyr2[yyrule];
  int yyi;
  YYFPRINTF (stderr, "Reducing stack by rule %d (line %d):\n",
             yyrule - 1, yylno);
  /* The symbols being reduced.  */
  for (yyi = 0; yyi < yynrhs; yyi++)
    {
      YYFPRINTF (stderr, "   $%d = ", yyi + 1);
      yy_symbol_print (stderr,
                       YY_ACCESSING_SYMBOL (+yyssp[yyi + 1 - yynrhs]),
                       &yyvsp[(yyi + 1) - (yynrhs)],
                       &(yylsp[(yyi + 1) - (yynrhs)])<%= output.user_args %>);
      YYFPRINTF (stderr, "\n");
    }
}

# define YY_REDUCE_PRINT(Rule<%= output.user_args %>) \
do {                                    \
  if (YY_UNLIKELY (yydebug))            \
    yy_reduce_print (yyssp, yyvsp, yylsp, Rule<%= output.user_args %>); \
} while (0)

/* Nonzero means print parse trace.  It is left uninitialized so that
   multiple parsers can coexist.  */
#ifndef <%= prefix %>debug
int yydebug;
#endif
#else /* !<%= upper %>DEBUG */
# define YYDPRINTF(Args) ((void) 0)
# define YY_SYMBOL_PRINT(Title, Kind, Value, Location<%= output.user_args %>)
# define YY_STACK_PRINT(Bottom, Top<%= output.user_args %>)
# define YY_REDUCE_PRINT(Rule<%= output.user_args %>)
#endif /* !<%= upper %>DEBUG */


/* YYINITDEPTH -- initial size of the parser's stacks.  */
#ifndef YYINITDEPTH
# define YYINITDEPTH 200
#endif

/* YYMAXDEPTH -- maximum size the stacks can grow to (effective only
   if the built-in stack extension method is used).

   Do not make this value too large; the results are undefined if
   YYSTACK_ALLOC_MAXIMUM < YYSTACK_BYTES (YYMAXDEPTH)
   evaluated with infinite-precision integer arithmetic.  */

#ifndef YYMAXDEPTH
# define YYMAXDEPTH 10000
#endif


<%- if journal -%>
<%= output.render_partial("bison/_syntax_diagnostic_journal.c") %>
<%- end -%>
/* Context of a parse error.  */
typedef struct
{
  yy_state_t *yyssp;
  yysymbol_kind_t yytoken;
  YYLTYPE *yylloc;
<%- if shifted_state_only -%>
  yy_state_t last_shift;
<%- elsif journal -%>
  const yysyntaxdiag_journal *journal;
  const yy_state_t *states;
  const YYSTYPE *values;
  const YYLTYPE *locations;
<%- end -%>
<%- if snapshot_aliases -%>
  const yysyntaxdiag_journal *aliases;
<%- end -%>
} yypcontext_t;
<%- if output.parse_error_custom? -%>

YY_ATTRIBUTE_UNUSED
static yysymbol_kind_t
yypcontext_token (const yypcontext_t *yyctx)
{
  return yyctx->yytoken;
}

YY_ATTRIBUTE_UNUSED
static YYLTYPE *
yypcontext_location (const yypcontext_t *yyctx)
{
  return yyctx->yylloc;
}

static int
yyreport_syntax_error (const yypcontext_t *yyctx<%= output.user_formals %>);
<%- end -%>

/* Put in YYARG at most YYARGN of the expected tokens given the
   current YYCTX, and return the number of tokens stored in YYARG.  If
   YYARG is null, return the number of expected tokens (guaranteed to
   be less than YYNTOKENS).  Return YYENOMEM on memory exhaustion.
   Return 0 if there are more than YYARGN expected tokens, yet fill
   YYARG up to YYARGN. */
static int
yypcontext_expected_tokens (const yypcontext_t *yyctx,
                            yysymbol_kind_t yyarg[], int yyargn)
{
  /* Actual size of YYARG. */
  int yycount = 0;
  int yyn = yypact[+*yyctx->yyssp];
  if (!yypact_value_is_default (yyn))
    {
      /* Start YYX at -YYN if negative to avoid negative indexes in
         YYCHECK.  In other words, skip the first -YYN actions for
         this state because they are default actions.  */
      int yyxbegin = yyn < 0 ? -yyn : 0;
      /* Stay within bounds of both yycheck and yytname.  */
      int yychecklim = YYLAST - yyn + 1;
      int yyxend = yychecklim < YYNTOKENS ? yychecklim : YYNTOKENS;
      int yyx;
      for (yyx = yyxbegin; yyx < yyxend; ++yyx)
        if (yycheck[yyx + yyn] == yyx && yyx != YYSYMBOL_YYerror
            && !yytable_value_is_error (yytable[yyx + yyn]))
          {
            if (!yyarg)
              ++yycount;
            else if (yycount == yyargn)
              return 0;
            else
              yyarg[yycount++] = YY_CAST (yysymbol_kind_t, yyx);
          }
    }
  if (yyarg && yycount == 0 && 0 < yyargn)
    yyarg[0] = YYSYMBOL_YYEMPTY;
  return yycount;
}




#ifndef yystrlen
# if defined __GLIBC__ && defined _STRING_H
#  define yystrlen(S) (YY_CAST (YYPTRDIFF_T, strlen (S)))
# else
/* Return the length of YYSTR.  */
static YYPTRDIFF_T
yystrlen (const char *yystr)
{
  YYPTRDIFF_T yylen;
  for (yylen = 0; yystr[yylen]; yylen++)
    continue;
  return yylen;
}
# endif
#endif

#ifndef yystpcpy
# if defined __GLIBC__ && defined _STRING_H && defined _GNU_SOURCE
#  define yystpcpy stpcpy
# else
/* Copy YYSRC to YYDEST, returning the address of the terminating '\0' in
   YYDEST.  */
static char *
yystpcpy (char *yydest, const char *yysrc)
{
  char *yyd = yydest;
  const char *yys = yysrc;

  while ((*yyd++ = *yys++) != '\0')
    continue;

  return yyd - 1;
}
# endif
#endif

#ifndef yytnamerr
/* Copy to YYRES the contents of YYSTR after stripping away unnecessary
   quotes and backslashes, so that it's suitable for yyerror.  The
   heuristic is that double-quoting is unnecessary unless the string
   contains an apostrophe, a comma, or backslash (other than
   backslash-backslash).  YYSTR is taken from yytname.  If YYRES is
   null, do not copy; instead, return the length of what the result
   would have been.  */
static YYPTRDIFF_T
yytnamerr (char *yyres, const char *yystr)
{
  if (*yystr == '"')
    {
      YYPTRDIFF_T yyn = 0;
      char const *yyp = yystr;
      for (;;)
        switch (*++yyp)
          {
          case '\'':
          case ',':
            goto do_not_strip_quotes;

          case '\\':
            if (*++yyp != '\\')
              goto do_not_strip_quotes;
            else
              goto append;

          append:
          default:
            if (yyres)
              yyres[yyn] = *yyp;
            yyn++;
            break;

          case '"':
            if (yyres)
              yyres[yyn] = '\0';
            return yyn;
          }
    do_not_strip_quotes: ;
    }

  if (yyres)
    return yystpcpy (yyres, yystr) - yyres;
  else
    return yystrlen (yystr);
}
#endif


static int
yy_syntax_error_arguments (const yypcontext_t *yyctx,
                           yysymbol_kind_t yyarg[], int yyargn)
{
  /* Actual size of YYARG. */
  int yycount = 0;
  /* There are many possibilities here to consider:
     - If this state is a consistent state with a default action, then
       the only way this function was invoked is if the default action
       is an error action.  In that case, don't check for expected
       tokens because there are none.
     - The only way there can be no lookahead present (in yychar) is if
       this state is a consistent state with a default action.  Thus,
       detecting the absence of a lookahead is sufficient to determine
       that there is no unexpected or expected token to report.  In that
       case, just report a simple "syntax error".
     - Don't assume there isn't a lookahead just because this state is a
       consistent state with a default action.  There might have been a
       previous inconsistent state, consistent state with a non-default
       action, or user semantic action that manipulated yychar.
     - Of course, the expected token list depends on states to have
       correct lookahead information, and it depends on the parser not
       to perform extra reductions after fetching a lookahead from the
       scanner and before detecting a syntax error.  Thus, state merging
       (from LALR or IELR) and default reductions corrupt the expected
       token list.  However, the list is correct for canonical LR with
       one exception: it will still contain any token that will not be
       accepted due to an error action in a later state.
  */
  if (yyctx->yytoken != YYSYMBOL_YYEMPTY)
    {
      int yyn;
      if (yyarg)
        yyarg[yycount] = yyctx->yytoken;
      ++yycount;
      yyn = yypcontext_expected_tokens (yyctx,
                                        yyarg ? yyarg + 1 : yyarg, yyargn - 1);
      if (yyn == YYENOMEM)
        return YYENOMEM;
      else
        yycount += yyn;
    }
  return yycount;
}

/* Copy into *YYMSG, which is of size *YYMSG_ALLOC, an error message
   about the unexpected token YYTOKEN for the state stack whose top is
   YYSSP.

   Return 0 if *YYMSG was successfully written.  Return -1 if *YYMSG is
   not large enough to hold the message.  In that case, also set
   *YYMSG_ALLOC to the required number of bytes.  Return YYENOMEM if the
   required number of bytes is too large to store.  */
static int
yysyntax_error (YYPTRDIFF_T *yymsg_alloc, char **yymsg,
                const yypcontext_t *yyctx<%= output.user_formals %>)
{
  enum { YYARGS_MAX = 5 };
  /* Internationalized format string. */
  const char *yyformat = YY_NULLPTR;
  /* Arguments of yyformat: reported tokens (one for the "unexpected",
     one per "expected"). */
  yysymbol_kind_t yyarg[YYARGS_MAX];
  /* Cumulated lengths of YYARG.  */
  YYPTRDIFF_T yysize = 0;

  /* Actual size of YYARG. */
  int yycount = yy_syntax_error_arguments (yyctx, yyarg, YYARGS_MAX);
  if (yycount == YYENOMEM)
    return YYENOMEM;

  switch (yycount)
    {
#define YYCASE_(N, S)                       \
      case N:                               \
        yyformat = S;                       \
        break
    default: /* Avoid compiler warnings. */
      YYCASE_(0, YY_("syntax error"));
      YYCASE_(1, YY_("syntax error, unexpected %s"));
      YYCASE_(2, YY_("syntax error, unexpected %s, expecting %s"));
      YYCASE_(3, YY_("syntax error, unexpected %s, expecting %s or %s"));
      YYCASE_(4, YY_("syntax error, unexpected %s, expecting %s or %s or %s"));
      YYCASE_(5, YY_("syntax error, unexpected %s, expecting %s or %s or %s or %s"));
#undef YYCASE_
    }

  /* Compute error message size.  Don't count the "%s"s, but reserve
     room for the terminator.  */
  yysize = yystrlen (yyformat) - 2 * yycount + 1;
  {
    int yyi;
    for (yyi = 0; yyi < yycount; ++yyi)
      {
        YYPTRDIFF_T yysize1
          = yysize + yytnamerr (YY_NULLPTR, yytname[yyarg[yyi]]);
        if (yysize <= yysize1 && yysize1 <= YYSTACK_ALLOC_MAXIMUM)
          yysize = yysize1;
        else
          return YYENOMEM;
      }
  }

  if (*yymsg_alloc < yysize)
    {
      *yymsg_alloc = 2 * yysize;
      if (! (yysize <= *yymsg_alloc
             && *yymsg_alloc <= YYSTACK_ALLOC_MAXIMUM))
        *yymsg_alloc = YYSTACK_ALLOC_MAXIMUM;
      return -1;
    }

  /* Avoid sprintf, as that infringes on the user's name space.
     Don't have undefined behavior even if the translation
     produced a string with the wrong number of "%s"s.  */
  {
    char *yyp = *yymsg;
    int yyi = 0;
    while ((*yyp = *yyformat) != '\0')
      if (*yyp == '%' && yyformat[1] == 's' && yyi < yycount)
        {
          yyp += yytnamerr (yyp, yytname[yyarg[yyi++]]);
          yyformat += 2;
        }
      else
        {
          ++yyp;
          ++yyformat;
        }
  }
  return 0;
}

<%- if output.parse_error_custom? -%>
/* Report the standard verbose diagnostic from a custom reporter.  */
YY_ATTRIBUTE_UNUSED
static int
yyreport_syntax_error_verbose (const yypcontext_t *yyctx<%= output.user_formals %>)
{
  char yymsgbuf[128];
  char *yymsg = yymsgbuf;
  YYPTRDIFF_T yymsg_alloc = sizeof yymsgbuf;
  int yystatus = yysyntax_error (&yymsg_alloc, &yymsg, yyctx<%= output.user_args %>);
  if (yystatus == -1)
    {
      yymsg = YY_CAST (char *, YYSTACK_ALLOC (YY_CAST (YYSIZE_T, yymsg_alloc)));
      if (!yymsg)
        return YYENOMEM;
      yystatus = yysyntax_error (&yymsg_alloc, &yymsg, yyctx<%= output.user_args %>);
    }
  if (yystatus == 0)
    yyerror (yyctx->yylloc<%= output.user_args %>, yymsg);
  if (yymsg != yymsgbuf)
    YYSTACK_FREE (yymsg);
  return yystatus;
}

<%- end -%>
<%- if journal -%>
static YYPTRDIFF_T YY_ATTRIBUTE_UNUSED
yysyntaxdiag_top (const yypcontext_t *ctx)
{
  return ctx->journal->top;
}

static yy_state_t YY_ATTRIBUTE_UNUSED
yysyntaxdiag_state (const yypcontext_t *ctx, YYPTRDIFF_T i)
{
  const yysyntaxdiag_journal *j = ctx->journal;
  return i < j->low ? ctx->states[i] : j->frames[j->top - i].state;
}

<%- if output.error_reporting.needs_values? || output.error_reporting.needs_locations? -%>
static const yysyntaxdiag_frame *
yysyntaxdiag_saved_frame (const yypcontext_t *ctx, YYPTRDIFF_T i)
{
  const yysyntaxdiag_journal *j = ctx->journal;
<%- if snapshot_aliases -%>
  if (ctx->aliases->low <= i && i <= ctx->aliases->top)
    j = ctx->aliases;
<%- end -%>
  return i < j->low ? YY_NULLPTR : &j->frames[j->top - i];
}

<%- end -%>
<%- if output.error_reporting.needs_values? -%>
YY_ATTRIBUTE_UNUSED
static const YYSTYPE *
yysyntaxdiag_value (const yypcontext_t *ctx, YYPTRDIFF_T i)
{
  const yysyntaxdiag_frame *frame = yysyntaxdiag_saved_frame (ctx, i);
  return frame ? &frame->value : &ctx->values[i];
}

<%- end -%>
<%- if output.error_reporting.needs_locations? -%>
YY_ATTRIBUTE_UNUSED
static const YYLTYPE *
yysyntaxdiag_location (const yypcontext_t *ctx, YYPTRDIFF_T i)
{
  const yysyntaxdiag_frame *frame = yysyntaxdiag_saved_frame (ctx, i);
  return frame ? &frame->location : &ctx->locations[i];
}

<%- end -%>
<%- end -%>
<%- if output.error_reporting -%>
<%= output.error_reporting.render(output) %>
<%- end -%>
<%# b4_yydestruct_define %>
/*-----------------------------------------------.
| Release the memory associated to this symbol.  |
`-----------------------------------------------*/

static void
yydestruct (const char *yymsg,
            yysymbol_kind_t yykind, YYSTYPE *yyvaluep, YYLTYPE *yylocationp<%= output.user_formals %>)
{
<%= output.parse_param_use("yyvaluep", "yylocationp") %>
  if (!yymsg)
    yymsg = "Deleting";
  YY_SYMBOL_PRINT (yymsg, yykind, yyvaluep, yylocationp<%= output.user_args %>);

  YY_IGNORE_MAYBE_UNINITIALIZED_BEGIN
  switch (yykind)
    {
<%= output.symbol_actions_for_destructor -%>
      default:
        break;
    }
  YY_IGNORE_MAYBE_UNINITIALIZED_END
}



<%- if output.error_recovery -%>
#ifndef YYMAXREPAIR
# define YYMAXREPAIR(<%= output.parse_param_name %>) (3)
#endif

#ifndef YYERROR_RECOVERY_ENABLED
# define YYERROR_RECOVERY_ENABLED(<%= output.parse_param_name %>) (1)
#endif

enum yy_repair_type {
  inserting,
  deleting,
  shifting,
};

struct yy_repair {
  enum yy_repair_type type;
  yysymbol_kind_t term;
};
typedef struct yy_repair yy_repair;

struct yy_repairs {
  /* For debug */
  int id;
  /* For breadth-first traversing */
  struct yy_repairs *next;
  YYPTRDIFF_T stack_length;
  /* Bottom of states */
  yy_state_t *states;
  /* Top of states */
  yy_state_t *state;
  /* repair length */
  int repair_length;
  /*  */
  struct yy_repairs *prev_repair;
  struct yy_repair repair;
};
typedef struct yy_repairs yy_repairs;

struct yy_term {
  yysymbol_kind_t kind;
  YYSTYPE value;
  YYLTYPE location;
};
typedef struct yy_term yy_term;

struct yy_repair_terms {
  int id;
  int length;
  yy_term terms[];
};
typedef struct yy_repair_terms yy_repair_terms;

static void
yy_error_token_initialize (yysymbol_kind_t yykind, YYSTYPE * const yyvaluep, YYLTYPE * const yylocationp<%= output.user_formals %>)
{
  YY_IGNORE_MAYBE_UNINITIALIZED_BEGIN
switch (yykind)
    {
<%= output.symbol_actions_for_error_token -%>
      default:
        break;
    }
  YY_IGNORE_MAYBE_UNINITIALIZED_END
}

static yy_repair_terms *
yy_create_repair_terms(yy_repairs *reps<%= output.user_formals %>)
{
  yy_repairs *r = reps;
  yy_repair_terms *rep_terms;
  int count = 0;

  while (r->prev_repair)
  {
    count++;
    r = r->prev_repair;
  }

  rep_terms = (yy_repair_terms *) YYMALLOC (sizeof (yy_repair_terms) + sizeof (yy_term) * count);
  rep_terms->id = reps->id;
  rep_terms->length = count;

  r = reps;
  while (r->prev_repair)
  {
    rep_terms->terms[count-1].kind = r->repair.term;
    count--;
    r = r->prev_repair;
  }

  return rep_terms;
}

static void
yy_print_repairs(yy_repairs *reps<%= output.user_formals %>)
{
  yy_repairs *r = reps;

  YYDPRINTF ((stderr,
        "id: %d, repair_length: %d, repair_state: %d, prev_repair_id: %d\n",
        reps->id, reps->repair_length, *reps->state, reps->prev_repair->id));

  while (r->prev_repair)
  {
    YYDPRINTF ((stderr, "%s ", yysymbol_name (r->repair.term)));
    r = r->prev_repair;
  }

  YYDPRINTF ((stderr, "\n"));
}

static void
yy_print_repair_terms(yy_repair_terms *rep_terms<%= output.user_formals %>)
{
  for (int i = 0; i < rep_terms->length; i++)
    YYDPRINTF ((stderr, "%s ", yysymbol_name (rep_terms->terms[i].kind)));

  YYDPRINTF ((stderr, "\n"));
}

static void
yy_free_repairs(yy_repairs *reps<%= output.user_formals %>)
{
  while (reps)
    {
      yy_repairs *r = reps;
      reps = reps->next;
      YYFREE (r->states);
      YYFREE (r);
    }
}

static int
yy_process_repairs(yy_repairs *reps, yysymbol_kind_t token<%= output.user_formals %>)
{
  int yyn;
  int yystate = *reps->state;
  int yylen = 0;
  yysymbol_kind_t yytoken = token;

  goto yyrecover_backup;

yyrecover_newstate:
  if (reps->state - reps->states + 1 == reps->stack_length)
    {
      YYPTRDIFF_T used = reps->stack_length;
      if (used >= YYMAXDEPTH)
        return 0;

      YYPTRDIFF_T size = used > YYMAXDEPTH / 2 ? YYMAXDEPTH : 2 * used;
      if (size > YYSIZE_MAXIMUM / YYSIZEOF (yy_state_t))
        return 0;
      yy_state_t *states = (yy_state_t *) YYMALLOC (size * sizeof (yy_state_t));
      if (!states)
        return 0;

      YYCOPY (states, reps->states, used);
      YYFREE (reps->states);
      reps->states = states;
      reps->state = states + used - 1;
      reps->stack_length = size;
    }
  reps->state += 1;
  *reps->state = (yy_state_t) yystate;


yyrecover_backup:
  yyn = yypact[yystate];
  if (yypact_value_is_default (yyn))
    goto yyrecover_default;

  /* "Reading a token" */
  if (yytoken == YYSYMBOL_YYEMPTY)
    return 1;

  yyn += yytoken;
  if (yyn < 0 || YYLAST < yyn || yycheck[yyn] != yytoken)
    goto yyrecover_default;
  yyn = yytable[yyn];
  if (yyn <= 0)
    {
      if (yytable_value_is_error (yyn))
        goto yyrecover_errlab;
      yyn = -yyn;
      goto yyrecover_reduce;
    }

  /* shift */
  yystate = yyn;
  yytoken = YYSYMBOL_YYEMPTY;
  goto yyrecover_newstate;


yyrecover_default:
  yyn = yydefact[yystate];
  if (yyn == 0)
    goto yyrecover_errlab;
  goto yyrecover_reduce;


yyrecover_reduce:
  yylen = yyr2[yyn];
  /* YYPOPSTACK */
  reps->state -= yylen;
  yylen = 0;

  {
    const int yyi = yyrbase[yyn] + *reps->state;
    yystate = (0 <= yyi && yyi <= YYLAST && yycheck[yyi] == *reps->state
               ? yytable[yyi]
               : yyrgoto[yyn]);
  }

  goto yyrecover_newstate;

yyrecover_errlab:
  return 0;
}

static yy_repair_terms *
yyrecover(yy_state_t *yyss, yy_state_t *yyssp, int yychar<%= output.user_formals %>)
{
  yysymbol_kind_t yytoken = YYTRANSLATE (yychar);
  yy_repair_terms *rep_terms = YY_NULLPTR;
  int count = 0;

  yy_repairs *head = (yy_repairs *) YYMALLOC (sizeof (yy_repairs));
  yy_repairs *current = head;
  yy_repairs *tail = head;
  YYPTRDIFF_T stack_length = yyssp - yyss + 1;

  head->id = count;
  head->next = 0;
  head->stack_length = stack_length;
  head->states = (yy_state_t *) YYMALLOC (sizeof (yy_state_t) * (stack_length));
  head->state = head->states + (yyssp - yyss);
  YYCOPY (head->states, yyss, stack_length);
  head->repair_length = 0;
  head->prev_repair = 0;

  count++;

  while (current)
    {
      int yystate = *current->state;
      int yyn = yypact[yystate];
      stack_length = current->stack_length;
      if (current->state - current->states + 1 == stack_length && stack_length < YYMAXDEPTH)
        ++stack_length;
      if (!yypact_value_is_default (yyn))
        {
          int yyx;
          for (yyx = 0; yyx < YYNTOKENS; ++yyx)
            {
              int yyindex = yyn + yyx;
              if ((yyindex < 0 || YYLAST < yyindex)
                  && (yyx != yytoken || !yydefact[yystate]))
                continue;

              if (yyx != YYSYMBOL_YYerror)
                {
                  if (current->repair_length + 1 > YYMAXREPAIR(<%= output.parse_param_name %>))
                    continue;

                  yy_repairs *reps = (yy_repairs *) YYMALLOC (sizeof (yy_repairs));
                  reps->id = count;
                  reps->next = 0;
                  reps->stack_length = stack_length;
                  reps->states = (yy_state_t *) YYMALLOC (sizeof (yy_state_t) * (stack_length));
                  reps->state = reps->states + (current->state - current->states);
                  YYCOPY (reps->states, current->states, current->state - current->states + 1);
                  reps->repair_length = current->repair_length + 1;
                  reps->prev_repair = current;
                  reps->repair.type = inserting;
                  reps->repair.term = (yysymbol_kind_t) yyx;

                  /* Process PDA assuming next token is yyx */
                  if (! yy_process_repairs (reps, (yysymbol_kind_t)yyx<%= output.user_args %>))
                    {
                      yy_free_repairs (reps<%= output.user_args %>);
                      continue;
                    }

                  tail->next = reps;
                  tail = reps;
                  count++;

                  if (yyx == yytoken)
                    {
                      rep_terms = yy_create_repair_terms (current<%= output.user_args %>);
                      YYDPRINTF ((stderr, "repair_terms found. id: %d, length: %d\n", rep_terms->id, rep_terms->length));
                      yy_print_repairs (current<%= output.user_args %>);
                      yy_print_repair_terms (rep_terms<%= output.user_args %>);

                      goto done;
                    }

                  YYDPRINTF ((stderr,
                        "New repairs is enqueued. count: %d, yystate: %d, yyx: %d\n",
                        count, yystate, yyx));
                  yy_print_repairs (reps<%= output.user_args %>);
                }
            }
        }

      current = current->next;
    }

done:

  yy_free_repairs(head<%= output.user_args %>);

  if (!rep_terms)
    {
      YYDPRINTF ((stderr, "repair_terms not found\n"));
    }

  return rep_terms;
}
<%- end -%>



/*----------.
| yyparse.  |
`----------*/

int
yyparse (<%= output.parse_param %>)
{
<%# b4_declare_scanner_communication_variables -%>
/* Lookahead token kind.  */
int yychar;


/* The semantic value of the lookahead symbol.  */
/* Default value used for initialization, for pacifying older GCCs
   or non-GCC compilers.  */
#ifdef __cplusplus
static const YYSTYPE yyval_default = {};
(void) yyval_default;
#else
<%- if save_depths && output.error_reporting.needs_values? -%>
static const YYSTYPE yyval_default;
<%- else -%>
YY_INITIAL_VALUE (static const YYSTYPE yyval_default;)
<%- end -%>
#endif
YYSTYPE yylval YY_INITIAL_VALUE (= yyval_default);

/* Location data for the lookahead symbol.  */
static const YYLTYPE yyloc_default
# if defined <%= upper %>LTYPE_IS_TRIVIAL && <%= upper %>LTYPE_IS_TRIVIAL
  = { 1, 1, 1, 1 }
# endif
;
YYLTYPE yylloc = yyloc_default;

<%# b4_declare_parser_state_variables -%>
    /* Number of syntax errors so far.  */
    int yynerrs = 0;
    YY_USE (yynerrs); /* Silence compiler warning.  */

    yy_state_fast_t yystate = 0;
    /* Number of tokens to shift before error messages enabled.  */
    int yyerrstatus = 0;

    /* Refer to the stacks through separate pointers, to allow yyoverflow
       to reallocate them elsewhere.  */

    /* Their size.  */
    YYPTRDIFF_T yystacksize = YYINITDEPTH;

    /* The state stack: array, bottom, top.  */
    yy_state_t yyssa[YYINITDEPTH];
    yy_state_t *yyss = yyssa;
    yy_state_t *yyssp = yyss;

    /* The semantic value stack: array, bottom, top.  */
    YYSTYPE yyvsa[YYINITDEPTH];
    YYSTYPE *yyvs = yyvsa;
    YYSTYPE *yyvsp = yyvs;

    /* The location stack: array, bottom, top.  */
    YYLTYPE yylsa[YYINITDEPTH];
    YYLTYPE *yyls = yylsa;
    YYLTYPE *yylsp = yyls;

  int yyn;
  /* The return value of yyparse.  */
  int yyresult;
  /* Lookahead symbol kind.  */
  yysymbol_kind_t yytoken = YYSYMBOL_YYEMPTY;
  /* The variables used to return semantic value and location from the
     action routines.  */
  YYSTYPE yyval;
  YYLTYPE yyloc;

<%- if shifted_state_only -%>
  yy_state_t yylastshift = 0;
<%- elsif journal -%>
  yysyntaxdiag_journal yyjournal = {0, 1, 0, YY_NULLPTR};
<%- end -%>
<%- if snapshot_aliases -%>
  /* Live frames whose addresses actions could retain across shifts.  */
  YYPTRDIFF_T yyexposed_low = 0, yyexposed_high = -1;
  yysyntaxdiag_journal yyaliases = {-1, 0, 0, YY_NULLPTR};
  int yyshifted = 0;
<%- end -%>
  /* The locations where the error started and ended.  */
  YYLTYPE yyerror_range[3];
#ifdef YY_BEFORE_SHIFT
  int yyis_recovery_token = 0;
  YY_USE (yyis_recovery_token);
#endif
<%- if output.error_recovery -%>
  yy_repair_terms *rep_terms = 0;
  yy_term term_backup;
  int rep_terms_index;
  int yychar_backup;
<%- end -%>

<%- unless output.parse_error_custom? -%>
  /* Buffer for error messages, and its allocated size.  */
  char yymsgbuf[128];
  char *yymsg = yymsgbuf;
  YYPTRDIFF_T yymsg_alloc = sizeof yymsgbuf;

<%- end -%>
#define YYPOPSTACK(N)   (yyvsp -= (N), yyssp -= (N), yylsp -= (N))

  /* The number of symbols on the RHS of the reduced rule.
     Keep to zero when no symbol should be popped.  */
  int yylen = 0;
  /* YYRBASE and YYRGOTO of the reduced rule.  */
  int yygotobase = 0;
  int yygotodefault = 0;

  YYDPRINTF ((stderr, "Starting parse\n"));

  yychar = YYEMPTY; /* Cause a token to be read.  */


<%# b4_user_initial_action -%>
<%= output.user_initial_action("/* User initialization code.  */") %>
#line [@oline@] [@ofile@]

<%- if save_depths && output.error_reporting.needs_values? -%>
  yyvsp[0] = yyval_default;
<%- end -%>
  yylsp[0] = yylloc;
  goto yysetstate;


/*------------------------------------------------------------.
| yynewstate -- push a new state, which is found in yystate.  |
`------------------------------------------------------------*/
yynewstate:
  /* In all cases, when you get here, the value and location stacks
     have just been pushed.  So pushing a state here evens the stacks.  */
  yyssp++;


/*--------------------------------------------------------------------.
| yysetstate -- set current state (the top of the stack) to yystate.  |
`--------------------------------------------------------------------*/
yysetstate:
  YYDPRINTF ((stderr, "Entering state %d\n", yystate));
  YY_ASSERT (0 <= yystate && yystate < YYNSTATES);
  YY_IGNORE_USELESS_CAST_BEGIN
  *yyssp = YY_CAST (yy_state_t, yystate);
  YY_IGNORE_USELESS_CAST_END
<%- if snapshot_aliases -%>
  if (yyexposed_high >= yyssp - yyss)
    yyexposed_high = yyssp - yyss - 1;
  if (yyshifted)
    {
      yyshifted = 0;
      yyaliases.top = yyexposed_high;
      yyaliases.low = yyaliases.top + 1;
      if (yyexposed_low <= yyexposed_high
          && yysyntaxdiag_save (&yyaliases, yyexposed_low, yyss, yyvs, yyls) == YYENOMEM)
        YYNOMEM;
    }
<%- end -%>
  YY_STACK_PRINT (yyss, yyssp<%= output.user_args %>);

  if (yyss + yystacksize - 1 <= yyssp)
#if !defined yyoverflow && !defined YYSTACK_RELOCATE
    YYNOMEM;
#else
    {
      /* Get the current used size of the three stacks, in elements.  */
      YYPTRDIFF_T yysize = yyssp - yyss + 1;

# if defined yyoverflow
      {
        /* Give user a chance to reallocate the stack.  Use copies of
           these so that the &'s don't force the real ones into
           memory.  */
        yy_state_t *yyss1 = yyss;
        YYSTYPE *yyvs1 = yyvs;
        YYLTYPE *yyls1 = yyls;

        /* Each stack pointer address is followed by the size of the
           data in use in that stack, in bytes.  This used to be a
           conditional around just the two extra args, but that might
           be undefined if yyoverflow is a macro.  */
        yyoverflow (YY_("memory exhausted"),
                    &yyss1, yysize * YYSIZEOF (*yyssp),
                    &yyvs1, yysize * YYSIZEOF (*yyvsp),
                    &yyls1, yysize * YYSIZEOF (*yylsp),
                    &yystacksize);
        yyss = yyss1;
        yyvs = yyvs1;
        yyls = yyls1;
      }
# else /* defined YYSTACK_RELOCATE */
      /* Extend the stack our own way.  */
      if (YYMAXDEPTH <= yystacksize)
        YYNOMEM;
      yystacksize *= 2;
      if (YYMAXDEPTH < yystacksize)
        yystacksize = YYMAXDEPTH;

      {
        yy_state_t *yyss1 = yyss;
        union yyalloc *yyptr =
          YY_CAST (union yyalloc *,
                   YYSTACK_ALLOC (YY_CAST (YYSIZE_T, YYSTACK_BYTES (yystacksize))));
        if (! yyptr)
          YYNOMEM;
        YYSTACK_RELOCATE (yyss_alloc, yyss);
        YYSTACK_RELOCATE (yyvs_alloc, yyvs);
        YYSTACK_RELOCATE (yyls_alloc, yyls);
#  undef YYSTACK_RELOCATE
        if (yyss1 != yyssa)
          YYSTACK_FREE (yyss1);
      }
# endif

      yyssp = yyss + yysize - 1;
      yyvsp = yyvs + yysize - 1;
      yylsp = yyls + yysize - 1;

      YY_IGNORE_USELESS_CAST_BEGIN
      YYDPRINTF ((stderr, "Stack size increased to %ld\n",
                  YY_CAST (long, yystacksize)));
      YY_IGNORE_USELESS_CAST_END

      if (yyss + yystacksize - 1 <= yyssp)
        YYABORT;
    }
#endif /* !defined yyoverflow && !defined YYSTACK_RELOCATE */


  if (yystate == YYFINAL)
    YYACCEPT;

  goto yybackup;


/*-----------.
| yybackup.  |
`-----------*/
yybackup:
  /* Do appropriate processing given the current state.  Read a
     lookahead token if we need one and don't already have one.  */

  /* First try to decide what to do without reference to lookahead token.  */
  yyn = yypact[yystate];
  if (yypact_value_is_default (yyn))
    goto yydefault;

  /* Not known => get a lookahead token if don't already have one.  */

<%- if output.error_recovery -%>
  if (YYERROR_RECOVERY_ENABLED(<%= output.parse_param_name %>))
    {
      if (yychar == YYEMPTY && rep_terms)
        {

          if (rep_terms_index < rep_terms->length)
            {
              YYDPRINTF ((stderr, "An error recovery token is used\n"));
              yy_term term = rep_terms->terms[rep_terms_index];
              yytoken = term.kind;
              yylval = term.value;
              yylloc = term.location;
#ifdef YY_BEFORE_SHIFT
              yyis_recovery_token = 1;
#endif
              yychar = yytranslate_inverted[yytoken];
              YY_SYMBOL_PRINT ("Next error recovery token is", yytoken, &yylval, &yylloc<%= output.user_args %>);
              rep_terms_index++;
            }
          else
            {
              YYDPRINTF ((stderr, "Error recovery is completed\n"));
              yytoken = term_backup.kind;
              yylval = term_backup.value;
              yylloc = term_backup.location;
#ifdef YY_BEFORE_SHIFT
              yyis_recovery_token = 0;
#endif
              yychar = yychar_backup;
              YY_SYMBOL_PRINT ("Next token is", yytoken, &yylval, &yylloc<%= output.user_args %>);

              YYFREE (rep_terms);
              rep_terms = 0;
              yychar_backup = 0;
            }
        }
    }
<%- end -%>
  /* YYCHAR is either empty, or end-of-input, or a valid lookahead.  */
  if (yychar == YYEMPTY)
    {
      YYDPRINTF ((stderr, "Reading a token\n"));
#ifdef YY_BEFORE_SHIFT
      yyis_recovery_token = 0;
#endif
      yychar = yylex <%= output.yylex_formals %>;
    }

  if (yychar <= <%= output.eof_symbol.name %>)
    {
      yychar = <%= output.eof_symbol.name %>;
      yytoken = <%= output.eof_symbol.enum_name %>;
      YYDPRINTF ((stderr, "Now at end of input.\n"));
    }
  else if (yychar == <%= output.error_symbol.name %>)
    {
      /* The scanner already issued an error message, process directly
         to error recovery.  But do not keep the error token as
         lookahead, it is too special and may lead us to an endless
         loop in error recovery. */
      yychar = <%= output.undef_symbol.name %>;
      yytoken = <%= output.error_symbol.enum_name %>;
      yyerror_range[1] = yylloc;
      goto yyerrlab1;
    }
  else
    {
      yytoken = YYTRANSLATE (yychar);
      YY_SYMBOL_PRINT ("Next token is", yytoken, &yylval, &yylloc<%= output.user_args %>);
    }

  /* If the proper action on seeing token YYTOKEN is to reduce or to
     detect an error, take that action.  */
  yyn += yytoken;
  if (yyn < 0 || YYLAST < yyn || yycheck[yyn] != yytoken)
    goto yydefault;
  yyn = yytable[yyn];
  if (yyn <= 0)
    {
      if (yytable_value_is_error (yyn))
        goto yyerrlab;
      yyn = -yyn;
      yylen = yyr2[yyn];
      yygotobase = yyrbase[yyn];
      yygotodefault = yyrgoto[yyn];
      goto yyreduce;
    }

  /* Count tokens shifted since error; after three, turn off error
     status.  */
  if (yyerrstatus)
    yyerrstatus--;

  /* Shift the lookahead token.  */
  YY_SYMBOL_PRINT ("Shifting", yytoken, &yylval, &yylloc<%= output.user_args %>);
  yystate = yyn;
  YY_IGNORE_MAYBE_UNINITIALIZED_BEGIN
  *++yyvsp = yylval;
  YY_IGNORE_MAYBE_UNINITIALIZED_END
  *++yylsp = yylloc;
  /* Let parser-specific bookkeeping distinguish recovery tokens. */
#ifdef YY_BEFORE_SHIFT
  YY_BEFORE_SHIFT (<%= output.parse_param_name %>, yyis_recovery_token);
#endif
<%= output.after_shift_function("/* %after-shift code. */") %>

<%- if shifted_state_only -%>
  yylastshift = YY_CAST (yy_state_t, yystate);
<%- elsif journal -%>
  yyjournal.top = yyssp - yyss + 1;
  yyjournal.low = yyjournal.top + 1;
<%- end -%>
<%- if snapshot_aliases -%>
  yyshifted = 1;
<%- end -%>
  /* Discard the shifted token.  */
  yychar = YYEMPTY;
  goto yynewstate;


/*-----------------------------------------------------------.
| yydefault -- do the default action for the current state.  |
`-----------------------------------------------------------*/
yydefault:
  yyn = yydefact[yystate];
  if (yyn == 0)
    goto yyerrlab;
  yylen = yydlen[yystate];
  yygotobase = yydbase[yystate];
  yygotodefault = yydgoto[yystate];
  goto yyreduce;


/*------------------------------------------------------------------.
| yyreduce -- do a reduction by rule YYN.  YYLEN is the number of   |
| symbols on its right-hand side, YYGOTOBASE and YYGOTODEFAULT are  |
| YYRBASE and YYRGOTO of the rule.                                  |
`------------------------------------------------------------------*/
yyreduce:
<%- if output.eliminate_unit_rules? -%>
  /* A unit rule without semantic action only replaces the state on the top.  */
  if (yyunit[yyn])
    {
      const int yyi = yygotobase + yyssp[-1];
      yystate = (0 <= yyi && yyi <= YYLAST && yycheck[yyi] == yyssp[-1]
                 ? yytable[yyi]
                 : yygotodefault);
      /* Nothing is popped.  */
      yylen = 0;
      yyerror_range[1] = *yylsp;
#if <%= upper %>DEBUG
      if (YY_UNLIKELY (yydebug))
        {
          yy_reduce_print (yyssp, yyvsp, yylsp, yyn<%= output.user_args %>);
          goto yysetstate;
        }
#endif
      YY_IGNORE_USELESS_CAST_BEGIN
      *yyssp = YY_CAST (yy_state_t, yystate);
      YY_IGNORE_USELESS_CAST_END
      if (yystate == YYFINAL)
        YYACCEPT;
      goto yybackup;
    }

<%- end -%>
<%- if journal -%>
  {
    YYPTRDIFF_T yybase = yyssp - yyss - <%= save_depths ? "yysyntaxdiag_depth[yyn]" : "yylen" %> + 1;
<%- if snapshot_aliases -%>
    if (yysyntaxdiag_depth[yyn] > yylen)
      {
        if (yyexposed_high < yyexposed_low || yybase < yyexposed_low)
          yyexposed_low = yybase;
        yyexposed_high = yyssp - yyss - yylen;
      }
<%- end -%>
    if (yybase < yyjournal.low
        && yysyntaxdiag_save (&yyjournal, yybase, yyss, yyvs, yyls) == YYENOMEM)
      {
        yylen = 0;
        YYNOMEM;
      }
  }

<%- end -%>
  /* If YYLEN is nonzero, implement the default value of the action:
     '$$ = $1'.

     Otherwise, the following line sets YYVAL to garbage.
     This behavior is undocumented and Bison
     users should not rely upon it.  Assigning to YYVAL
     unconditionally makes the parser a bit smaller, and it avoids a
     GCC warning that YYVAL may be used uninitialized.  */
  yyval = yyvsp[1-yylen];
<%= output.before_reduce_function("/* %before-reduce function. */") %>

  /* Default location. */
  YYLLOC_DEFAULT (yyloc, (yylsp - yylen), yylen);
  yyerror_range[1] = yyloc;
  YY_REDUCE_PRINT (yyn<%= output.user_args %>);
  switch (yyn)
    {
<%= output.user_actions -%>

      default: break;
    }
  /* User semantic actions sometimes alter yychar, and that requires
     that yytoken be updated with the new translation.  We take the
     approach of translating immediately before every use of yytoken.
     One alternative is translating here after every semantic action,
     but that translation would be missed if the semantic action invokes
     YYABORT, YYACCEPT, or YYERROR immediately after altering yychar or
     if it invokes YYBACKUP.  In the case of YYABORT or YYACCEPT, an
     incorrect destructor might then be invoked immediately.  In the
     case of YYERROR or YYBACKUP, subsequent parser actions might lead
     to an incorrect destructor call or verbose syntax error message
     before the lookahead is translated.  */
  YY_SYMBOL_PRINT ("-> $$ =", YY_CAST (yysymbol_kind_t, yyr1[yyn]), &yyval, &yyloc<%= output.user_args %>);

  YYPOPSTACK (yylen);
<%= output.after_reduce_function("/* %after-reduce function. */") %>
  yylen = 0;

  *++yyvsp = yyval;
  *++yylsp = yyloc;

  /* Now 'shift' the result of the reduction.  Determine what state
     that goes to, based on the state we popped back to and the rule
     number reduced by.  */
  {
    const int yyi = yygotobase + *yyssp;
    yystate = (0 <= yyi && yyi <= YYLAST && yycheck[yyi] == *yyssp
               ? yytable[yyi]
               : yygotodefault);
  }

  goto yynewstate;


/*--------------------------------------.
| yyerrlab -- here on detecting error.  |
`--------------------------------------*/
yyerrlab:
  /* Make sure we have latest lookahead translation.  See comments at
     user semantic actions for why this is necessary.  */
  yytoken = yychar == YYEMPTY ? YYSYMBOL_YYEMPTY : YYTRANSLATE (yychar);
  /* If not already recovering from an error, report this error.  */
  if (!yyerrstatus)
    {
      ++yynerrs;
      {
        yypcontext_t yyctx
          = {yyssp, yytoken, &yylloc<%= ", yylastshift" if shifted_state_only %><%= ", &yyjournal, yyss, yyvs, yyls" if journal %><%= ", &yyaliases" if snapshot_aliases %>};
<%- if output.parse_error_custom? -%>
        int yystatus = yyreport_syntax_error (&yyctx<%= output.user_args %>);
        /* Bison custom reporters return 2 on memory exhaustion.  */
        if (yystatus == YYENOMEM || yystatus == 2)
          YYNOMEM;
<%- else -%>
        char const *yymsgp = YY_("syntax error");
        int yysyntax_error_status;
        yysyntax_error_status = yysyntax_error (&yymsg_alloc, &yymsg, &yyctx<%= output.user_args %>);
        if (yysyntax_error_status == 0)
          yymsgp = yymsg;
        else if (yysyntax_error_status == -1)
          {
            if (yymsg != yymsgbuf)
              YYSTACK_FREE (yymsg);
            yymsg = YY_CAST (char *,
                             YYSTACK_ALLOC (YY_CAST (YYSIZE_T, yymsg_alloc)));
            if (yymsg)
              {
                yysyntax_error_status
                  = yysyntax_error (&yymsg_alloc, &yymsg, &yyctx<%= output.user_args %>);
                yymsgp = yymsg;
              }
            else
              {
                yymsg = yymsgbuf;
                yymsg_alloc = sizeof yymsgbuf;
                yysyntax_error_status = YYENOMEM;
              }
          }
        yyerror (<%= output.yyerror_args %>, yymsgp);
        if (yysyntax_error_status == YYENOMEM)
          YYNOMEM;
<%- end -%>
      }
    }

  yyerror_range[1] = yylloc;
  if (yyerrstatus == 3)
    {
      /* If just tried and failed to reuse lookahead token after an
         error, discard it.  */

      if (yychar <= <%= output.eof_symbol.name %>)
        {
          /* Return failure if at end of input.  */
          if (yychar == <%= output.eof_symbol.name %>)
            YYABORT;
        }
      else
        {
          yydestruct ("Error: discarding",
                      yytoken, &yylval, &yylloc<%= output.user_args %>);
          yychar = YYEMPTY;
        }
    }

  /* Else will try to reuse lookahead token after shifting the error
     token.  */
  goto yyerrlab1;


/*---------------------------------------------------.
| yyerrorlab -- error raised explicitly by YYERROR.  |
`---------------------------------------------------*/
yyerrorlab:
  /* Pacify compilers when the user code never invokes YYERROR and the
     label yyerrorlab therefore never appears in user code.  */
  if (0)
    YYERROR;
  ++yynerrs;

  /* Do not reclaim the symbols of the rule whose action triggered
     this YYERROR.  */
  YYPOPSTACK (yylen);
<%= output.after_pop_stack_function("yylen", "/* %after-pop-stack function. */") %>
  yylen = 0;
  YY_STACK_PRINT (yyss, yyssp<%= output.user_args %>);
  yystate = *yyssp;
  goto yyerrlab1;


/*-------------------------------------------------------------.
| yyerrlab1 -- common code for both syntax error and YYERROR.  |
`-------------------------------------------------------------*/
yyerrlab1:
<%- if output.error_recovery -%>
  if (YYERROR_RECOVERY_ENABLED(<%= output.parse_param_name %>))
    {
      rep_terms = yyrecover (yyss, yyssp, yychar<%= output.user_args %>);
      if (rep_terms)
        {
          for (int i = 0; i < rep_terms->length; i++)
            {
              yy_term *term = &rep_terms->terms[i];
              yy_error_token_initialize (term->kind, &term->value, &term->location<%= output.user_args %>);
            }

          yychar_backup = yychar;
          /* Can be packed into (the tail of) rep_terms? */
          term_backup.kind = yytoken;
          term_backup.value = yylval;
          term_backup.location = yylloc;
          rep_terms_index = 0;
          yychar = YYEMPTY;

          goto yybackup;
        }
    }
<%- end -%>
  yyerrstatus = 3;      /* Each real token shifted decrements this.  */

  /* Pop stack until we find a state that shifts the error token.  */
  for (;;)
    {
      yyn = yypact[yystate];
      if (!yypact_value_is_default (yyn))
        {
          yyn += YYSYMBOL_YYerror;
          if (0 <= yyn && yyn <= YYLAST && yycheck[yyn] == YYSYMBOL_YYerror)
            {
              yyn = yytable[yyn];
              if (0 < yyn)
                break;
            }
        }

      /* Pop the current state because it cannot handle the error token.  */
      if (yyssp == yyss)
        YYABORT;

      yyerror_range[1] = *yylsp;
      yydestruct ("Error: popping",
                  YY_ACCESSING_SYMBOL (yystate), yyvsp, yylsp<%= output.user_args %>);
      YYPOPSTACK (1);
<%= output.after_pop_stack_function(1, "/* %after-pop-stack function. */") %>
      yystate = *yyssp;
      YY_STACK_PRINT (yyss, yyssp<%= output.user_args %>);
    }

  YY_IGNORE_MAYBE_UNINITIALIZED_BEGIN
  *++yyvsp = yylval;
  YY_IGNORE_MAYBE_UNINITIALIZED_END

  yyerror_range[2] = yylloc;
  ++yylsp;
  YYLLOC_DEFAULT (*yylsp, yyerror_range, 2);

<%- if journal -%>
  yyjournal.top = yyssp - yyss + 1;
  yyjournal.low = yyjournal.top + 1;
<%- end -%>
<%- if snapshot_aliases -%>
  yyshifted = 1;
<%- end -%>
  /* Shift the error token.  */
  YY_SYMBOL_PRINT ("Shifting", YY_ACCESSING_SYMBOL (yyn), yyvsp, yylsp<%= output.user_args %>);
<%= output.after_shift_error_token_function("/* %after-shift-error-token code. */") %>

  yystate = yyn;
<%- if shifted_state_only -%>
  yylastshift = YY_CAST (yy_state_t, yystate);
<%- end -%>
  goto yynewstate;


/*-------------------------------------.
| yyacceptlab -- YYACCEPT comes here.  |
`-------------------------------------*/
yyacceptlab:
  yyresult = 0;
  goto yyreturnlab;


/*-----------------------------------.
| yyabortlab -- YYABORT comes here.  |
`-----------------------------------*/
yyabortlab:
  yyresult = 1;
  goto yyreturnlab;


/*-----------------------------------------------------------.
| yyexhaustedlab -- YYNOMEM (memory exhaustion) comes here.  |
`-----------------------------------------------------------*/
yyexhaustedlab:
  yyerror (<%= output.yyerror_args %>, YY_("memory exhausted"));
  yyresult = 2;
  goto yyreturnlab;


/*----------------------------------------------------------.
| yyreturnlab -- parsing is finished, clean up and return.  |
`----------------------------------------------------------*/
yyreturnlab:
<%- if journal -%>
  yysyntaxdiag_free (&yyjournal);
<%- end -%>
<%- if snapshot_aliases -%>
  yysyntaxdiag_free (&yyaliases);
<%- end -%>
  if (yychar != YYEMPTY)
    {
      /* Make sure we have latest lookahead translation.  See comments at
         user semantic actions for why this is necessary.  */
      yytoken = YYTRANSLATE (yychar);
      yydestruct ("Cleanup: discarding lookahead",
                  yytoken, &yylval, &yylloc<%= output.user_args %>);
    }
  /* Do not reclaim the symbols of the rule whose action triggered
     this YYABORT or YYACCEPT.  */
  YYPOPSTACK (yylen);
  YY_STACK_PRINT (yyss, yyssp<%= output.user_args %>);
  while (yyssp != yyss)
    {
      yydestruct ("Cleanup: popping",
                  YY_ACCESSING_SYMBOL (+*yyssp), yyvsp, yylsp<%= output.user_args %>);
      YYPOPSTACK (1);
    }
#ifndef yyoverflow
  if (yyss != yyssa)
    YYSTACK_FREE (yyss);
#endif
<%- unless output.parse_error_custom? -%>
  if (yymsg != yymsgbuf)
    YYSTACK_FREE (yymsg);
<%- end -%>
  return yyresult;
}

<%# b4_percent_code_get([[epilogue]]) -%>
<%- if output.aux.epilogue -%>
#line <%= output.aux.epilogue_first_lineno - 1 %> <%= output.quoted_grammar_file_path %>
<%= output.aux.epilogue -%>
<%- end -%>

