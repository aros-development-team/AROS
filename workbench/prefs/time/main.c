/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

/*********************************************************************************************/

#include "global.h"
#include "version.h"
#include "catalogs/catalog_version.h"

#include <stdlib.h>

#include <aros/debug.h>

#include <zune/clock.h>
#include <zune/calendar.h>

/*********************************************************************************************/

#define ARG_TEMPLATE    "FROM,EDIT/S,USE/S,SAVE/S,PUBSCREEN/K"

#define ARG_FROM        0
#define ARG_EDIT        1
#define ARG_USE         2
#define ARG_SAVE        3
#define ARG_PUBSCREEN   4

#define NUM_ARGS        5

#define DO_SPECIAL_BUTTON_LAYOUT 1 /* all button get same width, but as small as possible,
                                      and spread along whole parent group */

#define SPACING_BUTTONGROUP 4

#define RETURNID_USE    1
#define RETURNID_SAVE   2

/*********************************************************************************************/

static struct Hook              yearhook, clockhook, activehook, restorehook;
#if DO_SPECIAL_BUTTON_LAYOUT
static struct Hook              buttonlayouthook;
#endif
static struct RDArgs            *myargs;
static Object                   *activetimestrobj = NULL;
static IPTR                     args[NUM_ARGS];

static CONST_STRPTR monthlabels[] =
{
    (STRPTR)"January",
    (STRPTR)"February",
    (STRPTR)"March",
    (STRPTR)"April",
    (STRPTR)"May",
    (STRPTR)"June",
    (STRPTR)"July",
    (STRPTR)"August",
    (STRPTR)"September",
    (STRPTR)"October",
    (STRPTR)"November",
    (STRPTR)"December",
    NULL
};

/*********************************************************************************************/

static void CloseTimerDev(void);
static void FreeArguments(void);
static void KillGUI(void);

/*********************************************************************************************/

/*
 * Display an EasyRequestArgs requester without a parent window. The caller
 * supplies the title and format strings; no formatting arguments are
 * supplied. Return the requester result converted to WORD.
 */
WORD ShowMessage(STRPTR title, STRPTR text, STRPTR gadtext)
{
    struct EasyStruct es;
    
    es.es_StructSize   = sizeof(es);
    es.es_Flags        = 0;
    es.es_Title        = title;
    es.es_TextFormat   = text;
    es.es_GadgetFormat = gadtext;
   
    return EasyRequestArgs(NULL, &es, NULL, NULL);
}

/*********************************************************************************************/

/*
 * Report a non-NULL diagnostic through a requester for a Workbench process
 * with Intuition available, or through Printf otherwise. Release GUI,
 * argument, timer and locale state, then terminate with prog_exitcode; never
 * returns.
 */
void Cleanup(STRPTR msg)
{
    if (msg)
    {
        if (IntuitionBase && !((struct Process *)FindTask(NULL))->pr_CLI)
        {
            ShowMessage((STRPTR)"Time", msg, MSG(MSG_OK));
        }
        else
        {
            Printf((STRPTR)"Time: %s\n", msg);
        }
    }
    
    KillGUI();
    FreeArguments();
    CloseTimerDev();
    CleanupLocale();
    
    exit(prog_exitcode);
}

/*********************************************************************************************/

/*
 * Allocate a message port and timer request, then open timer.device
 * UNIT_VBLANK. Store the device base on success; report failure and
 * terminate through Cleanup otherwise.
 */
static void OpenTimerDev(void)
{
    if ((TimerMP = CreateMsgPort()))
    {
        if ((TimerIO = (struct timerequest *)CreateIORequest(TimerMP, sizeof(struct timerequest))))
        {
            if (!OpenDevice("timer.device", UNIT_VBLANK, (struct IORequest *)TimerIO, 0))
            {
                TimerBase = (struct Device *)TimerIO->tr_node.io_Device;
            }
        }
    }
    
    if (!TimerBase)
    {
        my_sprintf(s,(UBYTE *)MSG(MSG_CANT_OPEN_LIB),"timer.device", 0);
        Cleanup(s);
    }
}

/*********************************************************************************************/

/*
 * Release the timer request and message port if present. The current
 * implementation calls CloseDevice whenever TimerIO exists, even after an
 * unsuccessful open; this is a pre-existing cleanup limitation.
 */
