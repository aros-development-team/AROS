/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

/*********************************************************************************************/

#include <exec/rawfmt.h>

#include "global.h"
#include "compilerspecific.h"
//#define DEBUG 1
#include "debug.h"
#include "arossupport.h"
#include "object.h"

#include <stdio.h>
#include <string.h>

/*********************************************************************************************/

/* Many datatype classes seem to rely on OM_NOTIFY calls coming back to the datatype object
   as OM_UPDATE :-\ */
   
#define BACK_CONNECTION 1

/*********************************************************************************************/

/*
 * Copies the graphics library's current default-font attributes to the
 * object's textattr selection. Does not acquire an additional font handle;
 * LoadFont performs the subsequent open.
 */
void InitDefaultFont(struct ViewObject *vo)
{
    struct TextFont *defaultfont = GfxBase->DefaultFont;

    D(bug("[MultiView] %s()\n", __func__));

    /* This might be a bit problematic depending on how default system font
       switching through Font prefs program works and if then the previous
       default system font is closed or not. So this is very likely only safe
       when in such a case the previous font is not closed (means -> the font
       will remain in memory in any case)

       ClipView example program on Amiga Dev CD also does it like this. So ... */

    vo->textattr.ta_Name  = defaultfont->tf_Message.mn_Node.ln_Name;
    vo->textattr.ta_YSize = defaultfont->tf_YSize;
    vo->textattr.ta_Style = defaultfont->tf_Style;
    vo->textattr.ta_Flags = defaultfont->tf_Flags;
}

/*********************************************************************************************/

/*
 * Selects the font by name, appending the ".font" suffix if it is missing.
 */
void SetFontName(struct ViewObject *vo, CONST_STRPTR name)
{
    strncpy(vo->fontname, name, 255 - 5);
    if (!strstr(vo->fontname, ".font")) strcat(vo->fontname, ".font");

    vo->textattr.ta_Name = vo->fontname;
}

/*********************************************************************************************/

/*
 * Opens the selected disk font. If unavailable, tries the graphics default
 * font and finally the topaz 8 fallback; stores the resulting font pointer
 * for later use and release.
 */
void LoadFont(struct ViewObject *vo)
{
    D(bug("[MultiView] %s()\n", __func__));

    vo->font = OpenDiskFont(&vo->textattr);

    if (!vo->font)
    {
        InitDefaultFont(vo);
        vo->font = OpenDiskFont(&vo->textattr);
    }

    if (!vo->font)
    {
        vo->textattr.ta_Name  = "topaz.font";
        vo->textattr.ta_YSize = 8;
        vo->textattr.ta_Style = 0;
        vo->textattr.ta_Flags = 0;
        
        vo->font = OpenFont(&vo->textattr);
    }
}

/*********************************************************************************************/

/*
 * Closes the font currently stored in the object's font pointer, if any.
 * Called after the window and datatype objects have been torn down.
 */
void KillFont(struct ViewObject *vo)
{
    D(bug("[MultiView] %s()\n", __func__));

    if (vo->font) CloseFont(vo->font);
    vo->font = NULL;
}

/*********************************************************************************************/

/*
 * Constructs the Intuition model and interconnection objects used to map
 * datatype scrolling attributes to the scrollbar gadgets. Records model
 * membership and enters application cleanup if creation fails.
 */
