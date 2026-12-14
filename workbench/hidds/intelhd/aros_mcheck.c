/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    Mesa private allocation layer for AROS (mesa3dgl.library + intelhd.hidd).

    Why this exists
    ---------------
    With the IntelHD/iris driver active, freeing and later reusing Mesa heap
    blocks through the shared AROS TLSF pool eventually corrupts the pool's
    free-list metadata (documented AROS >4GB heap issue; the first allocation
    that touches the damaged list then crashes).  A leak build (never returning
    blocks) makes all demos run, which isolates the fault to the free/reuse
    path.

    This layer therefore keeps Mesa blocks out of the TLSF free path entirely:

      [ wrapper header ][ user data ][ canary ][ 512-byte poison guard ]

    Freed blocks are marked free and put on an exact-size recycling list; they
    are never handed back to CRT/TLSF.  A later request of the same size reuses
    the block after validating its canary/guard.  Peak memory is therefore
    bounded by the peak *per-size* usage, not by total allocations, and a stale
    write can only damage a private recycled block (reported on reuse), never
    TLSF metadata.

    Both modules share one pool/lock via a public Exec semaphore; the block
    layout is identical, so cross-module frees work.  Unwrapped allocations
    (rare libc paths) still fall back to the real free.
*/

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <exec/types.h>
#include <exec/semaphores.h>
#include <aros/debug.h>

#define MC_MAGIC   0x4D43484B4D454D31ULL
#define MC_FREED   0x4D43464B4D454D31ULL
#define MC_SEM_NAME "AROS_MCHK_SEM"
#define MC_POISON  0xDD
/* Guard band after each block.  It only has to be big enough to absorb the
 * typical small overrun and give the canary room; 512 bytes made every Mesa
 * malloc/free memset/scan half a kilobyte, which dominated per-draw CPU in
 * the 3D state tracker. */
#define MC_GUARD   64u
#define MC_NBINS   8192u

struct mc_hdr
{
    struct mc_hdr *next, *prev;   /* recycling bin list when free */
    uint64_t       magic;
    uint64_t       size;
    void          *ac[2];
    uint32_t       reported;
};

#define MC_HDRSIZE ((sizeof(struct mc_hdr) + 15) & ~(size_t)15)
#define MC_CANARY(sz) \
    ((uint64_t)0xA5A5000000000000ULL ^ ((uint64_t)(sz) * 0x9E3779B97F4A7C15ULL))
#define MC_BIN(sz)  (((sz) >> 4) % MC_NBINS)

struct mc_shared
{
    struct SignalSemaphore sem;
    struct mc_hdr         *bins[MC_NBINS];
    unsigned long          blocks;
    unsigned long          bytes;
};

extern void *__real_malloc(size_t size);
extern void *__real_calloc(size_t count, size_t size);
extern void *__real_realloc(void *ptr, size_t size);
extern void  __real_free(void *ptr);
extern int   __real_posix_memalign(void **memptr, size_t alignment, size_t size);
extern void *__real_aligned_alloc(size_t alignment, size_t size);
extern void *__real_malloc_align(size_t size, size_t alignment);

static struct mc_shared *
mc_shared(void)
{
    static struct mc_shared *shared;
    struct SignalSemaphore *sem;
    struct mc_shared *s;

    if (shared)
        return shared;

    sem = FindSemaphore((STRPTR)MC_SEM_NAME);
    if (sem) {
        shared = (struct mc_shared *)((char *)sem - offsetof(struct mc_shared, sem));
        return shared;
    }

    s = (struct mc_shared *)AllocVec(sizeof(struct mc_shared), MEMF_PUBLIC | MEMF_CLEAR);
    if (!s)
        return NULL;
    InitSemaphore(&s->sem);
    s->sem.ss_Link.ln_Name = (char *)MC_SEM_NAME;

    Forbid();
    sem = FindSemaphore((STRPTR)MC_SEM_NAME);
    if (!sem) {
        AddSemaphore(&s->sem);
        shared = s;
        s = NULL;
    } else {
        shared = (struct mc_shared *)((char *)sem - offsetof(struct mc_shared, sem));
    }
    Permit();

    if (s)
        FreeVec(s);
    return shared;
}

