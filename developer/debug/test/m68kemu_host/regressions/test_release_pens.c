/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#include <stdint.h>
#include <stdio.h>

typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef void *APTR;
struct ColorMap { int fixture_id; };
struct Screen { struct Screen *NextScreen; struct { struct ColorMap *ColorMap; } ViewPort; };
typedef int BOOL;
#define FALSE 0
#define WBENCHSCREEN 1
struct IntuitionBase { struct Screen *FirstScreen; };
struct TagItem { ULONG fixture_tag; };
struct M68KTaskState { int fixture_dummy; };
struct Node { int ln_Type; };
struct List { int fixture_dummy; };
struct M68KPen { struct ColorMap *cm; ULONG pen, count; };
struct M68KFileHandle { struct M68KFileHandle *next; };
#include "release_pens_defs.inc"

struct M68KEmuContext {
    struct M68KPen pens[M68KEMU_MAX_PENS];
    ULONG num_pens;
    struct M68KFileHandle *files, *files_closed;
    struct M68KTaskState tasks[1], orphan;
    struct List more_tasks, gfx_owned;
    UWORD num_notify;
    struct { struct { void *nr_Name; } *nr; } notify[1];
    struct { void *native; } fibs[16], anchors[16];
    void *handles, *own_rps[32], *mem;
    ULONG mem_size;
    int eng_kept, trace_calls;
    struct Screen *plane_screen;
    ULONG plane_base, plane_size, plane_depth;
    void *cbm_screen;
};

static unsigned fixture_failures, fixture_obtains, fixture_total, fixture_frees, fixture_cm_frees;
static unsigned fixture_releases[4][260];
static int fixture_locked, fixture_exiting, fixture_tags_live;
static struct ColorMap fixture_maps[] = {{0}, {1}, {2}, {3}};
static struct Screen fixture_back = {NULL, {&fixture_maps[0]}};
static struct Screen fixture_middle = {&fixture_back, {&fixture_maps[1]}};
static struct Screen fixture_front = {&fixture_middle, {&fixture_maps[2]}};
static struct IntuitionBase fixture_ibase = {&fixture_front};
/* the program's own screen (A0=0x3000), and one opened later by anybody */
static struct Screen fixture_own = {NULL, {&fixture_maps[3]}};
static struct Screen fixture_later = {NULL, {&fixture_maps[3]}};
static BOOL fixture_close_result;
static LONG fixture_wb_close_result;
static unsigned fixture_screen_closes, fixture_wb_closes;
struct IntuitionBase *IntuitionBase = &fixture_ibase;
static struct TagItem fixture_tags = {0x80000000};
static struct { ULONG a[2], d[5]; } fixture_regs = {{1, 0x2000}, {0, 0x92345678, 0x42, 0xfedcba98, 3}};
static LONG fixture_result;

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL: %s\n", #expr); fixture_failures++; } } while (0)
#define THUNK_A(reg) ((void)(cpu), fixture_regs.a[reg])
#define THUNK_D(reg) ((void)(cpu), fixture_regs.d[reg])
#define THUNK_PTR(reg) m68k_to_host_or_shadow(ctx, THUNK_A(reg))
static void *m68k_to_host_or_shadow(struct M68KEmuContext *fixture_context, ULONG fixture_addr)
{
    (void)fixture_context;
    return fixture_addr && fixture_addr <= 4 ? &fixture_maps[fixture_addr - 1] : NULL;
}

static struct TagItem *m68k_to_native_taglist(struct M68KEmuContext *fixture_context, ULONG fixture_addr)
{
    (void)fixture_context;
    if (!fixture_addr) return NULL;
    CHECK(fixture_addr == 0x2000 && !fixture_tags_live);
    fixture_tags_live = 1;
    return &fixture_tags;
}

static LONG ObtainBestPenA(struct ColorMap *fixture_map, ULONG fixture_red, ULONG fixture_green,
                           ULONG fixture_blue, struct TagItem *fixture_native_tags)
{
    CHECK(fixture_regs.a[0] >= 1 && fixture_regs.a[0] <= 4 &&
          fixture_map == &fixture_maps[fixture_regs.a[0] - 1]);
    CHECK(fixture_red == 0x92345678 && fixture_green == 0x42 && fixture_blue == 0xfedcba98);
    CHECK(fixture_regs.a[1] ? fixture_native_tags == &fixture_tags && fixture_tags_live : !fixture_native_tags);
    fixture_obtains++;
    return fixture_result;
}