void MakeICObjects(struct ViewObject *vo)
{
    static const struct TagItem dto_to_vert_map[] =
    {
        {DTA_TopVert            , PGA_Top       },
        {DTA_VisibleVert        , PGA_Visible   },
        {DTA_TotalVert          , PGA_Total     },
        {TAG_DONE                               }
    };
    static const struct TagItem dto_to_horiz_map[] =
    {
        {DTA_TopHoriz           , PGA_Top       },
        {DTA_VisibleHoriz       , PGA_Visible   },
        {DTA_TotalHoriz         , PGA_Total     },
        {TAG_DONE                               }
    };
    static const struct TagItem vert_to_dto_map[] =
    {
        {PGA_Top                , DTA_TopVert   },
        {TAG_DONE                               }
    };
    static const struct TagItem horiz_to_dto_map[] =
    {
        {PGA_Top                , DTA_TopHoriz  },
        {TAG_DONE                               }
    };

    D(bug("[MultiView] %s()\n", __func__));

    vo->model_obj           = NewObject(NULL, MODELCLASS, ICA_TARGET, ICTARGET_IDCMP,
                                                      TAG_DONE);
    vo->dto_to_vert_ic_obj  = NewObject(NULL, ICCLASS, ICA_MAP, (IPTR)dto_to_vert_map,
                                                   TAG_DONE);
    vo->dto_to_horiz_ic_obj = NewObject(NULL, ICCLASS, ICA_MAP, (IPTR)dto_to_horiz_map,
                                                   TAG_DONE);
    vo->vert_to_dto_ic_obj  = NewObject(NULL, ICCLASS, ICA_MAP, (IPTR)vert_to_dto_map,
                                                   TAG_DONE);
    vo->horiz_to_dto_ic_obj = NewObject(NULL, ICCLASS, ICA_MAP, (IPTR)horiz_to_dto_map,
                                                   TAG_DONE);
#if BACK_CONNECTION
    vo->model_to_dto_ic_obj = NewObject(NULL, ICCLASS, TAG_DONE);
#endif
    
    if (!vo->model_obj              ||
        !vo->dto_to_vert_ic_obj     ||
        !vo->dto_to_horiz_ic_obj    ||
        !vo->vert_to_dto_ic_obj     ||
        !vo->horiz_to_dto_ic_obj 
    #if BACK_CONNECTION
        || !vo->model_to_dto_ic_obj
    #endif
       )
    {
        Cleanup(MSG(MSG_CANT_CREATE_IC));
    }

    DoMethod(vo->model_obj, OM_ADDMEMBER, (IPTR) vo->dto_to_vert_ic_obj);
    DoMethod(vo->model_obj, OM_ADDMEMBER, (IPTR) vo->dto_to_horiz_ic_obj);
#if BACK_CONNECTION
    DoMethod(vo->model_obj, OM_ADDMEMBER, (IPTR) vo->model_to_dto_ic_obj);
#endif
    
    vo->model_has_members = TRUE;

}

/*********************************************************************************************/

/*
 * Disposes the model and interconnection objects created by MakeICObjects.
 * Unattached model interconnections are disposed individually. Once added
 * as members, they are released when the model is disposed; the separate
 * scrollbar-to-datatype connections are always disposed individually.
 */
void KillICObjects(struct ViewObject *vo)
{
    D(bug("[MultiView] %s()\n", __func__));

    if (!vo->model_has_members)
    {
        if (vo->dto_to_vert_ic_obj) DisposeObject(vo->dto_to_vert_ic_obj);
        if (vo->dto_to_horiz_ic_obj) DisposeObject(vo->dto_to_horiz_ic_obj);
    #if BACK_CONNECTION
        if (vo->model_to_dto_ic_obj) DisposeObject(vo->model_to_dto_ic_obj);
    #endif
    }

    if (vo->model_obj) DisposeObject(vo->model_obj);
    if (vo->vert_to_dto_ic_obj) DisposeObject(vo->vert_to_dto_ic_obj);
    if (vo->horiz_to_dto_ic_obj) DisposeObject(vo->horiz_to_dto_ic_obj);

    vo->model_obj           = NULL;
    vo->dto_to_vert_ic_obj  = NULL;
    vo->dto_to_horiz_ic_obj = NULL;
    vo->vert_to_dto_ic_obj  = NULL;
    vo->horiz_to_dto_ic_obj = NULL;
    vo->model_to_dto_ic_obj = NULL;
    vo->model_has_members   = FALSE;
}

/*********************************************************************************************/

/*
 * Connects the vertical and horizontal scrollbar gadgets with the datatype
 * interconnection objects, in both directions.
 */
void ConnectScrollers(struct ViewObject *vo, Object *vert, Object *horiz)
{
    SetAttrs(vert                   , ICA_TARGET, (IPTR)vo->vert_to_dto_ic_obj, TAG_DONE);
    SetAttrs(horiz                  , ICA_TARGET, (IPTR)vo->horiz_to_dto_ic_obj, TAG_DONE);
    SetAttrs(vo->dto_to_vert_ic_obj , ICA_TARGET, (IPTR)vert, TAG_DONE);
    SetAttrs(vo->dto_to_horiz_ic_obj, ICA_TARGET, (IPTR)horiz, TAG_DONE);
}

