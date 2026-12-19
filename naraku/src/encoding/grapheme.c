#include <naraku/internal/charset.h>

#include <stdint.h>
#include <string.h>

#include "generated/grapheme_unicode.h"

// ============================================================================
//
// Grapheme clusters
//
// An automaton made from the rules of UAX #29: a transition from the class of
// a character tells whether the position before it is a boundary and gives
// the state after it. The boundaries inside a code mapped to a sequence are
// dropped.
//
// ============================================================================

typedef enum {
  READ_UNICODE = 0,
  /** CR LF or one character, for the compat mode of the other encodings. */
  READ_CR_LF = 1,
  READ_LIMITED = 2,
  READ_MAPPED = 3,
} read_kind_t;

typedef struct {
  nk_scheme_t scheme;
  read_kind_t kind;
  const ink_charset_t* cs;
} reader_t;

static reader_t reader_of(const nk_encoding_t* enc, nk_charset_mode_t m) {
  reader_t r = {enc->scheme, READ_CR_LF, NULL};
  // The consistent charset of an encoding of Unicode codes may map some codes
  // to other characters.
  if (m == NK_CHARSET_CONSISTENT && enc->consistent_charset->kind == INK_CHARSET_KIND_MAPPED) {
    r.cs = enc->consistent_charset;
    r.kind = READ_MAPPED;
  } else if ((nk_scheme_info(enc->scheme)->flags & NK_SCHEME_FLAG_UNICODE_CODES) != 0) {
    r.kind = READ_UNICODE;
  } else if (m == NK_CHARSET_CONSISTENT) {
    r.cs = enc->consistent_charset;
    r.kind = r.cs->kind == INK_CHARSET_KIND_MAPPED ? READ_MAPPED : READ_LIMITED;
  }
  return r;
}

static inline unsigned unicode_class(uint32_t u) {
  if (u < 0x80) {
    // The table has the same classes.
    if (u >= 0x20 && u != 0x7F) {
      return GRAPHEME_CLASS_OTHER;
    }
    return u == 0x0D ? GRAPHEME_CLASS_CR : u == 0x0A ? GRAPHEME_CLASS_LF : GRAPHEME_CLASS_CONTROL;
  }
  return u <= 0x10FFFF ? grapheme_class(u) : GRAPHEME_CLASS_ISOLATED;
}

// `chars` is the characters of a code mapped to a sequence.
typedef struct {
  size_t len;
  unsigned cls;
  unsigned count;
  const uint32_t* chars;
} unit_t;

NARAKU_INLINE unit_t read_unit(read_kind_t kind, nk_scheme_t s, const ink_charset_t* cs, const uint8_t* p, size_t n) {
  nk_char_t c = nk_scheme_next_inline(s, p, n);
  unit_t u = {c.len, GRAPHEME_CLASS_ISOLATED, 1, NULL};
  if (c.status != NK_CHAR_VALID) {
    return u;
  }
  switch (kind) {
    case READ_UNICODE:
      u.cls = unicode_class(c.code);
      break;
    case READ_CR_LF:
      u.cls = c.code == 0x0D ? GRAPHEME_CLASS_CR : c.code == 0x0A ? GRAPHEME_CLASS_LF : GRAPHEME_CLASS_ISOLATED;
      break;
    case READ_LIMITED:
      if (c.code <= cs->max_code) {
        u.cls = unicode_class(c.code);
      }
      break;
    case READ_MAPPED:
    {
      const uint32_t* chars = ink_charset_mapped_sequence_chars(cs, c.code);
      if (chars != NULL) {
        unsigned count = 1;
        while (count < INK_CHARSET_SEQUENCE_MAX_CHARS && chars[count] != 0) {
          count++;
        }
        u.cls = unicode_class(chars[0]);
        u.count = count;
        u.chars = chars;
        break;
      }
      uint32_t ch = ink_charset_mapped_to_unicode(cs, c.code);
      if (ch != INK_CHARSET_UNMAPPED) {
        u.cls = unicode_class(ch);
      }
      break;
    }
  }
  return u;
}

