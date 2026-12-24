/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

/*********************************************************************************************/

#include <proto/icon.h>

#include "global.h"
#include "compilerspecific.h"
//#define DEBUG 1
#include "debug.h"
#include "arossupport.h"
#include "object.h"
#include "window.h"
#include "catalogs/catalog_version.h"

#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/*********************************************************************************************/

#define ARG_TEMPLATE    "FILE,CLIPBOARD/S,CLIPUNIT/K/N,SCREEN/S,PUBSCREEN/K,REQUESTER/S," \
                        "BOOKMARK/S,FONTNAME/K,FONTSIZE/K/N,CHARSET/K,BACKDROP/S,WINDOW/S," \
                        "PORTNAME/K,IMMEDIATE/S,REPEAT/S,PRTUNIT/K/N," \
                        "WINDOWLEFT/K/N,WINDOWTOP/K/N,WINDOWWIDTH/K/N,WINDOWHEIGHT/K/N," \
                        "AUTORESIZE/S"

#define ARG_FILE         0
#define ARG_CLIPBOARD    1
#define ARG_CLIPUNIT     2
#define ARG_SCREEN       3
#define ARG_PUBSCREEN    4
#define ARG_REQUESTER    5
#define ARG_BOOKMARK     6
#define ARG_FONTNAME     7
#define ARG_FONTSIZE     8
#define ARG_CHARSET      9
#define ARG_BACKDROP     10
#define ARG_WINDOW       11
#define ARG_PORTNAME     12
#define ARG_IMMEDIATE    13
#define ARG_REPEAT       14
#define ARG_PRTUNIT      15
#define ARG_WINDOWLEFT   16
#define ARG_WINDOWTOP    17
#define ARG_WINDOWWIDTH  18
#define ARG_WINDOWHEIGHT 19
#define ARG_AUTORESIZE   20

#define NUM_ARGS        21

#define BOOKMARK_FILE   "ENV:MultiView.bookmark"

/*********************************************************************************************/

static struct libinfo
{
    APTR        var;
    STRPTR      name;
    WORD        version;
} libtable[] =
{
    {&IntuitionBase     , "intuition.library"           , 39    },
    {&GfxBase           , "graphics.library"            , 39    },
    {&GadToolsBase      , "gadtools.library"            , 39    },
    {&LayersBase        , "layers.library"              , 39    },
    {&UtilityBase       , "utility.library"             , 39    },
    {&KeymapBase        , "keymap.library"              , 39    },
    {&DataTypesBase     , "datatypes.library"           , 39    },
    {&DiskfontBase      , "diskfont.library"            , 39    },
    {NULL                                                       }
};

/* The displayed object and its window. They are only accessed directly in this
   file, all other functions get a pointer to them. */
static struct ViewObject viewobj;
static struct ViewWindow viewwin = { .vo = &viewobj };

static struct RDArgs    *myargs;
static BOOL             bRequester = TRUE;
static BOOL             bWindow = FALSE;
static BOOL             bBookmark = FALSE;

/* Intuition's ScreenNotify */
static struct MsgPort   *isnport;
static APTR             isnstarted;
static ULONG            isnmask;

static jmp_buf          exit_buf;

/*********************************************************************************************/

static void CloseLibs(void);
static void FreeArguments(void);
static void EndIScreenNotify(void);

/*********************************************************************************************/

/*
 * Displays a diagnostic message when msg is non-NULL. An Intuition requester
 * is used if the window is open or if the process was launched by Workbench;
 * otherwise the message is printed.
 * No output is produced for a NULL message.
 */
void OutputMessage(CONST_STRPTR msg)
{
    struct EasyStruct es;
    
    D(bug("[MultiView] %s()\n", __func__));

    if (msg)
    {
        if ( IntuitionBase && (viewwin.win || !((struct Process *)FindTask(NULL))->pr_CLI) )
        {
            es.es_StructSize   = sizeof(es);
            es.es_Flags        = 0;
            es.es_Title        = "MultiView";
            es.es_TextFormat   = "%s"; /* msg may contain a file name with '%' */
            es.es_GadgetFormat = MSG(MSG_OK);

            EasyRequestArgs(viewwin.win, &es, NULL, (RAWARG)&msg);
        }
        else
        {
            Printf("[MultiView] %s\n", msg);
        }
    }
}

