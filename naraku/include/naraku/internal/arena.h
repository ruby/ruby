/**
 * @file naraku/internal/arena.h
 */

#ifndef NARAKU_INTERNAL_ARENA_H
#define NARAKU_INTERNAL_ARENA_H

#include <naraku/common.h>
#include <naraku/error.h>

#include <stdbool.h>
#include <stddef.h>

#if defined(__SANITIZE_ADDRESS__)
#define INK_ARENA_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define INK_ARENA_ASAN 1
#endif
#endif

#ifdef INK_ARENA_ASAN
#include <sanitizer/asan_interface.h>
#define INK_ARENA_POISON(ptr, size) ASAN_POISON_MEMORY_REGION((ptr), (size))
#define INK_ARENA_UNPOISON(ptr, size) ASAN_UNPOISON_MEMORY_REGION((ptr), (size))
#else
#define INK_ARENA_POISON(ptr, size) ((void)(ptr), (void)(size))
#define INK_ARENA_UNPOISON(ptr, size) ((void)(ptr), (void)(size))
#endif

typedef struct ink_arena_chunk ink_arena_chunk_t;
typedef struct ink_arena_free ink_arena_free_t;
typedef struct ink_arena_borrowed ink_arena_borrowed_t;

// C99 has no `max_align_t`.
typedef union {
  long double ld;
  long long ll;
  double d;
  void* p;
  void (*f)(void);
} ink_arena_max_align_t;

typedef struct {
  char c;
  ink_arena_max_align_t u;
} ink_arena_align_probe_t;

#define INK_ARENA_ALIGN ((size_t)offsetof(ink_arena_align_probe_t, u))

static inline size_t ink_arena_align_up(size_t size) {
  return (size + INK_ARENA_ALIGN - 1) & ~(INK_ARENA_ALIGN - 1);
}

struct ink_arena_chunk {
  ink_arena_chunk_t* next;
  size_t cap;
  size_t used;
  size_t last;  // the offset of the object allocated last
  ink_arena_max_align_t data[];
};

// More than an object takes for its alignment and the entry of a borrowed one.
#define INK_ARENA_ROOM_MARGIN ((size_t)128)

/** The number of the free lists of an arena: the list `k` has the objects of `2^k` bytes up to `2^(k+1)`. */
#define INK_ARENA_FREE_CLASSES 48

/** The classes of the objects that an arena may lend after a mark, of 256 bytes and more. */
#define INK_ARENA_BORROW_CLASSES (~((1ULL << 8) - 1))

/** `size` is not 0. */
static inline unsigned ink_arena_free_class(size_t size) {
  unsigned k;
#if defined(__GNUC__) || defined(__clang__)
  k = (unsigned)(sizeof(unsigned long long) * 8 - 1) - (unsigned)__builtin_clzll((unsigned long long)size);
#else
  k = 0;
  while (size > 1) {
    size >>= 1;
    k++;
  }
#endif
  return k < INK_ARENA_FREE_CLASSES ? k : INK_ARENA_FREE_CLASSES - 1;
}

/** The chunks that arenas have given up, kept for the arenas that share it to take again. */
typedef struct {
  ink_arena_chunk_t* head;
  size_t size;
} ink_arena_spare_t;

/** The bytes of the chunks that a spare keeps at most. */
#define INK_ARENA_SPARE_LIMIT ((size_t)64 * 1024)

/** An arena: a region from which objects are allocated one by one and released all at once. */
typedef struct {
  ink_arena_chunk_t* head;
  size_t size;
  size_t size_limit;
  // The bytes of the first chunk, unless an object needs more.
  size_t first_chunk_cap;
  // `NULL` to free the chunks given up.
  ink_arena_spare_t* spare;
  ink_arena_free_t* free_lists[INK_ARENA_FREE_CLASSES];
  unsigned long long free_classes;
  // The classes whose first objects may have been put back after the innermost mark.
  unsigned long long fresh_classes;
  size_t free_count;
  // The number of the objects put back before the innermost mark; `borrowed` has those allocated again after it.
  size_t free_floor;
  ink_arena_borrowed_t* borrowed;
  // The rest of the last free object cut, from which the objects that fit are
  // taken first, as from a chunk.
  unsigned char* run;
  size_t run_size;
} ink_arena_t;

void ink_arena_init(ink_arena_t* arena, size_t size_limit);

void ink_arena_spare_init(ink_arena_spare_t* spare);

void ink_arena_spare_free(ink_arena_spare_t* spare);

/** Whether no object of the free lists can be taken for `aligned_size` bytes. */
static inline bool ink_arena_no_free_object(const ink_arena_t* arena, size_t aligned_size) {
  return arena->free_classes == 0 || ((arena->free_classes & (arena->fresh_classes | INK_ARENA_BORROW_CLASSES)) >>
                                      ink_arena_free_class(aligned_size)) == 0;
}

/** Whether the first chunk has room for `size` bytes aligned. */
static inline bool ink_arena_fits(const ink_arena_t* arena, size_t size) {
  // The room is a multiple of `INK_ARENA_ALIGN`, so an object of fewer bytes
  // than it fits it aligned.
  const ink_arena_chunk_t* chunk = arena->head;
  return chunk != NULL && size < chunk->cap - chunk->used;
}

