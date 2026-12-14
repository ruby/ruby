/**
 * @file naraku/internal/scheme.h
 */

#ifndef NARAKU_INTERNAL_SCHEME_H
#define NARAKU_INTERNAL_SCHEME_H

#include <naraku/scheme.h>

#include <stdbool.h>

/** Sets `heads[b]` to whether the byte `b` cannot be a byte but the first of a character, for each of the 256. */
void ink_scheme_heads(nk_scheme_t s, bool* heads);

#endif  // NARAKU_INTERNAL_SCHEME_H
