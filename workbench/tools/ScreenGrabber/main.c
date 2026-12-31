/*
    Copyright (C) 2004-2026, The AROS Development Team. All rights reserved.
*/

/****** ScreenGrabber
    NAME
        ScreenGrabber -- Capture a public screen as a PNG image.

    SYNOPSIS
        ScreenGrabber [FILE [SCREEN] [DELAY <seconds>]]

    LOCATION
        SYS:Tools

    FUNCTION
        Start from Workbench or without arguments to open the capture window.
        Refresh the list of public screens and select a screen to view its
        dimensions, depth and titles. Set a delay from 0 to 30 seconds.
        Optionally hide the capture window during capture. Capture the screen,
        then select a filename and save the image. The graphical interface
        asks before overwriting an existing file or its associated icon.

        Specify FILE to capture directly without opening the window.
        An existing output file is overwritten without confirmation.

    INPUTS
        FILE - Output filename.
        SCREEN - Public screen name (default: default public screen).
        DELAY - Delay in seconds (default: 0). In direct capture mode,
            nonpositive values cause no delay.

    RESULT
        Direct capture returns RETURN_OK (0) if the write reports no DOS
        error, or RETURN_FAIL (20) on detected failure. Invalid arguments
        also return RETURN_FAIL. Graphical capture errors are not reflected
        reliably in the program's exit status.

    NOTES
        SCREEN and DELAY require FILE. The screen must exist when direct
        capture starts and remains locked during the delay.
        Output is PNG regardless of filename suffix. The PNG datatype is
        required.

    EXAMPLE
        ScreenGrabber RAM:shot.png
        ScreenGrabber RAM:shot.png Workbench DELAY 5
*******/

//#define DEBUG 1

#include <aros/debug.h>
#include <datatypes/datatypes.h>
#include <datatypes/pictureclass.h>
#include <intuition/classes.h>
#include <dos/bptr.h>
#include <cybergraphx/cybergraphics.h>
#include <libraries/mui.h>
#include <libraries/asl.h>
#include <workbench/startup.h>

#include <proto/alib.h>
#include <proto/dos.h>
#include <proto/datatypes.h>
#include <proto/intuition.h>
#include <proto/cybergraphics.h>
#include <proto/muimaster.h>
#include <proto/graphics.h>
#include <proto/icon.h>

#include <stdio.h>
#include <string.h>

#include "locale.h"

#define APPNAME "ScreenGrabber"
#define VERSION "ScreenGrabber 0.5 (26.12.2026)"

#define DEFAULT_FILENAME "RAM:Screengrabber.png"

#define ARG_TEMPLATE "FILE,SCREEN,DELAY/N"

enum
{
    ARG_FILE,
    ARG_SCREEN,
    ARG_DELAY,
    ARG_COUNT
};

static const char version[] __attribute__((used)) = "$VER: " VERSION " \xA9 2026 AROS Dev Team";

static Object *app, *MainWindow, *ScreenList, *FilenameString, *SaveButton, *RefreshButton, *GrabButton;
static Object *Size, *Title, *DefTitle, *Pause, *Hide, *Progress;

static Object *DTImage = NULL;
static struct DiskObject *disko;

static struct Hook display_hook;
static struct Hook refresh_hook;
static struct Hook select_hook;
static struct Hook grab_hook;
static struct Hook save_hook;

/* Save a public screen (NULL = default public screen) as PNG after waiting
   for the given number of seconds. */
