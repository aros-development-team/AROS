/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

/*********************************************************************************************/

#ifdef __AROS__
#include <proto/workbench.h>
#include <proto/icon.h>
#include <intuition/extensions.h>
#endif

#include "global.h"
#include "compilerspecific.h"
//#define DEBUG 1
#include "debug.h"
#include "arossupport.h"
#include "window.h"

#include <string.h>

/*********************************************************************************************/

#define MV_SIZE_MINIMUM  1
#define MV_SIZE_NORMAL   2
#define MV_SIZE_MAXIMUM  3

/*********************************************************************************************/

/*
 * Opens an own screen if requested, otherwise locks the selected public
 * screen. If the own screen can't be opened, the public screen is used.
 * Obtains DrawInfo and GadTools VisualInfo of the screen. Failure to obtain
 * any required resource enters Cleanup.
 */
static void GetVisual(struct ViewWindow *vw)
{
    D(bug("[MultiView] %s()\n", __func__));

    if (vw->separate_screen)
    {
        vw->ownscr = OpenScreenTags(NULL, SA_LikeWorkbench  , TRUE              ,
                                          SA_Type           , CUSTOMSCREEN      ,
                                          SA_Title          , (IPTR)"MultiView" ,
                                          SA_SharePens      , TRUE              ,
                                          TAG_DONE);
        if (!vw->ownscr)
        {
            OutputMessage("Can't open screen!");
            vw->separate_screen = FALSE;
        }
    }

    if (vw->ownscr)
        vw->scr = vw->ownscr;
    else
        vw->scr = LockPubScreen((CONST_STRPTR)vw->pubscreen);
    if (!vw->scr) Cleanup(MSG(MSG_CANT_LOCK_SCR));

    vw->dri = GetScreenDrawInfo(vw->scr);
    if (!vw->dri) Cleanup(MSG(MSG_CANT_GET_DRI));

    vw->vi = GetVisualInfoA(vw->scr, NULL);
    if (!vw->vi) Cleanup(MSG(MSG_CANT_GET_VI));
}

/*********************************************************************************************/

/*
 * Releases the GadTools VisualInfo and DrawInfo, then closes the own screen
 * or unlocks the public screen acquired by GetVisual. The datatype object must
 * already be disposed, because it may hold pens of the screen.
 */
static void FreeVisual(struct ViewWindow *vw)
{
    D(bug("[MultiView] %s()\n", __func__));

    if (vw->vi)  FreeVisualInfo(vw->vi);
    if (vw->dri) FreeScreenDrawInfo(vw->scr, vw->dri);
    if (vw->ownscr)
        CloseScreen(vw->ownscr);
    else if (vw->scr)
        UnlockPubScreen(NULL, vw->scr);

    vw->vi = NULL;
    vw->dri = NULL;
    vw->scr = NULL;
    vw->ownscr = NULL;
}

/*********************************************************************************************/

/*
 * Builds Intuition system images and the scroll/arrow gadgets for the
 * current screen, then connects scrollbar notifications with the datatype
 * interconnection objects. An allocation failure enters Cleanup.
 */