/*********************************************************************************************/

/*
 * Terminates the screen-notification subscription, releases application
 * resources and returns control to
 * main through exit_buf. The optional msg is reported before teardown.
 */
void Cleanup(CONST_STRPTR msg)
{
    D(bug("[MultiView] %s()\n", __func__));

    OutputMessage(msg);

    EndIScreenNotify();
    WinCleanup(&viewwin);
#ifdef __AROS__
    CloseIconify(&viewwin);
#endif

    FreeArguments();

    CleanupLocale();
    CloseLibs();

    longjmp(exit_buf, 0);
}

/*********************************************************************************************/

/*
 * Opens the libraries listed in libtable using their required versions.
 * A failed OpenLibrary call reports the missing library through Cleanup;
 * opened bases are later released by CloseLibs.
 */
static void OpenLibs(void)
{
    struct libinfo *li;
    TEXT errtext[300];

    D(bug("[MultiView] %s()\n", __func__));

    for(li = libtable; li->var; li++)
    {
        if (!((*(struct Library **)li->var) = OpenLibrary(li->name, li->version)))
        {
            __sprintf(errtext, MSG(MSG_CANT_OPEN_LIB), li->name, li->version);
            Cleanup(errtext);
        }
    }
       
}

/*********************************************************************************************/

/*
 * Closes library bases opened through libtable when their slots are non-NULL.
 * Called during final application cleanup.
 */
static void CloseLibs(void)
{
    struct libinfo *li;

    D(bug("[MultiView] %s()\n", __func__));
    
    for(li = libtable; li->var; li++)
    {
        if (*(struct Library **)li->var) CloseLibrary((*(struct Library **)li->var));
    }
}

/*********************************************************************************************/

/*
 * Maps parsed CLI options from args into filename, input-source flags,
 * font selection, clipboard unit, window type and coordinates,
 * public-screen name, and immediate and repeated playing.
 * CLIPBOARD, BOOKMARK and WINDOW modes disable the initial file requester and
 * are mutually exclusive; if several switches are supplied, WINDOW wins over
 * BOOKMARK, and BOOKMARK over CLIPBOARD. An explicit filename is not cleared
 * by this routine.
 */
static void GetArguments(IPTR *args)
{
    D(bug("[MultiView] %s()\n", __func__));

    if (!viewobj.filename)
        viewobj.filename = (STRPTR)args[ARG_FILE];
    
    if (args[ARG_REQUESTER]) /* Open file requester if using file and have no filename supplied */
        bRequester = TRUE;
        
    if (args[ARG_CLIPBOARD]) /* Start with Clipboard data as input, as opposed to file */
    {
        viewobj.clipboard = TRUE;
        bRequester = FALSE; /* Mutually Exclusive options */
        bWindow    = FALSE; /* Mutually Exclusive options */
        bBookmark  = FALSE; /* Mutually Exclusive options */
    }

    if (args[ARG_BOOKMARK]) /* Start with the bookmark file */
    {
        bBookmark  = TRUE;
        bRequester = FALSE; /* Mutually Exclusive options */
        bWindow    = FALSE; /* Mutually Exclusive options */
        viewobj.clipboard = FALSE; /* Mutually Exclusive options */
    }

    if (args[ARG_WINDOW]) /* Start with empty Window with no input */
    {
        bWindow    = TRUE;
        bBookmark  = FALSE; /* Mutually Exclusive options */
        bRequester = FALSE; /* Mutually Exclusive options */
        viewobj.clipboard = FALSE; /* Mutually Exclusive options */
    }

    if (args[ARG_CLIPUNIT])
        viewobj.clipunit = *(APTR *)args[ARG_CLIPUNIT];

    if (args[ARG_FONTNAME])
    {
        SetFontName(&viewobj, (CONST_STRPTR)args[ARG_FONTNAME]);
    }

    if (args[ARG_FONTSIZE])
        viewobj.textattr.ta_YSize = *(LONG *)args[ARG_FONTSIZE];

    if (args[ARG_WINDOWLEFT])
        viewwin.wincoords.MinX = *(LONG *)args[ARG_WINDOWLEFT];

    if (args[ARG_WINDOWTOP])
        viewwin.wincoords.MinY = *(LONG *)args[ARG_WINDOWTOP];
    
    if (args[ARG_WINDOWWIDTH])
        viewwin.wincoords.MaxX = *(LONG *)args[ARG_WINDOWWIDTH];

    if (args[ARG_WINDOWHEIGHT])
        viewwin.wincoords.MaxY = *(LONG *)args[ARG_WINDOWHEIGHT];

    if (args[ARG_SCREEN])
        viewwin.separate_screen = TRUE;

    if (args[ARG_BACKDROP])
        viewwin.backdrop = TRUE;

    if (args[ARG_IMMEDIATE])
        viewobj.immediate = TRUE;

    if (args[ARG_REPEAT])
        viewobj.repeat = TRUE;

    if (args[ARG_PUBSCREEN])
        viewwin.pubscreen = (STRPTR)args[ARG_PUBSCREEN];
}

