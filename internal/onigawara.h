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
};

/* The compiled form, for comparing the engines in tests. */
struct rb_onigawara_info {
    int num_mem;
    int num_repeat;
    int num_null_check;
    int num_call;
    uint32_t capture_history;
    uint32_t bt_mem_start;
    uint32_t bt_mem_end;
    int stack_pop_level;
    uint32_t options;
    int optimize;
    int threshold_len;
    int anchor;
    size_t anchor_dmin;
    size_t anchor_dmax;
    int sub_anchor;
    size_t dmin;
    size_t dmax;
    const unsigned char *program;
    size_t program_len;
    const unsigned char *exact;
    size_t exact_len;
    const unsigned char *map;
    const int *repeat_range;
    size_t repeat_range_len;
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
void rb_onigawara_info(const rb_onigawara_t *h, struct rb_onigawara_info *info);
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
/* In batch mode (1) the return value counts complete matches in beg/end,
 * up to num_regs. Zero requests a regular search at the same offset.
 * Mode 2 requests a bounded search at zero with no callbacks and
 * returns ONIGERR_INVALID_ARGUMENT when a full search is needed. */
OnigPosition rb_onigawara_search(const rb_onigawara_t *h, const unsigned char *str, size_t len,
                                   ptrdiff_t gpos, ptrdiff_t start, ptrdiff_t range,
                                   OnigPosition *beg, OnigPosition *end, int num_regs, uint32_t option,
                                   rb_onigawara_check_func *check, void *data,
                                   unsigned char *bits, size_t *size, int mode);
OnigPosition rb_onigawara_match(const rb_onigawara_t *h, const unsigned char *str, size_t len,
                                  ptrdiff_t at, OnigPosition *beg, OnigPosition *end, int num_regs,
                                  uint32_t option, rb_onigawara_check_func *check, void *data);

#endif /* INTERNAL_ONIGAWARA_H */