static void MakeGadgets(struct ViewWindow *vw)
{
    static WORD img2which[] =
    {
        UPIMAGE,
        DOWNIMAGE,
        LEFTIMAGE,
        RIGHTIMAGE,
        SIZEIMAGE
    };

    IPTR imagew[NUM_IMAGES], imageh[NUM_IMAGES];
    WORD v_offset, h_offset, btop, i;

    D(bug("[MultiView] %s()\n", __func__));

    for(i = 0; i < NUM_IMAGES; i++)
    {
        vw->img[i] = NewObject(NULL, SYSICLASS, SYSIA_DrawInfo      , (IPTR)( vw->dri ),
                                            SYSIA_Which         , (IPTR)( img2which[i] ),
                                            TAG_DONE);

        if (!vw->img[i]) Cleanup(MSG(MSG_CANT_CREATE_SYSIMAGE));

        GetAttr(IA_Width,(Object *)vw->img[i],&imagew[i]);
        GetAttr(IA_Height,(Object *)vw->img[i],&imageh[i]);
    }

    btop = vw->scr->WBorTop + vw->dri->dri_Font->tf_YSize + 1;

    v_offset = imagew[IMG_DOWNARROW] / 4;
    h_offset = imageh[IMG_LEFTARROW] / 4;

    vw->gad[GAD_UPARROW] = NewObject(NULL, BUTTONGCLASS,
            GA_Image            , (IPTR)( vw->img[IMG_UPARROW] ),
            GA_RelRight         , (IPTR)( -imagew[IMG_UPARROW] + 1 ),
            GA_RelBottom        , (IPTR)( -imageh[IMG_DOWNARROW] - imageh[IMG_UPARROW] - imageh[IMG_SIZE] + 1 ),
            GA_ID               , (IPTR)( GAD_UPARROW ),
            GA_RightBorder      , (IPTR)TRUE,
            GA_Immediate        , (IPTR)TRUE,
            GA_RelVerify        , (IPTR)TRUE,
            TAG_DONE);

    vw->gad[GAD_DOWNARROW] = NewObject(NULL, BUTTONGCLASS,
            GA_Image            , (IPTR)( vw->img[IMG_DOWNARROW] ),
            GA_RelRight         , (IPTR)( -imagew[IMG_UPARROW] + 1 ),
            GA_RelBottom        , (IPTR)( -imageh[IMG_UPARROW] - imageh[IMG_SIZE] + 1 ),
            GA_ID               , (IPTR)( GAD_DOWNARROW ),
            GA_RightBorder      , (IPTR)TRUE,
            GA_Previous         , (IPTR)( vw->gad[GAD_UPARROW] ),
            GA_Immediate        , (IPTR)TRUE,
            GA_RelVerify        , (IPTR)TRUE,
            TAG_DONE);

    vw->gad[GAD_VERTSCROLL] = NewObject(NULL, PROPGCLASS,
            GA_Top              , (IPTR)( btop + 1 ),
            GA_RelRight         , (IPTR)( -imagew[IMG_DOWNARROW] + v_offset + 1 ),
            GA_Width            , (IPTR)( imagew[IMG_DOWNARROW] - v_offset * 2 ),
            GA_RelHeight        , (IPTR)( -imageh[IMG_DOWNARROW] - imageh[IMG_UPARROW] - imageh[IMG_SIZE] - btop -2 ),
            GA_ID               , (IPTR)( GAD_VERTSCROLL ),
            GA_Previous         , (IPTR)( vw->gad[GAD_DOWNARROW] ),
            GA_RightBorder      , (IPTR)TRUE,
            GA_RelVerify        , (IPTR)TRUE,
            GA_Immediate        , (IPTR)TRUE,
            PGA_NewLook         , (IPTR)TRUE,
            PGA_Borderless      , (IPTR)TRUE,
            PGA_Total           , (IPTR)100,
            PGA_Visible         , (IPTR)100,
            PGA_Freedom         , (IPTR)FREEVERT,
            PGA_NotifyBehaviour , (IPTR)PG_BEHAVIOUR_NICE,
            TAG_DONE);

    vw->gad[GAD_RIGHTARROW] = NewObject(NULL, BUTTONGCLASS,
            GA_Image            , (IPTR)( vw->img[IMG_RIGHTARROW] ),
            GA_RelRight         , (IPTR)( -imagew[IMG_SIZE] - imagew[IMG_RIGHTARROW] + 1 ),
            GA_RelBottom        , (IPTR)( -imageh[IMG_RIGHTARROW] + 1 ),
            GA_ID               , (IPTR)( GAD_RIGHTARROW ),
            GA_BottomBorder     , (IPTR)TRUE,
            GA_Previous         , (IPTR)( vw->gad[GAD_VERTSCROLL] ),
            GA_Immediate        , (IPTR)TRUE,
            GA_RelVerify        , (IPTR)TRUE,
            TAG_DONE);

    vw->gad[GAD_LEFTARROW] = NewObject(NULL, BUTTONGCLASS,
            GA_Image            , (IPTR)( vw->img[IMG_LEFTARROW] ),
            GA_RelRight         , (IPTR)( -imagew[IMG_SIZE] - imagew[IMG_RIGHTARROW] - imagew[IMG_LEFTARROW] + 1 ),
            GA_RelBottom        , (IPTR)( -imageh[IMG_RIGHTARROW] + 1 ),
            GA_ID               , (IPTR)( GAD_LEFTARROW ),
            GA_BottomBorder     , (IPTR)TRUE,
            GA_Previous         , (IPTR)( vw->gad[GAD_RIGHTARROW] ),
            GA_Immediate        , (IPTR)TRUE,
            GA_RelVerify        , (IPTR)TRUE,
            TAG_DONE);

    vw->gad[GAD_HORIZSCROLL] = NewObject(NULL, PROPGCLASS,
            GA_Left             , (IPTR)( vw->scr->WBorLeft ),
            GA_RelBottom        , (IPTR)( -imageh[IMG_LEFTARROW] + h_offset + 1 ),
            GA_RelWidth         , (IPTR)( -imagew[IMG_LEFTARROW] - imagew[IMG_RIGHTARROW] - imagew[IMG_SIZE] - vw->scr->WBorRight - 2 ),
            GA_Height           , (IPTR)( imageh[IMG_LEFTARROW] - (h_offset * 2) ),
            GA_ID               , (IPTR)( GAD_HORIZSCROLL ),
            GA_Previous         , (IPTR)( vw->gad[GAD_LEFTARROW] ),
            GA_BottomBorder     , (IPTR)TRUE,
            GA_RelVerify        , (IPTR)TRUE,
            GA_Immediate        , (IPTR)TRUE,
            PGA_NewLook         , (IPTR)TRUE,
            PGA_Borderless      , (IPTR)TRUE,
            PGA_Total           , (IPTR)100,
            PGA_Visible         , (IPTR)100,
            PGA_Freedom         , (IPTR)FREEHORIZ,
            PGA_NotifyBehaviour , (IPTR)PG_BEHAVIOUR_NICE,
            TAG_DONE);

    for(i = 0;i < NUM_GADGETS;i++)
    {
        if (!vw->gad[i]) Cleanup(MSG(MSG_CANT_CREATE_GADGET));
    }
    
    ConnectScrollers(vw->vo, vw->gad[GAD_VERTSCROLL], vw->gad[GAD_HORIZSCROLL]);
}

/*********************************************************************************************/

/*
 * Removes the gadgets from the window where present and disposes
 * all gadget and system-image objects created by MakeGadgets.
 */
static void KillGadgets(struct ViewWindow *vw)
{
    WORD i;

    D(bug("[MultiView] %s()\n", __func__));

    for(i = 0; i < NUM_GADGETS;i++)
    {
        if (vw->win) RemoveGadget(vw->win, (struct Gadget *)vw->gad[i]);
        if (vw->gad[i]) DisposeObject(vw->gad[i]);
        vw->gad[i] = 0;
    }
    
    for(i = 0; i < NUM_IMAGES;i++)
    {
        if (vw->img[i]) DisposeObject(vw->img[i]);
        vw->img[i] = NULL;
    }
}

/*********************************************************************************************/

/*
 * Clears the window client area, sizes the current datatype object relative
 * to the window borders, attaches it to the window and requests a refresh.
 * Requires an open window and an existing datatype object.
 */
static void AddDTOToWin(struct ViewWindow *vw)
{
    struct ViewObject *vo = vw->vo;

    D(bug("[MultiView] %s()\n", __func__));

    EraseRect(vw->win->RPort, vw->win->BorderLeft,
                          vw->win->BorderTop,
                          vw->win->Width - 1 - vw->win->BorderRight,
                          vw->win->Height - 1 - vw->win->BorderBottom);
                          
    SetDTAttrs (vo->dto, NULL, NULL, GA_Left        , vw->win->BorderLeft + 2                           ,
                                 GA_Top         , vw->win->BorderTop + 2                            ,
                                 GA_RelWidth    , - vw->win->BorderLeft - vw->win->BorderRight - 4      ,
                                 GA_RelHeight   , - vw->win->BorderTop - vw->win->BorderBottom - 4      ,
                                 TAG_DONE);

    AddDTObject(vw->win, NULL, vo->dto, -1);
    RefreshDTObjects(vo->dto, vw->win, NULL, TAG_DONE); // seems to be needed by text datatype to render more than first line at start...
}

/*********************************************************************************************/

/*
 * Creates the MultiView window with its datatype, menus, scroll gadgets
 * and configured geometry. Without datatype object the window is empty and
 * by default fills the screen below the title bar. On AROS it offers the
 * iconify title gadget only when an icon object is available. A backdrop
 * window stays behind all other windows and can't be moved, sized or
 * iconified by the user, so it has only a close gadget. Registers a
 * Workbench AppWindow and sets the event-loop signal masks; creation
 * failures enter Cleanup.
 */
