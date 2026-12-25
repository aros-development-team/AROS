/*
    Copyright (C) 1995-2022, The AROS Development Team. All rights reserved.
*/

//#define DEBUG 1
#include <aros/debug.h>

#include <exec/types.h>
#include <workbench/startup.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/icon.h>
#include <proto/utility.h>
#include <proto/alib.h>

#define MUIMASTER_YES_INLINE_STDARG
#include <proto/muimaster.h>
#include <libraries/mui.h>
#include <zune/clock.h>

#include <stdio.h>  /* snprintf() */
#include <string.h> /* memset() */
#include <stdlib.h> /* exit() */

#include "locale.h"
#include "version.h"

/*** Version string *********************************************************/

char *versionString = VERSIONSTR;

/*** Argument parsing *******************************************************/

#define ARG_TEMPLATE    "DIGITAL/S,LEFT/N,TOP/N,WIDTH/N,HEIGHT/N," \
                        "24HOUR/S,SECONDS/S,DATE/S,PUBSCREEN/K"

enum {
    ARG_DIGITAL = 0,
    ARG_LEFT,
    ARG_TOP,
    ARG_WIDTH,
    ARG_HEIGHT,
    ARG_24HOUR,
    ARG_SECONDS,
    ARG_DATE,
    ARG_PUBSCREEN,
    NUM_ARGS
};

/*** Variables **************************************************************/
/* Options ******************************************************************/

struct ClockOptions
{
    BOOL   digital;     /* digital instead of analog display */
    LONG   left;
    LONG   top;
    LONG   width;       /* MUIV_Window_Width_Default if not given */
    LONG   height;      /* MUIV_Window_Height_Default if not given */
    BOOL   hour24;      /* 24 hour instead of 12 hour display */
    BOOL   seconds;     /* show seconds */
    BOOL   date;        /* show date */
    STRPTR pubscreen;   /* allocated with StrDup(), or NULL */
};

static struct ClockOptions options =
{
    .digital   = FALSE,
    .left      = MUIV_Window_LeftEdge_Centered,
    .top       = MUIV_Window_TopEdge_Centered,
    .width     = MUIV_Window_Width_Default,
    .height    = MUIV_Window_Height_Default,
    .hour24    = FALSE,
    .seconds   = FALSE,
    .date      = FALSE,
    .pubscreen = NULL
};

/* User interface ***********************************************************/
Object *application, *window, *clockobj;

enum {
    ID_ANALOG = 1,
    ID_DIGITAL,
    ID_DATE,
    ID_SECONDS,
    ID_SAVE
};

/* Workbench startup message, or NULL if started from a shell */
static struct WBStartup *wbstartup;


/*** Functions **************************************************************/

void ShowMessage(CONST_STRPTR title, CONST_STRPTR text, CONST_STRPTR gadgets)
{
    MUI_RequestA(application, window, 0, title, gadgets, text, NULL);
}

void Cleanup(CONST_STRPTR message)
{
    if(message != NULL)
    {
        if
        (
               IntuitionBase != NULL
            && ((struct Process *) FindTask(NULL))->pr_CLI == BNULL
        )
        {
            ShowMessage("Clock", message, MSG(MSG_OK));
        }
        else
        {
            Printf("Clock: %s\n", message);
        }
    }
    
    FreeVec(options.pubscreen);
    Locale_Deinitialize();
    
    if (message != NULL)
        exit(20);
    else
        exit(0);
}

