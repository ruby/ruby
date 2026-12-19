#include <naraku/internal/arena.h>
#include <naraku/internal/assertions.h>
#include <naraku/internal/compiler_runtime/runtime.h>
#include <naraku/internal/error_messages.h>

#include <stdint.h>
#include <string.h>

#define CHECK_NOT_EXCEPTION(code, message) \
  typedef char code##_check_t[(int)(code) < INK_COMPILER_EXCEPTIONS || (int)(code) >= 200 ? 1 : -1];
INK_PARSER_ERROR_MESSAGES(CHECK_NOT_EXCEPTION)
INK_NON_PARSER_ERROR_MESSAGES(CHECK_NOT_EXCEPTION)
#undef CHECK_NOT_EXCEPTION

#define ALL_ARENAS 6

#define ARENAS_IN(field) (sizeof(((ink_compiler_t*)0)->field) / sizeof(ink_arena_t))
typedef char all_arenas_check_t
  [ARENAS_IN(arenas) == 2 && ARENAS_IN(caller_arenas) == 2 && ARENAS_IN(callee_arenas) == ALL_ARENAS - 4 ? 1 : -1];
#undef ARENAS_IN

static ink_arena_t* arena_at(ink_compiler_t* compiler, size_t i) {
  return i < 2 ? &compiler->arenas[i] : i < 4 ? &compiler->caller_arenas[i - 2] : &compiler->callee_arenas[i - 4];
}

static void limit_arena(ink_compiler_t* compiler, ink_arena_t* arena, size_t size) {
  if (ink_arena_has_room(arena, size)) {
    return;
  }
  size_t others = 0;
  bool found = false;
  for (size_t i = 0; i < ALL_ARENAS; i++) {
    ink_arena_t* other = arena_at(compiler, i);
    if (other == arena) {
      found = true;
    } else {
      others += other->size;
    }
  }
  INK_ASSERT(found);
  arena->size_limit = others < compiler->size_limit ? compiler->size_limit - others : 0;
}

// Larger than the first objects of a compile (the state of the tree lowering is
// 1,040 bytes), so that they do not decide the sizes of the chunks after them.
#define FIRST_CHUNK_SIZE ((size_t)2080)

static void init_arena(ink_compiler_t* compiler, ink_arena_t* arena, size_t size_limit) {
  ink_arena_init(arena, size_limit);
  arena->first_chunk_cap = FIRST_CHUNK_SIZE;
  arena->spare = &compiler->spare;
}

#if INK_COMPILER_FIRST_COPIES != 64
#error "`first_copies_used` has a bit for each entry of `first_copies`"
#endif

static void drop_copies(ink_compiler_t* compiler) {
  compiler->copies = NULL;
  compiler->copies_len = 0;
  compiler->num_copies = 0;
  compiler->first_copies_used = 0;
}

void ink_compiler_init(ink_compiler_t* compiler, size_t size_limit) {
  ink_arena_spare_init(&compiler->spare);
  for (size_t i = 0; i < ALL_ARENAS; i++) {
    init_arena(compiler, arena_at(compiler, i), size_limit);
  }
  compiler->arena_boundary = INK_COMPILER_NO_ARENA_BOUNDARY;
  compiler->size_limit = size_limit;
  drop_copies(compiler);
  compiler->rescue = NULL;
  compiler->frames = NULL;
  compiler->thrown = NK_SUCCESS;
  compiler->error_code = NK_SUCCESS;
  compiler->error_offset = 0;
  compiler->error_length = 0;
}

void ink_compiler_free(ink_compiler_t* compiler) {
  for (size_t i = 0; i < ALL_ARENAS; i++) {
    ink_arena_free(arena_at(compiler, i));
  }
  ink_arena_spare_free(&compiler->spare);
  compiler->arena_boundary = INK_COMPILER_NO_ARENA_BOUNDARY;
  drop_copies(compiler);
}

nk_error_t ink_compiler_run(ink_compiler_t* compiler, ink_compiler_body_t body, void* context) {
  ink_compiler_rescue_t rescue = {.prev = compiler->rescue, .frames = compiler->frames};
  compiler->rescue = &rescue;
  if (NARAKU_XSETJMP(rescue.env) == 0) {
    body(compiler, context);
    INK_ASSERT(compiler->rescue == &rescue && compiler->frames == rescue.frames);
    compiler->rescue = rescue.prev;
    return NK_SUCCESS;
  }
  return compiler->thrown;
}