static void MakeWindow(struct ViewWindow *vw)
{
    struct ViewObject *vo = vw->vo;
    WORD winwidth, winheight, minwidth, minheight;

    D(bug("[MultiView] %s()\n", __func__));

    /*
     *  Add 4 Pixels for border around DataType-Object
     *  See AddDTOToWin() for details
     */
    winwidth = vo->origwidth;
    if (winwidth) winwidth += 4;
    winheight = vo->origheight;
    if (winheight) winheight += 4;

    if (vo->fit_win)
        winwidth = winheight = 0;

    if (vw->wincoords.MinX == 0)
        vw->wincoords.MinX = (- vw->scr->LeftEdge);
    if (vw->wincoords.MinY == 0)
        vw->wincoords.MinY = ( (- vw->scr->TopEdge) < (vw->scr->BarHeight + 1) ) ? (vw->scr->BarHeight + 1) : (- vw->scr->TopEdge);
    if (vw->wincoords.MaxX == 0)
        vw->wincoords.MaxX = vw->scr->ViewPort.DWidth;
    if (vw->wincoords.MaxY == 0)
        vw->wincoords.MaxY = vw->scr->ViewPort.DHeight - vw->scr->BarHeight - 1;
    
    minwidth  = ( (winwidth) && (winwidth < 50) ) ? winwidth : 50;
    minheight = ( (winheight) && (winheight < 50) ) ? winheight : 50;

    /* Keep the title gadgets and a usable client area accessible. */
    if (minwidth < 12 * vw->scr->BarHeight)
        minwidth = 12 * vw->scr->BarHeight;
    if (minheight < 6 * vw->scr->BarHeight)
        minheight = 6 * vw->scr->BarHeight;

    vw->win = OpenWindowTags(0,
              ( vw->ownscr ? WA_CustomScreen
                          : WA_PubScreen )      , (IPTR)vw->scr         ,
                            WA_Title            , (IPTR)( vo->dto ? (STRPTR)vo->objnamebuffer
                                                                  : (STRPTR)"MultiView" ),
                            WA_CloseGadget      , TRUE                  ,
                            WA_Backdrop         , vw->backdrop          ,
                            WA_DepthGadget      , !vw->backdrop         ,
                            WA_DragBar          , !vw->backdrop         ,
                            WA_SizeGadget       , !vw->backdrop         ,
#ifdef __AROS__
                            WA_ExtraGadget_Iconify, vw->iconifydiskobject != NULL && !vw->backdrop,
#endif
                            WA_Activate         , TRUE                  ,
                            WA_SimpleRefresh    , TRUE                  ,
                            WA_NoCareRefresh    , TRUE                  ,
                            WA_NewLookMenus     , TRUE                  ,
                            WA_Left             , vw->wincoords.MinX        ,
                            WA_Top              , vw->wincoords.MinY        ,
               ( winwidth ? WA_InnerWidth
                          : WA_Width )          ,
               ( winwidth ?                       winwidth
                          :                       vw->wincoords.MaxX )      ,
              ( winheight ? WA_InnerHeight
                          : WA_Height )         ,
              ( winheight ?                       winheight
                          :                       vw->wincoords.MaxY )      ,
                            WA_AutoAdjust       , TRUE                  ,
                            WA_MinWidth         , minwidth              ,
                            WA_MinHeight        , minheight             ,
                            WA_MaxWidth         , 16383                 ,
                            WA_MaxHeight        , 16383                 ,
                            WA_Gadgets          , (IPTR)vw->gad[GAD_UPARROW],
                            WA_IDCMP            , IDCMP_CLOSEWINDOW |
                                                  IDCMP_GADGETUP    |
                                                  IDCMP_GADGETDOWN  |
                                                  IDCMP_MOUSEMOVE   |
                                                  IDCMP_VANILLAKEY  |
                                                  IDCMP_RAWKEY      |
                                                  IDCMP_IDCMPUPDATE |
                                                  IDCMP_MENUPICK    |
                                                  IDCMP_NEWSIZE     |
                                                  IDCMP_INTUITICKS      ,
                            TAG_DONE);

    if (!vw->win) Cleanup(MSG(MSG_CANT_CREATE_WIN));

    if (vo->dto) AddDTOToWin(vw);
        
    SetMenuStrip(vw->win, vw->menus);
    
    vw->winmask = 1L << vw->win->UserPort->mp_SigBit;
    if (!(vw->msgport = CreateMsgPort()))
    {
        Cleanup(MSG(MSG_CANT_CREATE_MSGPORT));
    }
    if (!(vw->appwindow = AddAppWindow(0, 0, vw->win, vw->msgport, NULL)))
    {
        Cleanup(MSG(MSG_CANT_ADD_APPWINDOW));
    }
    vw->msgmask = 1L << vw->msgport->mp_SigBit;
}

/*********************************************************************************************/

/*
 * Detaches window-owned objects, clears the menu strip, closes the window
 * and forgets a held arrow gadget.
 */
static void KillWindow(struct ViewWindow *vw)
{
    struct ViewObject *vo = vw->vo;

    D(bug("[MultiView] %s()\n", __func__));

    if (vw->win)
    {
        if (vo->dto) RemoveDTObject(vw->win, vo->dto);
        if (vw->menus) ClearMenuStrip(vw->win);
        CloseWindow(vw->win);
        vw->win = NULL;
        vw->activearrowkind = 0;
    }
}

/*********************************************************************************************/

/*
 * Creates screen visuals, gadgets, menus and window for the current datatype
 * object, or an empty window if there is none. Applies current datatype
 * settings and initial picture fitting.
 */
static void OpenView(struct ViewWindow *vw)
{
    struct ViewObject *vo = vw->vo;

    D(bug("[MultiView] %s()\n", __func__));

    GetVisual(vw);
    MakeGadgets(vw);
    MakeMenus(vw);
    SetMenuFlags(vw);
    MakeWindow(vw);
    if (vo->dto)
    {
        SetDTAttrs (vo->dto, NULL, NULL,
                    PDTA_DestMode, (vo->force_map) ? PMODE_V42 : PMODE_V43,
                    PDTA_DitherQuality, (vo->pict_dither) ? 4 : 0,
                    TDTA_WordWrap, vo->text_wordwrap,
                    TAG_DONE);
        if (vo->fit_win && vo->subclass_gid == GID_PICTURE)
        {
            FitToWindow(vo, vw->win);
            DoLayout(vo, vw->win, TRUE);
        }
    }
}