static void GetArguments(int argc, char **argv)
{
    if (argc == 0) /* started from WB */
    {
        wbstartup = (struct WBStartup *)argv;

        UBYTE **array = ArgArrayInit(argc, (UBYTE **)argv);
        options.digital   = FindToolType((CONST STRPTR *)array, "DIGITAL") != NULL;
        options.left      = ArgInt(array, "LEFT", options.left);
        options.top       = ArgInt(array, "TOP", options.top);
        options.width     = ArgInt(array, "WIDTH", options.width);
        options.height    = ArgInt(array, "HEIGHT", options.height);
        options.hour24    = FindToolType((CONST STRPTR *)array, "24HOUR") != NULL;
        options.seconds   = FindToolType((CONST STRPTR *)array, "SECONDS") != NULL;
        options.date      = FindToolType((CONST STRPTR *)array, "DATE") != NULL;
        options.pubscreen = StrDup(ArgString(array, "PUBSCREEN", NULL));
        ArgArrayDone();
    }
    else
    {
#       define TMPSIZE 256
        TEXT           tmp[TMPSIZE];
        struct RDArgs *rdargs = NULL;
        IPTR           args[NUM_ARGS];

        memset(args, 0, sizeof(args));
        rdargs = ReadArgs(ARG_TEMPLATE, args, NULL);
        if (rdargs == NULL)
        {
            Fault(IoErr(), 0, tmp, TMPSIZE);
            Cleanup(tmp);
        }

        options.digital = args[ARG_DIGITAL] != 0;
        if (args[ARG_LEFT])      options.left      = *(LONG *)args[ARG_LEFT];
        if (args[ARG_TOP])       options.top       = *(LONG *)args[ARG_TOP];
        if (args[ARG_WIDTH])     options.width     = *(LONG *)args[ARG_WIDTH];
        if (args[ARG_HEIGHT])    options.height    = *(LONG *)args[ARG_HEIGHT];
        options.hour24  = args[ARG_24HOUR] != 0;
        options.seconds = args[ARG_SECONDS] != 0;
        options.date    = args[ARG_DATE] != 0;
        if (args[ARG_PUBSCREEN]) options.pubscreen = StrDup((STRPTR)args[ARG_PUBSCREEN]);

        FreeArgs(rdargs);
#       undef TMPSIZE
    }

    /* The digital clock uses the size of its text by default. */
    if (!options.digital)
    {
        if (options.width == MUIV_Window_Width_Default)   options.width  = 150;
        if (options.height == MUIV_Window_Height_Default) options.height = 150;
    }

    D(bug("Clock digital %d left %d top %d width %d height %d\n",
                options.digital, options.left, options.top, options.width, options.height));
    D(bug("Clock 24hour %d seconds %d date %d pubscreen %s\n",
                options.hour24, options.seconds, options.date,
                options.pubscreen ? options.pubscreen : (STRPTR)"(default)"));
}

/* Settings *****************************************************************/

#define CLOCK_WINDOW_ID (options.digital ? MAKE_ID('C','K','W','D') : MAKE_ID('C','K','W','N'))
#define CLOCK_FONT      (options.digital ? MUIV_Font_Big : MUIV_Font_Inherit)

/*
 * Pass the changed options to the clock. The window is reopened because the
 * minimum size and the font are only evaluated while it is opened.
 */
static void ApplySettings(BOOL modechanged)
{
    IPTR left = 0, top = 0, width = 0, height = 0;

    get(window, MUIA_Window_LeftEdge, &left);
    get(window, MUIA_Window_TopEdge, &top);
    if (modechanged)
    {
        /* analog and digital clock need different sizes */
        width  = options.digital ? MUIV_Window_Width_Default : 150;
        height = options.digital ? MUIV_Window_Height_Default : 150;
    }
    else
    {
        get(window, MUIA_Window_Width, &width);
        get(window, MUIA_Window_Height, &height);
    }

    SetAttrs(window, MUIA_Window_Open, FALSE, TAG_DONE);

    SetAttrs
    (
        clockobj,
        MUIA_Font,              CLOCK_FONT,
        MUIA_Clock_Digital,     options.digital,
        MUIA_Clock_ShowSeconds, options.seconds,
        MUIA_Clock_ShowDate,    options.date,
        TAG_DONE
    );
    SetAttrs
    (
        window,
        MUIA_Window_ID,         CLOCK_WINDOW_ID,
        MUIA_Window_LeftEdge,   left,
        MUIA_Window_TopEdge,    top,
        MUIA_Window_Width,      width,
        MUIA_Window_Height,     height,
        MUIA_Window_Open,       TRUE,
        TAG_DONE
    );
}