static LONG CaptureScreenToFile(CONST_STRPTR screenname, CONST_STRPTR filename,
    LONG delay)
{
    struct Screen *screen;
    Object *image = NULL;
    APTR row = NULL;
    BPTR fh = BNULL;
    LONG result = RETURN_FAIL;

    screen = LockPubScreen(screenname);
    if (!screen)
    {
        fprintf(stderr, "%s: unable to lock public screen '%s'\n",
            APPNAME, screenname ? (const char *)screenname : "<default>");
        return result;
    }

    row = AllocVec(4 * screen->Width, MEMF_ANY);
    if (!row)
    {
        fprintf(stderr, "%s: unable to allocate capture row\n", APPNAME);
        goto out;
    }

    if (delay > 0)
        Delay(delay * TICKS_PER_SECOND);

    image = NewDTObject((APTR)NULL,
        DTA_SourceType, DTST_RAM,
        DTA_BaseName, (IPTR)"png",
        PDTA_DestMode, PMODE_V43,
        TAG_DONE);
    if (image)
    {
        struct BitMapHeader *bmhd = NULL;

        GetDTAttrs(image, PDTA_BitMapHeader, (IPTR)&bmhd, TAG_DONE);
        if (bmhd)
        {
            ULONG y;
            struct pdtBlitPixelArray dtb;

            dtb.MethodID = PDTM_WRITEPIXELARRAY;
            dtb.pbpa_PixelData = row;
            dtb.pbpa_PixelFormat = PBPAFMT_ARGB;
            dtb.pbpa_PixelArrayMod = screen->Width;
            dtb.pbpa_Left = 0;
            dtb.pbpa_Width = screen->Width;
            dtb.pbpa_Height = 1;

            bmhd->bmh_Width = screen->Width;
            bmhd->bmh_Height = screen->Height;
            bmhd->bmh_Depth = 24;
            bmhd->bmh_PageWidth = screen->Width;
            bmhd->bmh_PageHeight = screen->Height;

            for (y = 0; y < screen->Height; y++)
            {
                ReadPixelArray(row, 0, 0, 4 * screen->Width,
                    &screen->RastPort, 0, y, screen->Width, 1,
                    RECTFMT_ARGB);
                dtb.pbpa_Top = y;
                DoMethodA(image, (Msg)&dtb);
            }

            fh = Open(filename, MODE_NEWFILE);
            if (fh)
            {
                struct dtWrite dtw;

                dtw.MethodID = DTM_WRITE;
                dtw.dtw_GInfo = NULL;
                dtw.dtw_FileHandle = fh;
                dtw.dtw_Mode = DTWM_RAW;
                dtw.dtw_AttrList = NULL;

                SetIoErr(0);
                DoMethodA(image, (Msg)&dtw);
                if (IoErr() == 0)
                {
                    printf("%s: captured %ux%u public screen to %s\n",
                        APPNAME, screen->Width, screen->Height, filename);
                    result = RETURN_OK;
                }
                else
                {
                    fprintf(stderr, "%s: failed to write %s (IoErr=%ld)\n",
                        APPNAME, filename, IoErr());
                }
            }
            else
            {
                fprintf(stderr, "%s: unable to open %s (IoErr=%ld)\n",
                    APPNAME, filename, IoErr());
            }
        }
    }
    else
    {
        fprintf(stderr, "%s: unable to create PNG datatype object\n", APPNAME);
    }

out:
    if (fh) Close(fh);
    if (image) DisposeDTObject(image);
    if (row) FreeVec(row);
    UnlockPubScreen(NULL, screen);
    return result;
}

AROS_UFH3(void, display_function,
    AROS_UFHA(struct Hook *, h, A0),
    AROS_UFHA(char **, strings, A2),
    AROS_UFHA(struct PubScreenNode *, psn, A1))
{
    AROS_USERFUNC_INIT

    static char buff[200];

    if (psn)
    {
        snprintf(buff, sizeof(buff)-1, "%s", psn->psn_Node.ln_Name);
        strings[0] = buff;
    }

    AROS_USERFUNC_EXIT
}

static void RefreshScreens()
{
    struct List *list;
    struct PubScreenNode *psn;
    
    DoMethod(ScreenList, MUIM_List_Clear);
    
    list = LockPubScreenList();

    ForeachNode(list, psn)
    {
        DoMethod(ScreenList, MUIM_List_InsertSingle, (IPTR)psn, MUIV_List_Insert_Bottom);
    }

    UnlockPubScreenList();
}

