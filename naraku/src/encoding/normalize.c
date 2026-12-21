#include <naraku/internal/charset.h>

#include <stdint.h>
#include <string.h>

#include "generated/normalization_unicode.h"

// ============================================================================
//
// Unicode normalization
//
// The text is cut into pieces at the boundaries of the normalization; a run
// that the quick check passes is copied as it is. A piece too long for the
// buffer on the stack is normalized as a stream, so that nothing is allocated.
// A piece of a non-Unicode encoding whose result has a character without a
// code stays as it is.
//
// ============================================================================

#define HANGUL_S_BASE 0xAC00
#define HANGUL_L_BASE 0x1100
#define HANGUL_V_BASE 0x1161
#define HANGUL_T_BASE 0x11A7
#define HANGUL_L_COUNT 19
#define HANGUL_V_COUNT 21
#define HANGUL_T_COUNT 28
#define HANGUL_N_COUNT (HANGUL_V_COUNT * HANGUL_T_COUNT)
#define HANGUL_S_COUNT (HANGUL_L_COUNT * HANGUL_N_COUNT)

#define UNMAPPED INK_CHARSET_UNMAPPED

static inline uint16_t info_of(uint32_t u) {
  return u < 0x110000 ? normalization_info(u) : 0;
}

// ----------------------------------------------------------------------------
// The forms
// ----------------------------------------------------------------------------

typedef struct {
  uint16_t not_yes;
  uint16_t maybe;
  /** The code points below it are starters with the quick check Yes. */
  uint32_t stable_below;
  bool compat;
  bool compose;
} form_t;

static const form_t FORMS[] = {
  [NK_NORMALIZATION_NFC] =
    {NORMALIZATION_NFC_NO | NORMALIZATION_NFC_MAYBE,
     NORMALIZATION_NFC_MAYBE,
     NORMALIZATION_NFC_STABLE_BELOW,
     false,
     true},
  [NK_NORMALIZATION_NFD] = {NORMALIZATION_NFD_NO, 0, NORMALIZATION_NFD_STABLE_BELOW, false, false},
  [NK_NORMALIZATION_NFKC] =
    {NORMALIZATION_NFKC_NO | NORMALIZATION_NFKC_MAYBE,
     NORMALIZATION_NFKC_MAYBE,
     NORMALIZATION_NFKC_STABLE_BELOW,
     true,
     true},
  [NK_NORMALIZATION_NFKD] = {NORMALIZATION_NFKD_NO, 0, NORMALIZATION_NFKD_STABLE_BELOW, true, false},
};

static bool form_valid(nk_normalization_form_t form) {
  switch (form) {
    case NK_NORMALIZATION_NFC:
    case NK_NORMALIZATION_NFD:
    case NK_NORMALIZATION_NFKC:
    case NK_NORMALIZATION_NFKD:
      return true;
  }
  return false;
}

// ----------------------------------------------------------------------------
// Decomposition
// ----------------------------------------------------------------------------

static inline uint32_t record_code(const uint16_t** p) {
  uint32_t unit = *(*p)++;
  if (unit >= 0xD800 && unit < 0xDC00) {
    return 0x10000 + ((unit - 0xD800) << 10) + (*(*p)++ - 0xDC00);
  }
  return unit;
}

static uint32_t first_decomposed(uint32_t u, bool compat) {
  if (u - HANGUL_S_BASE < HANGUL_S_COUNT) {
    return HANGUL_L_BASE + (u - HANGUL_S_BASE) / HANGUL_N_COUNT;
  }
  uint16_t r = u < 0x110000 ? normalization_record(u) : 0;
  if (r == 0) {
    return u;
  }
  unsigned canonical_len = NORMALIZATION_DATA[r] & 7;
  unsigned compat_len = (NORMALIZATION_DATA[r] >> 3) & 31;
  const uint16_t* p = &NORMALIZATION_DATA[r + 2];
  if (compat && compat_len != 0) {
    for (unsigned i = 0; i < canonical_len; i++) {
      record_code(&p);
    }
  } else if (canonical_len == 0) {
    return u;
  }
  return record_code(&p);
}

// `out` has NORMALIZATION_MAX_COMPAT_LEN code points.
static unsigned decompose(uint32_t u, bool compat, uint32_t* out) {
  if (u - HANGUL_S_BASE < HANGUL_S_COUNT) {
    uint32_t index = u - HANGUL_S_BASE;
    uint32_t t = index % HANGUL_T_COUNT;
    out[0] = HANGUL_L_BASE + index / HANGUL_N_COUNT;
    out[1] = HANGUL_V_BASE + (index % HANGUL_N_COUNT) / HANGUL_T_COUNT;
    out[2] = HANGUL_T_BASE + t;
    return t == 0 ? 2 : 3;
  }
  uint16_t r = u < 0x110000 ? normalization_record(u) : 0;
  if (r != 0) {
    unsigned canonical_len = NORMALIZATION_DATA[r] & 7;
    unsigned compat_len = (NORMALIZATION_DATA[r] >> 3) & 31;
    const uint16_t* p = &NORMALIZATION_DATA[r + 2];
    unsigned count = canonical_len;
    if (compat && compat_len != 0) {
      for (unsigned i = 0; i < canonical_len; i++) {
        record_code(&p);
      }
      count = compat_len;
    }
    if (count != 0) {
      for (unsigned i = 0; i < count; i++) {
        out[i] = record_code(&p);
      }
      return count;
    }
  }
  out[0] = u;
  return 1;
}

