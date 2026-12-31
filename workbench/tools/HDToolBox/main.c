/****** HDToolBox
    NAME
        HDToolBox -- Inspect and edit disk partition tables.

    SYNOPSIS
        HDToolBox

    LOCATION
        SYS:Tools

    FUNCTION
        Select a device and partition table in the graphical interface.
        Inspect nested tables and select a partition to edit its attributes.
        Use the partition editor to prepare changes to partition boundaries,
        types and boot settings, where supported by the table type.

        Save Changes to Drive writes changed partition tables. When asked
        to save a table, choose Yes to write it, All to write it and skip
        subsequent prompts, or No to skip that table. No does not cancel
        all remaining writes. Nested tables are saved before their parent
        tables. A write failure is reported in the text area but does not
        stop subsequent table writes.

    NOTES
        Back up important data before changing partition tables. Changing
        partition boundaries does not guarantee that filesystem contents
        are resized or moved. Saving multiple tables is not transactional.
        The program requires partition.library and ptedit.library.
        A device argument is accepted but does not select a device.
*******/

/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

#include <proto/alib.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>

#include <exec/memory.h>
#include <exec/nodes.h>

#include <stdio.h>
#include <stdlib.h>

#include "devices.h"
#include "error.h"
#include "gui.h"
#include "hdtoolbox_support.h"
#include "locale.h"
#include "partitions.h"
#include "partitiontables.h"
#include "platform.h"
#include "ptclass.h"
#include "prefs.h"
#include "catalogs/catalog_version.h"

#include "debug.h"

extern struct ListNode root;

struct IntuitionBase    *IntuitionBase = NULL;
struct GfxBase          *GfxBase = NULL;
struct PartitionBase    *PartitionBase = NULL;
struct Library          *PtEditBase = NULL;

LONG initEnv(char *device)
{
    LONG retval;

    D(bug("[HDToolBox] initEnv('%s')\n", device));

    if (!InitListNode(&root, NULL))
        return ERR_MEMORY;
    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 37);
    if (!IntuitionBase)
        return ERR_INTUI;
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 37);
    if (!GfxBase)
        return ERR_GFX;
    PartitionBase = (struct PartitionBase *)OpenLibrary("partition.library", 4);
    if (!PartitionBase)
        return ERR_PARTITION;
    /* Partition tables are created and written through ptedit.library */
    PtEditBase = OpenLibrary("ptedit.library", 1);
    if (!PtEditBase)
        return ERR_PTEDIT;

    retval = initGUI();
    if (retval != ERR_NONE)
        return retval;

    LoadPrefs("ENV:hdtoolbox.prefs");

    return ERR_NONE;
}

void uninitEnv()
{
    D(bug("[HDToolBox] uninitEnv()\n"));

    deinitGUI();
    freeDeviceList();

    if (PtEditBase)
        CloseLibrary(PtEditBase);
    if (PartitionBase)
        CloseLibrary((struct Library *)PartitionBase);
    if (GfxBase)
        CloseLibrary((struct Library *)GfxBase);
    if (IntuitionBase)
        CloseLibrary((struct Library *)IntuitionBase);
}

void waitMessage()
{
    ULONG sigs = 0;

    D(bug("[HDToolBox] waitMessage()\n"));

    while (!QuitGUI(&sigs))
    {
        if (sigs)
        {
            sigs = Wait(sigs | SIGBREAKF_CTRL_C | SIGBREAKF_CTRL_D);
            if (sigs & SIGBREAKF_CTRL_C)
                break;
            if (sigs & SIGBREAKF_CTRL_D)
                break;
        }
    }
}

int main(int argc, char **argv)
{
    ULONG error;
    char *device;

    D(bug("[HDToolBox] main()\n"));

    InitLocale("System/Tools/HDToolBox.catalog", CATALOG_VERSION);
    device = argc > 1 ? argv[1] : NULL;
    if ((error=initEnv(device))==ERR_NONE)
    {
        waitMessage();
    }
    else if (error == ERR_PTEDIT)
        printf("Can't open ptedit.library\n");
    else
        printf("Error %d\n", (int)error);

    uninitEnv();
    CleanupLocale();
    return 0;
}