static void CloseTimerDev(void)
{
    if (TimerIO)
    {
        CloseDevice((struct IORequest *)TimerIO);
        DeleteIORequest((struct IORequest *)TimerIO);
    }
    
    if (TimerMP)
    {
        DeleteMsgPort(TimerMP);
    }
}

/*********************************************************************************************/

/*
 * Obtain the battclock.resource base for preference operations. Report
 * failure and terminate through Cleanup if the resource is unavailable.
 */
static void OpenBattClockRes(void)
{
    BattClockBase = OpenResource("battclock.resource");

    if (!BattClockBase)
    {
        my_sprintf(s,(UBYTE *)MSG(MSG_CANT_OPEN_LIB),"battclock.resource", 0);
        Cleanup(s);
    }
}

/*********************************************************************************************/

/*
 * For nonzero argc, parse the CLI arguments into the global args array and
 * retain the RDArgs handle. On failure, format IoErr and terminate through
 * Cleanup. argv is unused; zero argc skips parsing.
 */
static void GetArguments(int argc, char **argv)
{

    if (argc) // started from CLI
    {
        if (!(myargs = ReadArgs(ARG_TEMPLATE, args, NULL)))
        {
            Fault(IoErr(), 0, s, 256);
            Cleanup(s);
        }
    }
    
    // if (!args[ARG_FROM]) args[ARG_FROM] = (IPTR)CONFIGNAME_ENV;
}

/*********************************************************************************************/

/*
 * Release the retained ReadArgs allocation if present. Used during final
 * cleanup, not as a reusable reset operation.
 */
static void FreeArguments(void)
{
    if (myargs) FreeArgs(myargs);
}

/*********************************************************************************************/

#if DO_SPECIAL_BUTTON_LAYOUT

/*********************************************************************************************/

/*
 * Handle the optional button-row layout hook. For MUILM_MINMAX, derive equal
 * button widths and a fixed height from child minima and return zero. For
 * MUILM_LAYOUT, distribute children across the supplied width and return
 * TRUE. Other message types return MUILM_UNKNOWN. The layout assumes the
 * configured button row; hook and obj are unused.
 */
static ULONG ButtonLayoutFunc(struct Hook *hook, Object *obj, struct MUI_LayoutMsg *msg)
{
    IPTR retval = MUILM_UNKNOWN;
    
    switch(msg->lm_Type)
    {
        case MUILM_MINMAX:
            {
                Object *cstate = (Object *)msg->lm_Children->mlh_Head;
            Object *child;
                
            WORD maxminwidth = 0;
            WORD maxminheight = 0;
            WORD numchilds = 0;
            
            while((child = NextObject(&cstate)))
            {
                if (_minwidth(child)  > maxminwidth) maxminwidth = _minwidth(child);
                if (_minheight(child) > maxminheight) maxminheight = _minheight(child);
                numchilds++;
            }
            
            msg->lm_MinMax.MinWidth =
            msg->lm_MinMax.DefWidth = numchilds * maxminwidth + SPACING_BUTTONGROUP * (numchilds - 1);
            msg->lm_MinMax.MaxWidth = MUI_MAXMAX;
            
            msg->lm_MinMax.MinHeight =
            msg->lm_MinMax.DefHeight =
            msg->lm_MinMax.MaxHeight = maxminheight;
            }
            retval = 0;
            break;
            
        case MUILM_LAYOUT:
            {
                Object *cstate = (Object *)msg->lm_Children->mlh_Head;
            Object *child;
            
            WORD maxminwidth = 0;
            WORD maxminheight = 0;
            WORD numchilds = 0;
            WORD x = 0, i = 0;
            
            while((child = NextObject(&cstate)))
            {
                if (_minwidth(child)  > maxminwidth) maxminwidth = _minwidth(child);
                if (_minheight(child) > maxminheight) maxminheight = _minheight(child);
                numchilds++;
            }
            
            cstate = (Object *)msg->lm_Children->mlh_Head;
            while((child = NextObject(&cstate)))
            {
                if (i == numchilds -1)
                {
                    x = msg->lm_Layout.Width - maxminwidth;
                }
                else
                {
                    x = maxminwidth + (msg->lm_Layout.Width - numchilds * maxminwidth) / (numchilds - 1);
                    x *= i;
                }
                MUI_Layout(child, x, 0, maxminwidth, maxminheight, 0);

                i++;
            }
            }
            retval = TRUE;
            break;
            
    } /* switch(msg->lm_Type) */
    
    return retval;
}