/*********************************************************************************************/

/*
 * Returns the window title for a title supplied by the current object. An
 * object loaded from the clipboard has no file name, and may supply only the
 * number of the clipboard unit. It is replaced by "Clipboard".
 */
CONST_STRPTR GetObjectTitle(struct ViewObject *vo, CONST_STRPTR title)
{
    STRPTR name = NULL;

    if (vo->clipboard)
    {
        GetDTAttrs(vo->dto, DTA_Name, (IPTR)&name, TAG_DONE);
        if (!title || !title[0] || (name && !strcmp(title, name))) return "Clipboard";
    }

    return title;
}

/*********************************************************************************************/

/*
 * Creates a datatype object from the selected file or clipboard and probes
 * its supported methods and capabilities. A previous object is detached from
 * the window and disposed. Returns TRUE if there is a new object, which the
 * caller has to add to the window. Returns FALSE if the previous object, or
 * the empty window, was kept because of an error, which has been reported to
 * the user; without window errors terminate through Cleanup.
 */
BOOL OpenDTO(struct ViewObject *vo, struct Window *win)
{
    struct DTMethod *triggermethods;
    ULONG           *methods;
    STRPTR          objname = NULL;
    IPTR            val;
    struct DataType *dt;
    Object          *old_dto;

    D(bug("[MultiView] %s()\n", __func__));

    old_dto = vo->dto;

    do
    {
        D(bug("[MultiView] calling NewDTObject\n"));

        if (vo->clipboard)
        {
            vo->dto = NewDTObject(vo->clipunit, ICA_TARGET    , (IPTR)vo->model_obj,
                                    GA_ID         , 1000           ,
                                    DTA_SourceType, DTST_CLIPBOARD ,
                                    DTA_TextAttr  , (IPTR)&vo->textattr,
                                    vo->repeat ? DTA_Repeat : TAG_IGNORE, TRUE,
                                    TAG_DONE);

        }
        else
        {
             vo->dto = NewDTObject(vo->filename, ICA_TARGET      , (IPTR)vo->model_obj,
                                    GA_ID           , 1000           ,
                                    DTA_TextAttr    , (IPTR)&vo->textattr,
                                    vo->repeat ? DTA_Repeat : TAG_IGNORE, TRUE,
                                    TAG_DONE);
        }
        D(bug("[MultiView] NewDTObject returned %x\n", vo->dto));

        if (!vo->dto)
        {
            ULONG errnum = IoErr();
            TEXT  errtext[400];
            BOOL  cancelled = FALSE;

            if (errnum == DTERROR_UNKNOWN_DATATYPE)
            {
                BPTR lock = Lock(vo->filename,ACCESS_READ);
                if (lock)
                {
                    struct DataType *dtn;
                    if ((dtn = ObtainDataTypeA(DTST_FILE, (APTR)lock, NULL)))
                    {
                        D(bug("[MultiView] %s ObtainDataTypeA returned %x\n", __func__, dtn));
                        if (!Stricmp(dtn->dtn_Header->dth_Name, "directory"))
                        {
                            /* file is a directory and no directory.datatype is installed */
                            strncpy(vo->filenamebuffer, (vo->filename ? vo->filename : (STRPTR)""), 298);
                            vo->filenamebuffer[298]=0;

                            if (strlen(vo->filenamebuffer) &&
                                vo->filenamebuffer[strlen(vo->filenamebuffer)-1] != ':' &&
                                vo->filenamebuffer[strlen(vo->filenamebuffer)-1] != '/')
                            {
                                strcat(vo->filenamebuffer,"/");
                            }

                            vo->filename = GetFileName(MSG_ASL_OPEN_TITLE, vo->filenamebuffer, win);
                            if (vo->filename)
                            {
                                D(bug("[MultiView] %s calling ReleaseDataType(%x)\n", __func__, dtn));
                                ReleaseDataType(dtn);
                                UnLock(lock);
                                continue;
                            }
                            cancelled = TRUE;
                        }
                        D(bug("[MultiView] %s calling ReleaseDataType(%x)\n", __func__, dtn));
                        ReleaseDataType(dtn);
                    }
                    UnLock(lock);
                }
            }

            /* NewDTObject() doesn't always tell the reason, e.g. for empty or damaged files */
            if (!errnum) errnum = DTERROR_COULDNT_OPEN;

            if (errnum >= DTERROR_UNKNOWN_DATATYPE)
                __sprintf(errtext, GetDTString(errnum), vo->clipboard ? (STRPTR)"clipboard" : vo->filename);
            else
                Fault(errnum, 0, errtext, 256);

            if (!old_dto && !win)
            {
                /* Check if file is 0-length, fail silently (AOS confirmed) */
                STRPTR msg = errtext;
                BPTR lock = Lock(vo->filename, ACCESS_READ);
                if (lock)
                {
                    struct FileInfoBlock * fib = AllocDosObject(DOS_FIB, NULL);
                    if (Examine(lock, fib))
                    {
                        if (fib->fib_Size == 0)
                        {
                            /* prog_exitcode = 20; */ /* ABIV1 Multiview no longer exits in Cleanup */
                            msg = NULL;
                        }
                    }
                    FreeDosObject(DOS_FIB, fib);
                    UnLock(lock);
                }

                Cleanup(msg);
            }

            if (!cancelled) OutputMessage(errtext);
            vo->dto = old_dto;
            return FALSE;
        }
    } while (!vo->dto);

    strncpy(vo->filenamebuffer, (vo->filename ? vo->filename : (STRPTR)""), 299);
    if (vo->filename) vo->filename = vo->filenamebuffer; /* the source may be a temporary buffer */

    SetAttrs(vo->vert_to_dto_ic_obj, ICA_TARGET, (IPTR)vo->dto, TAG_DONE);
    SetAttrs(vo->horiz_to_dto_ic_obj, ICA_TARGET, (IPTR)vo->dto, TAG_DONE);
#if BACK_CONNECTION
    SetAttrs(vo->model_to_dto_ic_obj, ICA_TARGET, (IPTR)vo->dto, TAG_DONE);
#endif

    val = 0;
    GetDTAttrs(vo->dto, DTA_NominalHoriz, (IPTR)&val, TAG_DONE);
    vo->origwidth = (WORD)val;
    GetDTAttrs(vo->dto, DTA_NominalVert , (IPTR)&val, TAG_DONE);
    vo->origheight = (WORD)val;
    vo->zoom = 1;

    GetDTAttrs(vo->dto, DTA_ObjName, (IPTR)&objname, TAG_DONE);
    if (!objname) objname = vo->filenamebuffer;
    strncpy(vo->objnamebuffer, GetObjectTitle(vo, objname), 299);
    
    dt = NULL;
    vo->subclass_gid = 0;
    if (GetDTAttrs(vo->dto, DTA_DataType, (IPTR)&dt, TAG_DONE))
    {
        if (dt)
        {
            vo->subclass_gid = dt->dtn_Header->dth_GroupID;
        }
    }

    vo->supports_write = FALSE;
    vo->supports_write_iff = FALSE;
    vo->supports_print = FALSE;
    vo->supports_copy = FALSE;
    vo->supports_selectall = FALSE;
    vo->supports_clearselected = FALSE;

    if (DoWriteMethod(vo, win, NULL, DTWM_RAW)) vo->supports_write = TRUE;       /* probe raw saving */
    if ((methods = GetDTMethods(vo->dto)))
    {
        if (FindMethod(methods, DTM_WRITE)) vo->supports_write_iff = TRUE;
        if (FindMethod(methods, DTM_PRINT)) vo->supports_print = TRUE;
        if (FindMethod(methods, DTM_COPY)) vo->supports_copy = TRUE;
        if (FindMethod(methods, DTM_SELECT)) vo->supports_selectall = TRUE;
        if (FindMethod(methods, DTM_CLEARSELECTED)) vo->supports_clearselected = TRUE;
    }

    vo->supports_activate_field =  FALSE;
    vo->supports_next_field =  FALSE;
    vo->supports_prev_field =  FALSE;
    vo->supports_retrace =  FALSE;
    vo->supports_browse_next =  FALSE;
    vo->supports_browse_prev =  FALSE;
    vo->supports_search =  FALSE;
    vo->supports_search_next =  FALSE;
    vo->supports_search_prev =  FALSE;
    
    if ((triggermethods = (struct DTMethod *)GetDTTriggerMethods(vo->dto)))
    {
        if (FindTriggerMethod(triggermethods, NULL, STM_ACTIVATE_FIELD)) vo->supports_activate_field = TRUE;
        if (FindTriggerMethod(triggermethods, NULL, STM_NEXT_FIELD))     vo->supports_next_field     = TRUE;
        if (FindTriggerMethod(triggermethods, NULL, STM_PREV_FIELD))     vo->supports_prev_field     = TRUE;
        if (FindTriggerMethod(triggermethods, NULL, STM_RETRACE))        vo->supports_retrace        = TRUE;
        if (FindTriggerMethod(triggermethods, NULL, STM_BROWSE_NEXT))    vo->supports_browse_next    = TRUE;
        if (FindTriggerMethod(triggermethods, NULL, STM_BROWSE_PREV))    vo->supports_browse_prev    = TRUE;
        if (FindTriggerMethod(triggermethods, NULL, STM_SEARCH))         vo->supports_search         = TRUE;
        if (FindTriggerMethod(triggermethods, NULL, STM_SEARCH_NEXT))    vo->supports_search_next    = TRUE;
        if (FindTriggerMethod(triggermethods, NULL, STM_SEARCH_PREV))    vo->supports_search_prev    = TRUE;
    }

    D(bug("\nMultiview: Found Methods:%s%s%s%s%s%s\n",
        vo->supports_write ? " DTM_WRITE->RAW" : "",
        vo->supports_write_iff ? " DTM_WRITE->IFF" : "",
        vo->supports_print ? " DTM_PRINT" : "",
        vo->supports_copy ? " DTM_COPY" : "",
        vo->supports_selectall ? " DTM_SELECT" : "",
        vo->supports_clearselected ? " DTM_CLEARSELECTED" : ""));
    
    D(bug("[MultiView] Found Triggers:%s%s%s%s%s%s%s\n\n",
        vo->supports_activate_field ? " STM_ACTIVATE_FIELD" : "",
        vo->supports_next_field ? " STM_NEXT_FIELD" : "",
        vo->supports_prev_field ? " STM_PREV_FIELD" : "",
        vo->supports_retrace ? " STM_RETRACE" : "",
        vo->supports_browse_next ? " STM_BROWSE_NEXT" : "",
        vo->supports_browse_prev ? " STM_BROWSE_PREV" : "",
        vo->supports_search ? " STM_SEARCH" : "",
        vo->supports_search_next ? " STM_SEARCH_NEXT" : "",
        vo->supports_search_prev ? " STM_SEARCH_PREV" : ""));
    
    if (old_dto)
    {
        if (win) RemoveDTObject(win, old_dto);
        D(bug("[MultiView] %s: calling DisposeDTOObject(%x)\n", __func__, old_dto));
        DisposeDTObject(old_dto);
    }
    D(bug("[MultiView] %s: finished\n", __func__));

    return TRUE;
}

