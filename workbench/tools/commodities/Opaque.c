/****** Opaque
    NAME
        Opaque -- Move and resize windows with their contents visible.

    SYNOPSIS
        Opaque [CX_PRIORITY <n>]

    LOCATION
        SYS:Tools/Commodities

    FUNCTION
        Opaque updates window position or size while dragging a window's
        drag or sizing gadget. Release the mouse button to finish the action.
        It observes the Intuition preference for off-screen layers and
        updates that preference when the IControl settings change.

        During resizing, Opaque may defer updates while an application has
        an unprocessed size notification. The wait is limited to 25 update cycles.
        Use Exchange to enable, disable or remove the commodity.

    INPUTS
        CX_PRIORITY - Commodity priority. The Shell also accepts PRI.
            The default is -120 when started from the Shell and 0 when
            started from Workbench without a CX_PRIORITY tooltype.

    BUGS
        Some application-defined drag and sizing gadgets in GZZ inner
        layers and BOOPSI gadgets with custom hit testing are not handled
        correctly.
*******/

/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/symbolsets.h>
#include <workbench/startup.h>
#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <graphics/gfx.h>
#include <graphics/gfxbase.h>
#include <libraries/commodities.h>
#include <libraries/locale.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/layers.h>
#include <proto/commodities.h>
#include <proto/locale.h>
#include <proto/alib.h>
#include <proto/iffparse.h>
#include <proto/icon.h>
#include <prefs/prefhdr.h>
#include <prefs/icontrol.h>

#define  DEBUG 0
#include <aros/debug.h>

#include <stdio.h>
#include <stdlib.h>

#define CATCOMP_ARRAY
#include "strings.h"

#define CATALOG_NAME     "System/Tools/Commodities.catalog"
#include "catalogs/catalog_version.h"


#define ACCELERATOR_THRESH      2
#define ACCELERATOR_MULTI       2

/************************************************************************************/

/* Using ChangeWindowBox has the advantage, that one can specify absolute window
   coords, instead of relative ones as in case of MoveWindow. OTOH it has the
   disadvantage that it also generates IDCMP_NEWSIZE IntuiMessages. */
   
#define USE_CHANGEWINDOWBOX 0

#define CALL_WINDOWFUNCS_IN_INPUTHANDLER 0

/************************************************************************************/

UBYTE version[] = "$VER: Opaque 0.7 (18.11.2026)";

#define ARG_TEMPLATE "CX_PRIORITY=PRI/N/K"

#define ARG_PRI   0
#define NUM_ARGS  1

#define ACTIONTYPE_DRAGGING 1
#define ACTIONTYPE_RESIZING 2

#define SYSGADTYPE(gad) ((gad)->GadgetType & GTYP_SYSTYPEMASK)


static struct NewBroker nb =
{
   NB_VERSION,
   NULL,
   NULL,
   NULL,
   NBU_NOTIFY | NBU_UNIQUE,
   0,
   -120,
   NULL,
   0
};

static struct Catalog *catalog;
static struct MsgPort *cxport;
static struct Window *actionwin;
static struct Screen *actionscr;
static struct Task *maintask;

static struct RDArgs *myargs;
static CxObj *cxbroker, *cxcust;
static ULONG cxmask, actionmask, icontrolmask;
static WORD  winoffx, winoffy, winwidth, winheight;
#if !USE_CHANGEWINDOWBOX
static WORD actionstart_winx, actionstart_winy;
#endif
static struct Rectangle mousebounds;
static LONG  gadgetLeft, gadgetTop;
static LONG  gadgetWidth, gadgetHeight;
static BYTE  actionsig, icontrolsig;
static UBYTE actiontype;
static BOOL  opaque_active;
static WORD  endmousex, endmousey;
static UBYTE sizewaits;

/* Frames to wait for a program that does not take its IDCMP_NEWSIZE */
#define MAXSIZEWAITS 25
static BOOL quitme, disabled;
static BOOL offScreenLayersFlag;
static struct NotifyRequest *IControlChangeNR;

static IPTR args[NUM_ARGS];
static char s[256];

static BOOL HandleAction(void);
static void HandleIControl(void);

/**********************************************************************************************/

#define ARRAY_TO_LONG(x) ( ((x)[0] << 24UL) + ((x)[1] << 16UL) + ((x)[2] << 8UL) + ((x)[3]) )
#define ARRAY_TO_WORD(x) ( ((x)[0] << 8UL) + ((x)[1]) )

