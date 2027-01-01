/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AROS_LIBFUNC_INIT
#define AROS_LIBFUNC_EXIT
#define DEBUG_COPYIEVENT(x) ((void)0)

#include "cxintern.h"

/* Allocation ledger tracking AllocVec/FreeVec and AllocMem/FreeMem separately */
enum { KIND_VEC = 1, KIND_MEM = 2 };

#define MAX_TRACKED 256
struct AllocRec {
    void *ptr;
    size_t size;
    int kind;
    int live;
};

static struct AllocRec ledger[MAX_TRACKED];
static int alloc_vec_calls = 0;
static int free_vec_calls = 0;
static int alloc_mem_calls = 0;
static int free_mem_calls = 0;
static int bad_frees = 0;
static int dispose_msg_calls = 0;

static APTR host_AllocVec(ULONG size, ULONG flags)
{
    void *p = (flags & MEMF_CLEAR) ? calloc(1, size ? size : 1) : malloc(size ? size : 1);
    assert(p != NULL);
    for (int i = 0; i < MAX_TRACKED; i++) {
        if (ledger[i].ptr == NULL) {
            ledger[i].ptr = p;
            ledger[i].size = size;
            ledger[i].kind = KIND_VEC;
            ledger[i].live = 1;
            alloc_vec_calls++;
            return p;
        }
    }
    abort();
}

static void host_FreeVec(APTR p)
{
    if (p == NULL)
        return;
    for (int i = 0; i < MAX_TRACKED; i++) {
        if (ledger[i].ptr == p) {
            if (!ledger[i].live || ledger[i].kind != KIND_VEC) {
                fprintf(stderr, "BAD FreeVec(%p): live=%d kind=%d\n", p, ledger[i].live, ledger[i].kind);
                bad_frees++;
                return;
            }
            ledger[i].live = 0;
            ledger[i].ptr = NULL;
            free_vec_calls++;
            free(p);
            return;
        }
    }
    fprintf(stderr, "FOREIGN FreeVec(%p): not allocated by commodities\n", p);
    bad_frees++;
}

static APTR host_AllocMem(ULONG size, ULONG flags)
{
    void *p = (flags & MEMF_CLEAR) ? calloc(1, size ? size : 1) : malloc(size ? size : 1);
    assert(p != NULL);
    for (int i = 0; i < MAX_TRACKED; i++) {
        if (ledger[i].ptr == NULL) {
            ledger[i].ptr = p;
            ledger[i].size = size;
            ledger[i].kind = KIND_MEM;
            ledger[i].live = 1;
            alloc_mem_calls++;
            return p;
        }
    }
    abort();
}

static void host_FreeMem(APTR p, ULONG size)
{
    if (p == NULL)
        return;
    for (int i = 0; i < MAX_TRACKED; i++) {
        if (ledger[i].ptr == p) {
            if (!ledger[i].live || ledger[i].kind != KIND_MEM || ledger[i].size != size) {
                fprintf(stderr, "BAD FreeMem(%p, %lu)\n", p, (unsigned long)size);
                bad_frees++;
                return;
            }
            ledger[i].live = 0;
            ledger[i].ptr = NULL;
            free_mem_calls++;
            free(p);
            return;
        }
    }
    fprintf(stderr, "FOREIGN FreeMem(%p, %lu)\n", p, (unsigned long)size);
    bad_frees++;
}

static void host_AddTail(struct List *list, struct Node *node)
{
    node->ln_Succ = (struct Node *)&list->lh_Tail;
    node->ln_Pred = list->lh_TailPred;
    list->lh_TailPred->ln_Succ = node;
    list->lh_TailPred = node;
}

static void host_DisposeCxMsg(CxMsg *msg)
{
    ++dispose_msg_calls;
    (void)msg;
}

#define AllocVec(s, f)     host_AllocVec((s), (f))
#define FreeVec(p)         host_FreeVec((p))
#define AllocMem(s, f)     host_AllocMem((s), (f))
#define FreeMem(p, s)      host_FreeMem((p), (s))
#define AddTail(l, n)      host_AddTail((l), (n))
#define DisposeCxMsg(m)    host_DisposeCxMsg((m))

BOOL CopyInputEvent(struct InputEvent *from, struct InputEvent *to, struct CommoditiesBase *CxBase);

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#include "extracted.inc"
#pragma GCC diagnostic pop

