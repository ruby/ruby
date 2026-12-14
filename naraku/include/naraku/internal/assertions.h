/**
 * @file naraku/internal/assertions.h
 *
 * Not `assert`: Ruby builds without `NDEBUG`, so it would be checked in the
 * builds that ship.
 */

#ifndef NARAKU_INTERNAL_ASSERTIONS_H
#define NARAKU_INTERNAL_ASSERTIONS_H

#ifdef NARAKU_ASSERTIONS

#include <stdio.h>
#include <stdlib.h>

#define INK_ASSERT(cond) \
  ((cond) ? (void)0 : (fprintf(stderr, "%s:%d: assertion failed: %s\n", __FILE__, __LINE__, #cond), abort()))

#else

// Under `sizeof`, the condition stays checked as C and its variables count as used.
#define INK_ASSERT(cond) ((void)sizeof(!(cond)))

#endif

#endif  // NARAKU_INTERNAL_ASSERTIONS_H