void ink_compiler_throw(ink_compiler_t* compiler, nk_error_t code) {
  ink_compiler_rescue_t* rescue = compiler->rescue;
  INK_ASSERT(rescue != NULL && code != NK_SUCCESS);
  // The frames are released before the jump, which leaves the memory that they are in.
  for (ink_compiler_frame_t* frame = compiler->frames; frame != rescue->frames; frame = frame->prev) {
    ink_arena_release(frame->arena, frame->mark);
  }
  compiler->frames = rescue->frames;
  compiler->rescue = rescue->prev;
  compiler->thrown = code;
  NARAKU_XLONGJMP(rescue->env, 1);
  // That of the host may not be declared not to return.
  __builtin_unreachable();
}

void ink_compiler_begin_arena_boundary(ink_compiler_t* compiler) {
  INK_ASSERT(compiler->arena_boundary == INK_COMPILER_NO_ARENA_BOUNDARY);
  for (size_t i = 0; i < 2; i++) {
    compiler->caller_arenas[i] = compiler->arenas[i];
    init_arena(compiler, &compiler->arenas[i], 0);
  }
  compiler->arena_boundary = INK_COMPILER_ARENA_BOUNDARY_RUNNING;
}

void ink_compiler_prepare_arena_boundary_copy(ink_compiler_t* compiler) {
  INK_ASSERT(compiler->arena_boundary == INK_COMPILER_ARENA_BOUNDARY_RUNNING);
  for (size_t i = 0; i < 2; i++) {
    compiler->callee_arenas[i] = compiler->arenas[i];
    init_arena(compiler, &compiler->arenas[i], 0);
  }
  compiler->arena_boundary = INK_COMPILER_ARENA_BOUNDARY_COPYING;
  drop_copies(compiler);
}

void ink_compiler_end_arena_boundary(ink_compiler_t* compiler) {
  INK_ASSERT(compiler->arena_boundary == INK_COMPILER_ARENA_BOUNDARY_COPYING);
  for (size_t i = 0; i < 2; i++) {
    ink_arena_free(&compiler->callee_arenas[i]);
    ink_arena_free(&compiler->caller_arenas[i]);
  }
  compiler->arena_boundary = INK_COMPILER_NO_ARENA_BOUNDARY;
  drop_copies(compiler);
}

void ink_compiler_error(ink_compiler_t* compiler, nk_error_t code, size_t offset, size_t length) {
  compiler->error_code = code;
  compiler->error_offset = offset;
  compiler->error_length = length;
  ink_compiler_throw(compiler, code);
}

static void check(ink_compiler_t* compiler, nk_error_t err) {
  if (err != NK_SUCCESS) {
    ink_compiler_throw(compiler, err);
  }
}

void* ink_compiler_alloc_slow(ink_compiler_t* compiler, ink_arena_t* arena, size_t size) {
  if (size < arena->run_size) {
    return ink_arena_take_run(arena, ink_arena_align_up(size == 0 ? 1 : size));
  }
  limit_arena(compiler, arena, size);
  void* ptr;
  check(compiler, ink_arena_alloc(arena, size, &ptr));
  return ptr;
}

// Kept out of `ink_compiler_grow` so that its fast paths have a small frame.
static __attribute__((noinline)) void grow_slow(
  ink_compiler_t* compiler,
  ink_arena_t* arena,
  void** items,
  size_t* cap,
  size_t new_cap,
  size_t old_size,
  size_t new_size
) {
  limit_arena(compiler, arena, new_size);
  // The items of an array that the scratch arena has may grow in the other.
  check(compiler, ink_arena_grow_either(arena, ink_compiler_scratch(compiler, arena), items, old_size, new_size));
  *cap = new_cap;
}