/*********************************************************************************************/

/*
 * Replaces the current object by a new one from the same source. Same result
 * as OpenDTO().
 */
BOOL ReloadDTO(struct ViewObject *vo, struct Window *win)
{
    STRPTR name = NULL;

    D(bug("[MultiView] %s()\n", __func__));

    /* vo->filename may already be something else, e.g. a directory that could not be opened */
    if (!vo->clipboard && GetDTAttrs(vo->dto, DTA_Name, (IPTR)&name, TAG_DONE) && name)
    {
        strncpy(vo->filenamebuffer, name, 299);
        vo->filename = vo->filenamebuffer;
    }

    return OpenDTO(vo, win);
}

/*********************************************************************************************/

/*
 * Disposes the current datatype object, clearing its pointer.
 * Detaches the object first if a window is open.
 */
void CloseDTO(struct ViewObject *vo, struct Window *win)
{
    D(bug("[MultiView] %s()\n", __func__));

    if (vo->dto)
    {
        if (win) RemoveDTObject(win, vo->dto);
        D(bug("[MultiView] %s: calling DisposeDTOObject(%x)\n", __func__, vo->dto));
        DisposeDTObject(vo->dto);
        vo->dto = NULL;
    }
}

/*********************************************************************************************/

/*
 * Send DTM_TRIGGER to the current datatype object in win, using what
 * as the trigger function and no trigger data. Return the result from
 * DoDTMethodA.
 */