/*
 * Check whether a tooltype has the given name. Disabled tooltypes, which are
 * enclosed in parentheses, match too.
 */
static BOOL MatchToolType(CONST_STRPTR tooltype, CONST_STRPTR name)
{
    ULONG len = strlen(name);

    if (*tooltype == '(') tooltype++;

    return Strnicmp(tooltype, name, len) == 0
        && (tooltype[len] == '\0' || tooltype[len] == '=' || tooltype[len] == ')');
}

#define NUM_SETTINGS    8
#define SETTING_SIZE    32

/*
 * Return a NULL terminated copy of the tooltype array with the current
 * settings. Other tooltypes are kept. The strings are borrowed from oldtypes
 * and settings. Free the array with FreeVec().
 */
static STRPTR *MergeToolTypes(STRPTR *oldtypes, TEXT settings[NUM_SETTINGS][SETTING_SIZE])
{
    static CONST_STRPTR const names[NUM_SETTINGS] =
    {
        "DIGITAL", "LEFT", "TOP", "WIDTH", "HEIGHT", "24HOUR", "SECONDS", "DATE"
    };
    BOOL    done[NUM_SETTINGS] = { FALSE };
    STRPTR *newtypes;
    ULONG   count = 0, n = 0, i, k;

    if (oldtypes)
        while (oldtypes[count]) count++;

    newtypes = AllocVec((count + NUM_SETTINGS + 1) * sizeof(STRPTR), MEMF_CLEAR);
    if (newtypes == NULL) return NULL;

    for (i = 0; i < count; i++)
    {
        for (k = 0; k < NUM_SETTINGS; k++)
            if (MatchToolType(oldtypes[i], names[k])) break;

        if (k == NUM_SETTINGS)
        {
            newtypes[n++] = oldtypes[i];
        }
        else if (!done[k])
        {
            newtypes[n++] = settings[k];
            done[k] = TRUE;
        }
    }

    for (k = 0; k < NUM_SETTINGS; k++)
        if (!done[k]) newtypes[n++] = settings[k];

    return newtypes;
}

/*
 * Save the current settings, including position and size of the window, to
 * the tooltypes of the program icon.
 */
static void SaveSettings(void)
{
    TEXT               settings[NUM_SETTINGS][SETTING_SIZE];
    TEXT               progname[256];
    STRPTR             iconname = NULL;
    BPTR               icondir = BNULL, olddir;
    struct DiskObject *icon;
    IPTR               left = 0, top = 0, width = 0, height = 0;
    BOOL               success = FALSE;

    get(window, MUIA_Window_LeftEdge, &left);
    get(window, MUIA_Window_TopEdge, &top);
    get(window, MUIA_Window_Width, &width);
    get(window, MUIA_Window_Height, &height);

    /* same order as in MergeToolTypes() */
    snprintf(settings[0], SETTING_SIZE, "%s", options.digital ? "DIGITAL" : "(DIGITAL)");
    snprintf(settings[1], SETTING_SIZE, "LEFT=%d", (int)left);
    snprintf(settings[2], SETTING_SIZE, "TOP=%d", (int)top);
    snprintf(settings[3], SETTING_SIZE, "WIDTH=%d", (int)width);
    snprintf(settings[4], SETTING_SIZE, "HEIGHT=%d", (int)height);
    snprintf(settings[5], SETTING_SIZE, "%s", options.hour24 ? "24HOUR" : "(24HOUR)");
    snprintf(settings[6], SETTING_SIZE, "%s", options.seconds ? "SECONDS" : "(SECONDS)");
    snprintf(settings[7], SETTING_SIZE, "%s", options.date ? "DATE" : "(DATE)");

    if (wbstartup)
    {
        icondir  = wbstartup->sm_ArgList[0].wa_Lock;
        iconname = (STRPTR)wbstartup->sm_ArgList[0].wa_Name;
    }
    else if (GetProgramName(progname, sizeof(progname)))
    {
        icondir  = GetProgramDir();
        iconname = FilePart(progname);
    }

    if (iconname)
    {
        olddir = CurrentDir(icondir);

        /* uses the default tool icon if the program has none */
        icon = GetDiskObjectNew(iconname);
        if (icon)
        {
            STRPTR *oldtypes = (STRPTR *)icon->do_ToolTypes;
            STRPTR *newtypes = MergeToolTypes(oldtypes, settings);

            if (newtypes)
            {
                icon->do_ToolTypes = (APTR)newtypes;
                success = PutDiskObject(iconname, icon);
                icon->do_ToolTypes = (APTR)oldtypes;
                FreeVec(newtypes);
            }
            FreeDiskObject(icon);
        }

        CurrentDir(olddir);
    }

    if (!success)
        ShowMessage(MSG(MSG_WINDOW_TITLE), MSG(MSG_ERROR_DISKOBJECT), MSG(MSG_OK));
}