AROS_UFH3(void, refresh_function,
    AROS_UFHA(struct Hook *, h, A0),
    AROS_UFHA(char **, dummy, A2),
    AROS_UFHA(struct Screen *, dummy2, A1))
{
    AROS_USERFUNC_INIT

    RefreshScreens();

    AROS_USERFUNC_EXIT
}

AROS_UFH3(void, select_function,
    AROS_UFHA(struct Hook *, h, A0),
    AROS_UFHA(Object *, object, A2),
    AROS_UFHA(APTR, msg, A1))
{
    AROS_USERFUNC_INIT

    ULONG active = XGET(object, MUIA_List_Active);

    if (active != MUIV_List_Active_Off)
    {
        struct PubScreenNode *psn;
        struct Screen *screen;
        char buff[200];
        
        DoMethod(object, MUIM_List_GetEntry, active, (IPTR)&psn);
        screen=psn->psn_Screen;

        snprintf(buff, sizeof(buff)-1, _(MSG_SCREEN_PARM),
            screen->Width, screen->Height, GetBitMapAttr(screen->RastPort.BitMap,BMA_DEPTH));
        set(Size, MUIA_Text_Contents, buff);
        set(Title, MUIA_Text_Contents, screen->Title);
        set(DefTitle, MUIA_Text_Contents, screen->DefaultTitle);

        set(GrabButton, MUIA_Disabled, FALSE);
    }
    else
    {
        set(GrabButton, MUIA_Disabled, TRUE);
        set(Size, MUIA_Text_Contents, "");
        set(Title, MUIA_Text_Contents, "");
        set(DefTitle, MUIA_Text_Contents, "");
    }

    AROS_USERFUNC_EXIT
}

AROS_UFH3(void, grab_function,
    AROS_UFHA(struct Hook *, h, A0),
    AROS_UFHA(char **, dummy, A2),
    AROS_UFHA(struct Screen *, dummy2, A1))
{
    AROS_USERFUNC_INIT

    ULONG delay,active;
    BOOL hide_win;
    struct PubScreenNode *psn;
    struct Screen *screen;

    delay = XGET(Pause, MUIA_Numeric_Value) * 10;
    hide_win = XGET(Hide, MUIA_Selected);
   
    active = XGET(ScreenList, MUIA_List_Active);
    DoMethod(ScreenList, MUIM_List_GetEntry, active, (IPTR)&psn);
    screen = LockPubScreen(psn->psn_Node.ln_Name);

    D(bug("delay=%d, hide=%d\n", delay, hide_win));

    if (screen)
    {
        APTR dst;

        if (delay)
        {
            set(Progress, MUIA_Gauge_Current, delay);
            set(Progress, MUIA_Gauge_Max, delay);
        }
        else if (hide_win) set(MainWindow, MUIA_Window_Open, FALSE);

        while(delay) {
            delay--;
            set(Progress, MUIA_Gauge_Current, delay);
            Delay(5);
            if ((delay < 5) && hide_win) set(MainWindow, MUIA_Window_Open, FALSE);
        }

        dst = AllocVec(4*screen->Width, MEMF_ANY);
        if (dst)
        {

            if (DTImage) DisposeDTObject(DTImage);

            DTImage = NewDTObject((APTR)NULL,
                    DTA_SourceType, DTST_RAM,
                    DTA_BaseName, (IPTR)"png",
                    PDTA_DestMode, PMODE_V43,
                    TAG_DONE);

            if (DTImage)
            {
                struct BitMapHeader *bmhd = NULL;

                GetDTAttrs(DTImage, PDTA_BitMapHeader, (IPTR)&bmhd, TAG_DONE);
                if (bmhd)
                {
                    ULONG y;
                    struct pdtBlitPixelArray dtb;
                    dtb.MethodID = PDTM_WRITEPIXELARRAY;
                    dtb.pbpa_PixelData = dst;
                    dtb.pbpa_PixelFormat = PBPAFMT_ARGB;
                    dtb.pbpa_PixelArrayMod = screen->Width;
                    dtb.pbpa_Left = 0;
                    dtb.pbpa_Width = screen->Width;
                    dtb.pbpa_Height = 1;

                    bmhd->bmh_Width = screen->Width;
                    bmhd->bmh_Height = screen->Height;
                    bmhd->bmh_Depth = 24;
                    bmhd->bmh_PageWidth = 320;
                    bmhd->bmh_PageHeight = 240;

                    for (y=0; y < screen->Height; y++)
                    {
                        ReadPixelArray(dst, 0, 0, 4*screen->Width, &screen->RastPort, 0, y, screen->Width, 1, RECTFMT_ARGB);
                        dtb.pbpa_Top = y;

                        DoMethodA(DTImage, (Msg) &dtb);
                    }

                    set(SaveButton, MUIA_Disabled, FALSE);
                }
            }
            else
            {
                MUI_Request(app, MainWindow, 0, _(MSG_ERROR_TITLE), _(MSG_GAD_OK), _(MSG_ERR_DATATYPE), NULL );
            }

            FreeVec(dst);
        }
        else
        {
            MUI_Request(app, MainWindow, 0, _(MSG_ERROR_TITLE), _(MSG_GAD_OK), _(MSG_NORAM), NULL);
        }


        if (hide_win)
            set(MainWindow, MUIA_Window_Open, TRUE);

        UnlockPubScreen(NULL, screen);
    }
    
    AROS_USERFUNC_EXIT
}