/*********************************************************************************************/

#endif /* DO_SPECIAL_BUTTON_LAYOUT */

/*********************************************************************************************/

/*
 * Read the year from obj and apply the signed hook argument (-1 or +1), or
 * acknowledge the existing value with zero. Clamp to 1978..2099, update the
 * string without notification when needed, and set the calendar year without
 * notification. hook is unused.
 */
static void YearFunc(struct Hook *hook, Object *obj, IPTR *param)
{
    IPTR year=1978;
    
    get(obj, MUIA_String_Integer, &year);
    
    if ((LONG)*param == -1)
    {
        year--;
    }
    else if ((LONG)*param == 1)
    {
        year++;
    }
    
    if (year < 1978)
    {
        year = 1978;
        nnset(obj, MUIA_String_Integer, year);
    }
    else if (year > 2099)
    {
        year = 2099;
        nnset(obj, MUIA_String_Integer, year);
    }
    else if (*param)
    {
        nnset(obj, MUIA_String_Integer, year);
    }
    
    nnset(calobj, MUIA_Calendar_Year, year);

}

/*********************************************************************************************/

/*
 * Read the active object pointer from param. If it identifies an hour,
 * minute or second field, retain that object and select the corresponding
 * clock hand. Other objects leave the previous selection unchanged. hook and
 * obj are unused.
 */
static void ActiveFunc(struct Hook *hook, Object *obj, IPTR *param)
{
    Object *active;
    WORD hand = -1;
 
    active = *(Object **)param;
 
    if (active == hourobj)
    {
        hand = MUIV_Clock_EditHand_Hour;
    }
    else if (active == minobj)
    {
        hand = MUIV_Clock_EditHand_Minute;
    }
    else if (active == secobj)
    {
        hand = MUIV_Clock_EditHand_Second;
    }
    
    if (hand != -1)
    {
        activetimestrobj = active;
        set(clockobj, MUIA_Clock_EditHand, hand);
    }
}

/*********************************************************************************************/

/*
 * Synchronize time fields from the clock on a zero hook argument when no
 * time field is selected. Otherwise edit the selected field: 100
 * acknowledges its value, other values are signed increments. Freeze the
 * clock, wrap the edited component at its limits, and update the field and
 * clock. Requires initialized GUI objects and a valid clock time pointer.
 * hook is unused.
 */
static void ClockFunc(struct Hook *hook, Object *obj, IPTR *param)
{
    struct ClockData *cd=NULL;
    UBYTE s[3];

    get(obj, MUIA_Clock_Time, &cd);
    
    if (*param == 0)
    {
        if (activetimestrobj == NULL)
        {
            my_sprintf(s,(UBYTE *)"%02d",cd->hour);
            nnset(hourobj, MUIA_String_Contents, s);
            
            my_sprintf(s,(UBYTE *)"%02d",cd->min);
            nnset(minobj, MUIA_String_Contents, s);
            
            my_sprintf(s,(UBYTE *)"%02d",cd->sec);
            nnset(secobj, MUIA_String_Contents, s);
        }
    }
    else
    {
        struct ClockData  cd2;
        LONG              diff = (LONG)*param;
        LONG              max = 0;
        UWORD            *cd2_member = NULL;

        if (diff == 100) diff = 0; /* 100 means string gadget acknowledge */
        
        if (activetimestrobj == hourobj)
        {
            max = 23;
            cd2_member = &cd2.hour;
        }
        else if (activetimestrobj == minobj)
        {
            max = 59;
            cd2_member = &cd2.min;
            
        }
        else if (activetimestrobj == secobj)
        {
            max = 59;
            cd2_member = &cd2.sec;
        }
        
        if (max)
        {
            IPTR number = 0;
            
            set(obj, MUIA_Clock_Frozen, TRUE);
            get(obj, MUIA_Clock_Time, &cd);
            
            cd2 = *cd;
            
            get(activetimestrobj, MUIA_String_Integer, &number);
           
            number += diff;
            
            if ((LONG)number < 0)
            {
                number = max;
            }
            else if ((LONG)number > max)
            {
                number = 0;
            }
            *cd2_member = number;
          
            my_sprintf(s,(UBYTE *)"%02ld",number);
      
            nnset(activetimestrobj, MUIA_String_Contents, s);
           
            set(obj, MUIA_Clock_Time, (IPTR)&cd2);
        }
    }
    
}