/* Menu *********************************************************************/

/*
 * Create the menu strip. The items send their MUIA_UserData as return ID.
 */
static Object *CreateMenu(void)
{
    return (Object *)MenustripObject,
        MUIA_Family_Child, (IPTR) MenuObject,
            MUIA_Menu_Title, (IPTR) MSG(MSG_MENU_PROJECT),
            MUIA_Family_Child, (IPTR) MenuitemObject,
                MUIA_Menuitem_Title,    (IPTR) MSG(MSG_MENU_ANALOG),
                MUIA_Menuitem_Checkit,  TRUE,
                MUIA_Menuitem_Checked,  !options.digital,
                MUIA_Menuitem_Exclude,  1 << 1, /* Digital */
                MUIA_UserData,          ID_ANALOG,
            End,
            MUIA_Family_Child, (IPTR) MenuitemObject,
                MUIA_Menuitem_Title,    (IPTR) MSG(MSG_MENU_DIGITAL),
                MUIA_Menuitem_Checkit,  TRUE,
                MUIA_Menuitem_Checked,  options.digital,
                MUIA_Menuitem_Exclude,  1 << 0, /* Analog */
                MUIA_UserData,          ID_DIGITAL,
            End,
            MUIA_Family_Child, (IPTR) MenuitemObject,
                MUIA_Menuitem_Title,    (IPTR) NM_BARLABEL,
            End,
            MUIA_Family_Child, (IPTR) MenuitemObject,
                MUIA_Menuitem_Title,    (IPTR) MSG(MSG_MENU_QUIT),
                MUIA_Menuitem_Shortcut, (IPTR) "Q",
                MUIA_UserData,          MUIV_Application_ReturnID_Quit,
            End,
        End,
        MUIA_Family_Child, (IPTR) MenuObject,
            MUIA_Menu_Title, (IPTR) MSG(MSG_MENU_SETTINGS),
            MUIA_Family_Child, (IPTR) MenuitemObject,
                MUIA_Menuitem_Title,    (IPTR) MSG(MSG_MENU_DATE),
                MUIA_Menuitem_Checkit,  TRUE,
                MUIA_Menuitem_Toggle,   TRUE,
                MUIA_Menuitem_Checked,  options.date,
                MUIA_UserData,          ID_DATE,
            End,
            MUIA_Family_Child, (IPTR) MenuitemObject,
                MUIA_Menuitem_Title,    (IPTR) MSG(MSG_MENU_SECONDS),
                MUIA_Menuitem_Checkit,  TRUE,
                MUIA_Menuitem_Toggle,   TRUE,
                MUIA_Menuitem_Checked,  options.seconds,
                MUIA_UserData,          ID_SECONDS,
            End,
            MUIA_Family_Child, (IPTR) MenuitemObject,
                MUIA_Menuitem_Title,    (IPTR) NM_BARLABEL,
            End,
            MUIA_Family_Child, (IPTR) MenuitemObject,
                MUIA_Menuitem_Title,    (IPTR) MSG(MSG_MENU_SAVE),
                MUIA_UserData,          ID_SAVE,
            End,
        End,
    End;
}

