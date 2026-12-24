/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

/*********************************************************************************************/

#include "global.h"
#include "version.h"
#include "window.h"

#include <string.h>

#include "compilerspecific.h"
#include "debug.h"

/*********************************************************************************************/

#ifdef __AROS__
/* NOTE: AROS uses '%id' for IPTR arrays */
static const char internal_about_tmpl[] = "%s %id.%id (%s)\n%s %s\n\n%s %s\n%s %s\n%s %s";
#else
static const char internal_about_tmpl[] = "%s %ld.%ld (%s)\n%s %s\n\n%s %s\n%s %s\n%s %s";
#endif

/*********************************************************************************************/

static struct NewMenu nm[] =
{
    {NM_TITLE, (STRPTR)MSG_MEN_PROJECT                                                  },      /* 0 */
     {NM_ITEM, (STRPTR)MSG_MEN_PROJECT_OPEN                                             },
     {NM_ITEM, NM_BARLABEL                                                              },
     {NM_ITEM, (STRPTR)MSG_MEN_PROJECT_EXPORT                                           },
     {NM_ITEM, (STRPTR)MSG_MEN_PROJECT_SAVEAS_IFF                                       },
     {NM_ITEM, NM_BARLABEL                                                              },
     {NM_ITEM, (STRPTR)MSG_MEN_PROJECT_PRINT                                            },
     {NM_ITEM, (STRPTR)MSG_MEN_PROJECT_ABOUT                                            },
     {NM_ITEM, NM_BARLABEL                                                              },
     {NM_ITEM, (STRPTR)MSG_MEN_PROJECT_QUIT                                             },
    {NM_TITLE, (STRPTR)MSG_MEN_EDIT                                                     },      /* 1 */
     {NM_ITEM, (STRPTR)MSG_MEN_EDIT_MARK                                                },
     {NM_ITEM, (STRPTR)MSG_MEN_EDIT_COPY                                                },
     {NM_ITEM, NM_BARLABEL                                                              },
     {NM_ITEM, (STRPTR)MSG_MEN_EDIT_SELECTALL                                           },
     {NM_ITEM, (STRPTR)MSG_MEN_EDIT_CLEARSELECTED                                       },
    {NM_TITLE, (STRPTR)MSG_MEN_WINDOW                                                   },      /* 2 */
     {NM_ITEM, (STRPTR)MSG_MEN_WINDOW_SEPSCREEN         , 0, CHECKIT | MENUTOGGLE       },
     {NM_ITEM, NM_BARLABEL                                                              },
     {NM_ITEM, (STRPTR)MSG_MEN_WINDOW_MINIMIZE                                          },
     {NM_ITEM, (STRPTR)MSG_MEN_WINDOW_NORMAL                                            },
     {NM_ITEM, (STRPTR)MSG_MEN_WINDOW_MAXIMIZE                                          },
    {NM_TITLE, (STRPTR)MSG_MEN_SETTINGS                                                 },      /* 3 */
     {NM_ITEM, (STRPTR)MSG_MEN_SETTINGS_SAVEDEF                                         },
    {NM_END}
};

static struct NewMenu nmpict[] =
{
    {NM_TITLE, (STRPTR)MSG_MEN_PICT                                                      },
     {NM_ITEM, (STRPTR)MSG_MEN_PICT_ZOOM_IN                                              },
     {NM_ITEM, (STRPTR)MSG_MEN_PICT_ZOOM_OUT                                             },
     {NM_ITEM, (STRPTR)MSG_MEN_PICT_RESET                                                },
     {NM_ITEM, NM_BARLABEL                                                               },
     {NM_ITEM, (STRPTR)MSG_MEN_PICT_FIT_WIN              , 0, CHECKIT | MENUTOGGLE       },
     {NM_ITEM, (STRPTR)MSG_MEN_PICT_KEEP_ASPECT          , 0, CHECKIT | MENUTOGGLE       },
     {NM_ITEM, NM_BARLABEL                                                               },
     {NM_ITEM, (STRPTR)MSG_MEN_PICT_FORCE_MAP            , 0, CHECKIT | MENUTOGGLE       },
     {NM_ITEM, (STRPTR)MSG_MEN_PICT_DITHER               , 0, CHECKIT | MENUTOGGLE | CHECKED },
    {NM_END}
};