static uint32_t compose_pair(uint32_t first, uint32_t second) {
  if (first - HANGUL_L_BASE < HANGUL_L_COUNT && second - HANGUL_V_BASE < HANGUL_V_COUNT) {
    return HANGUL_S_BASE + ((first - HANGUL_L_BASE) * HANGUL_V_COUNT + (second - HANGUL_V_BASE)) * HANGUL_T_COUNT;
  }
  if (
    first - HANGUL_S_BASE < HANGUL_S_COUNT && (first - HANGUL_S_BASE) % HANGUL_T_COUNT == 0 &&
    second - (HANGUL_T_BASE + 1) < HANGUL_T_COUNT - 1
  ) {
    return first + (second - HANGUL_T_BASE);
  }
  uint16_t r = first < 0x110000 ? normalization_record(first) : 0;
  if (r == 0) {
    return 0;
  }
  size_t lo = NORMALIZATION_DATA[r + 1];
  size_t hi = lo + (NORMALIZATION_DATA[r] >> 8);
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    uint32_t s = NORMALIZATION_COMPOSITIONS[2 * mid];
    if (s < second) {
      lo = mid + 1;
    } else if (s > second) {
      hi = mid;
    } else {
      return NORMALIZATION_COMPOSITIONS[2 * mid + 1];
    }
  }
  return 0;
}

// Whether `u` composes with the starter: not blocked from it, and a primary
// composite of them.
static inline bool
compose_step(uint32_t* starter, bool* between, unsigned* last_ccc, uint32_t u, unsigned ccc, uint16_t maybe) {
  if ((!*between || (*last_ccc != 0 && *last_ccc < ccc)) && (info_of(u) & maybe) != 0) {
    uint32_t composite = compose_pair(*starter, u);
    if (composite != 0) {
      // A primary composite is a starter.
      *starter = composite;
      return true;
    }
  }
  *between = true;
  *last_ccc = ccc;
  return false;
}

static bool boundary_before(const form_t* form, uint32_t u) {
  uint16_t info = info_of(u);
  if ((info & NORMALIZATION_CCC_MASK) != 0 || (info & form->maybe) != 0) {
    return false;
  }
  if ((info & form->not_yes) == 0) {
    return true;
  }
  uint16_t first = info_of(first_decomposed(u, form->compat));
  return (first & NORMALIZATION_CCC_MASK) == 0 && (first & form->maybe) == 0;
}

// ----------------------------------------------------------------------------
// The reading of the text
// ----------------------------------------------------------------------------

typedef enum {
  READ_UNICODE = 0,
  READ_MAPPED = 1,
} read_kind_t;

typedef struct {
  read_kind_t kind;
  const ink_charset_t* cs;
  const form_t* form;
  bool ascii_fast;
  /** The scan stops at the first piece that changes, with `read` at its start. */
  bool check_only;
  /** For the tests. */
  bool without_quick_check;
  /** For the tests. */
  bool stream_pieces;
} params_t;

typedef struct {
  uint32_t u;
  const uint32_t* sequence;
} chars_t;

static inline chars_t chars_of(const params_t* params, uint32_t code) {
  chars_t chars = {code, NULL};
  if (params->kind == READ_MAPPED) {
    const ink_charset_t* cs = params->cs;
    if (cs->sequence_count > 0 && code >= cs->sequence_codes[0] && code <= cs->sequence_codes[cs->sequence_count - 1]) {
      chars.sequence = ink_charset_mapped_sequence_chars(cs, code);
      if (chars.sequence != NULL) {
        chars.u = chars.sequence[0];
        return chars;
      }
    }
    chars.u = ink_charset_mapped_to_unicode(cs, code);
  }
  return chars;
}

static inline unsigned sequence_count(const uint32_t* sequence) {
  unsigned count = 1;
  while (count < INK_CHARSET_SEQUENCE_MAX_CHARS && sequence[count] != 0) {
    count++;
  }
  return count;
}

#define MAX_CODE_DECOMPOSITION (INK_CHARSET_SEQUENCE_MAX_CHARS * NORMALIZATION_MAX_COMPAT_LEN)

static unsigned code_decomposition(const form_t* form, chars_t chars, uint32_t* out) {
  if (chars.sequence == NULL) {
    return decompose(chars.u, form->compat, out);
  }
  unsigned count = sequence_count(chars.sequence);
  unsigned len = 0;
  for (unsigned i = 0; i < count; i++) {
    len += decompose(chars.sequence[i], form->compat, out + len);
  }
  return len;
}

#define SCAN_MAY_CHANGE 0x100