static void
mc_report(const char *what, struct mc_hdr *h, unsigned long off, uint64_t got)
{
    bug("[mchk] %s p=%p size=%lu off=%ld got=%016llx ac=%p %p\n",
        what, (char *)h + MC_HDRSIZE, (unsigned long)h->size, (long)off,
        (unsigned long long)got, h->ac[0], h->ac[1]);
}

/* Returns non-zero if the block was damaged. */
static int
mc_check(struct mc_hdr *h)
{
    unsigned char *user = (unsigned char *)h + MC_HDRSIZE;
    uint64_t got = *(uint64_t *)(user + h->size);
    unsigned i;

    if (got != MC_CANARY(h->size)) {
        mc_report("OVERRUN (canary)", h, (unsigned long)h->size, got);
        return 1;
    }
    {
        unsigned char *g = user + h->size + 8;
        const uint64_t pat = 0xDDDDDDDDDDDDDDDDULL;
        unsigned n = MC_GUARD - 8;

        for (i = 0; i + 8 <= n; i += 8) {
            if (*(const uint64_t *)(g + i) != pat) {
                mc_report("OVERRUN (guard)", h, (unsigned long)h->size + 8 + i,
                          g[i]);
                return 1;
            }
        }
        for (; i < n; i++) {
            if (g[i] != MC_POISON) {
                mc_report("OVERRUN (guard)", h,
                          (unsigned long)h->size + 8 + i, g[i]);
                return 1;
            }
        }
    }
    return 0;
}

static void
mc_prepare(struct mc_hdr *h)
{
    unsigned char *user = (unsigned char *)h + MC_HDRSIZE;
    *(uint64_t *)(user + h->size) = MC_CANARY(h->size);
    memset(user + h->size + 8, MC_POISON, MC_GUARD - 8);
    h->magic = MC_MAGIC;
    h->reported = 0;
}

void *
__wrap_malloc(size_t size)
{
    struct mc_shared *s = mc_shared();
    struct mc_hdr *h = NULL;

    if (s) {
        unsigned bin = MC_BIN(size);
        ObtainSemaphore(&s->sem);
        for (h = s->bins[bin]; h; h = h->next)
            if (h->size == size)
                break;
        if (h) {
            if (h->prev)
                h->prev->next = h->next;
            else
                s->bins[bin] = h->next;
            if (h->next)
                h->next->prev = h->prev;
            h->next = h->prev = NULL;
        }
        ReleaseSemaphore(&s->sem);

        if (h && mc_check(h))
            h->reported = 1;   /* stale/overrun write in a recycled block */
    }

    if (!h) {
        unsigned char *base =
            (unsigned char *)__real_malloc(MC_HDRSIZE + size + MC_GUARD);
        if (!base)
            return NULL;
        h = (struct mc_hdr *)base;
        h->size = size;
        h->ac[0] = __builtin_return_address(0);
        h->ac[1] = __builtin_return_address(1);
        h->next = h->prev = NULL;
        if (s) {
            ObtainSemaphore(&s->sem);
            s->blocks++;
            s->bytes += MC_HDRSIZE + size + MC_GUARD;
            ReleaseSemaphore(&s->sem);
        }
    }

    mc_prepare(h);
    return (char *)h + MC_HDRSIZE;
}

void *
__wrap_calloc(size_t count, size_t size)
{
    size_t total = count * size;
    void *p = __wrap_malloc(total);
    if (p)
        memset(p, 0, total);
    return p;
}

void *
__wrap_realloc(void *ptr, size_t size)
{
    unsigned char *base;
    struct mc_hdr *h;
    void *np;
    size_t copy;

    if (!ptr)
        return __wrap_malloc(size);

    base = (unsigned char *)ptr - MC_HDRSIZE;
    h = (struct mc_hdr *)base;
    if (h->magic == MC_FREED)
        return __wrap_malloc(size);   /* realloc of a freed pointer: just give a block */
    if (h->magic != MC_MAGIC)
        return __real_realloc(ptr, size);

    if (!h->reported)
        mc_check(h);

    np = __wrap_malloc(size);
    if (!np)
        return NULL;
    copy = h->size < size ? h->size : size;
    memcpy(np, ptr, copy);
    __wrap_free(ptr);
    return np;
}