static struct NewMenu nmtext[] =
{
    {NM_TITLE, (STRPTR)MSG_MEN_TEXT                                                      },
     {NM_ITEM, (STRPTR)MSG_MEN_TEXT_WORDWRAP             , 0, CHECKIT | MENUTOGGLE       },
     {NM_ITEM, (STRPTR)MSG_MEN_TEXT_SEARCH                                               },
     {NM_ITEM, (STRPTR)MSG_MEN_TEXT_SEARCH_PREV                                          },
     {NM_ITEM, (STRPTR)MSG_MEN_TEXT_SEARCH_NEXT                                          },
    {NM_END}
};

/*********************************************************************************************/

/*
 * Search the menu titles and their immediate items for the message ID
 * stored in GadTools user data. Return the matching entry (a menu title
 * is cast to struct MenuItem *) or NULL. Subitems are not searched.
 */
static struct MenuItem * FindMenuItem( struct Menu *menu, ULONG msgid )
{
    struct MenuItem *item;

    D(bug("[MultiView] %s()\n", __func__));

    while( menu )
    {
        if( (IPTR)GTMENU_USERDATA(menu) == msgid )
            return (struct MenuItem *)menu;
        item = menu->FirstItem;
        while( item )
        {
            if( (IPTR)GTMENUITEM_USERDATA(item) == msgid )
                return item;
            item = item->NextItem;
        }
        menu = menu->NextMenu;
    }
    return NULL;
}

/*********************************************************************************************/
                            
/*
 * Set or clear ITEMENABLED on the entry identified by msgid in menus.
 * Leave the menu unchanged if the entry is absent.
 */
static void ChangeItemState( struct Menu *menus, ULONG msgid, BOOL state )
{
    struct MenuItem *item;

    D(bug("[MultiView] %s()\n", __func__));

    item = FindMenuItem(menus, msgid);
    if (item)
    {
        if (state) item->Flags |= ITEMENABLED; else item->Flags &= ~ITEMENABLED;
    }
}

/*********************************************************************************************/
                            
/*
 * Set or clear CHECKED on the entry identified by msgid in menus.
 * Leave the menu unchanged if the entry is absent.
 */
static void SetItemChecked( struct Menu *menus, ULONG msgid, BOOL state )
{
    struct MenuItem *item;

    D(bug("[MultiView] %s()\n", __func__));

    item = FindMenuItem(menus, msgid);
    if (item)
    {
        if (state) item->Flags |= CHECKED; else item->Flags &= ~CHECKED;
    }
}

/*********************************************************************************************/

/*
 * Convert a NewMenu array of message IDs into localized labels and
 * command keys, retaining each ID in nm_UserData. The array must end
 * with NM_END; separators are left unchanged. Call once on the original
 * ID-based array after locale initialization, before creating menus.
 */
static void InitMenu(struct NewMenu *newm)
{
    struct NewMenu *actnm;

    D(bug("[MultiView] %s()\n", __func__));

    for(actnm = newm; actnm->nm_Type != NM_END; actnm++)
    {
        if (actnm->nm_Label != NM_BARLABEL)
        {
            ULONG  id = (IPTR)actnm->nm_Label;
            CONST_STRPTR str = MSG(id);
            
            if (actnm->nm_Type == NM_TITLE)
            {
                actnm->nm_Label = str;
            } else {
                actnm->nm_Label = str + 2;
                if (str[0] != ' ') actnm->nm_CommKey = str;
            }
            actnm->nm_UserData = (APTR)(IPTR)id;
            
        } /* if (actnm->nm_Label != NM_BARLABEL) */
        
    } /* for(actnm = nm; nm->nm_Type != NM_END; nm++) */

}

/*********************************************************************************************/

