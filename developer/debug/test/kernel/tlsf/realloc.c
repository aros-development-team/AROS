/* Host regression test for rom/kernel/tlsf.c.
 * "make test-kernel-tlsf" (part of "make test-host") builds it as
 * bin/<host>/gen/host/developer/debug/test/kernel/tlsf/tlsf-realloc and runs
 * it. By hand, from the repository root, with the include directory from an
 * AROS build and AddressSanitizer:
 *   d=developer/debug/test/kernel/tlsf
 *   cc -std=gnu11 -O1 -g -fsanitize=address -I"$d/include" \
 *      -idirafter "$AROS_INCLUDE" "$d/realloc.c" -o tlsf-realloc-test
 *   ./tlsf-realloc-test
 */
#ifdef NDEBUG
#error This test requires assertions.
#endif

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#define KERNEL_BASE_H
#include "../../../../../rom/kernel/tlsf.c"

APTR AllocMem(IPTR size, ULONG flags)
{
    (void)flags;
    return malloc(size);
}

void FreeMem(APTR ptr, IPTR size)
{
    (void)size;
    free(ptr);
}

void ObtainSemaphore(struct SignalSemaphore *semaphore)
{
    (void)semaphore;
    assert(0);
}

void ReleaseSemaphore(struct SignalSemaphore *semaphore)
{
    (void)semaphore;
    assert(0);
}

void CopyMemQuick(const APTR src, APTR dst, IPTR size)
{
    memcpy(dst, src, size);
}

APTR OpenResource(CONST_STRPTR name)
{
    (void)name;
    return NULL;
}

APTR FindTask(CONST_STRPTR name)
{
    (void)name;
    return NULL;
}

ULONG KrnBacktraceFromFrame(APTR frame, APTR *pcs, ULONG count)
{
    (void)frame;
    (void)pcs;
    (void)count;
    return 0;
}

int krnBug(const char *format, va_list args, APTR kernelBase)
{
    (void)kernelBase;
    return vfprintf(stderr, format, args);
}

#define REGION_SIZE (64 * 1024)

static void expect_free(struct MemHeaderExt *mhe, IPTR expected)
{
    IPTR actual = tlsf_avail(mhe, 0);
    if (actual != expected)
        fprintf(stderr, "expected free=%lu, got %lu\n", (unsigned long)expected, (unsigned long)actual);
    assert(actual == expected);
    assert(mhe->mhe_MemHeader.mh_Free == actual);
}

static void test_grow(IPTR amount, IPTR actual_growth)
{
    _Alignas(SIZE_ALIGN) UBYTE region[REGION_SIZE] = {0};
    struct MemHeaderExt *mhe = (void *)region;
    krnCreateTLSFMemHeader(NULL, 0, region, sizeof(region), MEMF_ANY);
    IPTR initial = tlsf_avail(mhe, 0);
    UBYTE *first = tlsf_malloc(mhe, 256, NULL);
    APTR neighbor = tlsf_malloc(mhe, 256, NULL);
    APTR guard = tlsf_malloc(mhe, 256, NULL);
    assert(first && neighbor && guard);
    assert(GET_NEXT_BHDR(MEM_TO_BHDR(first), 256) == MEM_TO_BHDR(neighbor));
    memset(first, 0x5a, 256);
    tlsf_freevec(mhe, neighbor);
    IPTR before = tlsf_avail(mhe, 0);
    assert(tlsf_realloc(mhe, first, 256 + amount) == first);
    assert(GET_SIZE(MEM_TO_BHDR(first)) == 256 + actual_growth);
    expect_free(mhe, before - actual_growth);
    for (unsigned i = 0; i < 256; ++i)
        assert(first[i] == 0x5a);
    tlsf_freevec(mhe, first);
    tlsf_freevec(mhe, guard);
    expect_free(mhe, initial);
    tlsf_destroy(mhe);
}

static void test_move(void)
{
    _Alignas(SIZE_ALIGN) UBYTE region[REGION_SIZE] = {0};
    struct MemHeaderExt *mhe = (void *)region;
    krnCreateTLSFMemHeader(NULL, 0, region, sizeof(region), MEMF_ANY);
    IPTR initial = tlsf_avail(mhe, 0);
    UBYTE *first = tlsf_malloc(mhe, 256, NULL);
    APTR guard = tlsf_malloc(mhe, 256, NULL);
    assert(first && guard);
    memset(first, 0x5a, 256);
    IPTR before = tlsf_avail(mhe, 0);
    UBYTE *replacement = tlsf_realloc(mhe, first, 512);
    assert(replacement && replacement != first);
    expect_free(mhe, before - 256);
    for (unsigned i = 0; i < 256; ++i)
        assert(replacement[i] == 0x5a);
    tlsf_freevec(mhe, replacement);
    tlsf_freevec(mhe, guard);
    expect_free(mhe, initial);
    tlsf_destroy(mhe);
}

static void test_shrink(IPTR from, IPTR to, IPTR expected_size, BOOL busy_next)
{
    _Alignas(SIZE_ALIGN) UBYTE region[REGION_SIZE] = {0};
    struct MemHeaderExt *mhe = (void *)region;
    krnCreateTLSFMemHeader(NULL, 0, region, sizeof(region), MEMF_ANY);
    IPTR initial = tlsf_avail(mhe, 0);
    UBYTE *first = tlsf_malloc(mhe, from, NULL);
    APTR guard = busy_next ? tlsf_malloc(mhe, 256, NULL) : NULL;
    assert(first && (!busy_next || guard));
    memset(first, 0x5a, from);

    IPTR before = tlsf_avail(mhe, 0);
    IPTR old_size = GET_SIZE(MEM_TO_BHDR(first));
    assert(tlsf_realloc(mhe, first, to) == first);
    assert(GET_SIZE(MEM_TO_BHDR(first)) == expected_size);
    expect_free(mhe, before + old_size - expected_size);
    for (IPTR i = 0; i < to; ++i)
        assert(first[i] == 0x5a);

    if (guard)
        tlsf_freevec(mhe, guard);
    tlsf_freevec(mhe, first);
    expect_free(mhe, initial);
    tlsf_destroy(mhe);
}

int main(void)
{
    const IPTR header = ROUNDUP(sizeof(hdr_t));
    const IPTR min_block = ROUNDUP(sizeof(bhdr_t));

    for (int busy = 0; busy <= 1; ++busy)
    {
        test_shrink(100, 50, ROUNDUP(50), busy);
        test_shrink(256, 256, 256, busy);
        test_shrink(256, 256 - header, 256, busy);
        test_shrink(256, 256 - min_block, 256 - min_block, busy);
    }
    test_grow(128, 128);
    test_grow(256 + header, 256 + header);
    test_grow(256, 256 + header);
    test_move();

    puts("TLSF realloc accounting passed (12 cases)");
    return 0;
}
