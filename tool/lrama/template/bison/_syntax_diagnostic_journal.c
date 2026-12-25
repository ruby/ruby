#if !defined YYMALLOC || !defined YYFREE
# include <stdlib.h>
# ifndef YYMALLOC
#  define YYMALLOC malloc
# endif
# ifndef YYFREE
#  define YYFREE free
# endif
#endif
#ifdef __cplusplus
# include <new>
#endif

typedef struct
{
  yy_state_t state;
<%- if output.error_reporting.needs_values? -%>
  YYSTYPE value;
<%- end -%>
<%- if output.error_reporting.needs_locations? -%>
  YYLTYPE location;
<%- end -%>
} yysyntaxdiag_frame;

typedef struct
{
  YYPTRDIFF_T top;
  /* Frames below low are still available in the parser stacks.  */
  YYPTRDIFF_T low;
  YYPTRDIFF_T capacity;
  yysyntaxdiag_frame *frames;
} yysyntaxdiag_journal;

static void
yysyntaxdiag_free (yysyntaxdiag_journal *journal)
{
#ifdef __cplusplus
  for (YYPTRDIFF_T i = 0; i < journal->capacity; ++i)
    journal->frames[i].~yysyntaxdiag_frame ();
#endif
  if (journal->frames)
    YYFREE (journal->frames);
}

static int
yysyntaxdiag_grow (yysyntaxdiag_journal *journal, YYPTRDIFF_T needed)
{
  YYPTRDIFF_T i;
  YYPTRDIFF_T limit = YYSIZE_MAXIMUM / YYSIZEOF (yysyntaxdiag_frame);
  YYPTRDIFF_T capacity = needed;
  yysyntaxdiag_frame *frames;
  if (limit < needed)
    return YYENOMEM;
  if (journal->capacity <= limit / 2 && needed < journal->capacity * 2)
    capacity = journal->capacity * 2;
  frames = YY_CAST (yysyntaxdiag_frame *, YYMALLOC (YY_CAST (YYSIZE_T, capacity) * sizeof *frames));
  if (!frames)
    return YYENOMEM;
#ifdef __cplusplus
  for (i = 0; i < capacity; ++i)
    new (frames + i) yysyntaxdiag_frame;
#endif
  for (i = 0; i <= journal->top - journal->low; ++i)
    frames[i] = journal->frames[i];
  yysyntaxdiag_free (journal);
  journal->frames = frames;
  journal->capacity = capacity;
  return 0;
}

static int
yysyntaxdiag_save (yysyntaxdiag_journal *journal, YYPTRDIFF_T base, const yy_state_t *states,
            const YYSTYPE *values, const YYLTYPE *locations)
{
  YYPTRDIFF_T needed = journal->top - base + 1;
  YY_USE (values);
  YY_USE (locations);
  if (YY_UNLIKELY (needed > journal->capacity)
      && yysyntaxdiag_grow (journal, needed) == YYENOMEM)
    return YYENOMEM;
  while (base < journal->low)
    {
      YYPTRDIFF_T i = --journal->low;
      yysyntaxdiag_frame *frame = &journal->frames[journal->top - i];
      frame->state = states[i];
<%- if output.error_reporting.needs_values? -%>
      frame->value = values[i];
<%- end -%>
<%- if output.error_reporting.needs_locations? -%>
      frame->location = locations[i];
<%- end -%>
    }
  return 0;
}