/*
 * Localize all menus. Call once after locale initialization.
 */
void InitMenus(void)
{
    InitMenu(nm);
    InitMenu(nmpict);
    InitMenu(nmtext);
}

/*********************************************************************************************/

/*
 * Create and lay out menus from the initialized NewMenu array using vi
 * and the new-look layout. Return the allocated menu strip; the caller
 * owns it. On creation or layout failure, call Cleanup, freeing the new
 * strip first if layout fails. Cleanup does not return to this call.
 */
static struct Menu * MakeMenu(struct NewMenu *newm, APTR vi)
{
    struct Menu *menu;
    struct TagItem menu_tags[] =
    {
        {GTMN_NewLookMenus, TRUE},
        {TAG_DONE               }
    };

    D(bug("[MultiView] %s()\n", __func__));

    menu = CreateMenusA(newm, NULL);
    if (!menu) Cleanup(MSG(MSG_CANT_CREATE_MENUS));
    
    if (!LayoutMenusA(menu, vi, menu_tags))
    {
        FreeMenus(menu);
        Cleanup(MSG(MSG_CANT_CREATE_MENUS));
    }
    return menu;
}

/*********************************************************************************************/

/*
 * Create the main, picture and text menus of the window.
 */
void MakeMenus(struct ViewWindow *vw)
{
    vw->menus = MakeMenu(nm, vw->vi);
    vw->pictmenus = MakeMenu(nmpict, vw->vi);
    vw->textmenus = MakeMenu(nmtext, vw->vi);
}

/*********************************************************************************************/

/*
 * Detach the menu strip from win, if present, and free the allocated
 * main, picture, and text menus. Clear their pointers.
 */
void KillMenus(struct ViewWindow *vw)
{
    D(bug("[MultiView] %s()\n", __func__));

    if (vw->win) ClearMenuStrip(vw->win);
    if (vw->menus) FreeMenus(vw->menus);
    if (vw->pictmenus) FreeMenus(vw->pictmenus);
    if (vw->textmenus) FreeMenus(vw->textmenus);
    
    vw->menus = NULL;
    vw->pictmenus = NULL;
    vw->textmenus = NULL;
}

/*********************************************************************************************/

/*
 * Update the main menu's enabled items from the current datatype's
 * supported methods and export command. Attach the picture or text menu
 * as appropriate, update group-specific checks and availability, and
 * lay out the resulting strip. Detach and reattach it if win exists.
 * Requires initialized menus and visual information; text objects are
 * queried for TDTA_WordWrap.
 */