/** Takes `aligned_size` bytes at the end of the first chunk, which has room for them. */
static inline void* ink_arena_bump(ink_arena_t* arena, size_t aligned_size) {
  ink_arena_chunk_t* chunk = arena->head;
  chunk->last = chunk->used;
  chunk->used += aligned_size;
  void* ptr = (unsigned char*)chunk->data + chunk->last;
  INK_ARENA_UNPOISON(ptr, aligned_size);
  return ptr;
}

/** Takes `aligned_size` bytes at the start of the run, which has them. */
static inline void* ink_arena_take_run(ink_arena_t* arena, size_t aligned_size) {
  void* ptr = arena->run;
  arena->run += aligned_size;
  arena->run_size -= aligned_size;
  INK_ARENA_UNPOISON(ptr, aligned_size);
  return ptr;
}

/** `ink_arena_alloc` but for its fast path. */
nk_error_t ink_arena_alloc_slow(ink_arena_t* arena, size_t size, void** out_ptr);

static inline nk_error_t ink_arena_alloc(ink_arena_t* arena, size_t size, void** out_ptr) {
  size_t aligned_size = ink_arena_align_up(size == 0 ? 1 : size);
  if (ink_arena_fits(arena, size) && ink_arena_no_free_object(arena, aligned_size)) {
    *out_ptr = ink_arena_bump(arena, aligned_size);
    return NK_SUCCESS;
  }
  return ink_arena_alloc_slow(arena, size, out_ptr);
}

nk_error_t ink_arena_calloc(ink_arena_t* arena, size_t size, void** out_ptr);

/** `*ptr` may be `NULL` when `old_size` is `0`. */
nk_error_t ink_arena_grow(ink_arena_t* arena, void** ptr, size_t old_size, size_t new_size);

/** The old object, if copied, is put back into whichever of the two owns it. */
nk_error_t ink_arena_grow_either(ink_arena_t* arena, ink_arena_t* other, void** ptr, size_t old_size, size_t new_size);

/** Whether an allocation, or a growth, of `size` bytes takes no new chunk. */
static inline bool ink_arena_has_room(const ink_arena_t* arena, size_t size) {
  const ink_arena_chunk_t* chunk = arena->head;
  return chunk != NULL && chunk->cap - chunk->used >= INK_ARENA_ROOM_MARGIN &&
         size <= chunk->cap - chunk->used - INK_ARENA_ROOM_MARGIN;
}

bool ink_arena_owns(const ink_arena_t* arena, const void* ptr);

/** Returns false if `ptr` is not an object of `arena`. */
bool ink_arena_put_back(ink_arena_t* arena, void* ptr, size_t size);

/** Puts `ptr` back into whichever of the two arenas owns it, if any. */
void ink_arena_put_back_either(ink_arena_t* arena, ink_arena_t* other, void* ptr, size_t size);

nk_error_t ink_arena_dup(ink_arena_t* arena, const void* src, size_t size, void** out_ptr);

void ink_arena_free(ink_arena_t* arena);

typedef struct {
  ink_arena_chunk_t* head;
  size_t used;
  size_t last;
  size_t free_count;
  size_t free_floor;
  ink_arena_borrowed_t* borrowed;
  unsigned long long fresh_classes;
  unsigned char* run;
  size_t run_size;
} ink_arena_mark_t;

static inline ink_arena_mark_t ink_arena_mark(ink_arena_t* arena) {
  ink_arena_chunk_t* chunk = arena->head;
  ink_arena_mark_t mark = {
    .head = chunk,
    .used = chunk == NULL ? 0 : chunk->used,
    .last = chunk == NULL ? 0 : chunk->last,
    .free_count = arena->free_count,
    .free_floor = arena->free_floor,
    .borrowed = arena->borrowed,
    .fresh_classes = arena->fresh_classes,
    .run = arena->run,
    .run_size = arena->run_size,
  };
  arena->free_floor = arena->free_count;
  arena->fresh_classes = 0;
  return mark;
}

/** `ink_arena_release` but for its fast path. */
void ink_arena_release_slow(ink_arena_t* arena, ink_arena_mark_t mark);

/** `mark` must be the innermost of the marks not released. */
static inline void ink_arena_release(ink_arena_t* arena, ink_arena_mark_t mark) {
  ink_arena_chunk_t* chunk = arena->head;
  if (chunk != mark.head || arena->free_count != mark.free_count || arena->borrowed != mark.borrowed) {
    ink_arena_release_slow(arena, mark);
    return;
  }
  arena->free_floor = mark.free_floor;
  arena->fresh_classes = mark.fresh_classes;
  // The objects taken from the run after the mark are released with the others.
  INK_ARENA_POISON(mark.run, mark.run_size);
  arena->run = mark.run;
  arena->run_size = mark.run_size;
  if (chunk != NULL) {
    INK_ARENA_POISON((unsigned char*)chunk->data + mark.used, chunk->used - mark.used);
    chunk->used = mark.used;
    chunk->last = mark.last;
  }
}

#endif  // NARAKU_INTERNAL_ARENA_H