/*********************************************************************************************/

/*
 * Reload the current system date through RestorePrefs, update the calendar,
 * month and year controls, and unfreeze the clock. The hook arguments are
 * unused.
 */
static void RestoreFunc(struct Hook *hook, Object *obj, APTR msg)
{
    RestorePrefs();
    
    set(calobj, MUIA_Calendar_Date, (IPTR)&clockdata);
    set(monthobj, MUIA_Cycle_Active, clockdata.month - 1);
    set(yearobj, MUIA_String_Integer, clockdata.year);
    set(clockobj, MUIA_Clock_Frozen, FALSE);
}

/*********************************************************************************************/

/*
 * Initialize layout and notification hooks, localize month labels, construct
 * the application and initialize its controls from clockdata. Return the
 * locked requested public screen, or NULL if none was locked; HandleAll
 * releases the lock. Application creation failure terminates through
 * Cleanup.
 */
static struct Screen *MakeGUI(void)
{
    extern struct NewMenu nm;
    
    struct Screen *pScreen = NULL;

    Object *menu, *yearaddobj, *yearsubobj, *timeaddobj, *timesubobj;
    Object *saveobj, *useobj, *cancelobj;
        
#if DO_SPECIAL_BUTTON_LAYOUT
    buttonlayouthook.h_Entry = HookEntry;
    buttonlayouthook.h_SubEntry = (HOOKFUNC)ButtonLayoutFunc;
#endif
    yearhook.h_Entry = HookEntry;
    yearhook.h_SubEntry = (HOOKFUNC)YearFunc;
    
    clockhook.h_Entry = HookEntry;
    clockhook.h_SubEntry = (HOOKFUNC)ClockFunc;
    
    activehook.h_Entry = HookEntry;
    activehook.h_SubEntry = (HOOKFUNC)ActiveFunc;

    restorehook.h_Entry = HookEntry;
    restorehook.h_SubEntry = (HOOKFUNC)RestoreFunc;
    
    if (LocaleBase)
    {
        struct Locale *locale = OpenLocale(NULL);
        
        if (locale)
        {
            WORD i;
            
            for(i = 0; i < 12; i++)
            {
                monthlabels[i] = GetLocaleStr(locale, MON_1 + i);
            }
            
            CloseLocale(locale);
        }
        
    }
    
    menu = MUI_MakeObject(MUIO_MenustripNM, &nm, 0);
                
    if (args[ARG_PUBSCREEN])
        pScreen = LockPubScreen((CONST_STRPTR)args[ARG_PUBSCREEN]);

    app = ApplicationObject,
        MUIA_Application_Title, (IPTR)"Time",
        MUIA_Application_Version, (IPTR)VERSIONSTR,
        MUIA_Application_Copyright, (IPTR)"Copyright \xa9 1995-2011, The AROS Development Team",
        MUIA_Application_Author, (IPTR)"The AROS Development Team",
        MUIA_Application_Description, (IPTR)MSG(MSG_WINTITLE),
        MUIA_Application_SingleTask, TRUE,
        MUIA_Application_Base, (IPTR)"Time",
        menu ? MUIA_Application_Menustrip : TAG_IGNORE, menu,
        
        SubWindow, wnd = WindowObject,
            MUIA_Window_Title, (IPTR)MSG(MSG_WINTITLE),
            MUIA_Window_Screen, (IPTR)pScreen,
            MUIA_Window_ID, MAKE_ID('T','W','I','N'),
            MUIA_Window_CloseGadget, FALSE,
            
            WindowContents, VGroup,
                Child, HGroup, /* Group containing calendar box and clock box */
                    MUIA_Group_SameWidth, TRUE,
                    