/*********************************************************************************************/

/*
 * Remembers window coordinates, preserving the saved normal geometry after a
 * menu-driven size change. Unregisters AppWindow/AppIcon objects before
 * replying to pending app messages and releasing window resources. Disposes
 * the datatype object before the screen is closed or unlocked.
 */
static void CloseView(struct ViewWindow *vw)
{
    D(bug("[MultiView] %s()\n", __func__));

    if (vw->win)
    {
        vw->wincoords.MinX = vw->sizechanged ? vw->normalbox.Left : vw->win->LeftEdge;
        vw->wincoords.MinY = vw->sizechanged ? vw->normalbox.Top : vw->win->TopEdge;
        vw->wincoords.MaxX = vw->sizechanged ? vw->normalbox.Width : vw->win->Width;
        vw->wincoords.MaxY = vw->sizechanged ? vw->normalbox.Height : vw->win->Height;
    }
    vw->sizechanged = FALSE;
    D(bug("[Multiview] WinCleanup() MinX = %d  MinY = %d  MaxX = %d  MaxY = %d\n",
        vw->wincoords.MinX, vw->wincoords.MinY, vw->wincoords.MaxX, vw->wincoords.MaxY));

    if (vw->appwindow)
    {
        RemoveAppWindow(vw->appwindow);
        vw->appwindow = NULL;
        D(bug("[Multiview] removed appwindow\n"));
    }
#ifdef __AROS__
    if (vw->appicon)
    {
        RemoveAppIcon(vw->appicon);
        vw->appicon = NULL;
    }
    vw->iconified = FALSE;
#endif
    if (vw->msgport)
    {
        struct AppMessage *appmsg;

        while ((appmsg = (struct AppMessage *)GetMsg(vw->msgport)))
            ReplyMsg((struct Message *)appmsg);
        DeleteMsgPort(vw->msgport);
        vw->msgport = NULL;
        vw->msgmask = 0;
        D(bug("[Multiview] removed msgport\n"));
    }

    KillWindow(vw);
    vw->winmask = 0;
    KillMenus(vw);
    KillGadgets(vw);
    CloseDTO(vw->vo, vw->win);
    FreeVisual(vw);
}

/*********************************************************************************************/

/*
 * Recreates the font, datatype notification objects, current datatype,
 * and the window with everything it needs. The window is empty if neither a
 * file nor the clipboard is selected.
 */
void InitWin(struct ViewWindow *vw)
{
    struct ViewObject *vo = vw->vo;

    D(bug("[MultiView] %s()\n", __func__));

    LoadFont(vo);
    MakeICObjects(vo);
    if (vo->filename || vo->clipboard) OpenDTO(vo, NULL);
    OpenView(vw);
}

/*********************************************************************************************/

/*
 * Releases everything created by InitWin().
 */
void WinCleanup(struct ViewWindow *vw)
{
    D(bug("[MultiView] %s()\n", __func__));

    CloseView(vw);
    KillICObjects(vw->vo);
    KillFont(vw->vo);
}

/*********************************************************************************************/

/*
 * Moves the display from the public screen to an own screen or back. The
 * datatype object is created anew, because objects can keep resources of the
 * screen they were shown on. If that fails, nothing is changed.
 * Must not be called while a message of the window is still unreplied, or
 * while screen notification is active, see InitIScreenNotify().
 */
void SwitchScreen(struct ViewWindow *vw)
{
    struct ViewObject *vo = vw->vo;
    Object *newdto;

    D(bug("[MultiView] %s()\n", __func__));

    vw->switchscreen = FALSE;

    if (vo->dto && !ReloadDTO(vo, vw->win))
    {
        SetMenuFlags(vw); /* restore checkmark */
        return;
    }

    /* The new object isn't attached to the old window. Hide it from CloseView(). */
    newdto = vo->dto;
    vo->dto = NULL;
    CloseView(vw);
    vo->dto = newdto;

    vw->separate_screen = !vw->separate_screen;
    OpenView(vw);
}

/*********************************************************************************************/

/*
 * Loads the file 'name' and shows it in the open window in place of the
 * previous object, if any. Window title, menus and the new object are
 * adopted to the current settings. If loading fails, the previous object
 * stays visible or the window stays empty.
 */
static void LoadObject(struct ViewWindow *vw, STRPTR name)
{
    struct ViewObject *vo = vw->vo;
    BOOL clipboard = vo->clipboard;
    STRPTR filename = vo->filename;

    vo->clipboard = FALSE;
    vo->filename = name;
    if (!OpenDTO(vo, vw->win))
    {
        vo->clipboard = clipboard;
        vo->filename = filename;
        return;
    }

    AddDTOToWin(vw);
    SetWindowTitles(vw->win, vo->objnamebuffer, (UBYTE *)~0);
    SetMenuFlags(vw);

    // adopt object to current settings
    if (vo->subclass_gid == GID_TEXT)
    {
        SetDTAttrs (vo->dto, NULL, NULL,
                    TDTA_WordWrap, vo->text_wordwrap,
                    TAG_DONE);
        DoLayout(vo, vw->win, TRUE);
    }
    else if (vo->subclass_gid == GID_PICTURE)
    {
        // zoom has been set to 1 by OpenDTO()
        FitToWindow(vo, vw->win);
        D(bug("[MultiView] %s: FitToWindow returned\n", __func__));

        SetDTAttrs (vo->dto, NULL, NULL,
                    PDTA_DestMode, (vo->force_map) ? PMODE_V42 : PMODE_V43,
                    TAG_DONE);
        SetDTAttrs (vo->dto, NULL, NULL,
                    PDTA_DitherQuality, vo->pict_dither ? 4 : 0,
                    TAG_DONE);
        DoLayout(vo, vw->win, TRUE);
    }

    PlayImmediately(vo);
}

/*********************************************************************************************/

/*
 * Converts cursor or AROS mouse-wheel directions and qualifier keys into
 * bounded datatype scrolling. Updates the matching scrollbar's PGA_Top
 * when the requested position differs from the current position. Does
 * nothing if the window is empty.
 */
