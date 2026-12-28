#ifndef RUBY_CFGUARD_H
#define RUBY_CFGUARD_H
/*
 * Control flow guard for indirect calls into C methods, builtin functions and
 * JIT code (--enable-cfguard).
 *
 * Modeled on Windows Control Flow Guard: indirect call targets are recorded in
 * a table which is mapped read-only, and are checked against it before being
 * called.  A mismatch terminates the process.
 *
 * Windows CFG accepts any valid function at any call site.  Here the table is
 * keyed by the address of the method definition which is being called, so the
 * only function accepted for a definition is the one it was defined with.
 */
#include "ruby/internal/config.h"
#include <stdint.h>
#include "ruby/ruby.h"
#include "ruby/atomic.h"

#ifdef RUBY_CFGUARD

/* Record the targets of the method definition whose C function fields are at
 * +cfunc+.  Replaces anything recorded for a freed definition at that address. */
void rb_cfguard_register(const void *cfunc, uintptr_t func, uintptr_t invoker, int argc);

/* Make the table read-only, from here on except while adding to it. */
void rb_cfguard_seal(void);

/* Record where the JIT puts its code */
void rb_cfguard_set_jit_region(const void *start, size_t size);

NORETURN(void rb_cfguard_violation(void));

/*
 * An open addressing hash table in its own pages.  Lookups take no lock: an
 * entry's values are written before its key is published, a key is never
 * removed, and a table which has been outgrown is never unmapped.  An entry is
 * only rewritten when its address is reused, so no lookup can be reading it.
 */
struct cfguard_entry {
    uintptr_t cfunc;   /* key; 0 if the slot is free */
    uintptr_t func;
    uintptr_t invoker;
    intptr_t argc;
};

struct cfguard_table {
    size_t mask;      /* capacity - 1 */
    size_t count;
    struct cfguard_entry entries[];
};

/* The largest page size in use on supported platforms */
#define RB_CFGUARD_ROOT_SIZE 65536

/* The pointer to the current table has to be read-only too, or an attacker
 * could substitute a table of their own.  It has pages to itself. */
union rb_cfguard_root {
    struct {
        struct cfguard_table *table;
        /* bounds of the memory which may be entered as JIT code */
        uintptr_t jit_start;
        size_t jit_size;
    };
    char pad[RB_CFGUARD_ROOT_SIZE];
};
extern union rb_cfguard_root rb_cfguard_root;

static inline struct cfguard_table *
rb_cfguard_current_table(void)
{
    return (struct cfguard_table *)rbimpl_atomic_ptr_load((void **)&rb_cfguard_root.table, RBIMPL_ATOMIC_ACQUIRE);
}

/* Returns the entry for +cfunc+, or the free slot where it belongs. */
static inline struct cfguard_entry *
rb_cfguard_probe(struct cfguard_table *table, uintptr_t cfunc)
{
    /* Fibonacci hashing; the low bits of addresses carry little */
    size_t i = (size_t)(((uint64_t)cfunc * UINT64_C(0x9E3779B97F4A7C15)) >> 32) & table->mask;

    for (;;) {
        struct cfguard_entry *entry = &table->entries[i];
        uintptr_t found = (uintptr_t)rbimpl_atomic_ptr_load((void **)&entry->cfunc, RBIMPL_ATOMIC_ACQUIRE);
        if (RB_LIKELY(found == cfunc) || found == 0) return entry;
        i = (i + 1) & table->mask;
    }
}

/* Terminate the process unless these are what was registered for +cfunc+. */
static inline void
rb_cfguard_check(const void *cfunc, uintptr_t func, uintptr_t invoker, int argc)
{
    struct cfguard_table *table = rb_cfguard_current_table();

    if (RB_UNLIKELY(!table || !cfunc)) rb_cfguard_violation();

    const struct cfguard_entry *entry = rb_cfguard_probe(table, (uintptr_t)cfunc);

    if (RB_UNLIKELY(entry->cfunc != (uintptr_t)cfunc || entry->func != func ||
                    entry->invoker != invoker || entry->argc != argc)) {
        rb_cfguard_violation();
    }
}

/* Builtin functions share the table, keyed by the address of their
 * rb_builtin_function.  In place of an invoker they record this, which no
 * method definition has. */
#define RB_CFGUARD_BUILTIN 1

/* Terminate the process unless +target+ points into the JIT's code.  This
 * cannot tell one piece of JIT code from another. */
static inline void
rb_cfguard_check_jit(uintptr_t target)
{
    if (RB_UNLIKELY(target - rb_cfguard_root.jit_start >= rb_cfguard_root.jit_size)) {
        rb_cfguard_violation();
    }
}

#endif
#endif
