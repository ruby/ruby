#include "prism/internal/arena.h"

#include "prism/internal/allocator.h"
#include "prism/internal/oom.h"

#include <stdint.h>
#include <stdlib.h>

/**
 * Compute the block allocation size using offsetof so it is correct regardless
 * of PM_FLEX_ARRAY_LENGTH.
 */
#define PM_ARENA_BLOCK_SIZE(data_size) (offsetof(pm_arena_block_t, data) + (data_size))

/**
 * Initial block data size: 8 KB. An embedder on a small heap can define a
 * smaller one; a parse of a short program then takes blocks of that size.
 */
#ifndef PM_ARENA_INITIAL_SIZE
#define PM_ARENA_INITIAL_SIZE 8192
#endif

/** Double the block size every this many blocks. */
#define PM_ARENA_GROWTH_INTERVAL 8

/** Maximum block data size: 1 MB. */
#define PM_ARENA_MAX_SIZE (1024 * 1024)

/**
 * An allocation that does not fit in the current block and is larger than this
 * fraction of the next block gets a block of its own. The current block keeps
 * its free space for the allocations after it, so a block is only given up
 * when a small allocation does not fit, with less than that much left unused.
 */
#define PM_ARENA_LARGE_DIVISOR 2

/**
 * Compute the data size for the next block.
 */
static size_t
pm_arena_next_block_size(const pm_arena_t *arena) {
    size_t size = PM_ARENA_INITIAL_SIZE;

    for (size_t exp = PM_ARENA_GROWTH_INTERVAL; exp <= arena->block_count; exp += PM_ARENA_GROWTH_INTERVAL) {
        if (size < PM_ARENA_MAX_SIZE) size *= 2;
    }

    return size;
}

/**
 * Allocate an empty block with the given data capacity, linked to
 * the given previous block. Aborts on allocation failure.
 */
static pm_arena_block_t *
pm_arena_block_alloc(pm_arena_block_t *prev, size_t data_size) {
    if (PRISM_UNLIKELY(data_size > SIZE_MAX - PM_ARENA_BLOCK_SIZE(0))) {
        pm_arena_alloc_overflow();
    }

    pm_arena_block_t *block = (pm_arena_block_t *) xmalloc(PM_ARENA_BLOCK_SIZE(data_size));
    if (block == NULL) PRISM_OOM();

    block->capacity = data_size;
    block->used = 0;
    block->prev = prev;

    return block;
}

/**
 * Allocate an empty block with the given data capacity, make it
 * the current block, and return it.
 */
static pm_arena_block_t *
pm_arena_block_new(pm_arena_t *arena, size_t data_size) {
    pm_arena_block_t *block = pm_arena_block_alloc(arena->current, data_size);
    arena->current = block;
    arena->block_count++;
    return block;
}

/**
 * Free every block in a chain linked through prev.
 */
static void
pm_arena_blocks_free(pm_arena_block_t *block) {
    while (block != NULL) {
        pm_arena_block_t *prev = block->prev;
        xfree_sized(block, PM_ARENA_BLOCK_SIZE(block->capacity));
        block = prev;
    }
}

/**
 * Ensure the arena has at least `capacity` bytes available in its current
 * block, allocating a new block if necessary. This allows callers to
 * pre-size the arena to avoid repeated small block allocations.
 */
void
pm_arena_reserve(pm_arena_t *arena, size_t capacity) {
    if (capacity <= PM_ARENA_INITIAL_SIZE) return;
    if (arena->current != NULL && (arena->current->capacity - arena->current->used) >= capacity) return;
    pm_arena_block_new(arena, capacity);
}

/**
 * A new block's address is unknown until it is allocated. Allow for the
 * maximum padding when choosing its capacity, then consume the actual padding.
 */
void *
pm_arena_alloc_slow(pm_arena_t *arena, size_t size, size_t alignment) {
    size_t max_padding = alignment - 1;
    if (PRISM_UNLIKELY(size > SIZE_MAX - max_padding)) pm_arena_alloc_overflow();
    size_t needed = size + max_padding;
    size_t block_data_size = pm_arena_next_block_size(arena);

    pm_arena_block_t *block;
    if (needed > block_data_size / PM_ARENA_LARGE_DIVISOR) {
        block = pm_arena_block_alloc(arena->large, needed);
        arena->large = block;
    } else {
        block = pm_arena_block_new(arena, block_data_size);
    }

    size_t padding = pm_arena_padding(block->data, alignment);
    block->used = padding + size;
    return block->data + padding;
}

/**
 * Report an allocation whose total size does not fit in a size_t. A
 * consumer's PRISM_OOM is not required to stop execution, so this aborts after
 * it to keep the promise that it never returns.
 */
void
pm_arena_alloc_overflow(void) {
    PRISM_OOM();
    abort();
}

/**
 * Returns a newly allocated and initialized arena.
 */
pm_arena_t *
pm_arena_new(void) {
    pm_arena_t *arena = (pm_arena_t *) xcalloc(1, sizeof(pm_arena_t));
    if (arena == NULL) PRISM_OOM();
    return arena;
}

/**
 * Free all blocks in the arena.
 */
void
pm_arena_cleanup(pm_arena_t *arena) {
    pm_arena_blocks_free(arena->current);
    pm_arena_blocks_free(arena->large);
    *arena = (pm_arena_t) { 0 };
}

/**
 * Frees both the held memory and the arena itself.
 */
void
pm_arena_free(pm_arena_t *arena) {
    pm_arena_cleanup(arena);
    xfree_sized(arena, sizeof(pm_arena_t));
}
