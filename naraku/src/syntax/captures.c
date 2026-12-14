#include <naraku/syntax.h>
#include <naraku/internal/arena.h>
#include <naraku/internal/syntax.h>

#include <stdint.h>
#include <string.h>

// The table of the captures of a parser and the map from the names to them.

#define CAPTURE_NAMES_MAP_MIN_BUCKETS 16
#define CAPTURE_ENTRIES_MIN_CAP 8
// While the names fit in the first array of the entries, they are found by
// comparing them one by one, without allocating the map.
#define CAPTURE_NAMES_SCAN_MAX CAPTURE_ENTRIES_MIN_CAP

static inline bool checked_add_size(size_t left, size_t right, size_t* out) {
  if (left > SIZE_MAX - right) {
    return false;
  }
  *out = left + right;
  return true;
}

static inline bool checked_mul_size(size_t left, size_t right, size_t* out) {
  if (left != 0 && right > SIZE_MAX / left) {
    return false;
  }
  *out = left * right;
  return true;
}

static inline bool can_mul_size(size_t left, size_t right) {
  return left == 0 || right <= SIZE_MAX / left;
}

static inline bool should_rehash_after_put(const ink_capture_names_map_t* map, bool* out_should_rehash) {
  size_t used_after_put = 0;
  if (!checked_add_size(map->buckets_used, 1, &used_after_put)) {
    return false;
  }

  // ceil(map->buckets_len * 7 / 10), without overflow.
  size_t q = map->buckets_len / 10;
  size_t r = map->buckets_len % 10;

  size_t base = 0;
  if (!checked_mul_size(q, 7, &base)) {
    return false;
  }
  size_t threshold = 0;
  if (!checked_add_size(base, (r * 7 + 9) / 10, &threshold)) {
    return false;
  }

  *out_should_rehash = used_after_put >= threshold;
  return true;
}

static bool pbuf_equal(const ink_pbuf_t* left, const ink_pbuf_t* right) {
  return left->bytes_len == right->bytes_len && memcmp(left->bytes, right->bytes, left->bytes_len) == 0;
}

static uint64_t pbuf_hash(const ink_pbuf_t* pbuf) {
  uint64_t h = 1469598103934665603ULL;
  for (size_t i = 0; i < pbuf->bytes_len; i++) {
    h ^= pbuf->bytes[i];
    h *= 1099511628211ULL;
  }
  return h;
}

static nk_error_t capture_names_map_init(ink_arena_t* arena, ink_capture_names_map_t** out_map) {
  ink_capture_names_map_t* map = NULL;
  nk_error_t err = ink_arena_alloc(arena, sizeof(ink_capture_names_map_t), (void**)&map);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (!can_mul_size(CAPTURE_NAMES_MAP_MIN_BUCKETS, sizeof(ink_capture_names_map_bucket_t))) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  err = ink_arena_calloc(
    arena,
    CAPTURE_NAMES_MAP_MIN_BUCKETS * sizeof(ink_capture_names_map_bucket_t),
    (void**)&map->buckets
  );
  if (err != NK_SUCCESS) {
    return err;
  }
  map->buckets_len = CAPTURE_NAMES_MAP_MIN_BUCKETS;
  map->buckets_used = 0;
  *out_map = map;
  return NK_SUCCESS;
}

static nk_error_t capture_names_map_rehash(ink_arena_t* arena, ink_capture_names_map_t* map, size_t new_len) {
  if (new_len == 0) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }

  ink_capture_names_map_bucket_t* old_buckets = map->buckets;
  size_t old_len = map->buckets_len;
  if (!can_mul_size(new_len, sizeof(ink_capture_names_map_bucket_t))) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  ink_capture_names_map_bucket_t* new_buckets = NULL;
  nk_error_t err = ink_arena_calloc(arena, new_len * sizeof(ink_capture_names_map_bucket_t), (void**)&new_buckets);
  if (err != NK_SUCCESS) {
    return err;
  }

  map->buckets = new_buckets;
  map->buckets_len = new_len;
  map->buckets_used = 0;

  for (size_t i = 0; i < old_len; i++) {
    ink_capture_names_map_bucket_t* old = &old_buckets[i];
    if (!old->in_use) {
      continue;
    }

    uint64_t h = pbuf_hash(&old->name_buf);
    size_t index = (size_t)(h % map->buckets_len);
    while (map->buckets[index].in_use) {
      index = (index + 1) % map->buckets_len;
    }
    map->buckets[index] = *old;
    map->buckets[index].in_use = true;
    map->buckets_used++;
  }

  return NK_SUCCESS;
}