static void ScrollTo(struct ViewWindow *vw, UWORD dir, UWORD quali)
{
    struct ViewObject *vo = vw->vo;
    IPTR val;
    LONG oldtop, top, total, visible, delta = 1;
    BOOL horiz;
    BOOL inc;

    D(bug("[MultiView] %s()\n", __func__));

    if (!vo->dto) return;

#ifdef __AROS__
    switch(dir)
    {
        case RAWKEY_NM_WHEEL_UP:
            dir = CURSORUP;
            delta = 3;
            break;

        case RAWKEY_NM_WHEEL_DOWN:
            dir = CURSORDOWN;
            delta = 3;
            break;

        case RAWKEY_NM_WHEEL_LEFT:
            dir = CURSORLEFT;
            delta = 3;
            break;

        case RAWKEY_NM_WHEEL_RIGHT:
            dir = CURSORRIGHT;
            delta = 3;
            break;
    }
#endif

    if ((dir == CURSORUP) || (dir == CURSORDOWN))
    {
        horiz = FALSE;
        if (dir == CURSORUP) inc = FALSE; else inc = TRUE;

        GetDTAttrs(vo->dto, DTA_TopVert, (IPTR)&val, TAG_DONE);
        top = (LONG)val;
        GetDTAttrs(vo->dto, DTA_TotalVert, (IPTR)&val, TAG_DONE);
        total = (LONG)val;
        GetDTAttrs(vo->dto, DTA_VisibleVert, (IPTR)&val, TAG_DONE);
        visible = (LONG)val;
    }
    else
    {
        horiz = TRUE;
        if (dir == CURSORLEFT) inc = FALSE; else inc = TRUE;

        GetDTAttrs(vo->dto, DTA_TopHoriz, (IPTR)&val, TAG_DONE);
        top = (LONG)val;
        GetDTAttrs(vo->dto, DTA_TotalHoriz, (IPTR)&val, TAG_DONE);
        total = (LONG)val;
        GetDTAttrs(vo->dto, DTA_VisibleHoriz, (IPTR)&val, TAG_DONE);
        visible = (LONG)val;

    }

    oldtop = top;
    if (quali & (IEQUALIFIER_LALT | IEQUALIFIER_RALT | IEQUALIFIER_CONTROL))
    {
        if (inc) top = total; else top = 0;
    }
    else
    if (quali & (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT))
    {
        if (inc) top += visible - 1; else top -= visible - 1;
    }
    else
    {
        if (inc) top += delta; else top -= delta;
    }

    if (top + visible > total) top = total - visible;
    if (top < 0) top = 0;

    if (top != oldtop)
    {
        struct Gadget *g;

        if (horiz)
        {
            g = (struct Gadget *)vw->gad[GAD_HORIZSCROLL];
        }
        else
        {
            g = (struct Gadget *)vw->gad[GAD_VERTSCROLL];
        }

        SetGadgetAttrs(g, vw->win, NULL, PGA_Top, top,
                                     TAG_DONE);

#ifdef __MORPHOS__
        /* Looks like setting PGA_Top on Amiga does not cause OM_NOTIFIEs
           to be sent (to dto). Or something like that. */

        SetDTAttrs(vo->dto, vw->win, NULL, (horiz ? DTA_TopHoriz : DTA_TopVert), top, TAG_DONE);
#endif

    } /* if (top != oldtop) */

}

/*********************************************************************************************/

/*
 * Handles the three Window menu size actions. The first Minimize or
 * Maximize saves the normal geometry; Normal restores it. Minimize uses
 * the window minimum, Maximize uses the screen viewport, and requests
 * changes through Intuition's ChangeWindowBox.
 */
static void ResizeWindow(struct ViewWindow *vw, UWORD action)
{
    WORD left, top, width, height;

    if (!vw->win) return;

    if (action == MV_SIZE_NORMAL)
    {
        if (!vw->sizechanged) return;
        ChangeWindowBox(vw->win, vw->normalbox.Left, vw->normalbox.Top,
                        vw->normalbox.Width, vw->normalbox.Height);
        vw->sizechanged = FALSE;
        return;
    }

    if (action != MV_SIZE_MINIMUM && action != MV_SIZE_MAXIMUM) return;

    if (action == MV_SIZE_MAXIMUM)
    {
        left = -vw->scr->LeftEdge;
        top = -vw->scr->TopEdge;
        if (top < vw->scr->BarHeight + 1) top = vw->scr->BarHeight + 1;
        width = vw->scr->ViewPort.DWidth;
        height = vw->scr->ViewPort.DHeight - (vw->scr->BarHeight + 1);
    }
    else
    {
        left = vw->sizechanged ? vw->normalbox.Left : vw->win->LeftEdge;
        top = vw->sizechanged ? vw->normalbox.Top : vw->win->TopEdge;
        width = vw->win->MinWidth;
        height = vw->win->MinHeight;
    }

    if (width <= 0 || height <= 0) return;

    if (!vw->sizechanged)
    {
        vw->normalbox.Left = vw->win->LeftEdge;
        vw->normalbox.Top = vw->win->TopEdge;
        vw->normalbox.Width = vw->win->Width;
        vw->normalbox.Height = vw->win->Height;
        vw->sizechanged = TRUE;
    }

    ChangeWindowBox(vw->win, left, top, width, height);
}

/*********************************************************************************************/

#ifdef __AROS__
/*
 * AROS only: opens the optional Workbench and icon libraries and loads a
 * default AppIcon or tool icon. A missing icon prevents iconification but
 * does not prevent ordinary window creation.
 */
void InitIconify(struct ViewWindow *vw)
{
    vw->iconifywbbase = OpenLibrary("workbench.library", 0);
    vw->iconifyiconbase = OpenLibrary("icon.library", 0);
    if (vw->iconifywbbase && vw->iconifyiconbase)
    {
        vw->iconifydiskobject = GetDefDiskObject(WBAPPICON);
        if (!vw->iconifydiskobject)
            vw->iconifydiskobject = GetDefDiskObject(WBTOOL);
    }
}

/*
 * AROS only: frees the loaded icon object and closes the optional
 * iconify-specific library handles. Invoked after window cleanup.
 */
void CloseIconify(struct ViewWindow *vw)
{
    if (vw->iconifydiskobject)
    {
        FreeDiskObject(vw->iconifydiskobject);
        vw->iconifydiskobject = NULL;
    }
    if (vw->iconifyiconbase)
    {
        CloseLibrary(vw->iconifyiconbase);
        vw->iconifyiconbase = NULL;
    }
    if (vw->iconifywbbase)
    {
        CloseLibrary(vw->iconifywbbase);
        vw->iconifywbbase = NULL;
    }
}

