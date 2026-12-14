#ifndef NARAKU_ONIGMO_XCHECK_H
#define NARAKU_ONIGMO_XCHECK_H
/* The clock, the interrupt check and the timeout of Ruby (naraku_re.c) for the matchings by the API of Onigmo in
 * Naraku (naraku/src/onigmo/api.c, built with -DNARAKU_ONIGMO_XCHECK). */
#include <stdbool.h>
#include <stdint.h>

uint64_t rb_reg_clock(void *);
bool rb_reg_check_ints(void *);
/* Regexp.timeout in nanoseconds, 0 for none. */
extern uint64_t rb_reg_match_time_limit;

#define NARAKU_ONIGMO_XCLOCK rb_reg_clock
#define NARAKU_ONIGMO_XINTERRUPT_CHECK rb_reg_check_ints
#define NARAKU_ONIGMO_XTIMEOUT_NS rb_reg_match_time_limit

#endif /* NARAKU_ONIGMO_XCHECK_H */