static nk_error_t
capture_names_map_get(const ink_capture_names_map_t* map, const ink_pbuf_t* name_buf, size_t* out_index) {
  if (map == NULL || map->buckets_len == 0) {
    return NK_ERR_UNDEFINED_GROUP;
  }

  uint64_t h = pbuf_hash(name_buf);
  size_t index = (size_t)(h % map->buckets_len);
  for (size_t i = 0; i < map->buckets_len; i++) {
    const ink_capture_names_map_bucket_t* bucket = &map->buckets[index];
    if (!bucket->in_use) {
      return NK_ERR_UNDEFINED_GROUP;
    }

    if (pbuf_equal(&bucket->name_buf, name_buf)) {
      *out_index = bucket->capture_entry_index;
      return NK_SUCCESS;
    }
    index = (index + 1) % map->buckets_len;
  }

  return NK_ERR_UNDEFINED_GROUP;
}

static nk_error_t capture_names_map_put(
  ink_arena_t* arena,
  ink_capture_names_map_t* map,
  const ink_pbuf_t* name_buf,
  size_t capture_entry_index
) {
  bool rehash = false;
  if (!should_rehash_after_put(map, &rehash)) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  if (rehash) {
    size_t new_buckets_len = 0;
    if (!checked_mul_size(map->buckets_len, 2, &new_buckets_len)) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    nk_error_t err = capture_names_map_rehash(arena, map, new_buckets_len);
    if (err != NK_SUCCESS) {
      return err;
    }
  }

  uint64_t h = pbuf_hash(name_buf);
  size_t index = (size_t)(h % map->buckets_len);
  for (size_t i = 0; i < map->buckets_len; i++) {
    ink_capture_names_map_bucket_t* bucket = &map->buckets[index];
    if (!bucket->in_use) {
      bucket->name_buf = *name_buf;
      bucket->capture_entry_index = capture_entry_index;
      bucket->in_use = true;
      map->buckets_used++;
      return NK_SUCCESS;
    }

    if (pbuf_equal(&bucket->name_buf, name_buf)) {
      bucket->capture_entry_index = capture_entry_index;
      return NK_SUCCESS;
    }

    index = (index + 1) % map->buckets_len;
  }
  return NK_ERR_INTERNAL_ERROR;
}

void ink_clear_capture_data(ink_parser_t* parser) {
  // The old data stays in the arena until the parser is freed.
  parser->capture_entries = NULL;
  parser->capture_entries_len = 0;
  parser->capture_entries_cap = 0;
  parser->capture_names_map = NULL;
}

nk_error_t ink_append_capture_num(ink_arena_t* arena, ink_capture_entry_t* entry, uint32_t capture_num) {
  if (entry->capture_nums_len >= entry->capture_nums_cap) {
    size_t new_cap = 0;
    if (entry->capture_nums_cap == 0) {
      new_cap = 4;
    } else {
      if (!checked_mul_size(entry->capture_nums_cap, 2, &new_cap)) {
        return NK_ERR_MEMORY_ALLOCATION_FAILED;
      }
    }
    size_t alloc_size = 0;
    if (!checked_mul_size(new_cap, sizeof(uint32_t), &alloc_size)) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    nk_error_t err =
      ink_arena_grow(arena, (void**)&entry->capture_nums, entry->capture_nums_cap * sizeof(uint32_t), alloc_size);
    if (err != NK_SUCCESS) {
      return err;
    }
    entry->capture_nums_cap = new_cap;
  }
  if (entry->capture_nums_len == SIZE_MAX) {
    return NK_ERR_TOO_MANY_CAPTURE_GROUPS;
  }
  entry->capture_nums[entry->capture_nums_len++] = capture_num;
  return NK_SUCCESS;
}

