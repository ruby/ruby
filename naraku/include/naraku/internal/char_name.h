/**
 * @file naraku/internal/char_name.h
 */

#ifndef NARAKU_INTERNAL_CHAR_NAME_H
#define NARAKU_INTERNAL_CHAR_NAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** The zeros that `ink_char_name_key` writes after a key. */
#define INK_CHAR_NAME_KEY_PADDING 8

static inline bool ink_char_name_is_alnum(uint8_t c) {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static inline uint8_t ink_char_name_to_lower(uint8_t c) {
  return (uint8_t)(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
}

/**
 * The key of a name by the loose matching of UAX44-LM2 into `key` of `cap`
 * bytes; false for a name of other characters or a key too long.
 */
bool ink_char_name_key(const uint8_t* name, size_t n, uint8_t* key, size_t cap, size_t* out_len);

/**
 * A table of names: the phrases of the records, of the words of a lexicon, and
 * the keys of the records in a perfect hash whose slots are the records.
 */
typedef struct {
  const uint16_t* displacements;
  const uint16_t* slots;
  const uint32_t* record_blocks;
  const uint8_t* phrases;
  const uint32_t* word_blocks;
  const uint8_t* lexicon;
  uint32_t bucket_count;
  uint32_t slot_count;
  uint32_t one_byte_words;
  /** The record whose medial hyphens are kept, or `INK_CHAR_NAME_NO_RECORD`. */
  uint32_t hyphen_kept_record;
} ink_char_name_table_t;

#define INK_CHAR_NAME_NO_RECORD UINT32_MAX

/** The record of `table` whose key is `key` of the hash `hash` (`ink_name_hash`), or `INK_CHAR_NAME_NO_RECORD`. */
uint32_t ink_char_name_record(const ink_char_name_table_t* table, const uint8_t* key, size_t len, uint64_t hash);

bool ink_char_name_ascii_code(const uint8_t* key, size_t len, uint64_t hash, uint32_t* out_code);

bool ink_char_name_in_ascii(const uint8_t* name, size_t n);

#endif  // NARAKU_INTERNAL_CHAR_NAME_H
