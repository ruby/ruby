#ifndef INTERNAL_ONIGAWARA_H                           /*-*-C-*-vi:se ft=c:*/
#define INTERNAL_ONIGAWARA_H
/**
 * @author     Ruby developers <ruby-core@ruby-lang.org>
 * @copyright  This  file  is   a  part  of  the   programming  language  Ruby.
 *             Permission  is hereby  granted,  to  either redistribute  and/or
 *             modify this file, provided that  the conditions mentioned in the
 *             file COPYING are met.  Consult the file for details.
 * @brief      Functions exported by Onigawara (onigawara/src/ffi.rs).
 */
#include <stddef.h>
#include <stdint.h>
#include "ruby/onigmo.h"

/* Must match onigawara::ffi::ABI_VERSION. */
#define RB_ONIGAWARA_ABI_VERSION 6

#define RB_REGEXP_WARN_ENABLED 1
#define RB_REGEXP_WARN_VERBOSE 2

/* Codes of Onigawara beyond Onigmo's (-24 and -25 are unused there). */
#define RB_REGEXP_INTERRUPTED (-24)
#define RB_REGEXP_PANICKED    (-25)
#define RB_REGEXP_STACK_OVERFLOW (-26)
#define RB_REGEXP_CACHE_LIMIT (-27)
/* Less the place from which on a search has to go on. */
#define RB_REGEXP_GO_ON       (-(1 << 16))

typedef struct rb_onigawara rb_onigawara_t;

struct rb_regexp_compile_result {
    int code;
    unsigned char message[ONIG_MAX_ERROR_MESSAGE_LEN];
    /* NUL-terminated messages one after another; free with rb_onigawara_free_bytes. */
    unsigned char *warnings;
    size_t warnings_len;
    /* Where the argument of the message lies in the pattern, for OnigErrorInfo. */
    int has_par;
    size_t par_off;
    size_t par_len;
};

struct rb_onigawara_header {
    uint32_t options;
    int num_mem;
    uint32_t case_fold_flag;
    int trailing_comment;
};

uint32_t rb_onigawara_abi_version(void);
void rb_onigawara_init(const OnigEncodingType *ascii, const OnigEncodingType *utf8);
int rb_onigawara_take_panic_message(char *buf, size_t len);
unsigned int rb_onigawara_get_parse_depth_limit(void);
int rb_onigawara_set_parse_depth_limit(unsigned int depth);

int rb_onigawara_compile(const unsigned char *pat, size_t len, uint32_t options,
                           const OnigEncodingType *enc, int warn_flags, uintptr_t stack_limit,
                           rb_onigawara_t **out, struct rb_regexp_compile_result *res);
void rb_onigawara_free(rb_onigawara_t *h);
void rb_onigawara_free_bytes(unsigned char *ptr, size_t len);
int rb_onigawara_num_mem(const rb_onigawara_t *h);
int rb_onigawara_error_str(unsigned char *buf, int code);
size_t rb_onigawara_name_count(const rb_onigawara_t *h);
int rb_onigawara_name_at(const rb_onigawara_t *h, size_t i,
                           const unsigned char **name, size_t *name_len,
                           int *ngroups, const int **groups);
int rb_onigawara_name_find(const rb_onigawara_t *h, const unsigned char *name, size_t name_len,
                             const int **groups);
rb_onigawara_t *rb_onigawara_copy(const rb_onigawara_t *h);
size_t rb_onigawara_memsize(const rb_onigawara_t *h);
int rb_onigawara_linear_time_p(const rb_onigawara_t *h);
void rb_onigawara_header(const rb_onigawara_t *h, struct rb_onigawara_header *out);

/* Called every 128 steps of a match. Returns 0, ONIGERR_TIMEOUT or
 * RB_REGEXP_INTERRUPTED, and must not longjmp. */
typedef int rb_onigawara_check_func(void *data);
OnigPosition rb_onigawara_search(const rb_onigawara_t *h, const unsigned char *str, size_t len,
                                   ptrdiff_t gpos, ptrdiff_t start, ptrdiff_t range,
                                   OnigPosition *beg, OnigPosition *end, int num_regs, uint32_t option,
                                   rb_onigawara_check_func *check, void *data,
                                   unsigned char *bits, size_t *size);
/* A bounded search with no callbacks. When a full search is needed, it returns
 * RB_REGEXP_GO_ON less the place to start that at. */
OnigPosition rb_onigawara_try(const rb_onigawara_t *h, const unsigned char *str, size_t len, size_t start,
                              OnigPosition *beg, OnigPosition *end, int num_regs);
/* The same at one place only. It returns RB_REGEXP_GO_ON when
 * rb_onigawara_match is needed. str is not broken if valid is set. */
OnigPosition rb_onigawara_try_match(const rb_onigawara_t *h, const unsigned char *str, size_t len, size_t at,
                                    OnigPosition *beg, OnigPosition *end, int num_regs, int valid);
/* Returns how many matches are in beg/end, up to num_regs in all, plus 1 << 16
 * if there are no more after them, or a negative number if they have to be
 * searched for one at a time. */
OnigPosition rb_onigawara_batch(const rb_onigawara_t *h, const unsigned char *str, size_t len, size_t start,
                                OnigPosition *beg, OnigPosition *end, int num_regs, int empty);
OnigPosition rb_onigawara_match(const rb_onigawara_t *h, const unsigned char *str, size_t len,
                                  ptrdiff_t at, OnigPosition *beg, OnigPosition *end, int num_regs,
                                  uint32_t option, rb_onigawara_check_func *check, void *data);

#endif /* INTERNAL_ONIGAWARA_H */
