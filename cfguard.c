/*
 * Control flow guard.  See cfguard.h.
 */
#include "cfguard.h"

#ifdef RUBY_CFGUARD

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "ruby/atomic.h"
#include "internal.h"
#include "vm_sync.h"

/*
 * The target table is an insertion-only open addressing hash table.  It lives
 * in its own pages, which are writable only while a target is being added.
 * Lookups take no lock: an entry's kinds are written before its address is
 * published, and a table which has been outgrown is never unmapped.
 */
#define CFGUARD_INITIAL_CAPA 8192
/* The largest page size in use on supported platforms */
#define CFGUARD_ROOT_SIZE 65536

union rb_cfguard_root rb_cfguard_root __attribute__((aligned(RB_CFGUARD_ROOT_SIZE)));

/* Until rb_cfguard_seal(), only core initialization has run and the table is
 * left writable, to spare two system calls for each of its methods.  This flag
 * only ever makes registration skip reprotecting; lookups do not read it. */
static int cfguard_sealed;

NORETURN(static void cfguard_die(const char *msg, size_t len));

/* Fail fast.  The process is known to be corrupted, so do not run Ruby code,
 * signal handlers or the bug reporter. */
static void
cfguard_die(const char *msg, size_t len)
{
    ssize_t written = write(2, msg, len);
    (void)written;

    signal(SIGABRT, SIG_DFL);
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGABRT);
    sigprocmask(SIG_UNBLOCK, &set, NULL);
    abort();
}

#define CFGUARD_DIE(msg) cfguard_die("[cfguard] " msg "\n", sizeof("[cfguard] " msg "\n") - 1)

static void
cfguard_protect(void *ptr, size_t size, int prot)
{
    if (mprotect(ptr, size, prot) != 0) {
        CFGUARD_DIE("mprotect failed");
    }
}

static size_t
cfguard_table_size(size_t capa)
{
    return sizeof(struct cfguard_table) + capa * sizeof(struct cfguard_entry);
}

/* The table must be writable. */
static void
cfguard_insert(struct cfguard_table *table, const struct cfguard_entry *src)
{
    struct cfguard_entry *entry = rb_cfguard_probe(table, src->cfunc);

    entry->func = src->func;
    entry->invoker = src->invoker;
    entry->argc = src->argc;
    if (!entry->cfunc) {
        rbimpl_atomic_ptr_store((volatile void **)&entry->cfunc, (void *)src->cfunc, RBIMPL_ATOMIC_RELEASE);
        table->count++;
    }
}
static struct cfguard_table *
cfguard_table_new(size_t capa)
{
    void *ptr = mmap(NULL, cfguard_table_size(capa), PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ptr == MAP_FAILED) CFGUARD_DIE("cannot allocate the target table");

    struct cfguard_table *table = ptr;
    table->mask = capa - 1;
    return table;
}

static void
cfguard_publish(struct cfguard_table *table)
{
    size_t page_size = (size_t)sysconf(_SC_PAGESIZE);

    if (cfguard_sealed) {
        cfguard_protect(table, cfguard_table_size(table->mask + 1), PROT_READ);
        cfguard_protect(&rb_cfguard_root, page_size, PROT_READ | PROT_WRITE);
    }
    rbimpl_atomic_ptr_store((volatile void **)&rb_cfguard_root.table, table, RBIMPL_ATOMIC_RELEASE);
    if (cfguard_sealed) cfguard_protect(&rb_cfguard_root, page_size, PROT_READ);
}

/* Make room for one more entry, keeping the table at most half full. */
static struct cfguard_table *
cfguard_reserve(void)
{
    struct cfguard_table *old = rb_cfguard_root.table;

    if (old && (old->count + 1) * 2 <= old->mask + 1) return old;

    struct cfguard_table *table = cfguard_table_new(old ? (old->mask + 1) * 2 : CFGUARD_INITIAL_CAPA);
    if (old) {
        for (size_t i = 0; i <= old->mask; i++) {
            const struct cfguard_entry *entry = &old->entries[i];
            if (entry->cfunc) cfguard_insert(table, entry);
        }
    }
    cfguard_publish(table);
    return table;
}

/* Change the protection of the pages holding [ptr, ptr + size). */
static void
cfguard_protect_range(const void *ptr, size_t size, int prot)
{
    uintptr_t page_size = (uintptr_t)sysconf(_SC_PAGESIZE);
    uintptr_t start = (uintptr_t)ptr & ~(page_size - 1);
    cfguard_protect((void *)start, (uintptr_t)ptr + size - start, prot);
}

void
rb_cfguard_register(const void *cfunc, uintptr_t func, uintptr_t invoker, int argc)
{
    if (argc < -2 || argc > 15) CFGUARD_DIE("arity out of range");
    if (!cfunc || !func || !invoker) CFGUARD_DIE("cannot register a null target");

    const struct cfguard_entry new_entry = {(uintptr_t)cfunc, func, invoker, argc};

    RB_VM_LOCKING() {
        struct cfguard_table *table = cfguard_reserve();
        struct cfguard_entry *entry = rb_cfguard_probe(table, new_entry.cfunc);

        if (cfguard_sealed) {
            cfguard_protect_range(&table->count, sizeof(table->count), PROT_READ | PROT_WRITE);
            cfguard_protect_range(entry, sizeof(*entry), PROT_READ | PROT_WRITE);
        }
        cfguard_insert(table, &new_entry);
        if (cfguard_sealed) {
            cfguard_protect_range(&table->count, sizeof(table->count), PROT_READ);
            cfguard_protect_range(entry, sizeof(*entry), PROT_READ);
        }
    }
}

void
rb_cfguard_set_jit_region(const void *start, size_t size)
{
    size_t page_size = (size_t)sysconf(_SC_PAGESIZE);

    RB_VM_LOCKING() {
        if (cfguard_sealed) cfguard_protect(&rb_cfguard_root, page_size, PROT_READ | PROT_WRITE);
        rb_cfguard_root.jit_start = (uintptr_t)start;
        rb_cfguard_root.jit_size = size;
        if (cfguard_sealed) cfguard_protect(&rb_cfguard_root, page_size, PROT_READ);
    }
}

void
rb_cfguard_seal(void)
{
    RB_VM_LOCKING() {
        struct cfguard_table *table = rb_cfguard_root.table;
        if (table) cfguard_protect(table, cfguard_table_size(table->mask + 1), PROT_READ);
        cfguard_protect(&rb_cfguard_root, (size_t)sysconf(_SC_PAGESIZE), PROT_READ);
        cfguard_sealed = 1;
    }
}

void
rb_cfguard_violation(void)
{
    CFGUARD_DIE("invalid indirect call target");
}

#endif /* RUBY_CFGUARD */