static inline unsigned scan_class(const params_t* params, uint32_t code) {
  if (params->without_quick_check) {
    return SCAN_MAY_CHANGE;
  }
  uint32_t u = code;
  if (params->kind == READ_MAPPED) {
    chars_t chars = chars_of(params, code);
    if (chars.sequence != NULL) {
      return SCAN_MAY_CHANGE;
    }
    if (chars.u == UNMAPPED) {
      return 0;
    }
    u = chars.u;
  }
  if (u < params->form->stable_below) {
    return 0;
  }
  uint16_t info = info_of(u);
  return (info & params->form->not_yes) != 0 ? SCAN_MAY_CHANGE : (info & NORMALIZATION_CCC_MASK);
}

// ----------------------------------------------------------------------------
// Encoding the result
// ----------------------------------------------------------------------------

// `u` is not a surrogate. Returns 0 if the scheme cannot encode it.
NARAKU_INLINE size_t encode_unicode(nk_scheme_t scheme, uint32_t u, uint8_t* buf) {
  switch (scheme) {
    case NK_SCHEME_UTF_8:
      if (u < 0x80) {
        buf[0] = (uint8_t)u;
        return 1;
      }
      if (u < 0x800) {
        buf[0] = (uint8_t)(0xC0 | (u >> 6));
        buf[1] = (uint8_t)(0x80 | (u & 0x3F));
        return 2;
      }
      if (u < 0x10000) {
        buf[0] = (uint8_t)(0xE0 | (u >> 12));
        buf[1] = (uint8_t)(0x80 | ((u >> 6) & 0x3F));
        buf[2] = (uint8_t)(0x80 | (u & 0x3F));
        return 3;
      }
      buf[0] = (uint8_t)(0xF0 | (u >> 18));
      buf[1] = (uint8_t)(0x80 | ((u >> 12) & 0x3F));
      buf[2] = (uint8_t)(0x80 | ((u >> 6) & 0x3F));
      buf[3] = (uint8_t)(0x80 | (u & 0x3F));
      return 4;
    case NK_SCHEME_UTF_16LE:
    case NK_SCHEME_UTF_16BE:
    {
      bool be = scheme == NK_SCHEME_UTF_16BE;
      uint32_t units[2] = {u, 0};
      size_t count = 1;
      if (u >= 0x10000) {
        units[0] = 0xD800 + ((u - 0x10000) >> 10);
        units[1] = 0xDC00 + ((u - 0x10000) & 0x3FF);
        count = 2;
      }
      for (size_t i = 0; i < count; i++) {
        buf[2 * i + (be ? 1 : 0)] = (uint8_t)units[i];
        buf[2 * i + (be ? 0 : 1)] = (uint8_t)(units[i] >> 8);
      }
      return 2 * count;
    }
    case NK_SCHEME_UTF_32LE:
    case NK_SCHEME_UTF_32BE:
      for (size_t i = 0; i < 4; i++) {
        buf[scheme == NK_SCHEME_UTF_32BE ? 3 - i : i] = (uint8_t)(u >> (8 * i));
      }
      return 4;
    default:
    {
      nk_encode_t e = nk_scheme_encode(scheme, u, buf, NK_SCHEME_MAX_CHAR_LEN);
      return e.status == NK_ENCODE_OK ? e.written : 0;
    }
  }
}

// `source` itself when it is the character, else the code of the character in
// the area of `source`.
static uint32_t mapped_code(const ink_charset_t* cs, uint32_t u, uint32_t source) {
  if (ink_charset_mapped_to_unicode(cs, source) == u) {
    return source;
  }
  return ink_charset_mapped_from_unicode_near(cs, u, source);
}

typedef struct {
  const uint8_t* piece;
  size_t piece_len;
  uint8_t* out;
  size_t room;
  size_t len;
  bool same;
} sink_t;

static inline void sink_put(sink_t* sink, const uint8_t* bytes, size_t k) {
  sink->same = sink->same && sink->len + k <= sink->piece_len && memcmp(bytes, sink->piece + sink->len, k) == 0;
  if (sink->out != NULL && sink->len + k <= sink->room) {
    memcpy(sink->out + sink->len, bytes, k);
  }
  sink->len += k;
}

// ----------------------------------------------------------------------------
// A piece in a buffer on the stack
// ----------------------------------------------------------------------------

typedef struct {
  /** The combining class is in bits 24..31. */
  uint32_t code;
  /** The code of the mapped charset that the code point comes from. */
  uint32_t source;
} item_t;

#define ITEM_CODE(item) ((item).code & 0x1FFFFF)
#define ITEM_CCC(item) ((item).code >> 24)

#define STACK_ITEMS 64

typedef struct {
  item_t items[STACK_ITEMS];
  item_t scratch[STACK_ITEMS];
  size_t len;
} work_t;

static void sort_run(item_t* run, size_t len, item_t* scratch) {
  if (len <= 16) {
    for (size_t i = 1; i < len; i++) {
      item_t item = run[i];
      size_t j = i;
      while (j > 0 && ITEM_CCC(run[j - 1]) > ITEM_CCC(item)) {
        run[j] = run[j - 1];
        j--;
      }
      run[j] = item;
    }
    return;
  }
  size_t starts[256] = {0};
  for (size_t i = 0; i < len; i++) {
    starts[ITEM_CCC(run[i])]++;
  }
  size_t sum = 0;
  for (size_t c = 0; c < 256; c++) {
    size_t count = starts[c];
    starts[c] = sum;
    sum += count;
  }
  for (size_t i = 0; i < len; i++) {
    scratch[starts[ITEM_CCC(run[i])]++] = run[i];
  }
  memcpy(run, scratch, len * sizeof(item_t));
}