// Bit 7 is the decision for the position before the unit, and the bits below
// are the state after it.
static inline unsigned unit_transition(const unit_t* u, unsigned state) {
  unsigned t = GRAPHEME_TRANSITIONS[state][u->cls];
  for (unsigned i = 1; i < u->count; i++) {
    t = (t & 0x80) | (GRAPHEME_TRANSITIONS[t & 0x7F][unicode_class(u->chars[i])] & 0x7F);
  }
  return t;
}

static inline unsigned unit_last_class(const unit_t* u) {
  return u->count > 1 ? unicode_class(u->chars[u->count - 1]) : u->cls;
}

NARAKU_INLINE size_t cluster_end_of(
  read_kind_t kind,
  nk_scheme_t s,
  const ink_charset_t* cs,
  unsigned* state,
  const uint8_t* p,
  size_t n,
  size_t pos
) {
  unit_t u = read_unit(kind, s, cs, p + pos, n - pos);
  unsigned st = unit_transition(&u, *state) & 0x7F;
  pos += u.len;
  while (pos < n) {
    u = read_unit(kind, s, cs, p + pos, n - pos);
    unsigned t = unit_transition(&u, st);
    if ((t & 0x80) != 0) {
      break;
    }
    st = t;
    pos += u.len;
  }
  *state = st;
  return pos;
}

static size_t cluster_end(const reader_t* r, unsigned* state, const uint8_t* p, size_t n, size_t pos) {
  switch (r->kind) {
    case READ_UNICODE:
      // The scheme as a constant, for the inline decoder.
      switch (r->scheme) {
        case NK_SCHEME_UTF_8:
          return cluster_end_of(READ_UNICODE, NK_SCHEME_UTF_8, NULL, state, p, n, pos);
        case NK_SCHEME_UTF_16LE:
          return cluster_end_of(READ_UNICODE, NK_SCHEME_UTF_16LE, NULL, state, p, n, pos);
        case NK_SCHEME_UTF_16BE:
          return cluster_end_of(READ_UNICODE, NK_SCHEME_UTF_16BE, NULL, state, p, n, pos);
        default:
          return cluster_end_of(READ_UNICODE, r->scheme, NULL, state, p, n, pos);
      }
    case READ_CR_LF:
      return cluster_end_of(READ_CR_LF, r->scheme, NULL, state, p, n, pos);
    case READ_LIMITED:
      return cluster_end_of(READ_LIMITED, r->scheme, r->cs, state, p, n, pos);
    case READ_MAPPED:
      return cluster_end_of(READ_MAPPED, r->scheme, r->cs, state, p, n, pos);
  }
  return n;
}

// Returns a position at or before `from` where a unit of the scan forward from
// the start of the text begins: in broken bytes, `nk_scheme_char_head` may
// differ from it.
static size_t unit_head_at_or_before(nk_scheme_t s, const uint8_t* p, size_t n, size_t from) {
  switch (s) {
    case NK_SCHEME_CESU_8:
    case NK_SCHEME_EUC_JP:
    case NK_SCHEME_EUC_TW:
    case NK_SCHEME_GB18030:
    case NK_SCHEME_EMACS_MULE:
      while (from > 0 && nk_scheme_can_be_non_first_byte(s, p[from])) {
        from--;
      }
      return from;
    default:
      return nk_scheme_char_head(s, p, n, from);
  }
}

// Whether a unit of the scan forward from the start of the text surely begins
// at `pos`.
static bool unit_begins_at(nk_scheme_t s, const uint8_t* p, size_t n, size_t pos) {
  switch (s) {
    case NK_SCHEME_CESU_8:
    case NK_SCHEME_EUC_JP:
    case NK_SCHEME_EUC_TW:
    case NK_SCHEME_GB18030:
    case NK_SCHEME_EMACS_MULE:
      return pos == 0;
    default:
      return nk_scheme_char_head(s, p, n, pos) == pos;
  }
}