static struct CommoditiesBase CxBaseInst;
static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAILED: %s\n", #cond); \
        failures++; \
    } \
} while (0)

static void reset_env(void)
{
    memset(&CxBaseInst, 0, sizeof(CxBaseInst));
    NEWLIST(&CxBaseInst.cx_GeneratedInputEvents);
    CxBaseInst.cx_EventExtra = &CxBaseInst.cx_IEvents;
    memset(ledger, 0, sizeof(ledger));
    alloc_vec_calls = 0;
    free_vec_calls = 0;
    alloc_mem_calls = 0;
    free_mem_calls = 0;
    bad_frees = 0;
    dispose_msg_calls = 0;
}

static void release_previous_cycle(void)
{
    struct Node *node, *succ;

    ForeachNodeSafe(&CxBaseInst.cx_GeneratedInputEvents, node, succ) {
        struct GeneratedInputEvent *tempEvent;
        tempEvent = (struct GeneratedInputEvent *)(((UBYTE *)node) - offsetof(struct GeneratedInputEvent, node));
        FreeCxStructure(tempEvent, CX_INPUTEVENT, (struct Library *)&CxBaseInst);
    }
    CxBaseInst.cx_IEvents = NULL;
    CxBaseInst.cx_EventExtra = &CxBaseInst.cx_IEvents;
    NEWLIST(&CxBaseInst.cx_GeneratedInputEvents);
}

static int count_live(int kind)
{
    int n = 0;
    for (int i = 0; i < MAX_TRACKED; i++) {
        if (ledger[i].live && ledger[i].kind == kind)
            n++;
    }
    return n;
}