static void reorder(work_t* w) {
  size_t i = 0;
  while (i < w->len) {
    if (ITEM_CCC(w->items[i]) == 0) {
      i++;
      continue;
    }
    size_t start = i;
    bool sorted = true;
    for (i++; i < w->len && ITEM_CCC(w->items[i]) != 0; i++) {
      sorted = sorted && ITEM_CCC(w->items[i - 1]) <= ITEM_CCC(w->items[i]);
    }
    if (!sorted) {
      sort_run(w->items + start, i - start, w->scratch);
    }
  }
}

static void compose(work_t* w, uint16_t maybe) {
  size_t out = 0;
  size_t starter = SIZE_MAX;
  uint32_t value = 0;
  bool between = false;
  unsigned last_ccc = 0;
  for (size_t i = 0; i < w->len; i++) {
    item_t item = w->items[i];
    unsigned ccc = ITEM_CCC(item);
    if (starter != SIZE_MAX && compose_step(&value, &between, &last_ccc, ITEM_CODE(item), ccc, maybe)) {
      w->items[starter].code = value;
      continue;
    }
    if (ccc == 0) {
      starter = out;
      value = ITEM_CODE(item);
      between = false;
    }
    w->items[out++] = item;
  }
  w->len = out;
}

// Returns SIZE_MAX if a character has no code.
NARAKU_INLINE size_t encode_items(nk_scheme_t scheme, const params_t* params, const work_t* w, uint8_t* bytes) {
  size_t len = 0;
  if (params->kind != READ_MAPPED) {
    for (size_t i = 0; i < w->len; i++) {
      size_t k = encode_unicode(scheme, ITEM_CODE(w->items[i]), bytes + len);
      if (k == 0) {
        return SIZE_MAX;
      }
      len += k;
    }
    return len;
  }
  for (size_t i = 0; i < w->len;) {
    uint32_t u = ITEM_CODE(w->items[i]);
    uint32_t source = w->items[i].source;
    size_t step = 1;
    uint32_t code;
    const uint32_t* sequence = ink_charset_mapped_sequence_chars(params->cs, source);
    if (sequence != NULL) {
      unsigned count = sequence_count(sequence);
      bool same = i + count <= w->len;
      for (unsigned k = 0; k < count && same; k++) {
        same = ITEM_CODE(w->items[i + k]) == sequence[k] && w->items[i + k].source == source;
      }
      code = same ? source : ink_charset_mapped_from_unicode_near(params->cs, u, source);
      step = same ? count : 1;
    } else {
      code = mapped_code(params->cs, u, source);
    }
    nk_encode_t e = {.status = NK_ENCODE_INVALID_CODE, .written = 0};
    if (code != UNMAPPED) {
      e = nk_scheme_encode(scheme, code, bytes + len, NK_SCHEME_MAX_CHAR_LEN);
    }
    if (e.status != NK_ENCODE_OK) {
      return SIZE_MAX;
    }
    len += e.written;
    i += step;
  }
  return len;
}

// ----------------------------------------------------------------------------
// A long piece as a stream
//
// The result of a piece is read again from the text as often as needed, with
// a state of a few positions. The time is the length of the piece times the
// number of the classes of a run.
// ----------------------------------------------------------------------------

typedef struct {
  nk_scheme_t scheme;
  const params_t* params;
  const uint8_t* src;
  size_t end;
} stream_t;

typedef struct {
  uint32_t u;
  unsigned ccc;
  uint32_t source;
} element_t;

typedef struct {
  size_t pos;
  unsigned index;
} dpos_t;

static bool dpos_equal(dpos_t a, dpos_t b) {
  return a.pos == b.pos && a.index == b.index;
}

static bool decomposed_next(const stream_t* s, dpos_t* d, element_t* e) {
  if (d->pos >= s->end) {
    return false;
  }
  nk_char_t c = nk_scheme_next(s->scheme, s->src + d->pos, s->end - d->pos);
  uint32_t codes[MAX_CODE_DECOMPOSITION];
  unsigned count = code_decomposition(s->params->form, chars_of(s->params, c.code), codes);
  e->u = codes[d->index];
  e->ccc = info_of(e->u) & NORMALIZATION_CCC_MASK;
  e->source = c.code;
  if (++d->index == count) {
    d->pos += c.len;
    d->index = 0;
  }
  return true;
}

typedef struct {
  dpos_t next;
  bool in_run;
  /** The run of non-starters is given by its classes in increasing order. */
  dpos_t run_start;
  dpos_t run_end;
  dpos_t scan;
  unsigned ccc;
} order_t;