/* Main loop ****************************************************************/

static void HandleEvents(void)
{
    ULONG sigs = 0;
    LONG  id;

    while
    (
        (id = (LONG)DoMethod(application, MUIM_Application_NewInput, (IPTR)&sigs))
        != MUIV_Application_ReturnID_Quit
    )
    {
        switch (id)
        {
            case ID_ANALOG:
            case ID_DIGITAL:
                /* selecting the checked item again changes nothing */
                if (options.digital != (id == ID_DIGITAL))
                {
                    options.digital = (id == ID_DIGITAL);
                    ApplySettings(TRUE);
                }
                break;

            case ID_DATE:
                options.date = !options.date;
                ApplySettings(FALSE);
                break;

            case ID_SECONDS:
                options.seconds = !options.seconds;
                ApplySettings(FALSE);
                break;

            case ID_SAVE:
                SaveSettings();
                break;
        }

        if (sigs)
        {
            sigs = Wait(sigs | SIGBREAKF_CTRL_C);
            if (sigs & SIGBREAKF_CTRL_C) break;
        }
    }
}

int main(int argc, char **argv)
{
    Locale_Initialize();
    GetArguments(argc, argv);
    
    application = (Object *)ApplicationObject,
        MUIA_Application_Title, (IPTR) MSG(MSG_WINDOW_TITLE),
        MUIA_Application_Version, (IPTR) versionString,
        MUIA_Application_Copyright, (IPTR)"\xa9 2006, The AROS Development Team",
        MUIA_Application_Description, (IPTR) MSG(MSG_DESCRIPTION),
        MUIA_Application_Base, (IPTR) "CLOCK",
        SubWindow, (IPTR) (window = (Object *)WindowObject,
            MUIA_Window_Title,    (IPTR) MSG(MSG_WINDOW_TITLE),
            MUIA_Window_Activate,        TRUE,
            MUIA_Window_Menustrip,       (IPTR) CreateMenu(),
            MUIA_Window_LeftEdge,        options.left,
            MUIA_Window_TopEdge,         options.top,
            MUIA_Window_Width,           options.width,
            MUIA_Window_Height,          options.height,
            MUIA_Window_PublicScreen,    (IPTR) options.pubscreen,
            MUIA_Window_ID,              CLOCK_WINDOW_ID,
            WindowContents, (IPTR) (clockobj = (Object *)ClockObject,
                MUIA_Font,              CLOCK_FONT,
                MUIA_Clock_Digital,     options.digital,
                MUIA_Clock_24Hour,      options.hour24,
                MUIA_Clock_ShowSeconds, options.seconds,
                MUIA_Clock_ShowDate,    options.date,
            End),
        End),
    End;

    if (application)
    {
        DoMethod
        (
            window, MUIM_Notify, MUIA_Window_CloseRequest, TRUE,
            (IPTR) application, 2,
            MUIM_Application_ReturnID, MUIV_Application_ReturnID_Quit
        );
        
        SetAttrs(window, MUIA_Window_Open, TRUE, TAG_DONE);
        
        HandleEvents();
        
        SetAttrs(window, MUIA_Window_Open, FALSE, TAG_DONE);
        MUI_DisposeObject(application);
    }
    else
    {
        Cleanup(MSG(MSG_ERROR_CANT_CREATE_APPLICATION));
    }
    
    Cleanup(NULL);
    
    return 0;
}