/*
 * Reads recognized MultiView options from the .info file associated with
 * fname and updates startup settings. Does nothing for a NULL filename or
 * missing disk object; frees a disk object after processing its ToolTypes.
 */
static void GetFileToolTypes(STRPTR fname)
{
    struct DiskObject *dobj;
    char **toolarray;
    char *s;

    D(bug("[MultiView] %s()\n", __func__));
    if (!fname)
        return;
    
    D(bug("[Multiview] Checking ToolTypes in filename = '%s.info'\n", fname));
    
    dobj=GetDiskObject(fname);
    if (!dobj)
    {
        char errtext[81];
        Fault(IoErr(), "GetDiskObject() Failed", errtext, 80);
    }
    else
    {
        /* We have read the DiskObject (icon) for this arg */
        toolarray = (char **)dobj->do_ToolTypes; 

        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"REQUESTER"))
            bRequester = TRUE;  

        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"CLIPBOARD"))
        {
            viewobj.clipboard = TRUE;
            bRequester = FALSE; /* Mutually Exclusive options */
            bWindow    = FALSE; /* Mutually Exclusive options */
            bBookmark  = FALSE; /* Mutually Exclusive options */
        }

        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"BOOKMARK"))
        {
            bBookmark  = TRUE;
            bRequester = FALSE; /* Mutually Exclusive options */
            bWindow    = FALSE; /* Mutually Exclusive options */
            viewobj.clipboard = FALSE; /* Mutually Exclusive options */
        }

        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"WINDOW"))
        {
            bWindow    = TRUE;
            bBookmark  = FALSE; /* Mutually Exclusive options */
            bRequester = FALSE; /* Mutually Exclusive options */
            viewobj.clipboard = FALSE; /* Mutually Exclusive options */
        }
        
        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"CLIPUNIT"))
            viewobj.clipunit = (APTR)(IPTR)atoi(s);
        
        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"SCREEN"))
            viewwin.separate_screen = TRUE;

        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"BACKDROP"))
            viewwin.backdrop = TRUE;

        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"PUBSCREEN"))
            viewwin.pubscreen = (STRPTR)strdup(s);

        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"FONTNAME"))
        {
            SetFontName(&viewobj, s);
        }
        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"FONTSIZE"))
            viewobj.textattr.ta_YSize = (LONG)atoi(s);

        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"WINDOWLEFT"))
            viewwin.wincoords.MinX = (LONG)atoi(s);

        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"WINDOWTOP"))
            viewwin.wincoords.MinY = (LONG)atoi(s);

        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"WINDOWWIDTH"))
            viewwin.wincoords.MaxX = (LONG)atoi(s);

        if (s = (char *)FindToolType((CONST STRPTR *)toolarray,"WINDOWHEIGHT"))
            viewwin.wincoords.MaxY = (LONG)atoi(s);

        FreeDiskObject(dobj);
    }
}

/*********************************************************************************************/

/*
 * Releases the ReadArgs allocation held in myargs if one exists.
 */
static void FreeArguments(void)
{
    D(bug("[MultiView] %s()\n", __func__));
    if (myargs) FreeArgs(myargs);
}