static bool ordered_next(const stream_t* s, order_t* o, element_t* e) {
  for (;;) {
    if (!o->in_run) {
      dpos_t at = o->next;
      if (!decomposed_next(s, &o->next, e)) {
        return false;
      }
      if (e->ccc == 0) {
        return true;
      }
      unsigned lowest = e->ccc;
      dpos_t p = o->next;
      for (;;) {
        dpos_t before = p;
        element_t x;
        if (!decomposed_next(s, &p, &x) || x.ccc == 0) {
          o->run_end = before;
          break;
        }
        lowest = x.ccc < lowest ? x.ccc : lowest;
      }
      o->in_run = true;
      o->run_start = at;
      o->scan = at;
      o->ccc = lowest;
    }
    while (!dpos_equal(o->scan, o->run_end)) {
      decomposed_next(s, &o->scan, e);
      if (e->ccc == o->ccc) {
        return true;
      }
    }
    unsigned next = 256;
    element_t x;
    for (dpos_t p = o->run_start; !dpos_equal(p, o->run_end) && decomposed_next(s, &p, &x);) {
      if (x.ccc > o->ccc && x.ccc < next) {
        next = x.ccc;
      }
    }
    if (next == 256) {
      o->in_run = false;
      o->next = o->run_end;
      continue;
    }
    o->ccc = next;
    o->scan = o->run_start;
  }
}

typedef struct {
  order_t order;
  /** The characters after the last starter given that are not given yet. */
  size_t remaining;
  uint32_t starter;
  bool between;
  unsigned last_ccc;
} output_t;

static bool output_next(const stream_t* s, output_t* it, element_t* e) {
  const form_t* form = s->params->form;
  if (!form->compose) {
    return ordered_next(s, &it->order, e);
  }
  while (it->remaining > 0) {
    ordered_next(s, &it->order, e);
    it->remaining--;
    if (!compose_step(&it->starter, &it->between, &it->last_ccc, e->u, e->ccc, form->maybe)) {
      return true;
    }
  }
  if (!ordered_next(s, &it->order, e)) {
    return false;
  }
  if (e->ccc != 0) {
    return true;
  }
  order_t scan = it->order;
  uint32_t value = e->u;
  bool between = false;
  unsigned last_ccc = 0;
  size_t count = 0;
  for (;;) {
    order_t before = scan;
    element_t x;
    if (!ordered_next(s, &scan, &x)) {
      break;
    }
    if (compose_step(&value, &between, &last_ccc, x.u, x.ccc, form->maybe)) {
      count++;
      continue;
    }
    if (x.ccc == 0) {
      scan = before;
      break;
    }
    count++;
  }
  it->remaining = count;
  it->starter = e->u;
  it->between = false;
  it->last_ccc = 0;
  e->u = value;
  return true;
}

// Returns false if a character has no code.
static bool encode_stream(const stream_t* s, size_t start, sink_t* sink) {
  const params_t* params = s->params;
  output_t it = {.order = {.next = {start, 0}}};
  element_t e;
  uint8_t bytes[NK_SCHEME_MAX_CHAR_LEN];
  while (output_next(s, &it, &e)) {
    if (params->kind != READ_MAPPED) {
      size_t k = encode_unicode(s->scheme, e.u, bytes);
      if (k == 0) {
        return false;
      }
      sink_put(sink, bytes, k);
      continue;
    }
    uint32_t code = UNMAPPED;
    const uint32_t* sequence = ink_charset_mapped_sequence_chars(params->cs, e.source);
    if (sequence != NULL) {
      output_t peek = it;
      unsigned count = sequence_count(sequence);
      bool same = e.u == sequence[0];
      for (unsigned k = 1; k < count && same; k++) {
        element_t f;
        same = output_next(s, &peek, &f) && f.u == sequence[k] && f.source == e.source;
      }
      if (same) {
        code = e.source;
        it = peek;
      } else {
        code = ink_charset_mapped_from_unicode_near(params->cs, e.u, e.source);
      }
    } else {
      code = mapped_code(params->cs, e.u, e.source);
    }
    nk_encode_t r = {.status = NK_ENCODE_INVALID_CODE, .written = 0};
    if (code != UNMAPPED) {
      r = nk_scheme_encode(s->scheme, code, bytes, sizeof(bytes));
    }
    if (r.status != NK_ENCODE_OK) {
      return false;
    }
    sink_put(sink, bytes, r.written);
  }
  return true;
}

// ----------------------------------------------------------------------------
// Pieces
// ----------------------------------------------------------------------------

typedef struct {
  size_t end;
  size_t len;
  bool modified;
  bool written;
} piece_t;

// A code without a character of Unicode is a piece by itself.
static size_t piece_end(nk_scheme_t scheme, const params_t* params, const uint8_t* src, size_t n, size_t start) {
  size_t pos = start;
  while (pos < n) {
    nk_char_t c = nk_scheme_next(scheme, src + pos, n - pos);
    if (c.status != NK_CHAR_VALID) {
      break;
    }
    chars_t chars = chars_of(params, c.code);
    if (chars.u == UNMAPPED) {
      return pos == start ? pos + c.len : pos;
    }
    if (pos > start && boundary_before(params->form, chars.u)) {
      break;
    }
    pos += c.len;
  }
  return pos;
}

