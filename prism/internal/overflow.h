#ifndef PRISM_INTERNAL_OVERFLOW_H
#define PRISM_INTERNAL_OVERFLOW_H

#include "prism/compiler/inline.h"
#include "prism/compiler/noreturn.h"

#include <stdlib.h>

/*
 * Called when a size or count cannot be represented without overflowing. A
 * consumer can define PRISM_OVERFLOW before building Prism to handle this
 * failure. The default reports the overflow and aborts.
 */
#ifndef PRISM_OVERFLOW
#include <stdio.h>
#define PRISM_OVERFLOW() do { fputs("prism integer overflow; aborting\n", stderr); abort(); } while (0)
#endif

/* Never continue with a wrapped value if a custom handler returns. */
PRISM_NORETURN static PRISM_INLINE void
pm_overflow(void) {
    PRISM_OVERFLOW();
    abort();
}

#endif