#define CONFIGNAME_ENV          "ENV:Sys/icontrol.prefs"

struct FileIControlPrefs
{
    UBYTE   ic_Reserved0[4];
    UBYTE   ic_Reserved1[4];
    UBYTE   ic_Reserved2[4];
    UBYTE   ic_Reserved3[4];
    UBYTE   ic_TimeOut[2];
    UBYTE   ic_MetaDrag[2];
    UBYTE   ic_Flags[4];
    UBYTE   ic_WBtoFront;
    UBYTE   ic_FrontToBack;
    UBYTE   ic_ReqTrue;
    UBYTE   ic_ReqFalse;
};
/************************************************************************************/

static CONST_STRPTR _(ULONG id)
{
    if (LocaleBase != NULL && catalog != NULL)
    {
        return GetCatalogStr(catalog, id, CatCompArray[id].cca_Str);
    }
    else
    {
        return CatCompArray[id].cca_Str;
    }
}

/************************************************************************************/

static BOOL Locale_Initialize(VOID)
{
    if (LocaleBase != NULL)
    {
        catalog = OpenCatalog
            (
             NULL, CATALOG_NAME, OC_Version, CATALOG_VERSION, TAG_DONE
            );
    }
    else
    {
        catalog = NULL;
    }

    return TRUE;
}

/************************************************************************************/

static VOID Locale_Deinitialize(VOID)
{
    if(LocaleBase != NULL && catalog != NULL) CloseCatalog(catalog);
}

/************************************************************************************/

static void showSimpleMessage(CONST_STRPTR msgString)
{
    struct EasyStruct easyStruct;

    easyStruct.es_StructSize    = sizeof(easyStruct);
    easyStruct.es_Flags         = 0;
    easyStruct.es_Title         = _(MSG_OPAQUE_CXNAME);
    easyStruct.es_TextFormat    = msgString;
    easyStruct.es_GadgetFormat  = _(MSG_OK);

    if (IntuitionBase != NULL && !Cli() )
    {
        EasyRequestArgs(NULL, &easyStruct, NULL, NULL);
    }
    else
    {
        PutStr(msgString);
    }
}

/************************************************************************************/

#define MINWINDOWWIDTH (5)
#define MINWINDOWHEIGHT (5)

#define mouseLeft    mousebounds.MinX
#define mouseTop     mousebounds.MinY
#define mouseRight   mousebounds.MaxX
#define mouseBottom  mousebounds.MaxY

void SetMouseBounds(struct Window *win)
{
    WORD minheight, minwidth, maxheight, maxwidth;

    if (win) {
        if (actiontype == ACTIONTYPE_DRAGGING) {
            if (offScreenLayersFlag) {
                mouseLeft = 0; /* as left as you want */
                mouseTop = winoffy; /* keep the titlebar visible */
                mouseRight = win->WScreen->Width; /* as far right as you want */
                mouseBottom = win->WScreen->Height - (gadgetHeight - (winoffy + 1));
            }
            else { /* bounds such that the window never goes offscreen */
                mouseLeft = winoffx;
                mouseTop = winoffy;
                mouseRight = (win->WScreen->Width - winwidth) + winoffx;
                mouseBottom = (win->WScreen->Height - winheight) + winoffy;
            }
        }
        else {  /* actiontype == ACTIONTYPE_RESIZING) */
            /* force legal min/max values */
            minwidth = win->MinWidth;
            maxwidth = win->MaxWidth;
            minheight = win->MinHeight;
            maxheight = win->MaxHeight;

            if (maxwidth <= 0) maxwidth = win->WScreen->Width;
            if (maxheight <= 0) maxheight = win->WScreen->Height;

            if ((minwidth < MINWINDOWWIDTH) || (minheight < MINWINDOWHEIGHT) || /* if any dimension too small, or */
                    (minwidth > maxwidth) || (minheight > maxheight) || /* either min/max value pairs are inverted, or */
                    (minwidth > win->Width) || (minheight > win->Height) || /* the window is already smaller than minwidth/height, or */
                    (maxwidth < win->Width) || (maxheight < win->Height)) { /* the window is already bigger than maxwidth/height */
                minwidth = MINWINDOWWIDTH; /* then put sane values in */
                minheight = MINWINDOWHEIGHT;
                maxwidth = win->WScreen->Width;
                maxheight = win->WScreen->Height;
            }

            /* set new mouse bounds */
            mouseLeft = win->LeftEdge + minwidth - (win->Width - winoffx);
            mouseTop = win->TopEdge + minheight - (win->Height - winoffy);
            mouseRight = (win->LeftEdge + maxwidth) - (win->Width - winoffx);
            mouseBottom = (win->TopEdge + maxheight) - (win->Height - winoffy);
            if ((win->WScreen->Width - (win->Width - winoffx)) < mouseRight)
                mouseRight = (win->WScreen->Width - (win->Width - winoffx));
            if ((win->WScreen->Height - (win->Height - winoffy)) < mouseBottom)
                mouseBottom = (win->WScreen->Height - (win->Height - winoffy));
        }
    }
}