ULONG DoTrigger(struct ViewObject *vo, struct Window *win, ULONG what)
{
    struct dtTrigger msg;

    D(bug("[MultiView] %s()\n", __func__));

    msg.MethodID          = DTM_TRIGGER;
    msg.dtt_GInfo         = NULL;
    msg.dtt_Function      = what;
    msg.dtt_Data          = NULL;

    return DoDTMethodA(vo->dto, win, NULL, (Msg)&msg);
}

/*********************************************************************************************/

/*
 * Send a method without further arguments (struct dtGeneral), e.g. DTM_COPY,
 * to the current datatype object in win. Return the result from DoDTMethodA.
 */
ULONG DoGeneralMethod(struct ViewObject *vo, struct Window *win, ULONG methodid)
{
    struct dtGeneral dtg;

    dtg.MethodID = methodid;
    dtg.dtg_GInfo = NULL;

    return DoDTMethodA(vo->dto, win, NULL, (Msg)&dtg);
}

/*********************************************************************************************/

/*
 * Send DTM_WRITE with the specified datatype write mode. If name is
 * non-NULL, open it with MODE_NEWFILE, pass the handle to the method,
 * and close it afterward. If name is NULL, pass BNULL instead. Return
 * the method result, or FALSE if the file cannot be opened. Report an
 * open failure or a zero method result when writing to a named file.
 */
