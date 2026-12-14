/**
 * @file naraku/internal/name_hash.h
 *
 * Must agree with `tools/lib/unicode/name_hash.rb`, which builds the tables.
 */

#ifndef NARAKU_INTERNAL_NAME_HASH_H
#define NARAKU_INTERNAL_NAME_HASH_H

#include <stddef.h>
#include <stdint.h>

static inline uint64_t ink_name_hash_mix(uint64_t hash, uint64_t word) {
  hash = (hash ^ word) * UINT64_C(0x9E3779B97F4A7C15);
  return hash ^ (hash >> 32);
}

static inline uint64_t ink_name_hash_fmix64(uint64_t hash) {
  hash ^= hash >> 33;
  hash *= UINT64_C(0xFF51AFD7ED558CCD);
  hash ^= hash >> 33;
  hash *= UINT64_C(0xC4CEB9FE1A85EC53);
  return hash ^ (hash >> 33);
}

static inline uint32_t ink_name_hash_fmix32(uint32_t hash) {
  hash ^= hash >> 16;
  hash *= 0x85EBCA6BU;
  hash ^= hash >> 13;
  hash *= 0xC2B2AE35U;
  return hash ^ (hash >> 16);
}

static inline uint32_t ink_name_hash_reduce(uint32_t value, uint32_t count) {
  return (uint32_t)(((uint64_t)value * count) >> 32);
}

static inline uint64_t ink_name_hash_word(const uint8_t* p) {
  return (uint64_t)p[0] | ((uint64_t)p[1] << 8) | ((uint64_t)p[2] << 16) | ((uint64_t)p[3] << 24) |
         ((uint64_t)p[4] << 32) | ((uint64_t)p[5] << 40) | ((uint64_t)p[6] << 48) | ((uint64_t)p[7] << 56);
}

/** `name` must be followed by 8 bytes of zeros, read for its last word. */
static inline uint64_t ink_name_hash(const uint8_t* name, size_t len) {
  uint64_t hash = 0;
  size_t k = 0;
  for (; k + 8 <= len; k += 8) {
    hash = ink_name_hash_mix(hash, ink_name_hash_word(name + k));
  }
  return ink_name_hash_fmix64(ink_name_hash_mix(hash, ink_name_hash_word(name + k) ^ ((uint64_t)len << 56)));
}

static inline uint32_t
ink_name_hash_slot(uint64_t hash, const uint16_t* displacements, uint32_t bucket_count, uint32_t slot_count) {
  uint16_t displacement = displacements[ink_name_hash_reduce((uint32_t)(hash >> 32), bucket_count)];
  return ink_name_hash_reduce(
    ink_name_hash_fmix32((uint32_t)hash ^ (uint32_t)(displacement * UINT32_C(0x9E3779B9))),
    slot_count
  );
}

#endif  // NARAKU_INTERNAL_NAME_HASH_H