/************************************************************************************/

BOOL GetOFFSCREENLAYERSPref()
{
    static struct FileIControlPrefs loadprefs;
    struct IFFHandle                *iff;
    BOOL                      retval = TRUE;

    if ((iff = AllocIFF()))
    {
        if ((iff->iff_Stream = (IPTR)Open(CONFIGNAME_ENV, MODE_OLDFILE)))
        {
            InitIFFasDOS(iff);

            if (!OpenIFF(iff, IFFF_READ))
            {
                if (!StopChunk(iff, ID_PREF, ID_ICTL))
                {
                    if (!ParseIFF(iff, IFFPARSE_SCAN))
                    {
                        struct ContextNode *cn;

                        cn = CurrentChunk(iff);

                        if (cn->cn_Size >= sizeof(loadprefs))
                        {
                            if (ReadChunkBytes(iff, &loadprefs, sizeof(loadprefs)) == sizeof(loadprefs))
                            {
                                if ( ! (ARRAY_TO_LONG(loadprefs.ic_Flags) & ICF_OFFSCREENLAYERS) ) retval = FALSE;
                            }
                        }

                    } /* if (!ParseIFF(iff, IFFPARSE_SCAN)) */

                } /* if (!StopChunk(iff, ID_PREF, ID_INPT)) */

                CloseIFF(iff);

            } /* if (!OpenIFF(iff, IFFF_READ)) */

            Close((BPTR)iff->iff_Stream);

        } /* if ((iff->iff_Stream = (IPTR)Open(CONFIGNAME_ENV, MODE_OLDFILE))) */

        FreeIFF(iff);

    } /* if ((iff = AllocIFF())) */

    return retval;
}

/************************************************************************************/

static void Cleanup(CONST_STRPTR msg)
{
    struct Message *cxmsg;

    if (msg)
    {
        showSimpleMessage(msg);
    }

    if(CxBase)
    {
        if (cxbroker) DeleteCxObjAll(cxbroker);
        if (cxport)
        {
            while((cxmsg = GetMsg(cxport)))
            {
                ReplyMsg(cxmsg);
            }

            DeleteMsgPort(cxport);
        }
    }

    if (myargs) FreeArgs(myargs);

    if (actionsig) FreeSignal(actionsig);
    if (icontrolsig) FreeSignal(icontrolsig);

    if (IControlChangeNR != NULL) {
        EndNotify(IControlChangeNR);
        FreeMem(IControlChangeNR, sizeof(struct NotifyRequest));
    }

    exit(0);
}

/************************************************************************************/

static void DosError(void)
{
    Fault(IoErr(),0,s,255);
    Cleanup(s);
}

/************************************************************************************/

static void Init(void)
{

    /* create "action" signal, to handle window dragging and resize events */
    maintask = FindTask(0);
    if((actionsig = AllocSignal(-1L)) != -1)
    {
        actionmask = 1L << actionsig;

        /* create "IControl pref changes" signal */
        if((icontrolsig = AllocSignal(-1L)) != -1)
        {
            icontrolmask = 1L << icontrolsig;
            if ((IControlChangeNR = AllocMem(sizeof(struct NotifyRequest), MEMF_CLEAR)))
            {
                IControlChangeNR->nr_Name = CONFIGNAME_ENV;
                IControlChangeNR->nr_Flags = NRF_SEND_SIGNAL;
                IControlChangeNR->nr_stuff.nr_Signal.nr_Task = maintask;
                IControlChangeNR->nr_stuff.nr_Signal.nr_SignalNum = icontrolsig;

                StartNotify(IControlChangeNR);

                /* set inital value for offscreenlayers */
                offScreenLayersFlag = GetOFFSCREENLAYERSPref();
            } else {
                showSimpleMessage(_(MSG_CANT_ALLOCATE_MEM));
            }
        }
    }
}