// Returns a boundary at or before `pos` after a character whose class alone
// decides the state after it. The rules that look further back (GB9c, GB11,
// GB12 and GB13) look only over the classes of their runs, which such a
// character cuts. The window doubles, as a run of regional indicators has no
// such boundary.
static size_t
back_to_independent_boundary(const reader_t* r, const uint8_t* p, size_t n, size_t pos, unsigned* out_state) {
  size_t window = 64;
  for (;;) {
    size_t from = pos > window ? pos - window : 0;
    size_t q = from == 0 ? 0 : unit_head_at_or_before(r->scheme, p, n, from);
    size_t found = SIZE_MAX;
    unsigned found_state = 0;
    if (q == 0) {
      found = 0;
    }
    // 0xFF when the unit before `q` has no state of its own.
    unsigned before = 0xFF;
    while (q <= pos && q < n) {
      unit_t u = read_unit(r->kind, r->scheme, r->cs, p + q, n - q);
      if (before != 0xFF && (GRAPHEME_TRANSITIONS[before][u.cls] & 0x80) != 0) {
        found = q;
        found_state = before;
      }
      before = GRAPHEME_SYNC_STATES[unit_last_class(&u)];
      q += u.len;
    }
    if (found != SIZE_MAX) {
      *out_state = found_state;
      return found;
    }
    window *= 2;
  }
}

size_t nk_encoding_grapheme_next(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_grapheme_state_t* state,
  const uint8_t* p,
  size_t n
) {
  if (n == 0) {
    return 0;
  }
  // The same function as nk_encoding_grapheme_next_inline, so that the two
  // agree.
  size_t simple = nk_encoding_grapheme_next_simple(enc, m, state, p, n);
  if (simple != 0) {
    return simple;
  }
  reader_t r = reader_of(enc, m);
  unsigned st = state != NULL && state->value < GRAPHEME_STATE_COUNT ? state->value : 0;
  size_t len = cluster_end(&r, &st, p, n, 0);
  if (state != NULL) {
    state->value = st;
  }
  return len;
}

size_t nk_encoding_grapheme_count(const nk_encoding_t* enc, nk_charset_mode_t m, const uint8_t* p, size_t n) {
  reader_t r = reader_of(enc, m);
  if (r.kind == READ_CR_LF) {
    // The units less the pairs CR LF. These schemes are all ASCII-compatible.
    size_t count = nk_scheme_count(r.scheme, p, n);
    const uint8_t* end = p + n;
    for (const uint8_t* q = p; q < end && (q = memchr(q, 0x0D, (size_t)(end - q))) != NULL;) {
      q++;
      if (q < end && *q == 0x0A) {
        count--;
      }
    }
    return count;
  }
  size_t count = 0;
  unsigned st = 0;
  for (size_t i = 0; i < n; count++) {
    i = cluster_end(&r, &st, p, n, i);
  }
  return count;
}

void nk_grapheme_cache_init(nk_grapheme_cache_t* cache, uint64_t* bits, size_t bits_cap) {
  cache->bits = bits;
  cache->bits_cap = bits != NULL ? bits_cap : 0;
  cache->origin = SIZE_MAX;
  cache->scanned_to = 0;
  cache->state.value = 0;
}

static inline size_t cache_limit(const nk_grapheme_cache_t* cache) {
  return cache->bits_cap * 64;
}

// The storage is cleared as the scan reaches it.
static void cache_record(nk_grapheme_cache_t* cache, size_t b) {
  size_t limit = cache_limit(cache);
  size_t from = cache->scanned_to - cache->origin;
  if (from >= limit) {
    return;
  }
  size_t i = b - cache->origin;
  size_t end_word = i < limit ? i / 64 + 1 : cache->bits_cap;
  for (size_t w = from / 64 + 1; w < end_word; w++) {
    cache->bits[w] = 0;
  }
  if (i < limit) {
    cache->bits[i / 64] |= (uint64_t)1 << (i % 64);
  }
}

// The cache goes back only once, at the first question.
static void cache_start(nk_grapheme_cache_t* cache, const reader_t* r, const uint8_t* p, size_t n, size_t pos) {
  if (cache->origin != SIZE_MAX) {
    return;
  }
  unsigned st;
  cache->origin = back_to_independent_boundary(r, p, n, pos, &st);
  cache->scanned_to = cache->origin;
  cache->state.value = st;
  if (cache->bits_cap > 0) {
    cache->bits[0] = 1;
  }
}

