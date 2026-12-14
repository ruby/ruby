/**
 * @file naraku/internal/jump.h
 *
 * With `-DNARAKU_XJMP`, the host defines these in `naraku_xjmp.h`, as
 * `jmp_buf`, `setjmp` and `longjmp` of the C library are. The compiler gives
 * its errors to its caller by them.
 */

#ifndef NARAKU_INTERNAL_JUMP_H
#define NARAKU_INTERNAL_JUMP_H

#ifdef NARAKU_XJMP
#include "naraku_xjmp.h"
#if !defined(NARAKU_XJMP_BUF) || !defined(NARAKU_XSETJMP) || !defined(NARAKU_XLONGJMP)
#error "naraku_xjmp.h must define NARAKU_XJMP_BUF, NARAKU_XSETJMP and NARAKU_XLONGJMP"
#endif
#else
#include <setjmp.h>
#define NARAKU_XJMP_BUF jmp_buf
#ifdef __APPLE__
#define NARAKU_XSETJMP(env) _setjmp(env)
#define NARAKU_XLONGJMP(env, val) _longjmp((env), (val))
#else
#define NARAKU_XSETJMP(env) setjmp(env)
#define NARAKU_XLONGJMP(env, val) longjmp((env), (val))
#endif
#endif

#endif  // NARAKU_INTERNAL_JUMP_H