AROS_UFH3(void, save_function,
    AROS_UFHA(struct Hook *, h, A0),
    AROS_UFHA(char **, dummy, A2),
    AROS_UFHA(struct Screen *, dummy2, A1))
{
    AROS_USERFUNC_INIT

    struct dtWrite dtw;
    UBYTE *filename;
    UBYTE *infofilename;
    BPTR fh;
    BPTR oldfile;
    BPTR oldinfofile;

    filename = (UBYTE*)XGET(FilenameString, MUIA_String_Contents);

    // Does file or icon already exist?
    infofilename = AllocVec(strlen(filename) + 6, MEMF_ANY);
    if ( infofilename == NULL )
    {
        MUI_Request(app, MainWindow, 0, _(MSG_ERROR_TITLE), _(MSG_GAD_OK), _(MSG_NORAM), NULL);
        return;
    }
    strcpy(infofilename, filename);
    strcat(infofilename, ".info");

    oldfile = Open(filename, MODE_OLDFILE);
    oldinfofile = Open(infofilename, MODE_OLDFILE);
    if (oldfile || oldinfofile)
    {
        if (oldfile) Close(oldfile);
        if (oldinfofile) Close(oldinfofile);
        if (MUI_Request(app, MainWindow, 0, _(MSG_ERROR_TITLE), _(MSG_GAD_YESNO), _(MSG_OVERWRITE), filename ) == 0)
        {
            FreeVec(infofilename);
            return;
        }
    }
    FreeVec(infofilename);
    
    if ((fh = Open(filename, MODE_NEWFILE)))
    {
        dtw.MethodID = DTM_WRITE;
        dtw.dtw_GInfo = NULL;
        dtw.dtw_FileHandle = fh;
        dtw.dtw_Mode = DTWM_RAW;
        dtw.dtw_AttrList = NULL;

        DoMethodA(DTImage, (Msg) &dtw);
        if (IoErr())
        {
            MUI_Request(app, MainWindow, 0, _(MSG_ERROR_TITLE), _(MSG_GAD_OK), _(MSG_ERR_DATATYPEIO), filename, IoErr() );
        }

        Close(fh);
    }
    else
    {
        MUI_Request(app, MainWindow, 0, _(MSG_ERROR_TITLE), _(MSG_GAD_OK), _(MSG_ERR_OPENFILE), filename);
    }

    AROS_USERFUNC_EXIT
}




