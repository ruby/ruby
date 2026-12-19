#ifndef PRISM_INTERNAL_NARAKU_XALLOCATOR_H
#define PRISM_INTERNAL_NARAKU_XALLOCATOR_H

/*
 * The allocator of Naraku when prism compiles its sources (naraku/):
 * they are compiled with NARAKU_XALLOCATOR and this directory in the paths of
 * the includes, so Naraku allocates with the allocator of prism, and follows
 * PRISM_XALLOCATOR and PRISM_BUILD_DEBUG as prism does.
 */

#include <stdlib.h>

#include "prism/internal/allocator.h"

#define NARAKU_XMALLOC(size) xmalloc(size)
#define NARAKU_XREALLOC(ptr, size) xrealloc((ptr), (size))
#define NARAKU_XFREE(ptr) xfree(ptr)
#define NARAKU_XREALLOC_SIZED(ptr, new_size, old_size) xrealloc_sized((ptr), (new_size), (old_size))
#define NARAKU_XFREE_SIZED(ptr, size) xfree_sized((ptr), (size))

#endif
