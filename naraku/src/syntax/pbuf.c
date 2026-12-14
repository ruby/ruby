// The buffers of the bytes of the names and the literals (`ink_pbuf_t`).

#include <naraku/syntax.h>
#include <naraku/internal/arena.h>
#include <naraku/internal/syntax.h>

#include <string.h>

nk_error_t ink_pbuf_append(ink_arena_t* arena, ink_pbuf_t* buf1, const ink_pbuf_t* buf2) {
  size_t len1 = buf1->bytes_len;
  size_t len2 = buf2->bytes_len;
  size_t new_len = len1 + len2;
  if (buf1->type == INK_PBUF_VIEW && buf2->type == INK_PBUF_VIEW && ink_bytes_end(buf1->bytes, len1) == buf2->bytes) {
    buf1->bytes_len = new_len;
    return NK_SUCCESS;
  }

  if (buf1->type == INK_PBUF_OWNED && buf1->cap >= new_len) {
    memcpy((uint8_t*)buf1->bytes + len1, buf2->bytes, len2);
    buf1->bytes_len = new_len;
    return NK_SUCCESS;
  }

  size_t new_cap = 8;
  while (new_cap < new_len) {
    new_cap *= 2;
  }

  void* new_bytes;
  nk_error_t err;
  if (buf1->type == INK_PBUF_OWNED) {
    new_bytes = (void*)buf1->bytes;
    err = ink_arena_grow(arena, &new_bytes, buf1->cap, new_cap);
  } else {
    err = ink_arena_alloc(arena, new_cap, &new_bytes);
    if (err == NK_SUCCESS && len1 > 0) {
      memcpy(new_bytes, buf1->bytes, len1);
    }
  }
  if (err != NK_SUCCESS) {
    return err;
  }

  memcpy((uint8_t*)new_bytes + len1, buf2->bytes, len2);

  buf1->type = INK_PBUF_OWNED;
  buf1->cap = new_cap;
  buf1->bytes = (const uint8_t*)new_bytes;
  buf1->bytes_len = new_len;

  return NK_SUCCESS;
}

static nk_error_t encode_status_to_error(uint8_t status) {
  switch (status) {
    case NK_ENCODE_OK:
      return NK_SUCCESS;
    case NK_ENCODE_OUT_OF_RANGE:
      return NK_ERR_CODE_POINT_OUT_OF_RANGE;
    case NK_ENCODE_INVALID_CODE:
      return NK_ERR_INVALID_CODE_POINT;
    default:
      return NK_ERR_INTERNAL_ERROR;
  }
}

nk_error_t ink_encode_code_check(nk_scheme_t scheme, uint32_t code) {
  return encode_status_to_error(nk_scheme_encode(scheme, code, NULL, 0).status);
}

nk_error_t ink_encode_code(nk_scheme_t scheme, uint32_t code, uint8_t* buf, size_t cap, size_t* out_len) {
  nk_encode_t r = nk_scheme_encode(scheme, code, buf, cap);
  *out_len = r.written;
  return encode_status_to_error(r.status);
}

nk_error_t ink_pbuf_append_code(ink_arena_t* arena, ink_pbuf_t* buf, nk_scheme_t scheme, uint32_t code) {
  uint8_t mbc_bytes[NK_SCHEME_MAX_CHAR_LEN];
  size_t mbc_width;
  nk_error_t err = ink_encode_code(scheme, code, mbc_bytes, sizeof(mbc_bytes), &mbc_width);
  if (err != NK_SUCCESS) {
    return err;
  }

  ink_pbuf_t mbc_pbuf = {.type = INK_PBUF_VIEW, .bytes = mbc_bytes, .bytes_len = mbc_width};
  return ink_pbuf_append(arena, buf, &mbc_pbuf);
}