ULONG DoWriteMethod(struct ViewObject *vo, struct Window *win, STRPTR name, ULONG mode)
{
    struct dtWrite msg;
    BPTR fh;
    ULONG retval;

    D(bug("[MultiView] %s()\n", __func__));

    fh = BNULL;
    if (name)
    {
        fh = Open( name, MODE_NEWFILE );
        if (!fh)
        {
            D(bug("[MultiView] Cannot open %s\n", name));
            OutputMessage(MSG(MSG_SAVE_FAILED));
            return FALSE;
        }
    }

    
    
    msg.MethodID          = DTM_WRITE;
    msg.dtw_GInfo         = NULL;
    msg.dtw_FileHandle    = fh;
    msg.dtw_Mode          = mode;
    msg.dtw_AttrList      = NULL;

    D(bug("[MultiView] Saving %s mode %ld\n", name ? name : (STRPTR)"[nothing]", mode));
    retval = DoDTMethodA(vo->dto, win, NULL, (Msg)&msg);
    if (fh)
    {
        Close( fh );
        if( !retval )
        {
            D(bug("[MultiView] Error during write !\n"));
            OutputMessage(MSG(MSG_SAVE_FAILED));
        }
    }
    return retval;
}

/*********************************************************************************************/

/*
 * Send DTM_PRINT for the current object using printer.device unit 0.
 * Disable window IDCMP events and show the busy pointer during the
 * method call, then restore the event flags and clear the pointer.
 * Release the device, I/O request, and message port. Return the method
 * result, or PDERR_CANCEL if the print resources cannot be acquired.
 */
ULONG DoPrintMethod(struct ViewObject *vo, struct Window *win)
{
    struct dtPrint msg;
    struct MsgPort *mp;
    struct IORequest *pio;
    ULONG retval = PDERR_CANCEL;

    D(bug("[MultiView] %s()\n", __func__));

    if ((mp = CreateMsgPort())) {
        if ((pio = CreateIORequest(mp, sizeof(union printerIO)))) {
            if (0 == OpenDevice("printer.device", 0, pio, 0)) {
                ULONG IDCMPFlags;

                msg.MethodID          = DTM_PRINT;
                msg.dtp_GInfo         = NULL;
                msg.dtp_PIO           = (union printerIO *)pio;
                msg.dtp_AttrList      = NULL;
                D(bug("[MultiView] Printing...\n"));

                /* We're not using PrintDTObjectA() here at this
                 * time, because we don't plan on waiting for the
                 * IDCMP_IDCMPUPDATE (DTA_PrinterStatus) message.
                 *
                 * So we just use the busy pointer while printing.
                 */
                IDCMPFlags = win->IDCMPFlags;
                ModifyIDCMP(win, 0);
                SetWindowPointer(win, WA_BusyPointer, TRUE);
                retval = DoDTMethodA(vo->dto, win, NULL, (Msg)&msg);
                ModifyIDCMP(win, IDCMPFlags);
                ClearPointer(win);

                CloseDevice(pio);
            }
            DeleteIORequest(pio);
        }
        DeleteMsgPort(mp);
    }

    return retval;
}