BOOL GUIInit()
{
    BOOL retval = FALSE;
    D(bug("GUIInit()\n"));
    
    app = ApplicationObject,
            MUIA_Application_Title, (IPTR)APPNAME,
            MUIA_Application_Version, (IPTR)VERSION,
            MUIA_Application_Copyright, (IPTR)"\xA9 2004-2026, The AROS Development Team",
            MUIA_Application_Author, (IPTR)"Michal Schulz",
            MUIA_Application_Description, _(MSG_WINDOW_TITLE),
        disko ? MUIA_Application_DiskObject : TAG_IGNORE, (IPTR)disko,
            MUIA_Application_Base, (IPTR)"SCREENGRABBER",

            SubWindow, MainWindow = WindowObject,
                MUIA_Window_Title, _(MSG_WINDOW_TITLE),
                MUIA_Window_ID, MAKE_ID('S','G','W','N'),
                WindowContents, HGroup,
                    MUIA_Group_SameWidth, FALSE,
                    Child, VGroup,
                        MUIA_Weight, 100,
                        Child, ListviewObject,
                            MUIA_Listview_List, ScreenList = ListObject,
                                InputListFrame,
                                MUIA_List_AdjustWidth, FALSE,
                                MUIA_List_DisplayHook, &display_hook,
                                End,
                            End,
                        Child, RefreshButton = MUI_MakeObject(MUIO_Button, _(MSG_REFRESH)),
                        End,    // VGroup
                    Child, VGroup,
                        MUIA_Weight, 200,
                        Child, VGroup,
                            TextFrame,
                            MUIA_Background, MUII_PageBack,
                            InnerSpacing(5,5),
                            Child, VGroup, GroupFrameT(_(MSG_SCREEN_INFO)),
                                Child, ColGroup(2),
                                    Child, Label(_(MSG_SIZE)),
                                    Child, Size = TextObject,
                                        StringFrame,
                                        MUIA_Text_SetMax, FALSE,
                                        MUIA_Text_Contents, "",
                                    End,
                                End,
                                Child, ColGroup(2),
                                    Child, Label(_(MSG_TITLE)),
                                    Child, Title = TextObject,
                                        StringFrame,
                                        MUIA_Text_SetMax, FALSE,
                                        MUIA_Text_Contents, "",
                                    End,
                                End,
                                Child, ColGroup(2),
                                    Child, Label(_(MSG_DEFAULT_TITLE)),
                                    Child, DefTitle = TextObject,
                                        StringFrame,
                                        MUIA_Text_SetMax, FALSE,
                                        MUIA_Text_Contents, "",
                                    End,
                                End,
                            End,
                            Child, VGroup, GroupFrameT(_(MSG_GRABBING_OPTIONS)),
                                Child, ColGroup(2),
                                    Child, Label(_(MSG_DELAY)),
                                    Child, Pause = SliderObject,
                                        MUIA_Numeric_Min, 0,
                                        MUIA_Numeric_Max, 30,
                                        MUIA_Numeric_Value, 0,
                                    End,
                                End,
                                Child, HGroup,
                                    Child, HVSpace,
                                    Child, Label(_(MSG_HIDE)),
                                    Child, Hide = MUI_MakeObject(MUIO_Checkmark, "aaaa"),
                                End,
                            End,
                            Child, GrabButton = MUI_MakeObject(MUIO_Button, _(MSG_SCREENSHOT)),
                            Child, Progress = GaugeObject,
                                GaugeFrame,
                                MUIA_Gauge_Horiz, TRUE,
                                MUIA_FixHeight, 8,
                                MUIA_Gauge_Current, 0,
                            End,
                            Child, VGroup, GroupFrameT(_(MSG_SAVE_OPTIONS)),
                                Child, PopaslObject,
                                    ASLFR_DoSaveMode, TRUE,
                                    MUIA_Popstring_String, FilenameString = MUI_MakeObject(MUIO_String, NULL, 200),
                                    MUIA_Popstring_Button, PopButton(MUII_PopFile),
                                End,
                                Child, SaveButton = MUI_MakeObject(MUIO_Button, _(MSG_SAVE_FILE)),
                            End,
                        End,
                    End,
                End, // WindowContents
            End, // WindowObject
        End; // ApplicationObject

    if (app)
    {
        D(bug("app=%p\n",app));
        set(SaveButton, MUIA_Disabled, TRUE);
        set(GrabButton, MUIA_Disabled, TRUE);
        set(FilenameString, MUIA_String_Contents, DEFAULT_FILENAME);

        DoMethod(RefreshButton, MUIM_Notify, MUIA_Pressed, FALSE,
            (IPTR)app, 2, MUIM_CallHook, (IPTR)&refresh_hook);

        DoMethod(GrabButton, MUIM_Notify, MUIA_Pressed, FALSE,
            (IPTR)app, 2, MUIM_CallHook, (IPTR)&grab_hook);

        DoMethod(SaveButton, MUIM_Notify, MUIA_Pressed, FALSE,
            (IPTR)app, 2, MUIM_CallHook, (IPTR)&save_hook);

        DoMethod(ScreenList, MUIM_Notify, MUIA_List_Active, MUIV_EveryTime,
            (IPTR)ScreenList, 2, MUIM_CallHook, (IPTR)&select_hook);

        DoMethod(MainWindow, MUIM_Notify, MUIA_Window_CloseRequest, TRUE,
            (IPTR)app, 2, MUIM_Application_ReturnID, MUIV_Application_ReturnID_Quit);

        retval = TRUE;
    }

    return retval;
}