/*
 * AROS only: creates a Wanderer AppIcon on the existing application port,
 * unregisters the AppWindow and hides the window. If hiding fails, removes
 * the new AppIcon and attempts to register the AppWindow again.
 */
static void IconifyWindow(struct ViewWindow *vw)
{
    if (!vw->win || !vw->msgport || !vw->iconifydiskobject || vw->iconified) return;

    vw->iconifydiskobject->do_CurrentX = NO_ICON_POSITION;
    vw->iconifydiskobject->do_CurrentY = NO_ICON_POSITION;

    vw->appicon = AddAppIconA(0, 0, "MultiView", vw->msgport, BNULL,
                          vw->iconifydiskobject, NULL);
    if (!vw->appicon) return;

    if (vw->appwindow)
    {
        RemoveAppWindow(vw->appwindow);
        vw->appwindow = NULL;
    }
    if (!HideWindow(vw->win))
    {
        RemoveAppIcon(vw->appicon);
        vw->appicon = NULL;
        vw->appwindow = AddAppWindow(0, 0, vw->win, vw->msgport, NULL);
        if (!vw->appwindow) OutputMessage(MSG(MSG_CANT_ADD_APPWINDOW));
        return;
    }
    vw->iconified = TRUE;

    /* the icon is on the Workbench */
    if (vw->ownscr) ScreenToBack(vw->ownscr);
}

/*
 * AROS only: shows an iconified window, removes its AppIcon, attempts to
 * register an AppWindow for file drops, and raises/activates the window.
 * If ShowWindow fails, the iconified state is retained; an AppWindow
 * registration failure is reported without undoing the restore.
 */
static void RestoreWindow(struct ViewWindow *vw)
{
    if (!vw->win || !vw->iconified || !ShowWindow(vw->win, NULL)) return;

    vw->iconified = FALSE;
    RemoveAppIcon(vw->appicon);
    vw->appicon = NULL;
    vw->appwindow = AddAppWindow(0, 0, vw->win, vw->msgport, NULL);
    if (!vw->appwindow) OutputMessage(MSG(MSG_CANT_ADD_APPWINDOW));
    WindowToFront(vw->win);
    ScreenToFront(vw->scr);
    ActivateWindow(vw->win);
}
#endif

/*********************************************************************************************/

/*
 * Handles Workbench AppWindow and AppIcon messages: loads a dropped file and
 * restores the window when its AppIcon is activated. Messages are replied to
 * after processing their data.
 */
void HandleAppMessages(struct ViewWindow *vw)
{
    struct AppMessage *appmsg;
    UBYTE namebuffer[300];

    while ( (vw->msgport) && (appmsg = (struct AppMessage *) GetMsg(vw->msgport)) )
    {
#ifdef __AROS__
        BOOL restore = appmsg->am_Type == AMTYPE_APPICON && vw->iconified &&
                       appmsg->am_NumArgs == 0 && appmsg->am_ArgList == NULL;
        BOOL drop = appmsg->am_Type == AMTYPE_APPWINDOW && !vw->iconified;
#else
        BOOL drop = appmsg->am_Type == AMTYPE_APPWINDOW;
#endif
        BOOL load = FALSE;

        if (drop && appmsg->am_NumArgs >= 1)
        {
            NameFromLock(appmsg->am_ArgList->wa_Lock, namebuffer, 299);
            AddPart(namebuffer, appmsg->am_ArgList->wa_Name, 299);
            load = TRUE;
            D(bug("[Multiview] appwindow received message: filename = %s\n", namebuffer));
        }

        ReplyMsg ((struct Message *) appmsg);
#ifdef __AROS__
        if (restore) RestoreWindow(vw);
#endif
        if (drop)
        {
            ActivateWindow(vw->win);
            if (load) LoadObject(vw, namebuffer);
        }

    } /* while ((appmsg = (struct AppMessage *) GetMsg(msgport))) */
}

/*********************************************************************************************/

/*
 * Handles IDCMP_VANILLAKEY. Returns TRUE if the program should quit.
 */
static BOOL HandleVanillaKey(struct ViewWindow *vw, UWORD code)
{
    struct ViewObject *vo = vw->vo;
    BOOL quit = FALSE;

    D(bug("[Multiview] Vanillakey %d\n", (int)code));
    switch(code)
    {
        case 27: /* ESC */
            quit = TRUE;
            break;

        case 13: /* RETURN */
            if (vo->supports_activate_field) DoTrigger(vo, vw->win, STM_ACTIVATE_FIELD);
            else if (vo->supports_search) DoTrigger(vo, vw->win, STM_SEARCH);
            if (vo->dto) RefreshDTObjects (vo->dto, vw->win, NULL, TAG_DONE);
            break;

        case 9: /* TAB */
            if (vo->supports_next_field) DoTrigger(vo, vw->win, STM_NEXT_FIELD);
            else if (vo->supports_search_next) DoTrigger(vo, vw->win, STM_SEARCH_NEXT);
            break;

        case 8: /* Backspace */
            if (vo->supports_retrace) DoTrigger(vo, vw->win, STM_RETRACE);
            else ScrollTo(vw, CURSORUP, IEQUALIFIER_LSHIFT);
            break;

        case ' ':
            ScrollTo(vw, CURSORDOWN, IEQUALIFIER_LSHIFT);
            break;

        case '>':
            if (vo->supports_browse_next) DoTrigger(vo, vw->win, STM_BROWSE_NEXT);
            break;

        case '<':
            if (vo->supports_browse_prev) DoTrigger(vo, vw->win, STM_BROWSE_PREV);
            break;

    } /* switch(code) */

    if (strchr(MSG(MSG_SHORTCUT_EDITOR), ToUpper(code)))
        EditObject(vo);

    return quit;
}

/*********************************************************************************************/

/*
 * Handles IDCMP_RAWKEY: scrolling by keyboard and mouse wheel, Shift-Tab.
 */