/*********************************************************************************************/

/*
 * Creates the screen-notification message port and requests callbacks
 * before Workbench screen closure and after reopening. Sets isnmask only
 * when the subscription succeeds; port creation failure enters Cleanup.
 *
 * Must not be active while we lock a public screen. If the Workbench screen
 * isn't open yet, LockPubScreen() opens it, and Intuition would wait for our
 * reply to SNOTIFY_AFTER_OPENWB: a deadlock.
 */
static void InitIScreenNotify(void)
{
    D(bug("[MultiView] %s()\n", __func__));

    if (!(isnport = CreateMsgPort()))
    {
        Cleanup(MSG(MSG_CANT_CREATE_MSGPORT));
    }
    if ( (isnstarted = StartScreenNotifyTags(SNA_Notify,   SNOTIFY_WAIT_REPLY     |
                                                           SNOTIFY_BEFORE_CLOSEWB |
                                                           SNOTIFY_AFTER_OPENWB,
                                             SNA_MsgPort,  isnport,
                                             SNA_Priority, 0,
                                             TAG_END                               )) )
    {
        isnmask = 1L << isnport->mp_SigBit;
    }
}

/*********************************************************************************************/

/*
 * Ends screen notification and deletes its message port. Does nothing if
 * it isn't active.
 */
static void EndIScreenNotify(void)
{
    struct Message *msg;

    D(bug("[MultiView] %s()\n", __func__));

    /* Fails as long as Intuition is waiting for our reply */
    while (!EndScreenNotify(isnstarted))
    {
        while ((msg = GetMsg(isnport)))
            ReplyMsg(msg);
        Delay(10);
    }
    isnstarted = NULL;
    isnmask = 0;

    if (isnport)
    {
        while ((msg = GetMsg(isnport)))
            ReplyMsg(msg);
        DeleteMsgPort(isnport);
        isnport = NULL;
    }
}

/************************************************************************************/
/* Handle Intuition's ScreenNotify signals                                          */

/*
 * Replies to queued screen-notification messages. Before Workbench
 * closes, tears down the current window; after reopening, rebuilds it
 * through InitWin when no window exists.
 */
static void HandleIScreenNotify(void)
{
    struct ScreenNotifyMessage *isnmsg;

    D(bug("[MultiView] %s()\n", __func__));

    while ((isnmsg = (struct ScreenNotifyMessage *) GetMsg (isnport)))
    {
        IPTR isnmclass = isnmsg->snm_Class;
    
        switch (isnmclass)
        {
            case SNOTIFY_BEFORE_CLOSEWB:
                D(bug("[Multiview] received isn before close WB msg\n"));
                /* a window on our own screen isn't affected */
                if (viewwin.win && !viewwin.ownscr)
                {
                    WinCleanup(&viewwin);
                }
                ReplyMsg ((struct Message *) isnmsg);
                break;
            case SNOTIFY_AFTER_OPENWB:
                ReplyMsg ((struct Message *) isnmsg);
                D(bug("[Multiview] received isn after open WB msg\n"));
                if (!viewwin.win)
                {
                    InitWin(&viewwin);
                }
                break;
            default:
                ReplyMsg ((struct Message *) isnmsg);
                D(bug("[Multiview] received unexpected msg!\n"));
                break;
      }
    }
}

/*********************************************************************************************/

/*
 * Waits for screen-notification, Workbench AppWindow/AppIcon and Intuition
 * window signals and dispatches them until the user quits.
 */
static void HandleAll(void)
{
    BOOL  quit = FALSE;
    ULONG sigs;

    D(bug("[MultiView] %s()\n", __func__));

    while (!quit)
    {
        sigs = Wait(viewwin.msgmask | viewwin.winmask | isnmask);

        if (sigs & isnmask)
            HandleIScreenNotify();

        HandleAppMessages(&viewwin);
        quit = HandleWindowMessages(&viewwin);

        while (viewwin.switchscreen && !quit)
        {
            EndIScreenNotify();
            SwitchScreen(&viewwin);
            InitIScreenNotify();

            quit = HandleWindowMessages(&viewwin);
        }
    }
}