int main(void)
{
    static struct IENewTablet caller_newtablet = { .ient_TabletX = 500, .ient_TabletY = 600, .ient_RangeX = 32767, .ient_RangeY = 32767 };
    static struct IEPointerPixel caller_pixel = { .iepp_Position = { 100, 200 } };
    static struct IEPointerTablet caller_tablet = { .iept_Range = { 1000, 1000 }, .iept_Value = { 250, 500 }, .iept_Pressure = 10 };
    static ULONG caller_foreign = 0xDEADBEEFUL;

    /* 1. ProduceEvent cycle with one event per subclass + foreign rewrite test */
    reset_env();

    struct InputEvent ev_newtab = { .ie_Class = IECLASS_NEWPOINTERPOS, .ie_SubClass = IESUBCLASS_NEWTABLET, .ie_EventAddress = &caller_newtablet };
    struct InputEvent ev_pixel  = { .ie_Class = IECLASS_NEWPOINTERPOS, .ie_SubClass = IESUBCLASS_PIXEL,     .ie_EventAddress = &caller_pixel };
    struct InputEvent ev_tab    = { .ie_Class = IECLASS_NEWPOINTERPOS, .ie_SubClass = IESUBCLASS_TABLET,    .ie_EventAddress = &caller_tablet };
    struct InputEvent ev_compat = { .ie_Class = IECLASS_NEWPOINTERPOS, .ie_SubClass = IESUBCLASS_COMPATIBLE,.ie_EventAddress = &caller_foreign };
    struct InputEvent ev_mouse  = { .ie_Class = IECLASS_RAWMOUSE,      .ie_SubClass = 0,                    .ie_EventAddress = &caller_foreign };

    typedef struct InputEvent *InputEventPtr;
    const InputEventPtr inputs[5] = { &ev_newtab, &ev_pixel, &ev_tab, &ev_compat, &ev_mouse };
    for (int i = 0; i < 5; i++) {
        CxMsg msg = { .cxm_Data = inputs[i] };
        ProduceEvent(&msg, &CxBaseInst);
    }

    CHECK(alloc_mem_calls == 5);
    CHECK(alloc_vec_calls == 3); /* NEWTABLET, PIXEL, TABLET only */
    CHECK(count_live(KIND_VEC) == 3);
    CHECK(count_live(KIND_MEM) == 5);

    /* Downstream handler (Intuition style) rewrites produced events in place */
    struct InputEvent *out = CxBaseInst.cx_IEvents;
    /* [0] NEWTABLET -> Intuition rewrites Class = IECLASS_RAWMOUSE, SubClass = 0, and even changes Address */
    CHECK(out != NULL && out->ie_EventAddress != &caller_newtablet);
    if (out == NULL)
        return EXIT_FAILURE;
    out->ie_Class = IECLASS_RAWMOUSE;
    out->ie_SubClass = 0;
    out->ie_X = 123;
    out->ie_Y = 456;
    out->ie_EventAddress = &caller_foreign;

    /* [1] PIXEL -> Intuition rewrites Class = IECLASS_RAWMOUSE, Code = IECODE_NOBUTTON */
    out = out->ie_NextEvent;
    CHECK(out != NULL && out->ie_EventAddress != &caller_pixel);
    if (out == NULL)
        return EXIT_FAILURE;
    out->ie_Class = IECLASS_RAWMOUSE;
    out->ie_Code = IECODE_NOBUTTON;

    /* [2] TABLET -> downstream rewrites Class = IECLASS_NULL, SubClass = 99 */
    out = out->ie_NextEvent;
    CHECK(out != NULL && out->ie_EventAddress != &caller_tablet);
    if (out == NULL)
        return EXIT_FAILURE;
    out->ie_Class = IECLASS_NULL;
    out->ie_SubClass = 99;

    /* [3] COMPATIBLE (no AllocVec) -> stays IECLASS_NEWPOINTERPOS, downstream rewrites SubClass = IESUBCLASS_NEWTABLET */
    out = out->ie_NextEvent;
    CHECK(out != NULL && out->ie_EventAddress == &caller_foreign);
    if (out == NULL)
        return EXIT_FAILURE;
    out->ie_SubClass = IESUBCLASS_NEWTABLET;

    /* [4] RAWMOUSE (no AllocVec) -> downstream rewrites into IECLASS_NEWPOINTERPOS + IESUBCLASS_NEWTABLET */
    out = out->ie_NextEvent;
    CHECK(out != NULL && out->ie_EventAddress == &caller_foreign);
    if (out == NULL)
        return EXIT_FAILURE;
    out->ie_Class = IECLASS_NEWPOINTERPOS;
    out->ie_SubClass = IESUBCLASS_NEWTABLET;
    CHECK(out->ie_NextEvent == NULL);

    /* Next CxTree() call frees previous cycle */
    release_previous_cycle();

    CHECK(free_vec_calls == alloc_vec_calls);
    CHECK(free_mem_calls == alloc_mem_calls);
    CHECK(count_live(KIND_VEC) == 0);
    CHECK(count_live(KIND_MEM) == 0);
    CHECK(bad_frees == 0);

    /* 2. CX_MESSAGE / CXM_DOUBLE path (SendFunc/TransFunc/AddIEvents) */
    reset_env();
    CxMsg *dmsg = (CxMsg *)AllocCxStructure(CX_MESSAGE, CXM_DOUBLE, (struct Library *)&CxBaseInst);
    CHECK(dmsg != NULL && dmsg->cxm_Data != NULL);
    if (dmsg == NULL)
        return EXIT_FAILURE;
    CHECK(CopyInputEvent(&ev_newtab, dmsg->cxm_Data, &CxBaseInst) == TRUE);
    CHECK(alloc_vec_calls == 2); /* CxMsg (1) + IENewTablet payload (1) */
    dmsg->cxm_Data->ie_Class = IECLASS_RAWMOUSE;
    dmsg->cxm_Data->ie_EventAddress = &caller_foreign;
    FreeCxStructure(dmsg, CX_MESSAGE, (struct Library *)&CxBaseInst);

    CHECK(free_vec_calls == 2); /* CxMsg itself (1) + payload (1) -> wait: AllocVec count includes CxMsg! */
    CHECK(count_live(KIND_VEC) == 0);
    CHECK(count_live(KIND_MEM) == 0);
    CHECK(bad_frees == 0);

    if (failures) {
        fprintf(stderr, "TOTAL FAILURES: %d (alloc_vec=%d free_vec=%d live_vec=%d bad_frees=%d)\n",
                failures, alloc_vec_calls, free_vec_calls, count_live(KIND_VEC), bad_frees);
        return EXIT_FAILURE;
    }
    printf("PASS: commodities_event_leak_host (alloc_vec==free_vec, 0 leaks, 0 bad frees)\n");
    return EXIT_SUCCESS;
}