static piece_t normalize_long_piece(
  nk_scheme_t scheme,
  const params_t* params,
  const uint8_t* src,
  size_t start,
  size_t end,
  uint8_t* dst,
  size_t room
) {
  stream_t s = {scheme, params, src, end};
  piece_t piece = {.end = end, .len = end - start, .modified = false, .written = false};
  sink_t sink = {src + start, end - start, NULL, 0, 0, true};
  if (encode_stream(&s, start, &sink) && !(sink.same && sink.len == end - start)) {
    piece.len = sink.len;
    piece.modified = true;
  }
  if (dst != NULL && piece.len <= room) {
    if (piece.modified) {
      sink_t out = {src + start, end - start, dst, room, 0, true};
      encode_stream(&s, start, &out);
    } else {
      memcpy(dst, src + start, piece.len);
    }
    piece.written = true;
  }
  return piece;
}

NARAKU_INLINE piece_t normalize_piece(
  nk_scheme_t scheme,
  const params_t* params,
  work_t* w,
  const uint8_t* src,
  size_t n,
  size_t start,
  uint8_t* dst,
  size_t room
) {
  const form_t* form = params->form;
  w->len = 0;
  size_t pos = start;
  bool long_piece = params->stream_pieces;
  while (pos < n && !long_piece) {
    nk_char_t c = nk_scheme_next_inline(scheme, src + pos, n - pos);
    if (c.status != NK_CHAR_VALID) {
      break;
    }
    chars_t chars = chars_of(params, c.code);
    if (chars.u == UNMAPPED) {
      if (pos == start) {
        pos += c.len;
      }
      break;
    }
    if (pos > start && boundary_before(form, chars.u)) {
      break;
    }
    uint32_t codes[MAX_CODE_DECOMPOSITION];
    unsigned count = code_decomposition(form, chars, codes);
    if (w->len + count > STACK_ITEMS) {
      long_piece = true;
      break;
    }
    for (unsigned i = 0; i < count; i++) {
      item_t item = {codes[i] | ((uint32_t)(info_of(codes[i]) & NORMALIZATION_CCC_MASK) << 24), c.code};
      w->items[w->len++] = item;
    }
    pos += c.len;
  }
  if (long_piece) {
    return normalize_long_piece(scheme, params, src, start, piece_end(scheme, params, src, n, start), dst, room);
  }

  piece_t piece = {.end = pos, .len = pos - start, .modified = false, .written = false};
  if (w->len > 0) {
    reorder(w);
    if (form->compose) {
      compose(w, form->maybe);
    }
  }
  uint8_t bytes[STACK_ITEMS * NK_SCHEME_MAX_CHAR_LEN];
  const uint8_t* out = src + start;
  size_t len = w->len > 0 ? encode_items(scheme, params, w, bytes) : SIZE_MAX;
  if (len != SIZE_MAX && (len != pos - start || memcmp(bytes, src + start, len) != 0)) {
    out = bytes;
    piece.len = len;
    piece.modified = true;
  }
  if (dst != NULL && piece.len <= room) {
    memcpy(dst, out, piece.len);
    piece.written = true;
  }
  return piece;
}

// ----------------------------------------------------------------------------
// The scan
// ----------------------------------------------------------------------------

// `src[from..limit]` is a run that the scan found unchanged.
static size_t
last_boundary(nk_scheme_t scheme, const params_t* params, const uint8_t* src, size_t n, size_t from, size_t limit) {
  size_t found = from;
  for (size_t pos = from; pos <= limit && pos < n;) {
    nk_char_t c = nk_scheme_next_inline(scheme, src + pos, n - pos);
    if (scan_class(params, c.code) == 0) {
      found = pos;
    }
    pos += c.len;
  }
  return found;
}

// Copies as much of the run as fits up to a boundary.
NARAKU_INLINE size_t copy_run(
  nk_scheme_t scheme,
  const params_t* params,
  const uint8_t* src,
  size_t n,
  size_t span,
  size_t end,
  uint8_t* dst,
  size_t cap,
  size_t* written
) {
  if (end - span > cap - *written) {
    end = last_boundary(scheme, params, src, n, span, span + (cap - *written));
  }
  if (end > span) {  // `dst` and `src` may be NULL
    memcpy(dst + *written, src + span, end - span);
  }
  *written += end - span;
  return end;
}

