/*
    Copyright (C) 2026, The AROS Development Team.
    All rights reserved.

    Checks what Busy.mcc draws, without user interaction: stripes of eight
    pixels in two pens, which move by one pixel with every MUIM_Busy_Move.
    Every pixel of the first and the last row is compared through more than
    one period of 16 moves, for a bar that ends with a whole stripe and for
    one that does not. The pixel next to the bar has to stay as it was.

    It also prints the time of 500 MUIM_Busy_Move calls on a wide bar.
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <proto/timer.h>
#include <clib/alib_protos.h>
#include <libraries/mui.h>
#include <mui/Busy_mcc.h>

#include <stdio.h>

#define MOVES 20

struct Library *MUIMasterBase;
struct Device *TimerBase;

static struct MsgPort *tport;
static struct timerequest *treq;
static Object *app;
static int failures;

static void check(BOOL ok, const char *what)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

/* Whether one row has the stripes of a bar that was moved pos times */
static BOOL row_ok(Object *obj, WORD y, int pos)
{
    LONG pen[2] = { -1, -1 };
    WORD x;

    for (x = 0; x < _mwidth(obj); x++)
    {
        int stripe = ((x + pos) / 8) % 2;
        LONG p = ReadPixel(_rp(obj), _mleft(obj) + x, y);

        if (pen[stripe] == -1)
            pen[stripe] = p;
        if (p != pen[stripe])
        {
            printf("      pixel %d of %d after %d moves\n", x, _mwidth(obj), pos);
            return FALSE;
        }
    }
    return pen[0] != pen[1];
}

static void check_bar(Object *obj, const char *what)
{
    LONG beside = ReadPixel(_rp(obj), _mright(obj) + 1, _mtop(obj));
    BOOL ok = TRUE, kept = TRUE;
    int pos;

    printf("%s, %d pixels\n", what, _mwidth(obj));
    for (pos = 0; pos <= MOVES && ok; pos++)
    {
        if (pos)
            DoMethod(obj, MUIM_Busy_Move);
        ok = row_ok(obj, _mtop(obj), pos) && row_ok(obj, _mbottom(obj), pos);
        if (ReadPixel(_rp(obj), _mright(obj) + 1, _mtop(obj)) != beside)
            kept = FALSE;
    }
    check(ok, "the stripes are where they belong");
    check(kept, "the pixel beside the bar is left alone");
}

static int cleanup(int rc)
{
    if (app)
        MUI_DisposeObject(app);
    if (TimerBase)
        CloseDevice(&treq->tr_node);
    if (treq)
        DeleteIORequest(&treq->tr_node);
    if (tport)
        DeleteMsgPort(tport);
    if (MUIMasterBase)
        CloseLibrary(MUIMasterBase);
    return rc;
}

static Object *bar(int width)
{
    return HGroup,
        Child, BusyObject,
            MUIA_FixWidth, width, MUIA_FixHeight, 16,
        End,
        Child, HSpace(0),
    End;
}

static Object *bar_of(Object *group)
{
    struct List *list = NULL;
    Object *state;

    get(group, MUIA_Group_ChildList, &list);
    state = (Object *)list->lh_Head;
    return NextObject(&state);
}

int main(void)
{
    Object *wnd, *g_whole, *g_part, *whole, *part;
    struct EClockVal t0, t1;
    ULONG rate;
    ULONG sigs = 0;
    int i;

    MUIMasterBase = OpenLibrary((CONST_STRPTR)"muimaster.library", 0);
    tport = CreateMsgPort();
    treq = (struct timerequest *)CreateIORequest(tport, sizeof(*treq));
    if (treq && !OpenDevice((CONST_STRPTR)"timer.device", UNIT_MICROHZ, &treq->tr_node, 0))
        TimerBase = treq->tr_node.io_Device;
    if (!MUIMasterBase || !TimerBase)
    {
        printf("cannot open muimaster.library or timer.device\n");
        return cleanup(RETURN_FAIL);
    }

    app = ApplicationObject,
        SubWindow, wnd = WindowObject,
            MUIA_Window_Title, "busydraw",
            WindowContents, VGroup,
                Child, g_whole = bar(600),
                Child, g_part = bar(61),
            End,
        End,
    End;
    if (!app)
    {
        printf("cannot create the application (Busy.mcc missing?)\n");
        return cleanup(RETURN_FAIL);
    }
    whole = bar_of(g_whole);
    part = bar_of(g_part);

    /* Only this program moves the bars */
    set(whole, MUIA_Busy_Speed, MUIV_Busy_Speed_Off);
    set(part, MUIA_Busy_Speed, MUIV_Busy_Speed_Off);

    set(wnd, MUIA_Window_Open, TRUE);
    for (i = 0; i < 10; i++)
    {
        Delay(1);
        DoMethod(app, MUIM_Application_NewInput, (IPTR)&sigs);
    }
    if (!XGET(wnd, MUIA_Window_Open))
    {
        printf("cannot open the window\n");
        return cleanup(RETURN_FAIL);
    }

    check_bar(whole, "a bar of whole stripes at the start");
    check_bar(part, "a bar that ends within a stripe");

    ReadEClock(&t0);
    for (i = 0; i < 500; i++)
        DoMethod(whole, MUIM_Busy_Move);
    rate = ReadEClock(&t1);
    printf("INFO: 500 moves of a %d pixel bar: %lu ms\n", (int)_mwidth(whole),
           (unsigned long)((UQUAD)(t1.ev_lo - t0.ev_lo) * 1000 / rate));

    printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
    return cleanup(failures ? RETURN_FAIL : RETURN_OK);
}
