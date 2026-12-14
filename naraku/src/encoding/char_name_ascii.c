#include <naraku/internal/char_name.h>
#include <naraku/internal/name_hash.h>

#include <string.h>

#include "generated/char_names_ascii.h"

// UAX44-LM2: "ignore case, whitespace, underscore ('_'), and all medial
// hyphens except the hyphen in U+1180 HANGUL JUNGSEONG O-E".
bool ink_char_name_key(const uint8_t* name, size_t n, uint8_t* key, size_t cap, size_t* out_len) {
  size_t max_len = cap - INK_CHAR_NAME_KEY_PADDING;
  size_t len = 0;
  bool hyphen_at_kept = false;
  for (size_t i = 0; i < n; i++) {
    uint8_t c = name[i];
    if (c == ' ' || c == '_' || (c >= '\t' && c <= '\r')) {
      continue;
    }
    if (c == '-' && i > 0 && i + 1 < n && ink_char_name_is_alnum(name[i - 1]) && ink_char_name_is_alnum(name[i + 1])) {
      hyphen_at_kept = hyphen_at_kept || len == CHAR_NAME_HYPHEN_KEPT_AT;
      continue;
    }
    if (!ink_char_name_is_alnum(c) && c != '-') {
      return false;
    }
    if (len == max_len) {
      return false;
    }
    key[len++] = ink_char_name_to_lower(c);
  }
  static const char hyphen_kept_loose_key[] = CHAR_NAME_HYPHEN_KEPT_LOOSE_KEY;
  if (hyphen_at_kept && len == sizeof(hyphen_kept_loose_key) - 1 && memcmp(key, hyphen_kept_loose_key, len) == 0) {
    memmove(key + CHAR_NAME_HYPHEN_KEPT_AT + 1, key + CHAR_NAME_HYPHEN_KEPT_AT, len - CHAR_NAME_HYPHEN_KEPT_AT);
    key[CHAR_NAME_HYPHEN_KEPT_AT] = '-';
    len++;
  }
  memset(key + len, 0, INK_CHAR_NAME_KEY_PADDING);
  *out_len = len;
  return true;
}

// The number of the bytes of the phrase, then the numbers of its words.
static const uint8_t* record_phrase(const ink_char_name_table_t* table, uint32_t record) {
  const uint8_t* phrase = table->phrases + table->record_blocks[record / CHAR_NAME_RECORD_BLOCK];
  for (uint32_t i = record % CHAR_NAME_RECORD_BLOCK; i > 0; i--) {
    phrase += 1 + phrase[0];
  }
  return phrase;
}

// The last byte of a word has the high bit.
static const uint8_t* lexicon_word(const ink_char_name_table_t* table, uint32_t id) {
  const uint8_t* word = table->lexicon + table->word_blocks[id / CHAR_NAME_WORD_BLOCK];
  for (uint32_t i = id % CHAR_NAME_WORD_BLOCK; i > 0; i--) {
    while ((*word++ & 0x80) == 0) {}
  }
  return word;
}

// The words are separated by one space in the name, so a hyphen at an end of
// a word is not medial.
static bool record_has_key(const ink_char_name_table_t* table, uint32_t record, const uint8_t* key, size_t len) {
  const uint8_t* phrase = record_phrase(table, record);
  const uint8_t* end = phrase + 1 + phrase[0];
  bool keep_hyphens = record == table->hyphen_kept_record;
  uint32_t one_byte_words = table->one_byte_words;
  size_t k = 0;
  for (const uint8_t* p = phrase + 1; p < end;) {
    uint32_t id = *p++;
    if (id >= one_byte_words) {
      id = one_byte_words + (((id - one_byte_words) << 8) | *p++);
    }
    const uint8_t* word = lexicon_word(table, id);
    uint8_t previous = 0;
    for (bool last = false; !last; word++) {
      uint8_t c = *word & 0x7F;
      last = (*word & 0x80) != 0;
      bool medial = c == '-' && !last && ink_char_name_is_alnum(previous) && ink_char_name_is_alnum(word[1] & 0x7F);
      previous = c;
      if (medial && !keep_hyphens) {
        continue;
      }
      if (k == len || key[k] != ink_char_name_to_lower(c)) {
        return false;
      }
      k++;
    }
  }
  return k == len;
}

uint32_t ink_char_name_record(const ink_char_name_table_t* table, const uint8_t* key, size_t len, uint64_t hash) {
  uint32_t slot = ink_name_hash_slot(hash, table->displacements, table->bucket_count, table->slot_count);
  uint32_t record = table->slots[slot];
  if (record == CHAR_NAME_EMPTY_SLOT || !record_has_key(table, record, key, len)) {
    return INK_CHAR_NAME_NO_RECORD;
  }
  return record;
}

static const ink_char_name_table_t ASCII_TABLE = {
  .displacements = CHAR_NAME_ASCII_DISPLACEMENTS,
  .slots = CHAR_NAME_ASCII_SLOTS,
  .record_blocks = CHAR_NAME_ASCII_RECORD_BLOCKS,
  .phrases = CHAR_NAME_ASCII_PHRASES,
  .word_blocks = CHAR_NAME_ASCII_WORD_BLOCKS,
  .lexicon = CHAR_NAME_ASCII_LEXICON,
  .bucket_count = CHAR_NAME_ASCII_BUCKET_COUNT,
  .slot_count = CHAR_NAME_ASCII_SLOT_COUNT,
  .one_byte_words = CHAR_NAME_ASCII_ONE_BYTE_WORDS,
  .hyphen_kept_record = INK_CHAR_NAME_NO_RECORD,
};

bool ink_char_name_ascii_code(const uint8_t* key, size_t len, uint64_t hash, uint32_t* out_code) {
  uint32_t record = ink_char_name_record(&ASCII_TABLE, key, len, hash);
  if (record == INK_CHAR_NAME_NO_RECORD) {
    return false;
  }
  *out_code = CHAR_NAME_ASCII_CODES[record];
  return true;
}

bool ink_char_name_in_ascii(const uint8_t* name, size_t n) {
  uint8_t key[CHAR_NAME_ASCII_MAX_BYTES + INK_CHAR_NAME_KEY_PADDING];
  size_t len;
  uint32_t code;
  return ink_char_name_key(name, n, key, sizeof(key), &len) &&
         ink_char_name_ascii_code(key, len, ink_name_hash(key, len), &code);
}