// The scheme is a constant at each call in `normalize_any`, so that the
// reading of a character is inline.
NARAKU_INLINE nk_normalize_t normalize_run(
  nk_scheme_t scheme,
  const params_t* params,
  work_t* w,
  const uint8_t* src,
  size_t n,
  uint8_t* dst,
  size_t cap
) {
  nk_normalize_t result = {.read = 0, .written = 0, .error = NK_SUCCESS, .modified = false};
  const form_t* form = params->form;
  bool ascii_fast = params->ascii_fast;
  bool check_only = params->check_only;
  // `span` is the start of the run not written yet, and `starter` the last
  // boundary of the run before `pos`.
  size_t span = 0;
  size_t starter = 0;
  unsigned last_ccc = 0;
  size_t pos = 0;
  size_t written = 0;
  while (pos < n) {
    if (ascii_fast && src[pos] < 0x80) {
      starter = pos;
      last_ccc = 0;
      pos++;
      continue;
    }
    nk_char_t c = nk_scheme_next_inline(scheme, src + pos, n - pos);
    if (c.status != NK_CHAR_VALID) {
      result.error = NK_ERR_INVALID_BYTE_SEQUENCE;
      break;
    }
    unsigned cls = scan_class(params, c.code);
    if (cls == 0) {
      starter = pos;
      last_ccc = 0;
      pos += c.len;
      continue;
    }
    if (cls != SCAN_MAY_CHANGE && cls >= last_ccc) {
      last_ccc = cls;
      pos += c.len;
      continue;
    }

    if (cls == SCAN_MAY_CHANGE && boundary_before(form, chars_of(params, c.code).u)) {
      starter = pos;
    }
    if (!check_only) {
      size_t end = copy_run(scheme, params, src, n, span, starter, dst, cap, &written);
      if (end != starter) {
        result.read = end;
        result.written = written;
        return result;
      }
    }
    span = starter;
    piece_t piece =
      normalize_piece(scheme, params, w, src, n, starter, check_only ? NULL : dst + written, cap - written);
    if (check_only) {
      if (piece.modified) {
        result.modified = true;
        result.read = starter;
        return result;
      }
    } else {
      if (!piece.written) {
        // `modified` is about the pieces before it.
        result.read = span;
        result.written = written;
        return result;
      }
      written += piece.len;
      result.modified |= piece.modified;
    }
    span = starter = pos = piece.end;
    last_ccc = 0;
  }

  if (!check_only) {
    size_t end = copy_run(scheme, params, src, n, span, pos, dst, cap, &written);
    if (end != pos) {
      // The invalid character is reported when the normalization continues up
      // to it.
      result.error = NK_SUCCESS;
    }
    pos = end;
  }
  result.read = pos;
  result.written = written;
  return result;
}

// ----------------------------------------------------------------------------
// The public functions
// ----------------------------------------------------------------------------

typedef enum {
  ROUTE_NORMALIZE,
  /** US-ASCII in the compat mode, as Ruby. */
  ROUTE_AS_IS,
  ROUTE_LIMITED,
  ROUTE_UNSUPPORTED,
} route_t;