nk_error_t ink_append_capture_entry(ink_parser_t* parser, size_t* out_index) {
  if (parser->capture_entries_len >= parser->capture_entries_cap) {
    size_t new_cap = 0;
    if (parser->capture_entries_cap == 0) {
      new_cap = CAPTURE_ENTRIES_MIN_CAP;
    } else {
      if (!checked_mul_size(parser->capture_entries_cap, 2, &new_cap)) {
        return NK_ERR_MEMORY_ALLOCATION_FAILED;
      }
    }
    size_t alloc_size = 0;
    if (!checked_mul_size(new_cap, sizeof(ink_capture_entry_t), &alloc_size)) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    nk_error_t err = ink_arena_grow(
      &parser->arena,
      (void**)&parser->capture_entries,
      parser->capture_entries_cap * sizeof(ink_capture_entry_t),
      alloc_size
    );
    if (err != NK_SUCCESS) {
      return err;
    }
    parser->capture_entries_cap = new_cap;
  }
  if (parser->capture_entries_len == SIZE_MAX) {
    return NK_ERR_TOO_MANY_CAPTURE_GROUPS;
  }
  *out_index = parser->capture_entries_len;
  parser->capture_entries[parser->capture_entries_len] = (ink_capture_entry_t){0};
  parser->capture_entries_len++;
  return NK_SUCCESS;
}

static nk_error_t scan_capture_entries(const ink_parser_t* parser, const ink_pbuf_t* name_buf, size_t* out_index) {
  for (size_t i = 0; i < parser->capture_entries_len; i++) {
    if (pbuf_equal(&parser->capture_entries[i].name_buf, name_buf)) {
      *out_index = i;
      return NK_SUCCESS;
    }
  }
  return NK_ERR_UNDEFINED_GROUP;
}

static nk_error_t capture_names_map_build(ink_parser_t* parser) {
  nk_error_t err = capture_names_map_init(&parser->arena, &parser->capture_names_map);
  for (size_t i = 0; err == NK_SUCCESS && i < parser->capture_entries_len; i++) {
    err = capture_names_map_put(&parser->arena, parser->capture_names_map, &parser->capture_entries[i].name_buf, i);
  }
  return err;
}

nk_error_t ink_capture_entry_for_name(ink_parser_t* parser, const ink_pbuf_t* name_buf, size_t* out_index) {
  if (parser->capture_names_map == NULL) {
    if (scan_capture_entries(parser, name_buf, out_index) == NK_SUCCESS) {
      return NK_SUCCESS;
    }
    nk_error_t err = ink_append_capture_entry(parser, out_index);
    if (err != NK_SUCCESS) {
      return err;
    }
    parser->capture_entries[*out_index].name_buf = *name_buf;
    if (parser->capture_entries_len > CAPTURE_NAMES_SCAN_MAX) {
      return capture_names_map_build(parser);
    }
    return NK_SUCCESS;
  }

  if (capture_names_map_get(parser->capture_names_map, name_buf, out_index) == NK_SUCCESS) {
    return NK_SUCCESS;
  }

  nk_error_t err = ink_append_capture_entry(parser, out_index);
  if (err != NK_SUCCESS) {
    return err;
  }
  parser->capture_entries[*out_index].name_buf = *name_buf;
  return capture_names_map_put(&parser->arena, parser->capture_names_map, name_buf, *out_index);
}

nk_error_t ink_find_capture_entry(ink_parser_t* parser, const ink_pbuf_t* name_buf, size_t* out_index) {
  if (parser->capture_names_map == NULL) {
    // The entries without the names of the groups have no names to find.
    if (!parser->has_named_captures) {
      return NK_ERR_UNDEFINED_GROUP;
    }
    return scan_capture_entries(parser, name_buf, out_index);
  }
  return capture_names_map_get(parser->capture_names_map, name_buf, out_index);
}