static LONG ObtainPen(struct ColorMap *fixture_map, ULONG fixture_request, ULONG fixture_red,
                      ULONG fixture_green, ULONG fixture_blue, ULONG fixture_flags)
{
    CHECK(fixture_regs.a[0] >= 1 && fixture_regs.a[0] <= 4 &&
          fixture_map == &fixture_maps[fixture_regs.a[0] - 1]);
    CHECK(fixture_request == fixture_regs.d[0] && fixture_flags == 3);
    CHECK(fixture_red == 0x92345678 && fixture_green == 0x42 && fixture_blue == 0xfedcba98);
    fixture_obtains++;
    return fixture_result;
}

static void ReleasePen(struct ColorMap *fixture_map, ULONG fixture_pen)
{
    CHECK(fixture_exiting ? fixture_locked && !fixture_frees :
          fixture_regs.a[0] >= 1 && fixture_regs.a[0] <= 4 &&
          fixture_map == &fixture_maps[fixture_regs.a[0] - 1] && fixture_pen == fixture_regs.d[0]);
    fixture_total++;
    for (unsigned fixture_index = 0; fixture_index < 4; fixture_index++)
        if (fixture_map == &fixture_maps[fixture_index] && fixture_pen < 260)
            fixture_releases[fixture_index][fixture_pen]++;
}

ULONG LockIBase(ULONG fixture_what)
{
    CHECK(fixture_what == 0 && !fixture_locked && fixture_exiting);
    CHECK(IntuitionBase != NULL);
    if (!IntuitionBase)
        IntuitionBase = &fixture_ibase;
    fixture_locked = 1;
    return 17;
}

void UnlockIBase(ULONG fixture_lock)
{
    CHECK(fixture_lock == 17 && fixture_locked);
    fixture_locked = 0;
}

static void *shadow_lookup(struct M68KEmuContext *fixture_context, ULONG fixture_addr)
{
    (void)fixture_context;
    return fixture_addr == 0x3000 ? &fixture_own : NULL;
}

/* native CloseScreen() frees the ColorMap only when it really closes */
static BOOL CloseScreen(struct Screen *fixture_screen)
{
    CHECK(fixture_screen == &fixture_own && !fixture_exiting);
    fixture_screen_closes++;
    if (fixture_close_result)
        fixture_ibase.FirstScreen = fixture_own.NextScreen;
    return fixture_close_result;
}

static void FreeColorMap(struct ColorMap *fixture_map)
{
    CHECK(!fixture_exiting &&
          (fixture_regs.a[0] == 0 ? fixture_map == NULL :
           fixture_regs.a[0] <= 4 && fixture_map == &fixture_maps[fixture_regs.a[0] - 1]));
    fixture_cm_frees++;
}

/* the Workbench screen is the back one */
static BOOL GetScreenData(void *fixture_buffer, ULONG fixture_size, ULONG fixture_type, struct Screen *fixture_screen)
{
    CHECK(fixture_size == sizeof(struct Screen) && fixture_type == WBENCHSCREEN && !fixture_screen);
    *(struct Screen *)fixture_buffer = fixture_back;
    return 1;
}

static LONG CloseWorkBench(void)
{
    CHECK(!fixture_exiting);
    fixture_wb_closes++;
    return fixture_wb_close_result;
}