static route_t route_of(const nk_encoding_t* enc, nk_charset_mode_t m, params_t* params) {
  nk_scheme_t s = enc->scheme;
  const nk_scheme_info_t* info = nk_scheme_info(s);
  params->kind = READ_UNICODE;
  params->cs = NULL;
  params->ascii_fast = (info->flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0 && !params->without_quick_check;
  bool unicode_codes = (info->flags & NK_SCHEME_FLAG_UNICODE_CODES) != 0;
  if (unicode_codes && (m == NK_CHARSET_COMPAT || enc->consistent_charset->kind != INK_CHARSET_KIND_MAPPED)) {
    return ROUTE_NORMALIZE;
  }
  if (m == NK_CHARSET_COMPAT && s != NK_SCHEME_GB18030) {
    return s == NK_SCHEME_US_ASCII ? ROUTE_AS_IS : ROUTE_UNSUPPORTED;
  }
  const ink_charset_t* cs = enc->consistent_charset;
  if (cs->kind != INK_CHARSET_KIND_MAPPED) {
    // No normalization changes ASCII.
    return ROUTE_LIMITED;
  }
  params->kind = READ_MAPPED;
  params->cs = cs;
  params->ascii_fast = params->ascii_fast && cs->ascii_identity;
  return ROUTE_NORMALIZE;
}

static nk_normalize_t normalize_any(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_normalization_form_t form,
  bool check_only,
  unsigned options,
  const uint8_t* src,
  size_t n,
  uint8_t* dst,
  size_t cap
) {
  nk_normalize_t result = {.read = 0, .written = 0, .error = NK_SUCCESS, .modified = false};
  if (!form_valid(form)) {
    result.error = NK_ERR_INVALID_NORMALIZATION_FORM;
    return result;
  }
  params_t params;
  params.form = &FORMS[form];
  params.check_only = check_only;
  params.without_quick_check = (options & INK_NORMALIZE_WITHOUT_QUICK_CHECK) != 0;
  params.stream_pieces = (options & INK_NORMALIZE_STREAM_PIECES) != 0;
  route_t route = route_of(enc, m, &params);
  switch (route) {
    case ROUTE_UNSUPPORTED:
      result.error = NK_ERR_UNSUPPORTED_ENCODING;
      return result;
    case ROUTE_AS_IS:
    case ROUTE_LIMITED:
    {
      size_t end = n;
      if (route == ROUTE_LIMITED && enc->scheme == NK_SCHEME_US_ASCII) {
        end = nk_scheme_scan(enc->scheme, src, n).first_invalid;
        if (end < n) {
          result.error = NK_ERR_INVALID_BYTE_SEQUENCE;
        }
      }
      if (!check_only) {
        if (end > cap) {
          end = cap;
          result.error = NK_SUCCESS;
        }
        memcpy(dst, src, end);
        result.written = end;
      }
      result.read = end;
      return result;
    }
    case ROUTE_NORMALIZE:
      break;
  }

  work_t w;
  switch (enc->scheme) {
    case NK_SCHEME_UTF_8:
      result = normalize_run(NK_SCHEME_UTF_8, &params, &w, src, n, dst, cap);
      break;
    case NK_SCHEME_UTF_16LE:
      result = normalize_run(NK_SCHEME_UTF_16LE, &params, &w, src, n, dst, cap);
      break;
    case NK_SCHEME_UTF_16BE:
      result = normalize_run(NK_SCHEME_UTF_16BE, &params, &w, src, n, dst, cap);
      break;
    default:
      result = normalize_run(enc->scheme, &params, &w, src, n, dst, cap);
      break;
  }
  return result;
}

nk_normalize_t nk_encoding_normalize(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_normalization_form_t form,
  const uint8_t* src,
  size_t n,
  uint8_t* out_bytes,
  size_t cap
) {
  nk_normalize_t result = normalize_any(enc, m, form, false, 0, src, n, out_bytes, cap);
  // When not even the first piece fits, the caller must know that a larger
  // buffer is needed.
  if (result.error == NK_SUCCESS && result.read == 0 && n > 0) {
    result.no_room = true;
  }
  return result;
}

nk_normalize_t ink_encoding_normalize_for_test(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_normalization_form_t form,
  unsigned options,
  const uint8_t* src,
  size_t n,
  uint8_t* dst,
  size_t cap
) {
  nk_normalize_t result = normalize_any(enc, m, form, dst == NULL, options, src, n, dst, cap);
  if (dst != NULL && result.error == NK_SUCCESS && result.read == 0 && n > 0) {
    result.no_room = true;
  }
  return result;
}

nk_error_t nk_encoding_normalized_span(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_normalization_form_t form,
  const uint8_t* src,
  size_t n,
  size_t* out_span
) {
  nk_normalize_t result = normalize_any(enc, m, form, true, 0, src, n, NULL, 0);
  if (result.error != NK_SUCCESS) {
    return result.error;
  }
  *out_span = result.modified ? result.read : n;
  return NK_SUCCESS;
}

nk_error_t nk_encoding_is_normalized(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_normalization_form_t form,
  const uint8_t* src,
  size_t n,
  bool* out_normalized
) {
  size_t span;
  nk_error_t error = nk_encoding_normalized_span(enc, m, form, src, n, &span);
  if (error != NK_SUCCESS) {
    return error;
  }
  if (span < n && nk_scheme_scan(enc->scheme, src + span, n - span).first_invalid < n - span) {
    return NK_ERR_INVALID_BYTE_SEQUENCE;
  }
  *out_normalized = span == n;
  return NK_SUCCESS;
}

static size_t saturating_multiply(size_t n, size_t factor) {
  return n > SIZE_MAX / factor ? SIZE_MAX : n * factor;
}

size_t nk_encoding_normalize_bound(const nk_encoding_t* enc, nk_normalization_form_t form, size_t n) {
  // An invalid form gives the largest bound.
  bool compat = form != NK_NORMALIZATION_NFC && form != NK_NORMALIZATION_NFD;
  switch (enc->scheme) {
    case NK_SCHEME_UTF_8:
    case NK_SCHEME_WTF_8:
      return saturating_multiply(n, compat ? NORMALIZATION_UTF_8_COMPAT_FACTOR : NORMALIZATION_UTF_8_CANONICAL_FACTOR);
    case NK_SCHEME_CESU_8:
      return saturating_multiply(
        n,
        compat ? NORMALIZATION_CESU_8_COMPAT_FACTOR : NORMALIZATION_CESU_8_CANONICAL_FACTOR
      );
    case NK_SCHEME_UTF_16LE:
    case NK_SCHEME_UTF_16BE:
    case NK_SCHEME_WTF_16LE:
    case NK_SCHEME_WTF_16BE:
      return saturating_multiply(
        n,
        compat ? NORMALIZATION_UTF_16_COMPAT_FACTOR : NORMALIZATION_UTF_16_CANONICAL_FACTOR
      );
    case NK_SCHEME_UTF_32LE:
    case NK_SCHEME_UTF_32BE:
      return saturating_multiply(
        n,
        compat ? NORMALIZATION_UTF_32_COMPAT_FACTOR : NORMALIZATION_UTF_32_CANONICAL_FACTOR
      );
    default:
      break;
  }
  const ink_charset_t* cs = enc->consistent_charset;
  if (cs->kind != INK_CHARSET_KIND_MAPPED) {
    return n;
  }
  // A code of at least one byte maps to its characters, each of which
  // decomposes to code points of codes of at most the longest character of
  // the scheme.
  size_t factor = (size_t)(compat ? NORMALIZATION_MAX_COMPAT_LEN : NORMALIZATION_MAX_CANONICAL_LEN) *
                  nk_scheme_info(enc->scheme)->max_len * (cs->sequence_count > 0 ? INK_CHARSET_SEQUENCE_MAX_CHARS : 1);
  return saturating_multiply(n, factor);
}