#define ABS(x) (((x)<0)?(-(x)):(x))
inline WORD WITHACCEL(WORD raw) { if (ABS(raw) > ACCELERATOR_THRESH) return(raw << 2); else return(raw << 1);}
inline WORD WITHOUTACCEL(WORD raw) { if (ABS(raw) > ACCELERATOR_THRESH) return(raw >> 2); else return(raw >> 1);}

/************************************************************************************/

static void GetArguments(int argc, char **argv)
{
    if (argc == 0)
    {
        UBYTE **array = ArgArrayInit(argc, (UBYTE**)argv);
        nb.nb_Pri = ArgInt(array, "CX_PRIORITY", 0);
        ArgArrayDone();
    }
    else
    {
        if (!(myargs = ReadArgs(ARG_TEMPLATE, args, 0)))
        {
            DosError();
        }

        if (args[ARG_PRI]) nb.nb_Pri = *(LONG *)args[ARG_PRI];
    }
}

/************************************************************************************/

static void OpaqueAction(CxMsg *msg,CxObj *obj)
{
    struct InputEvent *ie = (struct InputEvent *)CxMsgData(msg);
    struct Screen *scr;

    if (ie->ie_Class == IECLASS_RAWMOUSE)
    {
        switch(ie->ie_Code)
        {
            case SELECTDOWN:
                if (IntuitionBase->ActiveWindow)
                {
                    scr = IntuitionBase->ActiveWindow->WScreen;
                } else {
                    scr = IntuitionBase->ActiveScreen;
                }

                if (!opaque_active && scr)
                {
                    struct Layer *lay = NULL;
                    struct Window *win = NULL;

                    LockLayerInfo(&scr->LayerInfo);
                    lay = WhichLayer(&scr->LayerInfo, scr->MouseX, scr->MouseY);
                    UnlockLayerInfo(&scr->LayerInfo);

                    if (lay) win = (struct Window *)lay->Window;

                    if (win && !(ie->ie_Qualifier & (IEQUALIFIER_LCOMMAND | IEQUALIFIER_RCOMMAND)))
                    {
                        struct Gadget *gad;
                        struct Window *newwin = NULL;

                        for(gad = win->FirstGadget; gad; gad = gad->NextGadget)
                        {
                            /* FIXME: does not handle app made dragging/resize gadgets in
                               GZZ innerlayer or boopsi gadgets with special GM_HITTEST
                               method correctly! */

                            if (!(gad->Flags & GFLG_DISABLED))
                            {
                                WORD x = gad->LeftEdge;
                                WORD y = gad->TopEdge;
                                WORD w = gad->Width;
                                WORD h = gad->Height;
                                gadgetLeft = gad->LeftEdge;
                                gadgetTop = gad->TopEdge;
                                gadgetWidth = gad->Width;
                                gadgetHeight = gad->Height;

                                if (gad->Flags & GFLG_RELRIGHT)  x += win->Width  - 1;
                                if (gad->Flags & GFLG_RELBOTTOM) y += win->Height - 1;
                                if (gad->Flags & GFLG_RELWIDTH)  w += win->Width;
                                if (gad->Flags & GFLG_RELHEIGHT) h += win->Height;

                                if ((win->MouseX >= x) &&
                                        (win->MouseY >= y) &&
                                        (win->MouseX < x + w) &&
                                        (win->MouseY < y + h))
                                {
                                    if ((SYSGADTYPE(gad) == GTYP_WDRAGGING) || (SYSGADTYPE(gad) == GTYP_SIZING))
                                    {
                                        /* found dragging or resize gadget */
                                        newwin = win;
                                        actiontype = (SYSGADTYPE(gad) == GTYP_WDRAGGING) ? ACTIONTYPE_DRAGGING :
                                            ACTIONTYPE_RESIZING;
                                    }
                                    break;
                                }
                            }

                        } /* for(gad = win->FirstGadget; gad; gad = gad->NextGadget) */

                        win = newwin;

                    } /* if (win && !(ie->ie_Qualifier & (IEQUALIFIER_LCOMMAND | IEQUALIFIER_RCOMMAND))) */

                    if (win)
                    {
                        opaque_active = TRUE;
                        if (IntuitionBase->ActiveWindow != win) ActivateWindow(win);
                        actionwin = win;
                        actionscr = win->WScreen;
                        winoffx   = win->WScreen->MouseX - win->LeftEdge;
                        winoffy   = win->WScreen->MouseY - win->TopEdge;
                        winwidth  = win->Width;
                        winheight = win->Height;
#if !USE_CHANGEWINDOWBOX
                        actionstart_winx = win->LeftEdge;
                        actionstart_winy = win->TopEdge;
#endif
                        DisposeCxMsg(msg);
                        /* reset mouse bounds */
                        SetMouseBounds(actionwin);
                        if (!offScreenLayersFlag) SetPointerBounds(actionscr, &mousebounds, 0, NULL);

                        //Signal(maintask, icontrolmask);
                    }

                } /* if (!opaque_active && scr) */
                break;

            case SELECTUP:
                if (opaque_active)
                {
                    /* The window ends where the pointer was on release */
                    endmousex = actionscr->MouseX;
                    endmousey = actionscr->MouseY;
                    opaque_active = FALSE;
                    if (!offScreenLayersFlag) SetPointerBounds(actionscr, NULL, 0, NULL);
                    DisposeCxMsg(msg);
                }
                break;

            case IECODE_NOBUTTON:
                if (opaque_active)
                {
                    if (!offScreenLayersFlag) SetPointerBounds(actionscr, &mousebounds, 0, NULL);

#if CALL_WINDOWFUNCS_IN_INPUTHANDLER
                    HandleAction();
#else
                    Signal(maintask, actionmask);
#endif
                }
                break;

        } /* switch(ie->ie_Code) */

    } /* if (ie->ie_Class == IECLASS_RAWMOUSE) */
    else if (ie->ie_Class == IECLASS_TIMER)
    {
        if (opaque_active && !offScreenLayersFlag)
        {
            SetPointerBounds(actionscr, &mousebounds, 0, NULL);
        }
    }
}