#define bug(...) ((void)0)
#define M68KEmu_HeapFree(fixture_context, fixture_addr, fixture_size) ((void)(fixture_addr))
#define note_screen_in_bases(fixture_context, fixture_addr, fixture_add) ((void)(fixture_addr))
#define shadow_find_layout(fixture_name) (fixture_name)
#define shadow_destroy(fixture_context, fixture_layout, fixture_addr) ((void)(fixture_layout), (void)(fixture_addr))
#define m68k_sysrequest_cleanup(fixture_context) ((void)(fixture_context))
#define m68k_port_twins_cleanup(fixture_context) ((void)(fixture_context))
#define m68k_own_rps_cleanup(fixture_context) ((void)(fixture_context))
#define m68k_gfxbase_cleanup(fixture_context) ((void)(fixture_context))
#define m68k_pubscreen_list_release(fixture_context) ((void)(fixture_context))
#define M68KEMU_MAX_TASKS 1
#define DOS_FIB 1
#define IsMinListEmpty(fixture_list) (1)
#define IsListEmpty(fixture_list) (1)
#define RemHead(fixture_list) (NULL)
#define EndNotify(fixture_notify) ((void)(fixture_notify))
#define FreeDosObject(fixture_type, fixture_object) ((void)(fixture_object))
#define MatchEnd(fixture_anchor) ((void)(fixture_anchor))
#define M68KEmu_FreeNestCpus(fixture_context, fixture_task) ((void)(fixture_task))
#define m68k_input_cleanup(fixture_context) ((void)(fixture_context))
#define m68k_audio_cleanup(fixture_context) ((void)(fixture_context))
#define m68k_devices_busy(fixture_context) (0)
#define m68k_devices_cleanup(fixture_context) ((void)(fixture_context))
#define m68k_chipset_close(fixture_context) ((void)(fixture_context))
#define m68k_engine_close(fixture_context) ((void)(fixture_context))
#define m68k_boopsi_cleanup(fixture_context) ((void)(fixture_context))
#define m68k_bitmap_cleanup(fixture_context) ((void)(fixture_context))
#define m68k_iffparse_cleanup(fixture_context) ((void)(fixture_context))
#define m68k_asl_cleanup(fixture_context) ((void)(fixture_context))
#define M68KEmu_SegListsDone(fixture_context) ((void)(fixture_context))
#define m68k_library_table_done(fixture_context) ((void)(fixture_context))
#define m68k_heap_track_done(fixture_context) ((void)(fixture_context))
static void FreeMem(void *fixture_memory, size_t fixture_size)
{
    CHECK(fixture_memory && fixture_size && !fixture_locked);
    fixture_frees++;
}

static void FreeVec(void *fixture_pointer)
{
    CHECK(fixture_pointer == &fixture_tags && fixture_tags_live && fixture_obtains);
    fixture_tags_live = 0;
}

/* screens on the program's own BitMap are not under test here */
static void screen_bitmap_drop(struct M68KEmuContext *fixture_context)
{
    fixture_context->cbm_screen = NULL;
}

#include "release_pens.inc"

enum { FIXTURE_BEST, FIXTURE_RELEASE, FIXTURE_OBTAIN, FIXTURE_FREECM, FIXTURE_CLOSESCREEN, FIXTURE_CLOSEWB };
static struct M68KEmuContext fixture_context;

#define CALL(slot, map_reg, pen_reg, result) do { \
    fixture_regs.a[0] = (map_reg); fixture_regs.d[0] = (pen_reg); \
    fixture_result = (result); \
    CHECK(fixture_thunks[slot](&fixture_context, &fixture_regs) == (IPTR)(result)); \
    CHECK(!fixture_tags_live); \
} while (0)

static void fixture_begin(void)
{
    static const struct M68KEmuContext fixture_empty = { 0 };
    fixture_context = fixture_empty;
    fixture_context.mem = &fixture_context.mem_size;
    fixture_context.mem_size = sizeof(fixture_context.mem_size);
    for (unsigned fixture_map = 0; fixture_map < 4; fixture_map++)
        for (unsigned fixture_pen = 0; fixture_pen < 260; fixture_pen++)
            fixture_releases[fixture_map][fixture_pen] = 0;
    IntuitionBase = &fixture_ibase;
    fixture_obtains = fixture_total = fixture_frees = fixture_cm_frees = 0;
    fixture_screen_closes = fixture_wb_closes = 0;
    fixture_exiting = 0;
    fixture_regs.a[1] = 0;
    fixture_front.ViewPort.ColorMap = &fixture_maps[2];
    fixture_back.NextScreen = NULL;
    fixture_ibase.FirstScreen = &fixture_front;
}