int main(int argc, char **argv)
{
    static struct WBStartup *wbstartup;
    static struct WBArg *wb_arg;
    static STRPTR cxname;
    int result = RETURN_OK;

    if (argc)
    {
        IPTR args[ARG_COUNT] = { 0 };
        struct RDArgs *rda = ReadArgs(ARG_TEMPLATE, args, NULL);

        if (!rda)
        {
            PrintFault(IoErr(), APPNAME);
            return RETURN_FAIL;
        }

        if (args[ARG_FILE])
        {
            result = CaptureScreenToFile((CONST_STRPTR)args[ARG_SCREEN],
                (CONST_STRPTR)args[ARG_FILE],
                args[ARG_DELAY] ? *(LONG *)args[ARG_DELAY] : 0);
            FreeArgs(rda);
            return result;
        }

        if (args[ARG_SCREEN] || args[ARG_DELAY])
        {
            /* Capturing without the GUI needs a file name */
            FreeArgs(rda);
            PrintFault(ERROR_REQUIRED_ARG_MISSING, APPNAME);
            return RETURN_FAIL;
        }
        FreeArgs(rda);

        cxname=argv[0];
    }
    else
    {
        wbstartup = (struct WBStartup *)argv;
        wb_arg    = wbstartup->sm_ArgList;
        cxname    = wb_arg->wa_Name;
    }
    disko = GetDiskObject(cxname);

    display_hook.h_Entry = (APTR)display_function;
    refresh_hook.h_Entry = (APTR)refresh_function;
    select_hook.h_Entry = (APTR)select_function;
    grab_hook.h_Entry = (APTR)grab_function;
    save_hook.h_Entry = (APTR)save_function;
    if (GUIInit())
    {
        set(MainWindow, MUIA_Window_Open, TRUE);
        if (XGET(MainWindow, MUIA_Window_Open))
        {
            RefreshScreens();
            DoMethod(app, MUIM_Application_Execute);
        }
        set(MainWindow, MUIA_Window_Open, FALSE);
        MUI_DisposeObject(app);
        if (DTImage) DisposeDTObject(DTImage);
        DTImage = NULL;
    }
    else
    {
        MUI_Request(NULL, NULL, 0, _(MSG_ERROR_TITLE), _(MSG_GAD_OK), _(MSG_ERR_APP), NULL);
        result = RETURN_FAIL;
    }
    if (disko) FreeDiskObject(disko);
    return result;
}