void SetMenuFlags(struct ViewWindow *vw)
{
    struct ViewObject *vo = vw->vo;
    struct Menu *menu;
    struct MenuItem *item;
    IPTR val;
    BOOL ret;

    D(bug("[MultiView] %s()\n", __func__));

    if (vw->win) ClearMenuStrip(vw->win);

    ChangeItemState( vw->menus, MSG_MEN_PROJECT_EXPORT, (vo->exportcmd != NULL) ? TRUE : FALSE );
    ChangeItemState( vw->menus, MSG_MEN_PROJECT_SAVEAS_IFF, vo->supports_write_iff );
    ChangeItemState( vw->menus, MSG_MEN_PROJECT_PRINT, vo->supports_print );
    ChangeItemState( vw->menus, MSG_MEN_EDIT_MARK, vo->dto != NULL );
    ChangeItemState( vw->menus, MSG_MEN_EDIT_COPY, vo->supports_copy );
    ChangeItemState( vw->menus, MSG_MEN_EDIT_SELECTALL, vo->supports_selectall );
    ChangeItemState( vw->menus, MSG_MEN_EDIT_CLEARSELECTED, vo->supports_clearselected );

    SetItemChecked( vw->menus, MSG_MEN_WINDOW_SEPSCREEN, vw->separate_screen );

    item = FindMenuItem(vw->menus, MSG_MEN_SETTINGS);       /* Search last menu, then append dt group dependent menu */
    menu = (struct Menu *)item;
    if (menu)
    {
        if (vo->subclass_gid == GID_PICTURE)
        {
            D(bug("[MultiView] is picture.datatype\n"));
            menu->NextMenu = vw->pictmenus;
            SetItemChecked( vw->menus, MSG_MEN_PICT_FIT_WIN, vo->fit_win );
            SetItemChecked( vw->menus, MSG_MEN_PICT_KEEP_ASPECT, vo->keep_aspect );
            SetItemChecked( vw->menus, MSG_MEN_PICT_FORCE_MAP, vo->force_map );
            SetItemChecked( vw->menus, MSG_MEN_PICT_DITHER, vo->pict_dither );
        }
        else if (vo->subclass_gid == GID_TEXT)
        {
            D(bug("[MultiView] is text.datatype\n"));
            menu->NextMenu = vw->textmenus;
            ret = GetDTAttrs(vo->dto, TDTA_WordWrap, (IPTR)&val, TAG_DONE);
            item = FindMenuItem(vw->menus, MSG_MEN_TEXT_WORDWRAP);
            if (ret && item)
            {
                if (val) item->Flags |= CHECKED; else item->Flags &= ~CHECKED;
            }
            SetItemChecked( vw->menus, MSG_MEN_TEXT_WORDWRAP, vo->text_wordwrap );
            ChangeItemState( vw->menus, MSG_MEN_TEXT_WORDWRAP, ret );
            ChangeItemState( vw->menus, MSG_MEN_TEXT_SEARCH, vo->supports_search );
            ChangeItemState( vw->menus, MSG_MEN_TEXT_SEARCH_PREV, vo->supports_search_prev );
            ChangeItemState( vw->menus, MSG_MEN_TEXT_SEARCH_NEXT, vo->supports_search_next );
        }
        else
        {
            D(bug("[MultiView] is unknown datatype\n"));
            menu->NextMenu = NULL;
        }
    }

    {
        struct TagItem menu_tags[] =
        {
            {GTMN_NewLookMenus, TRUE},
            {TAG_DONE               }
        };
        
        LayoutMenusA(vw->menus, vw->vi, menu_tags);
    }
    
    if (vw->win) SetMenuStrip(vw->win, vw->menus);
}

/*********************************************************************************************/

/*
 * Open a file requester with the localized title selected by msgtextid,
 * initializing the drawer and file from initialname. Return the path
 * assembled in a static 300-byte buffer, or NULL if the requester is
 * cancelled or cannot be opened. The returned storage is not owned by
 * the caller and may be overwritten by the next call. The AddPart
 * result is not checked.
 */
STRPTR GetFileName(ULONG msgtextid, CONST_STRPTR initialname, struct Window *win)
{
    static UBYTE         pathbuffer[300];
    static UBYTE         filebuffer[300];
    struct FileRequester *req;
    STRPTR               filepart, retval = NULL;

    D(bug("[MultiView] %s()\n", __func__));

    AslBase = OpenLibrary("asl.library", 39);
    if (AslBase)
    {
        filebuffer[299] = 0;
        pathbuffer[299] = 0;
        
        strncpy(filebuffer, FilePart(initialname), 299);
        CopyMem(initialname, pathbuffer, 299);
        filepart = FilePart(pathbuffer);
        *filepart = 0;

        req = AllocAslRequestTags(ASL_FileRequest, ASLFR_TitleText     , (IPTR)MSG(msgtextid),
                                                   ASLFR_DoPatterns    , TRUE                ,
                                                   ASLFR_InitialPattern, "~(#?.info)"        ,
                                                   ASLFR_InitialDrawer , (IPTR)pathbuffer    ,
                                                   ASLFR_InitialFile   , (IPTR)filebuffer    ,
                                                   ASLFR_Window        , (IPTR)win           ,
                                                   TAG_DONE);
        if (req)
        {
            if (AslRequest(req, NULL))
            {
                strncpy(filebuffer, req->fr_Drawer, 299);
                AddPart(filebuffer, req->fr_File, 299);
                
                retval = filebuffer;
                
            } /* if (AslRequest(req, NULL) */
            
            FreeAslRequest(req);

        } /* if (req) */
        
        CloseLibrary(AslBase);
        
    } /* if (AslBase) */
    
    return retval;
}