static void HandleRawKey(struct ViewWindow *vw, UWORD code, UWORD qualifier)
{
    struct ViewObject *vo = vw->vo;

    switch(code)
    {
    #ifdef __AROS__
        case RAWKEY_NM_WHEEL_UP:
        case RAWKEY_NM_WHEEL_DOWN:
        case RAWKEY_NM_WHEEL_LEFT:
        case RAWKEY_NM_WHEEL_RIGHT:
    #endif
        case CURSORUP:
        case CURSORDOWN:
        case CURSORRIGHT:
        case CURSORLEFT:
            ScrollTo(vw, code, qualifier);
            break;

    #ifdef __AROS__
        case RAWKEY_HOME: /* HOME */
            ScrollTo(vw, CURSORUP, IEQUALIFIER_LALT);
            break;

        case RAWKEY_END: /* END */
            ScrollTo(vw, CURSORDOWN, IEQUALIFIER_LALT);
            break;

        case RAWKEY_PAGEUP: /* PAGE UP */
            ScrollTo(vw, CURSORUP, IEQUALIFIER_LSHIFT);
            break;

        case RAWKEY_PAGEDOWN: /* PAGE DOWN */
            ScrollTo(vw, CURSORDOWN, IEQUALIFIER_LSHIFT);
            break;
    #endif

        case 0x42: /* SHIFT TAB? */
            if (qualifier & (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT))
            {
                if (vo->supports_prev_field) DoTrigger(vo, vw->win, STM_PREV_FIELD);
                else if (vo->supports_search_prev) DoTrigger(vo, vw->win, STM_SEARCH_PREV);
            }
            break;

    } /* switch(code) */
}

/*********************************************************************************************/

/*
 * Handles IDCMP_GADGETDOWN: an arrow gadget scrolls immediately. Holding it
 * down is handled by HandleIntuiTicks().
 */
static void HandleGadgetDown(struct ViewWindow *vw, struct Gadget *gadget)
{
    vw->arrowticker = 3;
    vw->activearrowgad = gadget;
    switch(vw->activearrowgad->GadgetID)
    {
        case GAD_UPARROW:
            vw->activearrowkind = CURSORUP;
            ScrollTo(vw, CURSORUP, 0);
            break;

        case GAD_DOWNARROW:
            vw->activearrowkind = CURSORDOWN;
            ScrollTo(vw, CURSORDOWN, 0);
            break;

        case GAD_LEFTARROW:
            vw->activearrowkind = CURSORLEFT;
            ScrollTo(vw, CURSORLEFT, 0);
            break;

        case GAD_RIGHTARROW:
            vw->activearrowkind = CURSORRIGHT;
            ScrollTo(vw, CURSORRIGHT, 0);
            break;

        default:
            vw->activearrowkind = 0;
            break;

    }
}

/*********************************************************************************************/

/*
 * Handles IDCMP_INTUITICKS: repeats scrolling while an arrow gadget is held
 * down.
 */
static void HandleIntuiTicks(struct ViewWindow *vw)
{
    if (vw->activearrowkind)
    {
        if (vw->arrowticker)
        {
            vw->arrowticker--;
        }
        else if (vw->activearrowgad->Flags & GFLG_SELECTED)
        {
            ScrollTo(vw, vw->activearrowkind, 0);
        }
    }
}

/*********************************************************************************************/

/*
 * Performs the action of a menu item. Returns TRUE if the program should quit.
 */
static BOOL HandleMenuItem(struct ViewWindow *vw, struct MenuItem *item)
{
    struct ViewObject *vo = vw->vo;
    const STRPTR not_supported = "Sorry, not supported yet\n";
    STRPTR name;
    BOOL quit = FALSE;

    switch((IPTR)GTMENUITEM_USERDATA(item))
    {
        case MSG_MEN_PROJECT_OPEN:
            name = GetFileName(MSG_ASL_OPEN_TITLE, vo->filenamebuffer, vw->win);
            if (name) LoadObject(vw, name);
            break;

        case MSG_MEN_PROJECT_EXPORT:
            ExportObject(vo);
            break;

        case MSG_MEN_PROJECT_SAVEAS_IFF:
            name = GetFileName(MSG_ASL_SAVE_TITLE, vo->filenamebuffer, vw->win);
            if (name) DoWriteMethod(vo, vw->win, name, DTWM_IFF);
            break;

        case MSG_MEN_PROJECT_PRINT:
            DoPrintMethod(vo, vw->win);
            break;

        case MSG_MEN_PROJECT_ABOUT:
            About(vw);
            break;

        case MSG_MEN_PROJECT_QUIT:
            quit = TRUE;
            break;

        case MSG_MEN_EDIT_MARK:
            MarkObject(vo); //TODO: change mouse pointer to crosshair
            break;

        case MSG_MEN_EDIT_COPY:
            DoGeneralMethod(vo, vw->win, DTM_COPY);
            break;

        case MSG_MEN_EDIT_SELECTALL:
            OutputMessage(not_supported);
            break;

        case MSG_MEN_EDIT_CLEARSELECTED:
            DoGeneralMethod(vo, vw->win, DTM_CLEARSELECTED);
            break;

        case MSG_MEN_WINDOW_SEPSCREEN:
            /* The window can't be closed while its message is processed.
               The main loop calls SwitchScreen(). */
            vw->switchscreen = ((item->Flags & CHECKED) != 0) != (vw->separate_screen != 0);
            break;

        case MSG_MEN_WINDOW_MINIMIZE:
            ResizeWindow(vw, MV_SIZE_MINIMUM);
            break;

        case MSG_MEN_WINDOW_NORMAL:
            ResizeWindow(vw, MV_SIZE_NORMAL);
            break;

        case MSG_MEN_WINDOW_MAXIMIZE:
            ResizeWindow(vw, MV_SIZE_MAXIMUM);
            break;

        case MSG_MEN_SETTINGS_SAVEDEF:
            OutputMessage(not_supported);
            break;

        case MSG_MEN_PICT_ZOOM_IN:
            vo->zoom++;
            if (vo->zoom == -1 ) vo->zoom = 1;
            DoZoom(vo, vw->win, vo->zoom);
            break;

        case MSG_MEN_PICT_ZOOM_OUT:
            vo->zoom--;
            if (vo->zoom == 0 ) vo->zoom = -2;
            DoZoom(vo, vw->win, vo->zoom);
            break;

        case MSG_MEN_PICT_RESET:
            vo->zoom = 1;
            DoZoom(vo, vw->win, vo->zoom);
            break;

        case MSG_MEN_PICT_FIT_WIN:
            vo->fit_win = (item->Flags & CHECKED) ? TRUE : FALSE;
            FitToWindow(vo, vw->win);
            DoLayout(vo, vw->win, TRUE);
            break;

        case MSG_MEN_PICT_KEEP_ASPECT:
            vo->keep_aspect = (item->Flags & CHECKED) ? TRUE : FALSE;
            FitToWindow(vo, vw->win);
            DoLayout(vo, vw->win, TRUE);
            break;

        case MSG_MEN_PICT_FORCE_MAP:
            vo->force_map = (item->Flags & CHECKED) ? TRUE : FALSE;
            SetDTAttrs (vo->dto, NULL, NULL,
                        PDTA_DestMode, (vo->force_map) ? PMODE_V42 : PMODE_V43,
                        TAG_DONE);
            DoLayout(vo, vw->win, TRUE);
            break;

        case MSG_MEN_PICT_DITHER:
            vo->pict_dither = (item->Flags & CHECKED) ? TRUE : FALSE;
            SetDTAttrs (vo->dto, NULL, NULL,
                        PDTA_DitherQuality, vo->pict_dither ? 4 : 0,
                        TAG_DONE);
            DoLayout(vo, vw->win, TRUE);
            break;

        case MSG_MEN_TEXT_WORDWRAP:
            vo->text_wordwrap = (item->Flags & CHECKED) ? TRUE : FALSE;
            D(
                if (vo->text_wordwrap)
                    bug("wordwrap enabled\n");
                else
                    bug("wordwrap disabled\n");
            )
            SetDTAttrs (vo->dto, NULL, NULL,
                        TDTA_WordWrap, vo->text_wordwrap,
                        TAG_DONE);
            DoLayout(vo, vw->win, TRUE);
            break;

        case MSG_MEN_TEXT_SEARCH:
            if (vo->supports_search) DoTrigger(vo, vw->win, STM_SEARCH);
            break;

        case MSG_MEN_TEXT_SEARCH_PREV:
            if (vo->supports_search_prev) DoTrigger(vo, vw->win, STM_SEARCH_PREV);
            break;

        case MSG_MEN_TEXT_SEARCH_NEXT:
            if (vo->supports_search_next) DoTrigger(vo, vw->win, STM_SEARCH_NEXT);
            break;

    } /* switch(GTMENUITEM_USERDATA(item)) */

    return quit;
}