// Returns the boundary before `scanned_to` found by this call, or SIZE_MAX if
// the scan did not move.
static size_t cache_scan(nk_grapheme_cache_t* cache, const reader_t* r, const uint8_t* p, size_t n, size_t target) {
  size_t previous = SIZE_MAX;
  unsigned st = cache->state.value;
  while (cache->scanned_to < target && cache->scanned_to < n) {
    size_t b = cluster_end(r, &st, p, n, cache->scanned_to);
    cache_record(cache, b);
    previous = cache->scanned_to;
    cache->scanned_to = b;
  }
  cache->state.value = st;
  return previous;
}

static inline bool cache_covers(const nk_grapheme_cache_t* cache, size_t pos) {
  return cache->origin != SIZE_MAX && pos >= cache->origin && pos <= cache->scanned_to &&
         pos - cache->origin < cache_limit(cache);
}

static inline bool cache_bit(const nk_grapheme_cache_t* cache, size_t pos) {
  size_t i = pos - cache->origin;
  return (cache->bits[i / 64] >> (i % 64) & 1) != 0;
}

bool nk_encoding_grapheme_is_boundary(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  const uint8_t* p,
  size_t n,
  size_t pos,
  nk_grapheme_cache_t* cache
) {
  if (pos == 0 || pos >= n) {
    return true;
  }
  reader_t r = reader_of(enc, m);
  if (cache != NULL) {
    cache_start(cache, &r, p, n, pos);
    if (pos >= cache->origin) {
      cache_scan(cache, &r, p, n, pos);
      if (pos == cache->scanned_to) {
        return true;
      }
      if (cache_covers(cache, pos)) {
        return cache_bit(cache, pos);
      }
    }
  }
  unsigned st;
  size_t q = back_to_independent_boundary(&r, p, n, pos, &st);
  while (q < pos) {
    q = cluster_end(&r, &st, p, n, q);
  }
  return q == pos;
}

size_t nk_encoding_grapheme_next_boundary(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  const uint8_t* p,
  size_t n,
  size_t pos,
  nk_grapheme_cache_t* cache
) {
  if (pos >= n) {
    return n;
  }
  reader_t r = reader_of(enc, m);
  if (unit_begins_at(r.scheme, p, n, pos)) {
    size_t simple = nk_encoding_grapheme_next_simple(enc, m, NULL, p + pos, n - pos);
    if (simple != 0) {
      return pos + simple;
    }
    unit_t u = read_unit(r.kind, r.scheme, r.cs, p + pos, n - pos);
    if (GRAPHEME_SYNC_STATES[unit_last_class(&u)] != 0xFF) {
      unsigned st = 0;
      return cluster_end(&r, &st, p, n, pos);
    }
  }
  if (cache != NULL) {
    cache_start(cache, &r, p, n, pos);
    if (pos >= cache->origin) {
      if (cache_scan(cache, &r, p, n, pos + 1) != SIZE_MAX) {
        return cache->scanned_to;
      }
      for (size_t q = pos + 1; cache_covers(cache, q); q++) {
        if (q == cache->scanned_to || cache_bit(cache, q)) {
          return q;
        }
      }
    }
  }
  unsigned st;
  size_t q = back_to_independent_boundary(&r, p, n, pos, &st);
  while (q <= pos) {
    q = cluster_end(&r, &st, p, n, q);
  }
  return q;
}

size_t nk_encoding_grapheme_prev_boundary(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  const uint8_t* p,
  size_t n,
  size_t pos,
  nk_grapheme_cache_t* cache
) {
  if (pos == 0) {
    return 0;
  }
  if (pos > n) {
    pos = n;
  }
  reader_t r = reader_of(enc, m);
  if (cache != NULL) {
    cache_start(cache, &r, p, n, pos - 1);
    if (pos > cache->origin) {
      size_t previous = cache_scan(cache, &r, p, n, pos);
      if (previous != SIZE_MAX) {
        return previous;
      }
      for (size_t q = pos - 1; cache_covers(cache, q); q--) {
        if (cache_bit(cache, q)) {
          return q;
        }
      }
    }
  }
  unsigned st;
  size_t q = back_to_independent_boundary(&r, p, n, pos - 1, &st);
  for (;;) {
    size_t next = cluster_end(&r, &st, p, n, q);
    if (next >= pos) {
      return q;
    }
    q = next;
  }
}