static void fixture_end(void)
{
    fixture_exiting = 1;
    M68KEmu_DestroyContext(&fixture_context);
    CHECK(!fixture_locked && fixture_frees == 2);
}

/* the program's screen is open in front of the others */
static void fixture_open_own(void)
{
    fixture_own.NextScreen = fixture_ibase.FirstScreen;
    fixture_ibase.FirstScreen = &fixture_own;
}

/* a screen opened later gets the ColorMap address that went away */
static void fixture_open_later(void)
{
    fixture_later.NextScreen = fixture_ibase.FirstScreen;
    fixture_ibase.FirstScreen = &fixture_later;
}

static void fixture_counts(void)
{
    fixture_begin();
    fixture_regs.a[1] = 0x2000;
    CALL(FIXTURE_BEST, 1, 0, 7);
    fixture_regs.a[1] = 0;
    CALL(FIXTURE_BEST, 1, 0, 7);
    CALL(FIXTURE_OBTAIN, 1, UINT32_MAX, 7);
    CALL(FIXTURE_RELEASE, 2, 7, 0);
    CALL(FIXTURE_RELEASE, 1, 7, 0);
    CALL(FIXTURE_OBTAIN, 1, 8, 8);
    CALL(FIXTURE_OBTAIN, 2, 7, 7);
    CALL(FIXTURE_RELEASE, 1, 8, 0);
    CALL(FIXTURE_OBTAIN, 3, 7, 7);
    CALL(FIXTURE_BEST, 1, 0, -1);
    CALL(FIXTURE_OBTAIN, 1, UINT32_MAX, -1);
    CHECK(fixture_obtains == 8 && fixture_total == 3);

    fixture_front.ViewPort.ColorMap = &fixture_maps[3];
    fixture_end();
    CHECK(fixture_total == 6);
    CHECK(fixture_releases[0][7] == 3 && fixture_releases[1][7] == 2);
    CHECK(fixture_releases[0][8] == 1 && fixture_releases[2][7] == 0);
}

/* pens left on the program's own screen go with it when it closes */
static void fixture_closed_screen(void)
{
    fixture_begin();
    fixture_open_own();
    CALL(FIXTURE_OBTAIN, 4, 5, 5);
    CALL(FIXTURE_BEST, 4, 0, 5);
    CALL(FIXTURE_OBTAIN, 1, 6, 6);
    fixture_regs.a[0] = 0x3000;
    fixture_close_result = 1;
    /* CloseScreen() returns the native result to the program */
    CHECK(fixture_thunks[FIXTURE_CLOSESCREEN](&fixture_context, &fixture_regs) == 1);
    CHECK(fixture_screen_closes == 1 && fixture_ibase.FirstScreen == &fixture_front);
    fixture_open_later();
    fixture_end();
    CHECK(fixture_releases[3][5] == 0);
    CHECK(fixture_releases[0][6] == 1 && fixture_total == 1);
}

/* a close native refuses keeps the screen, its ColorMap and the pens */
static void fixture_refused_close(void)
{
    fixture_begin();
    fixture_open_own();
    CALL(FIXTURE_OBTAIN, 4, 5, 5);
    CALL(FIXTURE_OBTAIN, 4, 5, 5);
    fixture_regs.a[0] = 0x3000;
    fixture_close_result = 0;
    CHECK(fixture_thunks[FIXTURE_CLOSESCREEN](&fixture_context, &fixture_regs) == 0);
    CHECK(fixture_screen_closes == 1 && fixture_ibase.FirstScreen == &fixture_own);
    fixture_end();
    CHECK(fixture_releases[3][5] == 2 && fixture_total == 2);
}

/* the same for a ColorMap the program frees itself */
static void fixture_freed_colormap(void)
{
    fixture_begin();
    CALL(FIXTURE_OBTAIN, 4, 3, 3);
    CALL(FIXTURE_OBTAIN, 2, 3, 3);
    CALL(FIXTURE_FREECM, 4, 0, 0);
    CHECK(fixture_cm_frees == 1);
    fixture_open_later();
    fixture_end();
    CHECK(fixture_releases[3][3] == 0);
    CHECK(fixture_releases[1][3] == 1 && fixture_total == 1);
}