                    Child, VGroup, /* Calendar box */
                        GroupFrame,
                        MUIA_Background, MUII_GroupBack,
                        MUIA_InnerLeft, 4,
                        MUIA_InnerRight, 4,
                        MUIA_InnerTop, 4,
                        MUIA_InnerBottom, 4,
                        MUIA_Group_VertSpacing, 8,
                        Child, HGroup, /* Month/year row */
                            MUIA_Group_SameHeight, TRUE,
                            Child, monthobj = MUI_MakeObject(MUIO_Cycle, NULL, monthlabels),
                            Child, HVSpace,
                            Child, yearobj = StringObject, /* year gadget */
                                StringFrame,
                                MUIA_CycleChain, TRUE,
                                MUIA_String_Accept, (IPTR)"0123456789",
                                MUIA_FixWidthTxt, (IPTR)"55555",
                            End,
                            Child, HGroup,
                                MUIA_Group_Spacing, 0,
                                Child, yearsubobj = TextObject, /* year [-] gadget */
                                    ButtonFrame,
                                    MUIA_Background, MUII_ButtonBack,
                                    MUIA_CycleChain, TRUE,
                                    MUIA_Font, MUIV_Font_Button,
                                    MUIA_InputMode, MUIV_InputMode_RelVerify,
                                    MUIA_Text_Contents, "\033c-",
                                    MUIA_FixWidthTxt, (IPTR)"+",
                                End,
                                Child, yearaddobj = TextObject, /* year [+] gadget */
                                    ButtonFrame,
                                    MUIA_Background, MUII_ButtonBack,
                                    MUIA_CycleChain, TRUE,
                                    MUIA_Font, MUIV_Font_Button,
                                    MUIA_InputMode, MUIV_InputMode_RelVerify,
                                    MUIA_Text_Contents, "\033c+",
                                    MUIA_FixWidthTxt, (IPTR)"-",
                                End,
                            End,
                        End,
                        Child, calobj = CalendarObject,
                            MUIA_CycleChain, TRUE,
                        End,
                    End,
                    
                    Child, VGroup, /* Clock box */
                        GroupFrame,
                        MUIA_Background, MUII_GroupBack,
                        
                        Child, clockobj = ClockObject,
                        End,
                        
                        Child, HGroup,
                            Child, HVSpace,
                            Child, PageGroup,
                            Child, HVSpace,
                            Child, HGroup,
                                MUIA_Group_Spacing, 0,
                                Child,  TextObject, /* phantom time [-] gadget */
                                    ButtonFrame,
                                    MUIA_Background, MUII_ButtonBack,
                                    MUIA_Font, MUIV_Font_Button,
                                    MUIA_InputMode, MUIV_InputMode_RelVerify,
                                    MUIA_Text_Contents, "\033c-",
                                    MUIA_FixWidthTxt, (IPTR)"+",
                                End,
                                Child,  TextObject, /* phantom time [+] gadget */
                                    ButtonFrame,
                                    MUIA_Background, MUII_ButtonBack,
                                    MUIA_Font, MUIV_Font_Button,
                                    MUIA_InputMode, MUIV_InputMode_RelVerify,
                                    MUIA_Text_Contents, "\033c+",
                                    MUIA_FixWidthTxt, (IPTR)"-",
                                End,
                            End,
                        End,
                        
                        Child, hourobj = StringObject, /* hour gadget */
                            StringFrame,
                            MUIA_CycleChain, TRUE,
                            MUIA_String_Accept, (IPTR)"0123456789",
                            MUIA_FixWidthTxt, (IPTR)"555",
                        End,
                        Child, CLabel2(":"),
                        Child, minobj = StringObject, /* min gadget */
                            StringFrame,
                            MUIA_CycleChain, TRUE,
                            MUIA_String_Accept, (IPTR)"0123456789",
                            MUIA_FixWidthTxt, (IPTR)"555",
                        End,
                        Child, CLabel2(":"),
                        Child, secobj = StringObject, /* sec gadget */
                            StringFrame,
                            MUIA_CycleChain, TRUE,
                            MUIA_String_Accept, (IPTR)"0123456789",
                            MUIA_FixWidthTxt, (IPTR)"555",
                        End,
                        