/*********************************************************************************************/

/*
 * Look up className in the Exec library list while task switching is
 * forbidden. Return the matching library base or NULL. This lookup
 * neither opens the library nor extends its lifetime.
 */
static struct Library * FindClassBase(CONST_STRPTR className)
{
    struct Library *lib;

    D(bug("[MultiView] %s()\n", __func__));

    Forbid();
    lib = (struct Library *)FindName(&SysBase->LibList, className);
    Permit();

    return lib;
}

/*
 * Walk the superclass chain starting at baseClass->cl_Super, stopping
 * at a class with no superclass or one whose superclass ID begins with
 * "datatypesclass". Return the selected class without acquiring a
 * reference. Requires baseClass to have a superclass and the examined
 * superclass IDs to be valid strings.
 */
static struct IClass *FindClassSuper(struct IClass *baseClass)
{
    struct IClass *tmp = baseClass->cl_Super;

    D(bug("[MultiView] %s()\n", __func__));

    while ((tmp->cl_Super != NULL) &&
           (strncmp(tmp->cl_Super->cl_ID, "datatypesclass", 14)))
    {
        tmp = tmp->cl_Super;
    }

    return tmp;
}

/*
 * Extract the first version-like token from a NUL-terminated library
 * ID string. A token must begin with digits followed by a dot and a
 * digit, or consist only of digits. Tokens are separated by spaces or
 * tabs; the search does not cross a line ending. Copy from that token
 * through the first closing parenthesis, line ending, or string end,
 * up to 99 bytes. Return an empty string if no token matches. The
 * caller releases the allocated result with FreeVec. The input must
 * not be NULL; allocation failure is not handled here.
 */
static char *versToStr(char *version)
{
    UBYTE  stringBuff[100];
    char *tmp;
    STRPTR              sp;
    WORD                i = 0;

    D(bug("[MultiView] %s()\n", __func__));

    sp = version;
    while (*sp && (*sp != '\r') && (*sp != '\n'))
    {
        if ((*sp >= '0') && (*sp <= '9'))
        {
            for (tmp = sp; (*tmp >= '0') && (*tmp <= '9'); tmp++)
            {
            }
            if ((*tmp == '.') && (tmp[1] >= '0') && (tmp[1] <= '9'))
                break;
            if ((*tmp == 0) || (*tmp == ' ') || (*tmp == '\t') ||
                (*tmp == '\r') || (*tmp == '\n'))
                break;
        }
        while (*sp && (*sp != ' ') && (*sp != '\t') &&
               (*sp != '\r') && (*sp != '\n'))
            sp++;
        while ((*sp == ' ') || (*sp == '\t'))
            sp++;
    }
    while ((*sp != 0) && (*sp != '\r') && (*sp != '\n') && (i < 99))
    {
        stringBuff[i++] = *sp++;
        if (stringBuff[i-1] == ')')
            break;
    }
    stringBuff[i] = '\0';

    tmp = AllocVec(i + 1, MEMF_ANY);
    CopyMem(stringBuff, tmp, i + 1);

    return tmp;
}

/*
 * Display the About requester for the current datatype object, combining
 * MultiView and library version information with datatype name, group,
 * and optional class-specific details. If the window is empty, only the
 * version information of MultiView and datatypes.library is shown.
 * Requires DataTypesBase to remain valid. Release temporary strings, class-specific
 * data, and the requester argument buffers after the requester closes.
 * Allocation failures are not handled here.
 */