void
__wrap_free(void *ptr)
{
    struct mc_shared *s;
    unsigned char *base;
    struct mc_hdr *h;
    unsigned bin;

    if (!ptr)
        return;

    s = mc_shared();
    base = (unsigned char *)ptr - MC_HDRSIZE;
    h = (struct mc_hdr *)base;

    if (h->magic == MC_FREED) {
        bug("[mchk] DOUBLE FREE p=%p\n", ptr);
        return;
    }
    if (h->magic != MC_MAGIC) {
        /* Unwrapped libc/aligned allocation. */
        __real_free(ptr);
        return;
    }

    if (!h->reported && mc_check(h))
        h->reported = 1;

    h->magic = MC_FREED;

    if (!s) {
        __real_free(base);
        return;
    }

    bin = MC_BIN(h->size);
    ObtainSemaphore(&s->sem);
    h->prev = NULL;
    h->next = s->bins[bin];
    if (s->bins[bin])
        s->bins[bin]->prev = h;
    s->bins[bin] = h;
    ReleaseSemaphore(&s->sem);
}

void
aros_mchk_report(void)
{
    struct mc_shared *s = mc_shared();
    if (s)
        bug("[mchk] pool: blocks=%lu bytes=%lu\n", s->blocks, s->bytes);
}

/* ---- libc string helpers -------------------------------------------------- */

char *
__wrap_strdup(const char *str)
{
    size_t n;
    char *p;
    if (!str)
        return NULL;
    n = strlen(str) + 1;
    p = __wrap_malloc(n);
    if (p)
        memcpy(p, str, n);
    return p;
}

char *
__wrap_strndup(const char *str, size_t n)
{
    size_t len = 0;
    char *p;
    if (!str)
        return NULL;
    while (len < n && str[len])
        len++;
    p = __wrap_malloc(len + 1);
    if (p) {
        memcpy(p, str, len);
        p[len] = 0;
    }
    return p;
}

/* ---- C++ allocations ------------------------------------------------------ */

void *__wrap__Znwm(size_t size) { return __wrap_malloc(size); }
void *__wrap__Znam(size_t size) { return __wrap_malloc(size); }
void *__wrap__ZnwmRKSt9nothrow_t(size_t size, const void *nt) { (void)nt; return __wrap_malloc(size); }
void *__wrap__ZnamRKSt9nothrow_t(size_t size, const void *nt) { (void)nt; return __wrap_malloc(size); }
void __wrap__ZdlPv(void *ptr) { __wrap_free(ptr); }
void __wrap__ZdaPv(void *ptr) { __wrap_free(ptr); }
void __wrap__ZdlPvm(void *ptr, size_t size) { (void)size; __wrap_free(ptr); }
void __wrap__ZdaPvm(void *ptr, size_t size) { (void)size; __wrap_free(ptr); }
void __wrap__ZdlPvRKSt9nothrow_t(void *ptr, const void *nt) { (void)nt; __wrap_free(ptr); }
void __wrap__ZdaPvRKSt9nothrow_t(void *ptr, const void *nt) { (void)nt; __wrap_free(ptr); }

/* ---- aligned allocations -------------------------------------------------- */

int
__wrap_posix_memalign(void **memptr, size_t alignment, size_t size)
{
    if (!memptr)
        return 22; /* EINVAL */
    if (alignment <= 16) {
        void *p = __wrap_malloc(size);
        if (!p)
            return 12; /* ENOMEM */
        *memptr = p;
        return 0;
    }
    return __real_posix_memalign(memptr, alignment, size);
}

void *
__wrap_aligned_alloc(size_t alignment, size_t size)
{
    if (alignment <= 16)
        return __wrap_malloc(size);
    return __real_aligned_alloc(alignment, size);
}

void *
__wrap_malloc_align(size_t size, size_t alignment)
{
    if (alignment <= 16)
        return __wrap_malloc(size);
    return __real_malloc_align(size, alignment);
}