/*********************************************************************************************/

/*
 * Initializes MultiView from Workbench startup arguments or CLI ReadArgs,
 * configures locale, file/clipboard/window input and screen notifications,
 * runs the window event loop, and performs cleanup on exit. Startup and
 * fatal resource failures return through the setjmp/longjmp cleanup path.
 */
int main(int argc, char **argv)
{
    struct WBStartup *WBenchMsg;
    struct WBArg *wbarg;
    IPTR args[NUM_ARGS] = { 0 };
    char filepath[256]; /* viewobj.filename may point to it */
    int rc;

    D(bug("[MultiView] %s()\n", __func__));

    BOOL FromWb = (argc == 0 ) ? TRUE : FALSE;
    viewobj.filename = NULL;

    /* This is for when Cleanup() is called */
    rc = setjmp(exit_buf);
    if (rc)
        return rc;

    viewwin.wincoords.MinX = 0;
    viewwin.wincoords.MinY = 0;
    viewwin.wincoords.MaxX = 0;
    viewwin.wincoords.MaxY = 0;
    
    viewobj.fit_win       = FALSE;
    viewobj.keep_aspect   = FALSE;
    viewobj.force_map     = FALSE;
    viewobj.pict_dither   = TRUE;
    viewobj.text_wordwrap = TRUE;

    OpenLibs();
#ifdef __AROS__
    InitIconify(&viewwin);
#endif
    InitDefaultFont(&viewobj); /* May be overridden in GetArguments() if user specifies a font */
    InitLocale("System/Utilities/MultiView.catalog", 2);
    InitMenus();

    if (FromWb)
    {
        WBenchMsg = (struct WBStartup *) argv;

        if ( WBenchMsg->sm_NumArgs > 0)
        {
            wbarg = WBenchMsg->sm_ArgList;
            /* Look at icon for Multiview program */
            if (wbarg->wa_Lock)
            {
                NameFromLock(wbarg->wa_Lock, filepath, 256);
                AddPart(filepath, wbarg->wa_Name, 256);
                GetFileToolTypes(filepath); /*defaults from Multiview Icon*/
            }
            else
                D(bug("[MultiView] No wa_lock exits for program = %s\n", wbarg->wa_Name));
        }
        if ( WBenchMsg->sm_NumArgs > 1)
        {
            wbarg++; /* skip to input file */
            D(bug("[MultiView] filename = %s\n", wbarg->wa_Name));
            if (wbarg->wa_Lock)
            {   
                NameFromLock(wbarg->wa_Lock, filepath, 256);
                AddPart(filepath, wbarg->wa_Name, 256);
                viewobj.filename = filepath;
                D(bug("[MultiView] Fully qualified filename = %s\n", viewobj.filename));
            }
            else
                D(bug("[MultiView] No lock exits for filename = %s\n", wbarg->wa_Name));
        }
    }
    else /* from CLI */
    {
        if (!(myargs = ReadArgs(ARG_TEMPLATE, args, NULL)))
        {
            TEXT errtext[300];

            Fault(IoErr(), 0, errtext, 256);
            Cleanup(errtext);
        }
        GetArguments(args);
    }

    if (!viewobj.filename && bBookmark)
        viewobj.filename = BOOKMARK_FILE;

    /* if running with no filename, then maybe bring up a requester */
    if (!viewobj.filename && bRequester && !bWindow && !viewobj.clipboard)
        viewobj.filename = GetFileName(MSG_ASL_OPEN_TITLE, viewobj.filenamebuffer, NULL);

    /* did we select a file ? If so, check to see if it has an icon to get options from */
    if (viewobj.filename)
        GetFileToolTypes(viewobj.filename);

    /* ensure CLI parms (other than filename) beat icon parms */
    if (!FromWb)
        GetArguments(args);

    if (!viewobj.filename &&!bWindow && !viewobj.clipboard)
        Cleanup(NULL);

    /* The window must be opened first, see InitIScreenNotify() */
    InitWin(&viewwin);
    InitIScreenNotify();
    PlayImmediately(&viewobj);

    HandleAll();
    Cleanup(NULL);
    
    return 0;
}