/*********************************************************************************************/

/*
 * Handles attribute changes reported by the datatype object.
 */
static void HandleIDCMPUpdate(struct ViewWindow *vw, struct TagItem *tags)
{
    struct ViewObject *vo = vw->vo;
    struct TagItem *tstate = tags, *tag;
    IPTR            tidata;

    while ((tag = NextTagItem(&tstate)) != NULL)
    {
        tidata = tag->ti_Data;
//      D(bug("IDCMP UPDATE %08lx %08lx\n", (long)tag->ti_Tag, (long)tag->ti_Data));
        switch (tag->ti_Tag)
        {
            /* Change in busy state */
            case DTA_Busy:
                if (tidata)
                    SetWindowPointer (vw->win, WA_BusyPointer, TRUE, TAG_DONE);
                else
                    SetWindowPointer (vw->win, WA_Pointer, (IPTR) NULL, TAG_DONE);
                break;

            case DTA_Title:
                SetWindowTitles(vw->win, GetObjectTitle(vo, (CONST_STRPTR)tidata), (UBYTE *)~0);
                break;

            /* Error message */
            case DTA_ErrorLevel:
/*              if (tidata)
                {
                    errnum = GetTagData (DTA_ErrorNumber, NULL, tags);
                    PrintErrorMsg (errnum, (STRPTR) options[OPT_NAME]);
                }*/
                break;

            /* Time to refresh */
            case DTA_Sync:
                /* Refresh the DataType object,
                   unless we wait for initial rendering */
                D(bug("[MultiView] DTA_SYNC\n"));
                RefreshDTObjects (vo->dto, vw->win, NULL, TAG_DONE);
                break;

        } /* switch (tag->ti_Tag) */

    } /* while ((tag = NextTagItem ((const struct TagItem **)&tstate))) */
}

/*********************************************************************************************/

/*
 * Handles all pending Intuition messages of the window. Messages are replied
 * to after processing their data; the AROS iconify gadget is acted on after
 * the reply. Stops early if the screen has to be switched. Returns TRUE if
 * the program should quit.
 */
BOOL HandleWindowMessages(struct ViewWindow *vw)
{
    struct IntuiMessage *msg;
    struct MenuItem     *item;
    UWORD                men;
    BOOL                 quit = FALSE;

    while (!vw->switchscreen && (vw->win) && (msg = (struct IntuiMessage *)GetMsg(vw->win->UserPort)))
    {
#ifdef __AROS__
        BOOL doiconify = FALSE;
#endif
        switch (msg->Class)
        {
            case IDCMP_CLOSEWINDOW:
                quit = TRUE;
                break;

            case IDCMP_VANILLAKEY:
                if (HandleVanillaKey(vw, msg->Code)) quit = TRUE;
                break;

            case IDCMP_RAWKEY:
                HandleRawKey(vw, msg->Code, msg->Qualifier);
                break;

            case IDCMP_GADGETDOWN:
                HandleGadgetDown(vw, (struct Gadget *)msg->IAddress);
                break;

            case IDCMP_INTUITICKS:
                HandleIntuiTicks(vw);
                break;

            case IDCMP_GADGETUP:
#ifdef __AROS__
                if (msg->IAddress &&
                    ((struct Gadget *)msg->IAddress)->GadgetID == ETI_Iconify)
                {
                    doiconify = TRUE;
                    break;
                }
#endif
                switch (((struct Gadget *)msg->IAddress)->GadgetID)
                {
                    case GAD_UPARROW:
                    case GAD_DOWNARROW:
                    case GAD_LEFTARROW:
                    case GAD_RIGHTARROW:
                        vw->activearrowkind = 0;
                        break;
                }
                break;

            case IDCMP_MENUPICK:
                men = msg->Code;
                while (men != MENUNULL)
                {
                    item = ItemAddress(vw->menus, men);
                    if (!item) break;

                    if (HandleMenuItem(vw, item)) quit = TRUE;
                    men = item->NextSelect;
                }
                break;

            case IDCMP_NEWSIZE:
                D(bug("IDCMP NEWSIZE\n"));
                RefitToWindow(vw->vo, vw->win);
                break;

            case IDCMP_IDCMPUPDATE:
                HandleIDCMPUpdate(vw, (struct TagItem *)msg->IAddress);
                break;

        } /* switch (msg->Class) */

        ReplyMsg((struct Message *)msg);
#ifdef __AROS__
        if (doiconify) IconifyWindow(vw);
#endif
    }

    return quit;
}