void ink_compiler_grow(
  ink_compiler_t* compiler,
  ink_arena_t* arena,
  void** items,
  size_t* cap,
  size_t min_cap,
  size_t item_size
) {
  if (min_cap <= *cap) {
    return;
  }

  size_t new_cap = *cap < 2 ? 2 : *cap;
  while (new_cap < min_cap) {
    if (new_cap > SIZE_MAX / 2) {
      ink_compiler_throw(compiler, NK_ERR_MEMORY_ALLOCATION_FAILED);
    }
    new_cap *= 2;
  }
  size_t new_size;
  if (__builtin_mul_overflow(new_cap, item_size, &new_size)) {
    ink_compiler_throw(compiler, NK_ERR_MEMORY_ALLOCATION_FAILED);
  }
  size_t old_size = *cap * item_size;
  size_t aligned_size = ink_arena_align_up(new_size);
  ink_arena_chunk_t* chunk = arena->head;
  if (old_size == 0) {
    if (new_size < arena->run_size) {
      *items = ink_arena_take_run(arena, aligned_size);
      *cap = new_cap;
      return;
    }
    if (ink_arena_fits(arena, new_size) && ink_arena_no_free_object(arena, aligned_size)) {
      *items = ink_arena_bump(arena, aligned_size);
      *cap = new_cap;
      return;
    }
  } else if (
    // The last object of the first chunk grows where it is, as in `ink_arena_grow_either`.
    chunk != NULL && (unsigned char*)*items == (unsigned char*)chunk->data + chunk->last &&
    chunk->last + ink_arena_align_up(old_size) == chunk->used && chunk->cap - chunk->last >= aligned_size
  ) {
    size_t used = chunk->last + aligned_size;
    INK_ARENA_UNPOISON((unsigned char*)chunk->data + chunk->used, used - chunk->used);
    chunk->used = used;
    *cap = new_cap;
    return;
  }
  grow_slow(compiler, arena, items, cap, new_cap, old_size, new_size);
}

bool ink_compiler_slots_reserve(ink_compiler_t* compiler, ink_arena_t* arena, ink_compiler_slots_t* slots, size_t len) {
  if (len <= slots->len / 2) {
    return false;
  }
  size_t new_len = slots->len == 0 ? 8 : slots->len;
  while (len > new_len / 2) {
    if (new_len > SIZE_MAX / sizeof(size_t) / 2) {
      ink_compiler_throw(compiler, NK_ERR_MEMORY_ALLOCATION_FAILED);
    }
    new_len *= 2;
  }
  size_t* items = ink_compiler_alloc(compiler, arena, new_len * sizeof(size_t));
  memset(items, 0, new_len * sizeof(size_t));
  if (slots->len > 0) {
    ink_compiler_put_back(compiler, slots->items, slots->len * sizeof(size_t));
  }
  slots->items = items;
  slots->len = new_len;
  return true;
}

static bool copied_entry_used(const ink_compiler_t* compiler, const ink_compiler_copied_t* copies, size_t i) {
  return copies == compiler->first_copies ? ((compiler->first_copies_used >> i) & 1) != 0 : copies[i].object != NULL;
}

// The table has a free entry, as it is at most half full.
static ink_compiler_copied_t* copied_entry(const ink_compiler_t* compiler, const void* object, bool* out_found) {
  size_t mask = compiler->copies_len - 1;
  for (size_t i = ink_compiler_first_slot((uint64_t)(uintptr_t)object, mask);; i = (i + 1) & mask) {
    ink_compiler_copied_t* entry = &compiler->copies[i];
    if (!copied_entry_used(compiler, compiler->copies, i)) {
      *out_found = false;
      return entry;
    }
    if (entry->object == object) {
      *out_found = true;
      return entry;
    }
  }
}

static void put_copied(ink_compiler_t* compiler, ink_compiler_copied_t* entry, ink_compiler_copied_t copied) {
  *entry = copied;
  if (compiler->copies == compiler->first_copies) {
    compiler->first_copies_used |= UINT64_C(1) << (size_t)(entry - compiler->first_copies);
  }
}