void About(struct ViewWindow *vw)
{
    struct ViewObject *vo = vw->vo;
    struct Library      *tmpBase;
    struct IClass       *clSuper;
    struct DataType     *dt = NULL;
    struct EasyStruct   es;
    struct DTClassInfo  *classInfo;
    char                *fmtTemplate;
    int                 count = 13, tmplLen;
    IPTR                *abouttxt;
    WORD                i = 0;

    D(bug("[MultiView] %s()\n", __func__));

    tmplLen = strlen(internal_about_tmpl);
    
    if ((classInfo = FindClassInfo(vo->subclass_gid)) != NULL)
    {
        i += classInfo->templen + 1;
        count += classInfo->entries;
    }

    fmtTemplate = AllocVec(tmplLen + i + 1, MEMF_ANY);
    CopyMem(internal_about_tmpl, fmtTemplate, tmplLen + 1);
    if (!vo->dto)
        *strstr(fmtTemplate, "\n\n") = '\0'; /* no datatype to describe */
    else if (classInfo)
    {
        fmtTemplate[tmplLen++] = '\n';
        classInfo->aboutTemplate(&fmtTemplate[tmplLen]);
    }
    es.es_TextFormat = fmtTemplate;

    abouttxt = AllocVec(count * sizeof(IPTR), MEMF_ANY | MEMF_CLEAR);

    if (vo->dto) GetAttr(DTA_Name, vo->dto, (IPTR *)&abouttxt[6]);
    if (abouttxt[6])
        abouttxt[6] = (IPTR)FilePart((CONST_STRPTR)abouttxt[6]);

    if (vo->dto && GetDTAttrs(vo->dto, DTA_DataType, (IPTR)&dt, TAG_DONE))
    {
        if (dt)
        {
            abouttxt[7] = (IPTR) GetDTString(dt->dtn_Header->dth_GroupID);
            abouttxt[6] = (IPTR) dt->dtn_Header->dth_Name;
        }
    }
    
    if (!abouttxt[7]) abouttxt[7] = (IPTR)"";
    if (!abouttxt[6]) abouttxt[6] = (IPTR)"";

    /* display version info about datatypes.library */
    abouttxt[5] = (IPTR) versToStr(DataTypesBase->lib_IdString);

    /* display version info about datatype object's class */
    if (vo->dto && (tmpBase = FindClassBase(OCLASS(vo->dto)->cl_ID)) != NULL)
    {
        abouttxt[8] = (IPTR) tmpBase->lib_Node.ln_Name;
        abouttxt[9] = (IPTR) versToStr(tmpBase->lib_IdString);
    }

    /* display version info about datatype object's superclass */
    if (vo->dto && (clSuper = FindClassSuper(OCLASS(vo->dto))) != NULL)
    {
        if ((tmpBase = FindClassBase(clSuper->cl_ID)) != NULL)
        {
            abouttxt[10] = (IPTR) tmpBase->lib_Node.ln_Name;
            abouttxt[11] = (IPTR) versToStr(tmpBase->lib_IdString);
        }
    }

    if (!abouttxt[10]) abouttxt[10] = (IPTR)"";
    if (!abouttxt[11]) abouttxt[11] = (IPTR)StrDup("");

    es.es_StructSize   = sizeof(es);
    es.es_Flags        = 0;
    es.es_Title        = MSG(MSG_ABOUT_TITLE);
    es.es_GadgetFormat = MSG(MSG_CONTINUE);
 
    abouttxt[0]   = (IPTR) es.es_Title;
    abouttxt[1]   = VERSION;
    abouttxt[2]   = REVISION;
    abouttxt[3]   = (IPTR) DATESTR;
    abouttxt[4]   = (IPTR)DataTypesBase->lib_Node.ln_Name;

    if (classInfo)
        classInfo->aboutFunc(vo->dto, (char **)&abouttxt[12]);
    else
        abouttxt[12] = (IPTR)"";

    EasyRequestArgs(vw->win, &es, NULL, (RAWARG)abouttxt);
  
    if (classInfo)
        classInfo->aboutDispose((char **)&abouttxt[12]);

    FreeVec(fmtTemplate);
    FreeVec((APTR)abouttxt[5]);
    FreeVec((APTR)abouttxt[9]);
    FreeVec((APTR)abouttxt[11]);
    FreeVec(abouttxt);
}
