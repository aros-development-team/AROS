/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Reject a list entry in the construct hook. No window is required.
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <utility/hooks.h>
#include <libraries/mui.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <clib/alib_protos.h>
#include <stdio.h>

static ULONG calls, fail_at, live, failures;
static APTR last_removed;

static IPTR Construct(const struct Hook *hook, APTR pool, APTR entry)
{
    if (++calls == fail_at)
        return 0;
    live++;
    return (IPTR)entry;
}

static IPTR Destruct(const struct Hook *hook, APTR pool, APTR entry)
{
    live--;
    last_removed = entry;
    return 0;
}

static void Check(BOOL ok, CONST_STRPTR what)
{
    if (!ok)
    {
        fputs("FAIL ", stdout);
        puts(what);
        failures++;
    }
}

static APTR Entry(Object *list, LONG pos)
{
    APTR entry = NULL;

    DoMethod(list, MUIM_List_GetEntry, pos, (IPTR)&entry);
    return entry;
}

int main(void)
{
    struct Hook construct = {0}, destruct = {0};
    APTR original[] = { "A", "B", "C", NULL };
    APTR batch[] = { "X", "Y", "Z", NULL };
    LONG positions[] = { MUIV_List_Insert_Top, 1, MUIV_List_Insert_Bottom,
        MUIV_List_Insert_Active, MUIV_List_Insert_Sorted };
    Object *list;
    ULONG i;

    construct.h_Entry = HookEntry;
    construct.h_SubEntry = (HOOKFUNC)Construct;
    destruct.h_Entry = HookEntry;
    destruct.h_SubEntry = (HOOKFUNC)Destruct;
    list = ListObject,
        MUIA_List_ConstructHook, (IPTR)&construct,
        MUIA_List_DestructHook, (IPTR)&destruct,
        End;
    if (!list)
        return RETURN_FAIL;

    DoMethod(list, MUIM_List_InsertSingle, (IPTR)original[0], MUIV_List_Insert_Top);
    DoMethod(list, MUIM_List_Clear);
    fail_at = calls + 1;
    Check(DoMethod(list, MUIM_List_InsertSingle, (IPTR)batch[0],
        MUIV_List_Insert_Top) == (IPTR)-1, "reject first entry after clear");
    Check(live == 0 && XGET(list, MUIA_List_Entries) == 0, "still empty");

    Check(DoMethod(list, MUIM_List_Insert, (IPTR)original, -1,
        MUIV_List_Insert_Bottom) == 2, "insert after failure");
    set(list, MUIA_List_Active, 1);

    for (i = 0; i < sizeof(positions) / sizeof(positions[0]); i++)
    {
        ULONG n;

        for (n = 1; n <= 3; n++)
        {
            last_removed = NULL;
            fail_at = calls + n;
            Check(DoMethod(list, MUIM_List_Insert, (IPTR)batch, 3,
                positions[i]) == (IPTR)-1, "reject batch");
            Check(calls == fail_at && live == 3, "balanced constructs");
            Check(last_removed == (n > 1 ? batch[0] : NULL), "reverse cleanup");
            Check(XGET(list, MUIA_List_Entries) == 3, "count unchanged");
            Check(XGET(list, MUIA_List_Active) == 1, "active unchanged");
            Check(Entry(list, 0) == original[0] && Entry(list, 1) == original[1]
                && Entry(list, 2) == original[2], "order unchanged");
        }
    }

    Check(DoMethod(list, MUIM_List_Insert, (IPTR)batch, 3, 1) == 3, "retry");
    Check(live == 6 && XGET(list, MUIA_List_Entries) == 6, "retry count");
    Check(Entry(list, 1) == batch[0] && Entry(list, 3) == batch[2]
        && Entry(list, 4) == original[1], "retry order");
    Check(XGET(list, MUIA_List_Active) == 4, "active follows retry");
    MUI_DisposeObject(list);
    Check(live == 0, "all entries released");
    if (failures)
        return RETURN_FAIL;
    puts("PASS list insertion rollback");
    return RETURN_OK;
}
