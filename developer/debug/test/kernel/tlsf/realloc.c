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

/* No memory fits these requests, so they must fail and leave the pool as it is */
static void test_too_large(void)
{
    const IPTR top = (IPTR)1 << (MAX_FLI - 1);
    const IPTR sizes[] =
    {
        MAX_ALLOC_SIZE - 1, MAX_ALLOC_SIZE, MAX_ALLOC_SIZE + 1,
        top, top + 16, 2 * top - 1, 2 * top, 2 * top + 16, 4 * top + 16, 1024 * top + 16,
        ~(IPTR)0 / 2 + 17, ~(IPTR)0 - (~(IPTR)0 >> 7), ~(IPTR)0 - 16, ~(IPTR)0, 0
    };
    _Alignas(SIZE_ALIGN) UBYTE region[REGION_SIZE] = {0};
    struct MemHeaderExt *mhe = (void *)region;
    krnCreateTLSFMemHeader(NULL, 0, region, sizeof(region), MEMF_ANY);
    IPTR initial = tlsf_avail(mhe, 0);
    int fl, sl;

    /* The largest size uses the last list, one byte more would be behind it */
    IPTR size = MAX_ALLOC_SIZE;
    MAPPING_SEARCH(&size, &fl, &sl);
    assert(size == MAX_ALLOC_SIZE && fl == REAL_FLI - 1 && sl == MAX_SLI - 1);

    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i)
    {
        APTR ptr = tlsf_malloc(mhe, sizes[i], NULL);
        assert(!ptr);
        expect_free(mhe, initial);
    }
    tlsf_destroy(mhe);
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

/* Follow all blocks of the pool: links, flags, sizes and the free lists. */
static void check_blocks(const struct MemHeaderExt *mhe)
{
    tlsf_t *tlsf = mhe->mhe_UserData;
    bhdr_t *prev = MEM_TO_BHDR(tlsf->memory_area);
    bhdr_t *end = tlsf->memory_area->end;
    unsigned in_memory = 0, in_lists = 0;

    for (bhdr_t *b = GET_NEXT_BHDR(prev, GET_SIZE(prev)); b != end; b = GET_NEXT_BHDR(b, GET_SIZE(b)))
    {
        assert(b > prev && b < end);
        assert(((IPTR)b->mem & (SIZE_ALIGN - 1)) == 0);
        /* Only a gap in front of an AllocAbs() block has no memory */
        assert(GET_SIZE(b) >= ROUNDUP(sizeof(free_node_t)) || (GET_SIZE(b) == 0 && !FREE_BLOCK(b)));
        assert(GET_SIZE(prev) != 0 || !FREE_BLOCK(b));
        assert(b->header.prev == prev);
        assert(!FREE_PREV_BLOCK(b) == !FREE_BLOCK(prev));
        assert(!(FREE_BLOCK(b) && FREE_BLOCK(prev)));
        in_memory += FREE_BLOCK(b);
        prev = b;
    }
    assert(end->header.prev == prev);
    assert(GET_SIZE(end) == 0 && !FREE_BLOCK(end));
    assert(!FREE_PREV_BLOCK(end) == !FREE_BLOCK(prev));

    for (int fl = 0; fl < REAL_FLI; ++fl)
        for (int sl = 0; sl < MAX_SLI; ++sl)
            for (bhdr_t *b = tlsf->matrix[fl][sl]; b; b = b->free_node.next)
            {
                assert(FREE_BLOCK(b));
                ++in_lists;
            }
    assert(in_lists == in_memory);
}

/* Free a block of "hole" bytes and take "size" bytes at "offset" in it. */
static void test_allocabs(IPTR hole, IPTR offset, IPTR size, BOOL first_in_pool)
{
    _Alignas(SIZE_ALIGN) UBYTE region[REGION_SIZE] = {0};
    struct MemHeaderExt *mhe = (void *)region;
    krnCreateTLSFMemHeader(NULL, 0, region, sizeof(region), MEMF_ANY);
    IPTR initial = tlsf_avail(mhe, 0);
    APTR before = first_in_pool ? NULL : tlsf_malloc(mhe, 256, NULL);
    UBYTE *block = tlsf_malloc(mhe, hole, NULL);
    UBYTE *guard = tlsf_malloc(mhe, 256, NULL);
    assert(block && guard && (first_in_pool || before));
    memset(guard, 0x5a, 256);
    tlsf_freevec(mhe, block);

    UBYTE *mem = tlsf_allocabs(mhe, size, block + offset);
    assert(mem == block + ROUNDDOWN(offset));
    assert(GET_SIZE(MEM_TO_BHDR(mem)) >= block + offset + size - mem);
    check_blocks(mhe);
    APTR again = tlsf_allocabs(mhe, size, block + offset);
    assert(again == NULL);
    memset(mem, 0xa5, block + offset + size - mem);
    check_blocks(mhe);

    /* Release in both orders */
    if (offset & SIZE_ALIGN)
    {
        tlsf_freevec(mhe, before);
        check_blocks(mhe);
        before = NULL;
    }
    tlsf_freevec(mhe, mem);
    check_blocks(mhe);
    for (unsigned i = 0; i < 256; ++i)
        assert(guard[i] == 0x5a);
    tlsf_freevec(mhe, before);
    tlsf_freevec(mhe, guard);
    check_blocks(mhe);
    expect_free(mhe, initial);
    tlsf_destroy(mhe);
}

/* A gap must not get lost while the block in front of it stays in use. */
static void test_allocabs_repeat(void)
{
    _Alignas(SIZE_ALIGN) UBYTE region[REGION_SIZE] = {0};
    struct MemHeaderExt *mhe = (void *)region;
    krnCreateTLSFMemHeader(NULL, 0, region, sizeof(region), MEMF_ANY);
    UBYTE *first = tlsf_malloc(mhe, 256, NULL);
    IPTR before = tlsf_avail(mhe, 0);
    const UBYTE *expected = first + 256 + ROUNDUP(sizeof(hdr_t));
    for (unsigned i = 0; i < 100; ++i)
    {
        UBYTE *block = tlsf_malloc(mhe, 1024, NULL);
        assert(block == expected);
        tlsf_freevec(mhe, block);
        UBYTE *mem = tlsf_allocabs(mhe, 512, block + SIZE_ALIGN);
        assert(mem == block + SIZE_ALIGN);
        check_blocks(mhe);
        tlsf_freevec(mhe, mem);
        check_blocks(mhe);
        expect_free(mhe, before);
    }
    tlsf_freevec(mhe, first);
    tlsf_destroy(mhe);
}

int main(void)
{
    const IPTR header = ROUNDUP(sizeof(hdr_t));
    const IPTR min_block = ROUNDUP(sizeof(bhdr_t));

    test_too_large();
    puts("TLSF size limit passed");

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

    for (int first = 0; first <= 1; ++first)
    {
        for (IPTR offset = 0; offset < 256; offset += 4)
            for (IPTR size = 1; offset + size <= 256; ++size)
                test_allocabs(256, offset, size, first);
        /* A size between two free lists */
        test_allocabs(4096 + SIZE_ALIGN, 0, 4096 + SIZE_ALIGN, first);
    }

    test_allocabs_repeat();

    puts("TLSF realloc accounting and AllocAbs passed");
    return 0;
}