/* and for the Workbench screen once CloseWorkBench() closed it: here a
   reopened one has the old address */
static void fixture_closed_workbench(void)
{
    fixture_begin();
    CALL(FIXTURE_OBTAIN, 1, 4, 4);
    CALL(FIXTURE_OBTAIN, 2, 4, 4);
    fixture_wb_close_result = 0;
    CHECK(fixture_thunks[FIXTURE_CLOSEWB](&fixture_context, &fixture_regs) == 0);
    CALL(FIXTURE_OBTAIN, 1, 9, 9);
    fixture_wb_close_result = 1;
    CHECK(fixture_thunks[FIXTURE_CLOSEWB](&fixture_context, &fixture_regs) == 1);
    CHECK(fixture_wb_closes == 2);
    fixture_end();
    CHECK(fixture_releases[0][4] == 0 && fixture_releases[0][9] == 0);
    CHECK(fixture_releases[1][4] == 1 && fixture_total == 1);
}

/* NULL ColorMap arguments must not call native pen routines or corrupt tracking */
static void fixture_null_colormap(void)
{
    fixture_begin();
    CALL(FIXTURE_OBTAIN, 1, 2, 2);
    fixture_regs.a[1] = 0x2000;
    CALL(FIXTURE_BEST, 0, 0, -1);
    fixture_regs.a[1] = 0;
    CALL(FIXTURE_OBTAIN, 0, 2, -1);
    CALL(FIXTURE_RELEASE, 0, 2, 0);
    CALL(FIXTURE_FREECM, 0, 0, 0);
    CHECK(fixture_obtains == 1 && fixture_total == 0 && fixture_cm_frees == 1);
    CHECK(fixture_context.num_pens == 1);
    fixture_end();
    CHECK(fixture_releases[0][2] == 1 && fixture_total == 1);
    CHECK(fixture_context.num_pens == 0);
}

/* Table tracks up to 256 distinct (ColorMap, pen) pairs; 257th is untracked */
static void fixture_capacity_256(void)
{
    fixture_begin();
    for (ULONG pen = 0; pen < 257; pen++)
        CALL(FIXTURE_OBTAIN, 1, pen, (LONG)pen);
    CHECK(fixture_obtains == 257);
    CHECK(fixture_context.num_pens == 256);
    fixture_end();
    CHECK(fixture_total == 256);
    for (ULONG pen = 0; pen < 256; pen++)
        CHECK(fixture_releases[0][pen] == 1);
    CHECK(fixture_releases[0][256] == 0);
    CHECK(fixture_context.num_pens == 0);
}

/* Count saturates at UINT32_MAX, cleanup is idempotent, and NULL IntuitionBase is safe */
static void fixture_saturation_and_cleanup_guards(void)
{
    fixture_begin();
    CALL(FIXTURE_OBTAIN, 1, 5, 5);
    fixture_context.pens[0].count = UINT32_MAX;
    CALL(FIXTURE_OBTAIN, 1, 5, 5);
    CHECK(fixture_context.pens[0].count == UINT32_MAX);
    fixture_context.pens[0].count = 2;
    fixture_end();
    CHECK(fixture_releases[0][5] == 2 && fixture_total == 2);
    CHECK(fixture_context.num_pens == 0);

    /* Calling m68k_pens_cleanup() a second time releases nothing further */
    m68k_pens_cleanup(&fixture_context);
    CHECK(fixture_total == 2 && !fixture_locked);

    /* NULL IntuitionBase clears tracked entries without calling LockIBase() */
    fixture_begin();
    CALL(FIXTURE_OBTAIN, 1, 6, 6);
    IntuitionBase = NULL;
    fixture_end();
    CHECK(fixture_total == 0 && fixture_context.num_pens == 0 && !fixture_locked);
    IntuitionBase = &fixture_ibase;
}

int main(void)
{
    fixture_counts();
    fixture_closed_screen();
    fixture_refused_close();
    fixture_freed_colormap();
    fixture_closed_workbench();
    fixture_null_colormap();
    fixture_capacity_256();
    fixture_saturation_and_cleanup_guards();
    printf("Pens at exit: %u checks failed\n", fixture_failures);
    return fixture_failures != 0;
}