                        Child, HGroup,
                            MUIA_Group_Spacing, 0,
                            Child,  timesubobj = TextObject, /* time [-] gadget */
                                ButtonFrame,
                                MUIA_Background, MUII_ButtonBack,
                                MUIA_CycleChain, TRUE,
                                MUIA_Font, MUIV_Font_Button,
                                MUIA_InputMode, MUIV_InputMode_RelVerify,
                                MUIA_Text_Contents, "\033c-",
                                MUIA_FixWidthTxt, (IPTR)"+",
                            End,
                            Child,  timeaddobj = TextObject, /* time [+] gadget */
                                ButtonFrame,
                                MUIA_Background, MUII_ButtonBack,
                                MUIA_CycleChain, TRUE,
                                MUIA_Font, MUIV_Font_Button,
                                MUIA_InputMode, MUIV_InputMode_RelVerify,
                                MUIA_Text_Contents, "\033c+",
                                MUIA_FixWidthTxt, (IPTR)"-",
                            End,
                        End,
                        
                        Child, HVSpace,
                        End,
                    End,
                End,
                Child, HGroup, /* save/use/cancel button row */
#if DO_SPECIAL_BUTTON_LAYOUT
                    MUIA_Group_LayoutHook, (IPTR)&buttonlayouthook,
#else
                    MUIA_FixHeight, 1,
                    MUIA_Group_SameWidth, TRUE,
#endif
                    Child, saveobj = ImageButton(MSG(MSG_GAD_SAVE), "THEMEIMAGES:Save"),
                    Child, useobj = ImageButton(MSG(MSG_GAD_USE), "THEMEIMAGES:Use"),
                    Child, cancelobj = ImageButton(MSG(MSG_GAD_CANCEL), "THEMEIMAGES:Cancel"),
                End,
            End,
            End,
        End;
        
    if (!app) Cleanup(MSG(MSG_CANT_CREATE_APP));

    DoMethod(cancelobj, MUIM_Notify, MUIA_Pressed, FALSE, (IPTR) app, 2, MUIM_Application_ReturnID, MUIV_Application_ReturnID_Quit);
    DoMethod(saveobj, MUIM_Notify, MUIA_Pressed, FALSE, (IPTR) app, 2, MUIM_Application_ReturnID, RETURNID_SAVE);
    DoMethod(useobj, MUIM_Notify, MUIA_Pressed, FALSE, (IPTR) app, 2, MUIM_Application_ReturnID, RETURNID_USE);

    DoMethod(wnd, MUIM_Notify, MUIA_Window_MenuAction, MSG_MEN_PROJECT_QUIT, (IPTR) app, 2, MUIM_Application_ReturnID, MUIV_Application_ReturnID_Quit);
    DoMethod(wnd, MUIM_Notify, MUIA_Window_MenuAction, MSG_MEN_EDIT_RESTORE, (IPTR) app, 2, MUIM_CallHook, (IPTR)&restorehook);
        
    DoMethod(wnd, MUIM_Notify, MUIA_Window_ActiveObject, MUIV_EveryTime, (IPTR) app, 3, MUIM_CallHook, (IPTR)&activehook, MUIV_TriggerValue);
    DoMethod(monthobj, MUIM_Notify, MUIA_Cycle_Active, MUIV_EveryTime, (IPTR) calobj, 3, MUIM_NoNotifySet, MUIA_Calendar_Month0, MUIV_TriggerValue);
    DoMethod(yearobj, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime, (IPTR) yearobj, 3, MUIM_CallHook, (IPTR)&yearhook, 0);
    DoMethod(yearaddobj, MUIM_Notify, MUIA_Timer, MUIV_EveryTime, (IPTR) yearobj, 3, MUIM_CallHook, (IPTR)&yearhook, 1);
    DoMethod(yearsubobj, MUIM_Notify, MUIA_Timer, MUIV_EveryTime, (IPTR) yearobj, 3, MUIM_CallHook, (IPTR)&yearhook, -1);
    DoMethod(timeaddobj, MUIM_Notify, MUIA_Timer, MUIV_EveryTime, (IPTR) clockobj, 3, MUIM_CallHook, (IPTR)&clockhook, 1);
    DoMethod(timesubobj, MUIM_Notify, MUIA_Timer, MUIV_EveryTime, (IPTR) clockobj, 3, MUIM_CallHook, (IPTR)&clockhook, -1);
    DoMethod(clockobj, MUIM_Notify, MUIA_Clock_Ticked, TRUE, (IPTR) clockobj, 3, MUIM_CallHook, (IPTR)&clockhook, 0);
    DoMethod(hourobj, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime, (IPTR) clockobj, 3, MUIM_CallHook, (IPTR)&clockhook, 100);
    DoMethod(minobj, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime, (IPTR) clockobj, 3, MUIM_CallHook, (IPTR)&clockhook, 100);
    DoMethod(secobj, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime, (IPTR) clockobj, 3, MUIM_CallHook, (IPTR)&clockhook, 100);
    