/*********************************************************************************************/

/*
 * Erase the window's interior and send GM_LAYOUT to the current object
 * with initial as gpl_Initial. Return the method result. Requires a
 * valid window, RastPort, and datatype object.
 */
ULONG DoLayout(struct ViewObject *vo, struct Window *win, ULONG initial)
{
    ULONG res = 0;
    struct gpLayout msg;

    D(bug("[MultiView] %s()\n", __func__));

    D(bug("=> erase\n"));
    EraseRect(win->RPort, win->BorderLeft,
                          win->BorderTop,
                          win->Width - 1 - win->BorderRight,
                          win->Height - 1 - win->BorderBottom);

#if 1
    msg.MethodID        = GM_LAYOUT;
    msg.gpl_GInfo       = NULL;
    msg.gpl_Initial     = initial;

#if 0
    D(bug("=> doasynclayout libcall\n"));
    res = DoAsyncLayout(vo->dto, &msg);
#else
    D(bug("=> GM_Layout method\n"));
    res = DoDTMethodA(vo->dto, win, 0, (Msg)&msg);
#endif
    D(bug("layout result %ld\n", res));
#else
    RemoveDTObject(win, vo->dto);
    AddDTObject(win, NULL, vo->dto, -1);
#endif

    D(bug("[MultiView] %s: done\n", __func__));
    return res;
}

/*********************************************************************************************/

/*
 * Starts playing a newly loaded sound or animation if the user wants that.
 * Must be called when the object has been added to the window and the previous
 * object is gone. Other datatypes ignore the attribute.
 */
void PlayImmediately(struct ViewObject *vo)
{
    D(bug("[MultiView] %s()\n", __func__));

    if (vo->dto && vo->immediate)
        SetDTAttrs(vo->dto, NULL, NULL, DTA_Immediate, TRUE, TAG_DONE);
}

/*********************************************************************************************/

/*
 * With GNU C, send PDTM_SCALE to the current object with the requested
 * width and height, setting PScale_KeepAspect when aspect is true.
 * Return the method result. Other compilers return zero without sending
 * the method.
 */
static ULONG DoScaleMethod(struct ViewObject *vo, ULONG xsize, ULONG ysize, BOOL aspect)
{
    D(bug("[MultiView] %s()\n", __func__));

#ifdef __GNUC__
    struct pdtScale msg;
    
    D(bug(" scale width %d height %d\n", xsize, ysize));
    msg.MethodID        = PDTM_SCALE;
    msg.ps_NewWidth     = xsize;
    msg.ps_NewHeight    = ysize;
    msg.ps_Flags        = aspect ? PScale_KeepAspect : 0;
    // D(bug("- method %08lx newwidth %ld newheight %ld flags %08lx\n", msg.MethodID, msg.ps_NewWidth, msg.ps_NewHeight, msg.ps_Flags));

    return DoMethodA(vo->dto, (Msg)&msg);
#else
    return 0;
#endif
}

/*********************************************************************************************/

/*
 * When picture fitting is enabled, scales the current datatype content
 * to the window client dimensions, honoring the aspect-ratio setting.
 * The new size becomes visible with the next layout.
 */
void FitToWindow(struct ViewObject *vo, struct Window *win)
{
    D(bug("[MultiView] %s()\n", __func__));

    if( vo->dto && vo->fit_win )
    {
        int x, y;
        
        x = win->Width - (win->BorderLeft + win->BorderRight + 4);
        y = win->Height - (win->BorderTop + win->BorderBottom + 4);
        D(bug("=> width %ld height %ld\n", x, y));
        DoScaleMethod(vo, x, y, vo->keep_aspect);
        vo->fitwidth = win->Width;
        vo->fitheight = win->Height;
    }
    D(bug("[MultiView] %s: done\n", __func__));
}

/*********************************************************************************************/

/*
 * Fits a picture to a window which was resized. Intuition does a layout
 * before it sends IDCMP_NEWSIZE, i.e. still with the old picture size. That's
 * why another layout is needed after scaling. Does nothing if the picture is
 * already fitted to this window size, e.g. if several messages were queued.
 */