/************************************************************************************/

static void InitCX(void)
{
    if (!(cxport = CreateMsgPort()))
    {
        Cleanup(_(MSG_CANT_CREATE_MSGPORT));
    }

    nb.nb_Port = cxport;

    cxmask = 1L << cxport->mp_SigBit;

    if (!(cxbroker = CxBroker(&nb, 0)))
    {
        //Cleanup(_(MSG_CANT_CREATE_BROKER));
        Cleanup(NULL); // TO DO: show error if commodity wasn't running
    }

    if (!(cxcust = CxCustom(OpaqueAction, 0)))
    {
        Cleanup(_(MSG_CANT_CREATE_CUSTOM));
    }

    AttachCxObj(cxbroker, cxcust);
    ActivateCxObj(cxbroker, 1);

}

/************************************************************************************/

/* Handle the case where the IControl Prefs have changed */
static void HandleIControl(void)
{
    D(bug("[Opaque] notified of icontrol.prefs change\n"));
    offScreenLayersFlag = GetOFFSCREENLAYERSPref();
    //SetMouseBounds();
}

/************************************************************************************/

/* The dragged window can be closed while the button is still down */
static BOOL WindowIsOpen(struct Window *win)
{
    struct Screen *scr;
    struct Window *w;

    for (scr = IntuitionBase->FirstScreen; scr; scr = scr->NextScreen)
    {
        for (w = scr->FirstWindow; w; w = w->NextWindow)
        {
            if (w == win) return TRUE;
        }
    }

    return FALSE;
}

/************************************************************************************/

/* Has the owner of the window not yet taken the IDCMP_NEWSIZE of an earlier
   resize? Call with IntuitionBase locked. */
static BOOL SizePending(struct Window *win)
{
    struct MsgPort *port = win->UserPort;
    struct Node *node;
    BOOL pending = FALSE;

    if (!port) return FALSE;

    Forbid();
    ForeachNode(&port->mp_MsgList, node)
    {
        struct IntuiMessage *im = (struct IntuiMessage *)node;

        if ((im->ExecMessage.mn_Length >= sizeof(struct IntuiMessage)) &&
            (im->Class == IDCMP_NEWSIZE) && (im->IDCMPWindow == win))
        {
            pending = TRUE;
            break;
        }
    }
    Permit();

    return pending;
}

/************************************************************************************/

/* Move or resize the window to where the pointer is. Returns TRUE when the
   request was put off and has to be tried again. */