    set(calobj, MUIA_Calendar_Date, &clockdata);
    set(monthobj, MUIA_Cycle_Active, clockdata.month - 1);
    set(yearobj, MUIA_String_Integer, clockdata.year);
    
    CallHook(&clockhook, clockobj, 0);

    return pScreen;
}

/*********************************************************************************************/

/*
 * Dispose the application object and its owned GUI children. Used by final
 * cleanup.
 */
static void KillGUI(void)
{
    DisposeObject(app);
}

/*********************************************************************************************/

/*
 * Open the window, release a supplied public-screen lock and process
 * application input until quit, Use, Save or Ctrl-C. On Use or Save, combine
 * the selected calendar date with frozen clock time or current system time
 * and invoke the corresponding preference operation.
 */
static void HandleAll(struct Screen *pScreen)
{
    ULONG sigs = 0;
    LONG returnid;
    
    set (wnd, MUIA_Window_Open, TRUE);
    
    if (pScreen)
        UnlockPubScreen(NULL, pScreen);

    for(;;)
    {
        returnid = (LONG) DoMethod(app, MUIM_Application_NewInput, (IPTR) &sigs);

        if ((returnid == MUIV_Application_ReturnID_Quit) ||
            (returnid == RETURNID_SAVE) || (returnid == RETURNID_USE)) break;
        
        if (sigs)
        {
            sigs = Wait(sigs | SIGBREAKF_CTRL_C);
            if (sigs & SIGBREAKF_CTRL_C) break;
        }
    }

    switch(returnid)
    {
        case RETURNID_SAVE:
        case RETURNID_USE:
            {
                struct ClockData cal_date, clock_time, *dateptr=NULL;
            IPTR frozen = 0;
                
                get(calobj, MUIA_Calendar_Date, &dateptr);
            cal_date = *dateptr;
                
            get(clockobj, MUIA_Clock_Frozen, &frozen);
            if (frozen)
            {
                get(clockobj, MUIA_Clock_Time, &dateptr);
                clock_time = *dateptr;
            }
            else
            {
                struct timeval tv;
                
                GetSysTime(&tv);
                Amiga2Date(tv.tv_secs, &clock_time);
            }
            
            clockdata.sec   = clock_time.sec;
            clockdata.min   = clock_time.min;
            clockdata.hour  = clock_time.hour;
            clockdata.mday  = cal_date.mday;
            clockdata.month = cal_date.month;
            clockdata.year  = cal_date.year;
            clockdata.wday  = cal_date.wday;

            if (returnid == RETURNID_SAVE)
            {
                SavePrefs();
            }
            else
            {
                UsePrefs();
            }
            }
            break;
            
    }
}

/*********************************************************************************************/

/*
 * Initialize locale, menus, timer and battery-clock access, parse arguments
 * and initialize preferences. CLI Use or Save may terminate during
 * InitPrefs; otherwise create and run the GUI and terminate through Cleanup.
 */
int main(int argc, char **argv)
{
    InitLocale("System/Prefs/Time.catalog", CATALOG_VERSION);
    InitMenus();
    OpenTimerDev();
    OpenBattClockRes();
    GetArguments(argc, argv);
    InitPrefs((args[ARG_USE] ? TRUE : FALSE), (args[ARG_SAVE] ? TRUE : FALSE));
    struct Screen *pScreen = MakeGUI();
    HandleAll(pScreen);
    Cleanup(NULL);
    
    return 0;
}

/*********************************************************************************************/