void RefitToWindow(struct ViewObject *vo, struct Window *win)
{
    if (vo->dto && vo->fit_win && vo->subclass_gid == GID_PICTURE &&
        (vo->fitwidth != win->Width || vo->fitheight != win->Height))
    {
        FitToWindow(vo, win);
        DoLayout(vo, win, TRUE);
    }
}

/*********************************************************************************************/

/*
 * Scale from the original picture dimensions: multiply by a positive
 * zoomer or divide by its magnitude if negative, then perform initial
 * layout. The dimensions are stored as UWORD; the caller must supply
 * a nonzero factor whose computed dimensions fit. Scaling is requested
 * without PScale_KeepAspect; the scale result is not checked.
 */
void DoZoom(struct ViewObject *vo, struct Window *win, WORD zoomer)
{
    UWORD curwidth, curheight;

    D(bug("[MultiView] %s()\n", __func__));

    if (zoomer > 0)
    {
        curwidth = vo->origwidth * zoomer;
        curheight = vo->origheight * zoomer;
    }
    else
    {
        curwidth = vo->origwidth / -zoomer;
        curheight = vo->origheight / -zoomer;
    }
    D(bug(" zoom %d width %d height %d\n", zoomer, curwidth, curheight));
    DoScaleMethod(vo, curwidth, curheight, 0);
    DoLayout(vo, win, TRUE);
}

/*********************************************************************************************/

/*
 * Start selecting a part of the current object with the mouse.
 */
void MarkObject(struct ViewObject *vo)
{
#if defined(__AROS__) && !defined(__MORPHOS__)
    StartDragSelect(vo->dto);
#else
    struct DTSpecialInfo *si;

    /*
    ** ClipView example on AmigaDev CD does just the following.
    ** None of the checks AROS datatypes.library/StartDragSelect()
    ** does.
    */

    si = (struct DTSpecialInfo *)(((struct Gadget *)vo->dto)->SpecialInfo);
    si->si_Flags |= DTSIF_DRAGSELECT;
#endif
}

/*********************************************************************************************/

/*
 * Run the export command with the full path of the current file in a console
 * window. Does nothing if there is no export command.
 */
void ExportObject(struct ViewObject *vo)
{
    UBYTE *autocon="CON:0/40/640/150/Export.../auto/close/wait";

    struct TagItem stags[5];
    char command[1024];
    char filepath[256];
    BPTR tmpLock;

    if (!vo->exportcmd) return;

    if ((tmpLock = Lock(vo->filename, ACCESS_READ)) != BNULL)
    {
        NameFromLock(tmpLock, filepath, 256);
        UnLock(tmpLock);
    }
    else
    {
        NameFromLock(((struct Process *)FindTask(NULL))->pr_CurrentDir, filepath, 256);
        AddPart(filepath, vo->filename, 256);
    }

    stags[0].ti_Data = (IPTR)filepath;
    RawDoFmt(vo->exportcmd, (RAWARG)&stags[0].ti_Data, RAWFMTFUNC_STRING, command);
    if (tmpLock = Open(autocon, MODE_OLDFILE))
    {
        stags[0].ti_Tag = SYS_Input;
        stags[0].ti_Data = (IPTR)tmpLock;
        stags[1].ti_Tag = SYS_Output;
        stags[1].ti_Data = 0;
        stags[2].ti_Tag = SYS_Asynch;
        stags[2].ti_Data = TRUE;
        stags[3].ti_Tag = SYS_UserShell;
        stags[3].ti_Data = TRUE;
        stags[4].ti_Tag = TAG_END;

        System(command, stags);
    }
}

/*********************************************************************************************/

/*
 * Load the current file into the editor set in the global variable "editor".
 * Does nothing if there is no current file.
 */
void EditObject(struct ViewObject *vo)
{
    TEXT editorvarbuffer[300];
    TEXT command[700];

    if (!vo->filename) return;

    if ( (GetVar("editor", (STRPTR) editorvarbuffer, 299, GVF_GLOBAL_ONLY)) != -1L )
    {
        __sprintf(command, "Run QUIET \"%s\" \"%s\"", editorvarbuffer, vo->filename );
        D(bug("[Multiview] editor command: '%s'\n", command));
        if (SystemTags(command, TAG_END))
            DisplayBeep(NULL);
    }
}