static BOOL HandleAction(void)
{
    struct Window *win = actionwin;
    WORD mousex = 0, mousey = 0, winx = 0, winy = 0, winw = 0, winh = 0;
    BOOL open = FALSE, busy = FALSE;
    ULONG lock;

    if (!win) return FALSE;

    lock = LockIBase(0);
    if (WindowIsOpen(win))
    {
        open   = TRUE;
        mousex = win->WScreen->MouseX;
        mousey = win->WScreen->MouseY;
        winx   = win->LeftEdge;
        winy   = win->TopEdge;
        winw   = win->Width;
        winh   = win->Height;
        busy   = SizePending(win);
    }
    UnlockIBase(lock);

    if (!opaque_active)
    {
        mousex = endmousex;
        mousey = endmousey;
    }

    if (!open)
    {
        /* Ignore the rest of this drag, unless the input handler has started a new one */
        Forbid();
        if (actionwin == win) actionwin = NULL;
        Permit();
        return FALSE;
    }

    if (actiontype == ACTIONTYPE_DRAGGING)
    {
        WORD newx = mousex - winoffx;
        WORD newy = mousey - winoffy;

        /* MoveWindow(win, newx - winx, newy - winy); */
#if USE_CHANGEWINDOWBOX
        ChangeWindowBox(win, newx, newy, winw, winh);
#else
        MoveWindow(win, newx - actionstart_winx, newy - actionstart_winy);
        actionstart_winx = newx;
        actionstart_winy = newy;
#endif
    }
    else
    {
        LONG neww = winwidth  + mousex - winx - winoffx;
        LONG newh = winheight + mousey - winy - winoffy;

        if ((neww != winw) || (newh != winh))
        {
            /* A program that has not yet seen the last size cannot keep up:
               every further resize uncovers more of the screen before anything
               is redrawn. Wait for it, but not for ever. */
            if (busy && (sizewaits < MAXSIZEWAITS))
            {
                sizewaits++;
                return TRUE;
            }

            /* SizeWindow(win, neww - winw, newh - winh); */
            ChangeWindowBox(win, winx, winy, neww, newh);
        }
        sizewaits = 0;
    }

    return FALSE;
}

/************************************************************************************/

static void HandleCx(void)
{
    CxMsg *msg;
    while((msg = (CxMsg *)GetMsg(cxport)))
    {
        switch(CxMsgType(msg))
        {
            case CXM_COMMAND:
                switch(CxMsgID(msg))
                {
                    case CXCMD_DISABLE:
                        ActivateCxObj(cxbroker,0L);
                        disabled = TRUE;
                        break;

                    case CXCMD_ENABLE:
                        ActivateCxObj(cxbroker,1L);
                        disabled = FALSE;
                        break;

                    case CXCMD_UNIQUE:
                    case CXCMD_KILL:
                        quitme = TRUE;
                        break;

                } /* switch(CxMsgID(msg)) */
                break;

        } /* switch (CxMsgType(msg))*/

        ReplyMsg((struct Message *)msg);

    } /* while((msg = (CxMsg *)GetMsg(cxport))) */
}

/************************************************************************************/

static void HandleAll(void)
{
    ULONG sigs;

    while(!quitme)
    {
        sigs = Wait(cxmask | actionmask | icontrolmask | SIGBREAKF_CTRL_C);

        if (sigs & cxmask) HandleCx();
        if (sigs & actionmask)
        {
            /* "Action" == window moving or resizing */
            if (HandleAction()) Signal(maintask, actionmask);

            /* One move or resize per frame. Mouse events that arrive during the
               wait set the signal again, and the next pass takes the pointer
               position of that moment, so the last position is never lost. */
            WaitTOF();
        }
        if (sigs & icontrolmask) HandleIControl();
        if (sigs & SIGBREAKF_CTRL_C) quitme = TRUE;
    } /* while(!quitme) */
}

/************************************************************************************/

int main(int argc, char **argv)
{
    Init();

    nb.nb_Name = _(MSG_OPAQUE_CXNAME);
    nb.nb_Title = _(MSG_OPAQUE_CXTITLE);
    nb.nb_Descr = _(MSG_OPAQUE_CXDESCR);

    GetArguments(argc, argv);
    InitCX();
    HandleAll();
    Cleanup(NULL);
    return 0;
}

/************************************************************************************/

ADD2INIT(Locale_Initialize,   90);
ADD2EXIT(Locale_Deinitialize, 90);