static void grow_copies(ink_compiler_t* compiler) {
  if (compiler->copies_len == 0) {
    compiler->copies = compiler->first_copies;
    compiler->copies_len = INK_COMPILER_FIRST_COPIES;
    return;
  }
  if (compiler->copies_len > SIZE_MAX / sizeof(ink_compiler_copied_t) / 2) {
    ink_compiler_throw(compiler, NK_ERR_MEMORY_ALLOCATION_FAILED);
  }
  size_t new_len = compiler->copies_len * 2;
  ink_arena_t* arena = &compiler->callee_arenas[0];
  limit_arena(compiler, arena, new_len * sizeof(ink_compiler_copied_t));
  void* entries;
  check(compiler, ink_arena_calloc(arena, new_len * sizeof(ink_compiler_copied_t), &entries));
  ink_compiler_copied_t* old = compiler->copies;
  size_t old_len = compiler->copies_len;
  compiler->copies = (ink_compiler_copied_t*)entries;
  compiler->copies_len = new_len;
  for (size_t i = 0; i < old_len; i++) {
    if (copied_entry_used(compiler, old, i)) {
      bool found;
      *copied_entry(compiler, old[i].object, &found) = old[i];
    }
  }
  if (old != compiler->first_copies) {
    ink_arena_put_back(arena, old, old_len * sizeof(ink_compiler_copied_t));
  }
}

void* ink_compiler_copy(
  ink_compiler_t* compiler,
  ink_arena_t* arena,
  const void* object,
  size_t size,
  bool* out_fresh
) {
  *out_fresh = false;
  if (object == NULL) {
    return NULL;
  }
  INK_ASSERT(compiler->arena_boundary == INK_COMPILER_ARENA_BOUNDARY_COPYING);
  ink_compiler_copied_t* entry = NULL;
  bool found;
  if (compiler->copies_len > 0) {
    entry = copied_entry(compiler, object, &found);
    if (found) {
      return entry->copy;
    }
  }
  if (compiler->num_copies + 1 > compiler->copies_len / 2) {
    grow_copies(compiler);
    entry = copied_entry(compiler, object, &found);
  }
  void* copy = ink_compiler_alloc(compiler, arena, size);
  if (size > 0) {
    memcpy(copy, object, size);
  }
  put_copied(compiler, entry, (ink_compiler_copied_t){.object = object, .copy = copy});
  compiler->num_copies++;
  *out_fresh = true;
  return copy;
}

void* ink_compiler_dup(ink_compiler_t* compiler, ink_arena_t* arena, const void* bytes, size_t size) {
  void* copy = ink_compiler_alloc(compiler, arena, size);
  memcpy(copy, bytes, size);
  return copy;
}

typedef char peek_table_len_check_t[INK_PEEK_TABLE_LEN % 64 == 1 ? 1 : -1];

static uint64_t word_at(const uint64_t* words, size_t len, size_t index) {
  return index < len ? words[index] : 0;
}

static uint64_t spread_bits(uint64_t byte) {
  uint64_t bits = byte & 0xFF;
  bits = (bits | (bits << 28)) & UINT64_C(0x0000000F0000000F);
  bits = (bits | (bits << 14)) & UINT64_C(0x0003000300030003);
  bits = (bits | (bits << 7)) & UINT64_C(0x0101010101010101);
  return bits;
}

size_t
ink_peek_table(const uint64_t* first, size_t first_len, const uint64_t* rest, size_t rest_len, uint8_t* out_table) {
  for (size_t i = 0; i < INK_PEEK_TABLE_LEN / 64; i++) {
    uint64_t first_word = word_at(first, first_len, i);
    uint64_t rest_word = word_at(rest, rest_len, i);
    for (size_t j = 0; j < 8; j++) {
      uint64_t ways = spread_bits(first_word >> (j * 8)) | (spread_bits(rest_word >> (j * 8)) << 1);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
      ways = __builtin_bswap64(ways);
#endif
      // One store of the 8 bytes, because gcc keeps the loop of 8 stores of a byte.
      memcpy(out_table + i * 64 + j * 8, &ways, sizeof(ways));
    }
  }
  size_t last = INK_PEEK_TABLE_LEN - 1;
  uint64_t first_last = word_at(first, first_len, last / 64) >> (last % 64);
  uint64_t rest_last = word_at(rest, rest_len, last / 64) >> (last % 64);
  out_table[last] = (uint8_t)((first_last & 1) | ((rest_last & 1) << 1));
  return INK_PEEK_TABLE_LEN;
}
