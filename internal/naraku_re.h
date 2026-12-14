#ifndef INTERNAL_NARAKU_RE_H                             /*-*-C-*-vi:se ft=c:*/
#define INTERNAL_NARAKU_RE_H
/**
 * @author     Ruby developers <ruby-core@ruby-lang.org>
 * @copyright  This  file  is   a  part  of  the   programming  language  Ruby.
 *             Permission  is hereby  granted,  to  either redistribute  and/or
 *             modify this file, provided that  the conditions mentioned in the
 *             file COPYING are met.  Consult the file for details.
 * @brief      Internal header for the successive matches of Regexp with
 *             Naraku, which needs the headers of Naraku.
 */
#include "ruby/internal/stdbool.h"     /* for bool */
#include "ruby/ruby.h"          /* for VALUE */
#include "ruby/onigmo.h"        /* for struct re_registers */
#include <naraku/engine.h>

/* naraku_re.c */
/* The successive matches of a regexp in a string, from start before the first match. */
struct rb_reg_successive_matches {
    rb_len_t start;
    bool matched;
    /* The last match. */
    rb_len_t beg, end;
};

static inline void
rb_reg_successive_matches_init(struct rb_reg_successive_matches *matches, rb_len_t start)
{
    matches->start = start;
    matches->matched = false;
}

/* What a matching or an iterator refers to, unchanged until it ends but interrupt_state. */
struct rb_reg_match_context {
    nk_match_settings_t settings;
    nk_match_limits_t limits;
    /* the tag of what an interrupt raised in the matching, or 0 */
    int interrupt_state;
};

/* Where the successive matches work: initialized by rb_reg_match_series_init() before the first, not moved, and
 * destroyed by rb_reg_match_series_destroy() after the last, also when they are left by a non-local exit. */
struct rb_reg_match_series {
    nk_match_iter_t iter;
    /* What iter is initialized for, with no program before the first match and after rb_reg_match_series_restart(). */
    const nk_program_t *program;
    uint64_t timelimit;
    struct rb_reg_match_context ctx;
    /* The registers of the last match, with no registers before the first, and of the search after it. */
    struct re_registers last, next;
    /* Where the registers are, unless they need more than ONIG_NREGION each and are on the heap. */
    OnigPosition positions[4 * ONIG_NREGION];
};

static inline void
rb_reg_match_series_init(struct rb_reg_match_series *series)
{
    series->program = NULL;
    series->last.allocated = 0;
    series->last.num_regs = 0;
}

void rb_reg_match_series_destroy(struct rb_reg_match_series *series);

/* Makes the next search of series begin a new iterator, which the caller needs after the bytes of the string move. */
void rb_reg_match_series_restart(struct rb_reg_match_series *series);

/* As rb_reg_search0(), searches for the first match, and then for the one after the last match in the string unchanged
 * since then, whose bytes stay where they are unless the caller restarts series. */
rb_len_t rb_reg_search_next(VALUE re, VALUE str, struct rb_reg_successive_matches *matches,
                            struct rb_reg_match_series *series, int set_backref_str, VALUE *match);

/* Sets $~ and *match (if match) to the last match that series found in str by re, and $~ to nil without one. */
void rb_reg_set_last_match(VALUE re, VALUE str, const struct rb_reg_match_series *series, VALUE *match);

#endif /* INTERNAL_NARAKU_RE_H */
