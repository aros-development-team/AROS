/*
** $PROJECT: amigaguide.datatype
**
** $VER: amigaguideclass.c 50.2 (14.08.26)
**
** $AUTHOR: Stefan Ruppert <stefan@ruppert-it.de>
**
*/

/* ------------------------------- includes ------------------------------- */

#include "classbase.h"
#include <libraries/diskfont.h>

/* ------------------------------ prototypes ------------------------------ */

IPTR om_new(Class *cl, Object *obj, struct opSet *msg);
IPTR om_dispose(Class *cl, Object *obj, Msg msg);
IPTR _om_set(Class *cl, Object *obj, struct opSet *msg);
IPTR _om_update(Class *cl, Object *obj, struct opSet *msg);

IPTR gm_render(Class *cl, Object *obj, struct gpRender *msg);
IPTR gm_layout(Class *cl, Object *obj, struct gpLayout *msg);
IPTR gm_input(Class *cl, Object *obj, struct gpInput *msg);

IPTR dtm_asynclayout(Class *cl, Object *obj, struct gpLayout *msg);
IPTR dtm_trigger(Class *cl, Object *obj, struct dtTrigger *msg);


static void ActivateAGObject(Class *cl, Object *obj, struct GadgetInfo *ginfo,
			     struct AmigaGuideObject *agobj);

/* ------------------------------ constants ------------------------------- */

static const struct NavigatorButton navbuttons[] =
{
   {"Contents", STM_CONTENTS, NBF_DISABLED},
   {"Index",    STM_INDEX, NBF_DISABLED},
   {"Help",     STM_HELP, 0},
   {"Retrace",  STM_RETRACE, NBF_DISABLED},
   {"< Browse", STM_BROWSE_PREV, NBF_DISABLED},
   {"> Browse", STM_BROWSE_NEXT, NBF_DISABLED},
   {NULL, 0, 0}
};

static const struct DTMethod triggermethods[] =
{
   {"Contents", "CONTENTS", STM_CONTENTS},
   {"Index",    "INDEX",    STM_INDEX},
   {"Help",     "HELP",     STM_HELP},
   {"Retrace",  "RETRACE",  STM_RETRACE},
   {"< Browse", "PREVIOUS", STM_BROWSE_PREV},
   {"> Browse", "NEXT",     STM_BROWSE_NEXT},
   {"Next Field", NULL,     STM_NEXT_FIELD},
   {"Prev Field", NULL,     STM_PREV_FIELD},
   {"Activate Field", NULL, STM_ACTIVATE_FIELD},
   {NULL, NULL, 0}
};

static const struct TagItem navmap[] =
{
   {NA_Command, AGNA_Command},
   {TAG_END,0}
};

static const ULONG supported_methods[] =
{
   DTM_COPY,
   DTM_SELECT,
   DTM_CLEARSELECTED,
   DTM_WRITE,
   DTM_PRINT,
   DTM_TRIGGER,
   DTM_GOTO,
   ~0,
};

/* -------------------------- user library init --------------------------- */

/* Create both private BOOPSI subclasses during library initialization on
 * AROS, or library open on the legacy route. Return FALSE if either class
 * is unavailable.
 */
BOOL UserClassBaseOpen(struct ClassBase *cb)
{
   cb->cb_Navigator = MakeNavigatorClass(cb);
   cb->cb_NodeClass = MakeNodeClass(cb);
   if(cb->cb_Navigator != NULL &&
      cb->cb_NodeClass != NULL)
   {
      return TRUE;
   }

   return FALSE;
}

/* Attempt to free the navigator and node classes at library expunge; clear
 * their handles only when the respective FreeClass succeeds. Returns TRUE.
 */
int UserClassBaseClose(struct ClassBase *cb)
{
   if(cb->cb_Navigator != NULL)
      if(FreeNavigatorClass(cb, cb->cb_Navigator))
         cb->cb_Navigator = NULL;
   if(cb->cb_NodeClass != NULL)
      if(FreeNodeClass(cb, cb->cb_NodeClass))
         cb->cb_NodeClass = NULL;
    
    return TRUE;
}

#ifdef __AROS__
#include <aros/symbolsets.h>

ADD2INITLIB(UserClassBaseOpen, -1);
ADD2EXPUNGELIB(UserClassBaseClose, -1);
#endif /* __AROS__ */

/* ------------------------------ functions ------------------------------- */

/* Create the optional navigator gadget once using the current root gadget
 * geometry and the allocated button model.
 */
static
void MakeNavGadget(Class *cl, Object *obj, struct IBox *domain)
{
   CLASSBASE;
   INSTDATA;

   if(data->ag_Gadget != NULL)
      return;

   data->ag_Gadget =
      NewObject(cb->cb_Navigator,NULL,
	        ((CAST_GAD(obj)->Flags & GFLG_RELRIGHT)  == GFLG_RELRIGHT)  ? GA_RelRight  : GA_Left, domain->Left,
	        ((CAST_GAD(obj)->Flags & GFLG_RELBOTTOM) == GFLG_RELBOTTOM) ? GA_RelBottom : GA_Top, domain->Top,
	        GA_RelWidth, CAST_GAD(obj)->Width,
	        GA_Height, 10,
	        NA_Buttons, (IPTR) data->ag_Buttons,
	        NA_Target, (IPTR) obj,
	        ICA_MAP, (IPTR) navmap,
	        ICA_TARGET, (IPTR) obj,
	        TAG_DONE);
}

/****** amigaguide.datatype/OM_NEW *******************************************

    NAME
	OM_NEW

    INPUTS
        struct opSet
        {
    	    ULONG              MethodID;
    	    struct TagItem    *ops_AttrList;
    	    struct GadgetInfo *ops_GInfo;
        };

    FUNCTION
        Creates and initializes an AmigaGuide datatype object. Supports
        DTST_FILE sources. OM_SET attributes may also be specified during
        initialization. The following attributes apply only at creation.

    TAGS
        DTA_NodeName -- (STRPTR) name of the node to load initially. If
            omitted or NULL, the datatype selects "main". If that node
            is absent, it selects the first node when its name can be
            copied. The initial node is loaded during layout.

        DTA_ARexxPortName -- (STRPTR) base name for the ARexx port.

    RESULT
        The new object, or zero if construction fails.

    SEE ALSO
        datatypes.library/NewDTObjectA(), OM_DISPOSE, OM_SET, --arexx--

******************************************************************************/

IPTR om_new(Class *cl, Object *obj, struct opSet *msg)
{
   IPTR rv;
   INSTDATA;

   STRPTR nodename = NULL;
   ULONG sourcetype;
   BPTR handle;

   IPTR val;

   struct TagItem *tstate = msg->ops_AttrList;
   struct TagItem *tag;

   rv = DoSuperMethodA(cl, obj, (Msg)msg);
   if (rv == 0)
	return rv;
    else
    {
	obj = (Object *)rv;
        data = (struct AmigaGuideData *)INST_DATA(cl, obj);
    }

   /* initialize the instance data */
   data->ag_Pool = CreatePool(MEMF_CLEAR | MEMF_ANY, AG_PUDDLE_SIZE, AG_PUDDLE_SIZE);

   /* prepare lists */
   NewList(&data->ag_Files);
   NewList(&data->ag_Visited);

   InitSemaphore(&data->ag_ASyncLayout);

   data->ag_ARexxPortName = "AMIGAGUIDE";

   /* lets use this object for the actual one until one node
      could be loaded. Therefore we don't need to check some
      conditions if a node is loaded or not. */
   data->ag_Actual = obj;
   data->ag_Creator = FindTask(NULL);

   /* process attributes that only belong to this class
      and intialization phase. */
   while((tag = NextTagItem(&tstate)) != NULL)
   {
      switch(tag->ti_Tag)
      {
      case DTA_NodeName:
	 nodename = (STRPTR) tag->ti_Data;
	 break;
      case DTA_ARexxPortName:
         data->ag_ARexxPortName = (STRPTR) tag->ti_Data;
         break;
      }
   }

   /* if the caller didn't ask for a specific node start with "main" */
   /* Both allocations depend on the instance pool. If it could not be
    * created, or the initial node name could not be allocated, OM_NEW must
    * fail before scanning or looking up any node. */
   data->ag_InitialNode = NULL;
   data->ag_File = NULL;
   if(data->ag_Pool != NULL)
      data->ag_InitialNode = CopyAGString(cl, obj,
                                       (nodename != NULL) ? nodename : (STRPTR) "main");

   if(data->ag_InitialNode == NULL)
      rv = 0;
   if(rv != 0)
      data->ag_File = AllocAGFile(cl, obj);
   if(data->ag_File == NULL)
      rv = 0;
   else
   {
      /* set attributes provided by the user */
      _om_set(cl, obj, msg);

      /* now get the source type only DTST_FILE is supported.
         Then start scanning the AmigaGuide file */
      if(GetDTAttrs(obj,
   		    DTA_SourceType, (IPTR) &val,
   		    DTA_Handle, (IPTR) &handle,
   		    TAG_DONE) != 2)
      {
         rv = 0;
      } else
      {
         sourcetype = val;

         switch(sourcetype)
         {
         case DTST_FILE:
   	    data->ag_File->agf_Handle = handle;
            data->ag_File->agf_Lock = DupLockFromFH(handle);
            if(!ScanFile(cl, obj, data->ag_File))
            {
               rv = 0;
               break;
            }

            /* A database isn't required to provide a node called "main".
               If the default initial node isn't part of this file, fall
               back to its first node instead of letting DTM_GOTO try to
               interpret "main" as an external file name. */
            if(nodename == NULL &&
               GetAGNode(cl, obj, data->ag_File, data->ag_InitialNode) == NULL)
            {
               struct Node *first = data->ag_File->agf_Nodes.lh_Head;

               if(first->ln_Succ != NULL)
               {
                  STRPTR initial = CopyString(cl, obj, first->ln_Name);

                  if(initial != NULL)
                  {
                     FreeAGVec(cl, obj, data->ag_InitialNode);
                     data->ag_InitialNode = initial;
                  }
               }
            }

            /* The @ONOPEN command needs the ARexx reply port, which is
             * not created until the worker process has started. */
   	    break;
         default:
            DB(("sourcetype unsupported : %ld\n",sourcetype));
   	    rv = 0;
         }
      }

      /* now create navigation bar */
      if(rv != 0)
      {
         struct IBox domain;

         if(GetDTDomain(cl, obj, &domain))
         {
   	    data->ag_Buttons = AllocAGVec(cl, obj, sizeof(navbuttons));
   	    if(data->ag_Buttons != NULL)
   	    {
   	       memcpy(data->ag_Buttons, navbuttons, sizeof(navbuttons));

               MakeNavGadget(cl, obj, &domain);
   	    }
         }

         /* CreateAGProcess completes its startup handshake before returning.
          * A successful process handle alone is insufficient if its command
          * port could not be allocated. */
         if(CreateAGProcess(cl, obj) == NULL || data->ag_ProcPort == NULL)
            rv = 0;
         else if(data->ag_File->agf_OnOpen != NULL &&
                 SendRexxCommand(cl, obj, data->ag_File->agf_OnOpen, AGRX_RX) != RC_OK)
            rv = 0;
      }
   }

   if (rv == 0)
	CoerceMethod(cl, obj, OM_DISPOSE);

   return rv;
}


/****** amigaguide.datatype/OM_DISPOSE ***************************************

    NAME
	OM_DISPOSE

    INPUTS
        none

    FUNCTION
        Disposes the AmigaGuide datatype object and releases its owned
        resources, including its worker and open files. Disposal waits for
        the worker shutdown handshake and may block while an external
        ARexx receiver has not returned a pending reply.

    RESULT
        The superclass disposal result.

    SEE ALSO
        datatypes.library/DisposeDTObject(), OM_NEW

******************************************************************************/

IPTR om_dispose(Class *cl,Object *obj,Msg msg)
{
   INSTDATA;
   IPTR rv;
   struct AmigaGuideObject *ago;
   struct AmigaGuideFile *agf;

   DeleteAGProcess(cl, obj);

   /* close and unlock files, memory will be free's by DeletePool() */
   while((agf = (struct AmigaGuideFile *) RemHead(&data->ag_Files)) != NULL)
   {
      if(agf->agf_Handle != BNULL)
         if(agf->agf_Flags.CloseHandle)
            Close(agf->agf_Handle);

      if(agf->agf_Lock != BNULL)
         UnLock(agf->agf_Lock);
   }

   while((ago = (struct AmigaGuideObject *) RemHead(&data->ag_Visited)) != NULL)
   {
      FreeAGObject(cl, obj, ago);
   }

   /* cleanup navigator gadget */
   if(data->ag_Gadget != NULL)
      DisposeObject(data->ag_Gadget);

   /* cleanup our data here */
   if(data->ag_Pool != NULL)
      DeletePool(data->ag_Pool);

   rv = DoSuperMethodA(cl,obj,msg);

   return rv;
}

/****** amigaguide.datatype/OM_GET *******************************************

    NAME
	OM_GET

    INPUTS
        struct opGet
        {
    	    ULONG  MethodID;
    	    Tag    opg_AttrID;
    	    IPTR  *opg_Storage;
        };

    FUNCTION
        Returns the attributes listed below directly. Requests for other
        attributes are delegated to the superclass. DTA_Methods is obtained
        from the active child datatype when one is displayed.

    TAGS
        DTA_Title -- (STRPTR) document name from @DATABASE or @AMIGAGUIDE,
            or NULL if unset. The string is owned by the datatype.

        DTA_NominalHoriz -- (ULONG) nominal document width in pixels,
            calculated from @WIDTH and the font width. Zero if font
            dimensions cannot be obtained.

        DTA_NominalVert -- (ULONG) nominal document height in pixels,
            calculated from @HEIGHT and the font height. Zero if font
            dimensions cannot be obtained.

        DTA_Methods -- (ULONG *) supported method IDs, terminated by ~0.
            When a child datatype is active, its method list is returned.

        DTA_ARexxPortName -- (STRPTR) name of this object's ARexx port,
            held in object-owned storage. It is empty if the ARexx port
            could not be created. The pointer is valid while the object lives.

        DTA_TriggerMethods -- (const struct DTMethod *) available datatype
            trigger descriptors, terminated by a NULL dtm_Label. Individual
            entries can have a NULL dtm_Command.

        AGNA_Contents -- (STRPTR) contents node name, or "main" if unset.

        AGNA_Help -- (STRPTR) help node name, or
            "sys/amigaguide.guide" if unset.

        AGNA_Index -- (STRPTR) index node name, or NULL if unset.

    RESULT
        1 for an attribute handled successfully by this class, or 0
        if the active child cannot supply DTA_Methods. Other attributes
        return the superclass result.

    SEE ALSO
        datatypes.library/GetDTAttrsA(), OM_SET

******************************************************************************/

IPTR om_get(Class *cl,Object *obj,struct opGet *msg)
{
   IPTR rv;
   INSTDATA;

   rv = 1;
   switch(msg->opg_AttrID)
   {
   case DTA_Title:
      *msg->opg_Storage = (IPTR) data->ag_File->agf_Name;
      break;
   case DTA_NominalHoriz:
      {
         WORD x=0,y=0;
         GetFontDimension(cl, obj, data->ag_File->agf_Font, &x, &y);
         *msg->opg_Storage = data->ag_File->agf_Width*x;
      }
      break;
   case DTA_NominalVert:
      {
         WORD x=0,y=0;
         GetFontDimension(cl, obj, data->ag_File->agf_Font, &x, &y);
         *msg->opg_Storage = data->ag_File->agf_Height*y;
      }
      break;
   case DTA_ARexxPortName:
      *msg->opg_Storage = (IPTR) data->ag_RexxName;
      break;
   case DTA_TriggerMethods:
      *msg->opg_Storage = (IPTR) triggermethods;
      break;

   case AGNA_Contents:
      if(data->ag_File->agf_TOC != NULL)
	 *msg->opg_Storage = (IPTR) data->ag_File->agf_TOC;
      else
	 *msg->opg_Storage = (IPTR) "main";
      break;
   case AGNA_Help:
      if(data->ag_File->agf_Help != NULL)
	 *msg->opg_Storage = (IPTR) data->ag_File->agf_Help;
      else
	 *msg->opg_Storage = (IPTR) "sys/amigaguide.guide";
      break;
   case AGNA_Index:
      *msg->opg_Storage = (IPTR) data->ag_File->agf_Index;
      break;
   case DTA_Methods:
      if(data->ag_Actual == obj)
         *msg->opg_Storage = (IPTR) supported_methods;
      else
         /* get methods from sub object. */
         if(DoMethodA(data->ag_Actual, (Msg) msg) == 0)
            rv = 0;
      break;
   default:
      rv = DoSuperMethodA(cl,obj,(Msg) msg);
   }

   return rv;
}

/* Apply AGNA_Command from an OM_UPDATE tag list by forwarding it to
 * DoTrigger; returns zero, leaving ordinary attributes to the separate setter
 * and superclass.
 */
IPTR _om_update(Class *cl, Object *obj, struct opSet *msg)
{
   IPTR rv = 0;

   struct TagItem *tstate = msg->ops_AttrList;
   struct TagItem *tag;

   /* process attributes that only belong to this class */
   while((tag = NextTagItem(&tstate)) != NULL)
   {
      switch(tag->ti_Tag)
      {
      case AGNA_Command:
	 DoTrigger(cl, obj, msg->ops_GInfo, tag->ti_Data, NULL);
	 break;
      }
   }

   return rv;
}

/****** amigaguide.datatype/OM_SET *******************************************

    NAME
	OM_SET

    INPUTS
        struct opSet
        {
    	    ULONG              MethodID;
    	    struct TagItem    *ops_AttrList;
    	    struct GadgetInfo *ops_GInfo;
        };

    FUNCTION
        Applies the AmigaGuide-specific attributes listed below. Forwards
        attributes to the active child datatype, when present, and to
        the superclass.

    TAGS
        AGA_Secure, AGDTA_Secure -- (BOOL) if TRUE no program or ARexx script
            will be launched by the amigaguide datatype. Defaults to FALSE.

    RESULT
        The accumulated result of local handling, any active child method,
        and the superclass. On AROS, a nonzero result requests a redraw of
        a direct instance if a RastPort can be obtained.

    SEE ALSO
        datatypes.library/SetDTAttrsA(), OM_GET

******************************************************************************/


IPTR _om_set(Class *cl,Object *obj,struct opSet *msg)
{
   INSTDATA;
   IPTR rv = 0;

   struct TagItem *tstate = msg->ops_AttrList;
   struct TagItem *tag;

   /* process attributes that only belong to this class */
   while((tag = NextTagItem(&tstate)) != NULL)
   {
      switch(tag->ti_Tag)
      {
      case AGDTA_Secure:
      case AGA_Secure:
         data->ag_Flags.Secure = tag->ti_Data ? TRUE : FALSE;
         break;
      case AGDTA_HelpGroup:
         /* TODO: help group set attr? */
         break;
      case DTA_Sync:
	 /* now redraw the object */
	 rv = 1;
	 break;
      case ICA_TARGET:
         data->ag_ICTarget = (Object *) tag->ti_Data;
         break;
      case ICA_MAP:
         data->ag_ICMap = (struct TagItem *) tag->ti_Data;
         break;
      }

      DA(msg->MethodID == OM_SET, ("OM_SET: %lx=0x%lx\n", tag->ti_Tag, tag->ti_Data));
      DA(msg->MethodID == OM_UPDATE, ("OM_UPDATE: %lx=0x%lx\n", tag->ti_Tag, tag->ti_Data));
   }

   if(data->ag_Flags.Redraw)
      rv++;

   if(data->ag_Actual != obj)
   {
      rv += DoMethodA(data->ag_Actual, (Msg) msg);
   }
   return rv;
}


/* Record the window, lay out the navigator and active child, update the child
 * domain, and request asynchronous layout outside the worker task. Returns
 * the accumulated superclass/child layout result, not the result of the
 * queued worker request.
 */
IPTR gm_layout(Class *cl, Object *obj, struct gpLayout *msg)
{
   INSTDATA;
   IPTR rc;

   /* remember window pointer to be used by ARexx commands */
   if(data->ag_Window == NULL)
      data->ag_Window = msg->gpl_GInfo->gi_Window;

   rc = DoSuperMethodA(cl,obj,(Msg) msg);

   DB(("inital layout %ld\n", msg->gpl_Initial));

   if(data->ag_Gadget == NULL)
   {
      struct IBox domain;
      if(GetDTDomain(cl, obj, &domain))
         MakeNavGadget(cl, obj, &domain);
   }

   if(data->ag_Gadget != NULL)
      DoMethodA(CAST_OBJ(data->ag_Gadget),(Msg) msg);

   if(GetDTDomain(cl, obj, &data->ag_SubObjDomain))
   {
      if(data->ag_Gadget != NULL)
	 data->ag_NavHeight = CAST_GAD(data->ag_Gadget)->Height + AG_NAV_DISTANCE;

      data->ag_SubObjDomain.Top    += data->ag_NavHeight;
      data->ag_SubObjDomain.Height -= data->ag_NavHeight;
   }

   if(data->ag_Actual != obj)
   {
      rc += DoMethodA(data->ag_Actual, (Msg) msg);
      /* adjust initial layout domain attributes */
      if(msg->gpl_Initial)
      {
         SetAttrs(data->ag_Actual,
                  GA_Top, CAST_GAD(obj)->TopEdge + data->ag_NavHeight,
                  GA_RelHeight, CAST_GAD(obj)->Height - data->ag_NavHeight,
                  TAG_DONE);
      }
   }

   if(!data->ag_Flags.InAsyncLayout)
   {
      /* if we aren't in our external process send layout msg. */
      if(data->ag_Process != (struct Process *) FindTask(NULL))
      {
         struct DTSpecialInfo *si= CAST_GAD(obj)->SpecialInfo;

         ObtainSemaphore(&data->ag_ASyncLayout);
         if(si->si_Flags & DTSIF_LAYOUT)
         {
            si->si_Flags |= DTSIF_NEWSIZE;
            /* terminate layout process */
            Signal(&data->ag_Process->pr_Task, SIGBREAKF_CTRL_C);
         } else
         {
            if(SendAGLayout(cl, obj, msg))
               si->si_Flags |= DTSIF_LAYOUT;
         }
         ReleaseSemaphore(&data->ag_ASyncLayout);
      } else
      {
         struct gpLayout layout = *msg;

         layout.MethodID = DTM_ASYNCLAYOUT;
         DoMethodA(obj, (Msg) &layout);

         if(data->ag_Flags.GotoLine)
         {
            /* ag_ActualObject stays NULL if the goto failed, ie. if no
               node of the database could be activated at all. */
            if(data->ag_ActualObject != NULL)
            {
               /* set possible new vertical top position (goto line). */
               SetAttrs(obj, DTA_TopVert, data->ag_ActualObject->ago_TopVert, TAG_DONE);
               /* and also tell others... */
               NotifyAttrs(obj, msg->gpl_GInfo, 0,
      	                   GA_ID,       CAST_GAD(obj)->GadgetID,
                           DTA_TopVert, data->ag_ActualObject->ago_TopVert,
                           TAG_DONE);
            }
            data->ag_Flags.GotoLine = FALSE;
         }
      }
   }

   return rc;
}

/* Draw the navigator and active child when the datatype layout lock is
 * available. Return 0 and retain a redraw request if busy or locked;
 * otherwise return 1, irrespective of the child rendering result.
 */
IPTR gm_render(Class *cl, Object *obj, struct gpRender *msg)
{
   INSTDATA;
   struct DTSpecialInfo *si= CAST_GAD(obj)->SpecialInfo;
   IPTR rv = 0;

   /* do not render in busy state */
   if(si->si_Flags & DTSIF_LAYOUT)
   {
      DB(("gm_render(): in layout\n"));
      data->ag_Flags.Redraw = TRUE;
   }
   else if(!AttemptSemaphoreShared(&si->si_Lock))
   {
      DB(("gm_render(): lock failed\n"));
      data->ag_Flags.Redraw = TRUE;
   }
   else
   {
      if (data->ag_Flags.ClearArea)
      {
         DB(("do EraseRect in amigaguide %lx\n", (long) data));
         data->ag_Flags.ClearArea = FALSE;
         struct IBox *domain = &data->ag_SubObjDomain;
         EraseRect(((struct gpRender*)msg)->gpr_RPort,
                 domain->Left, domain->Top,
                 domain->Left+domain->Width-1,
                 domain->Top+domain->Height-1);
      }
      /* first draw navigator gadget */
      Object *nav = CAST_OBJ(data->ag_Gadget);
      if(nav != NULL)
      {
	 ULONG drawmode = msg->gpr_Redraw;
	 ULONG draw = data->ag_Flags.Redraw || drawmode == GREDRAW_REDRAW;

	 if(drawmode == GREDRAW_UPDATE)
	    if(DoMethod(nav, NVM_CHANGED))
	       draw = TRUE;

	 if(draw)
	 {
	    struct IBox *domain = &data->ag_SubObjDomain;
	    struct RastPort *rp = msg->gpr_RPort;
	    struct GadgetInfo *ginfo = msg->gpr_GInfo;
	    WORD y = domain->Top - AG_NAV_DISTANCE;
            struct gpRender render;

            render.MethodID  = GM_RENDER;
            render.gpr_GInfo = ginfo;
            render.gpr_RPort = rp;
            render.gpr_Redraw= drawmode;

	    DoMethodA(CAST_OBJ(nav), (Msg) &render);

	    SetAPen(rp, ginfo->gi_DrInfo->dri_Pens[SHINEPEN]);
	    Move(rp, domain->Left                    , y);
	    Draw(rp, domain->Left + domain->Width - 1, y);
	    SetAPen(rp, ginfo->gi_DrInfo->dri_Pens[SHADOWPEN]);
	    Move(rp, domain->Left                    , ++y);
	    Draw(rp, domain->Left + domain->Width - 1, y);
	 }
      }

      /* now lets draw the actual displayed object */
      if(data->ag_Actual != obj)
      {
	 rv = DoMethodA(data->ag_Actual, (Msg) msg);
      }

      rv = 1;

      data->ag_Flags.Redraw = FALSE;
      ReleaseSemaphore(&si->si_Lock);
   }

   return rv;
}

/****** amigaguide.datatype/GM_HANDLEINPUT ***********************************

    NAME
	GM_HANDLEINPUT

    INPUTS
        struct gpInput
        {
        	ULONG              MethodID;
        	struct GadgetInfo *gpi_GInfo;
        	struct InputEvent *gpi_IEvent;
        	LONG              *gpi_Termination;
        	struct
        	{
        		WORD X;
        		WORD Y;
        	}                  gpi_Mouse;
        	struct TabletData *gpi_TabletData;
        };

    FUNCTION
        Handles pointer input for the navigation gadget or the displayed
        node or datatype object. Adjusts the mouse position before forwarding
        an event below the navigation gadget.

        Requires a non-NULL gpi_IEvent. Returns GMR_NOREUSE while layout
        is active or its semaphore is unavailable. Otherwise returns
        GMR_MEACTIVE or the result of the active gadget or child object.

    SEE ALSO

******************************************************************************/

IPTR gm_input(Class *cl, Object *obj, struct gpInput *msg)
{
   INSTDATA;
   struct DTSpecialInfo *si= CAST_GAD(obj)->SpecialInfo;
   IPTR rv = GMR_MEACTIVE;

   /* do not handle input in busy state */
   if(si->si_Flags & DTSIF_LAYOUT)
   {
      rv = GMR_NOREUSE;
   } else if(!AttemptSemaphoreShared(&si->si_Lock))
   {
      rv = GMR_NOREUSE;
   } else
   {
      struct InputEvent *ie = msg->gpi_IEvent;
      struct Gadget *nav = (struct Gadget *) data->ag_Gadget;

      switch(ie->ie_Class)
      {
      case IECLASS_RAWMOUSE:
	 if(nav != NULL && ((msg->gpi_Mouse.Y < nav->Height &&
			     !data->ag_Flags.InDocInput) ||
			    data->ag_Flags.InNavInput))
	 {
	    /* check if gadget is even active. This is needed to deactivate the gadget, if
	     * the user makes a great step with the mouse, so that msg->gpi_Mouse.Y > nav->Height !
	     */
	    rv = DoMethodA(CAST_OBJ(nav),(Msg) msg);

	    data->ag_Flags.InNavInput = (rv == GMR_MEACTIVE) ? TRUE : FALSE;
	 } else if(data->ag_Actual != obj)
	 {
            /* adjust mouse y coordinate so the sub-object doesn't need to
             * know about the navigation bar height.
             */
            msg->gpi_Mouse.Y -= (nav->Height + AG_NAV_DISTANCE);

	    rv = DoMethodA(data->ag_Actual, (Msg) msg);

	    data->ag_Flags.InDocInput = (rv == GMR_MEACTIVE) ? TRUE : FALSE;
	 }
	 break;
      }
      ReleaseSemaphore(&si->si_Lock);
   }

   return rv;
}

/* Forget the window pointer used by worker-side DoDTMethod calls and forward
 * the removal method to the superclass; this does not dispose the navigator.
 * Return the superclass method result.
 */
IPTR dtm_removedtobject(Class *cl, Object *obj, Msg msg)
{
   INSTDATA;

   /* clear window pointer which is used in the external process
      using DoDTMethod() to get a valid GInfo structure. */
   data->ag_Window = NULL;

#if 0
   CLASSBASE;
   if(data->ag_Gadget != NULL)
   {
      DisposeObject(data->ag_Gadget);
      data->ag_Gadget = NULL;
   }
#endif

   return DoSuperMethodA(cl, obj, msg);
}

/* Synchronize layout/scroll attributes and notifications from the current
 * child datatype. Uses the datatype layout semaphore and existing object
 * state. Return the retrieved vertical total, or zero when the attribute
 * query does not succeed.
 */
IPTR dtm_asynclayout(Class *cl, Object *obj, struct gpLayout *msg)
{
   INSTDATA;
   struct DTSpecialInfo *si = (struct DTSpecialInfo *) CAST_GAD(obj)->SpecialInfo;
   struct DTSpecialInfo *sosi = (struct DTSpecialInfo *) CAST_GAD(data->ag_Actual)->SpecialInfo;
   struct IBox domain;
   LONG topv,totv = 0,unitv;
   LONG toph,toth,unith;
   STRPTR title = "amigaguide.datatype";

   IPTR val1, val2, val3, val4, val5, val6; // storage variables for Get...

   GetDTDomain(cl, obj, &domain);

   ObtainSemaphore(&si->si_Lock);

   /* indicate sub object that we are in layout */
   sosi->si_Flags |= DTSIF_LAYOUT;

   /* try to load initial node */
   if(data->ag_Actual == obj)
   {
      data->ag_Flags.InAsyncLayout = TRUE;
      GotoObject(cl, obj, msg->gpl_GInfo, data->ag_InitialNode, 0);
      data->ag_Flags.InAsyncLayout = FALSE;
   }

   /* layout the actual sub object. */
   if(data->ag_Actual != obj)
   {
      BOOL initial = msg->gpl_Initial;
      ULONG mid = msg->MethodID;

      /* if ag_Flags.InitialLayout is set to TRUE, the sub-object
       * needs an initial layout! */
      if(data->ag_Flags.InitialLayout)
      {
 	  msg->gpl_Initial = TRUE;
	 data->ag_Flags.InitialLayout = FALSE;
      }

      /* we are in asynclayout, so make really sure, overwriting proclayout id! */
      msg->MethodID = DTM_ASYNCLAYOUT;
      DoMethodA(data->ag_Actual, (Msg) msg);
      msg->MethodID = mid;

      if(!initial)
	 msg->gpl_Initial = FALSE;
   }

   if(GetDTAttrs(data->ag_Actual,
		 DTA_TopVert,    (IPTR) &val1,
		 DTA_TotalVert,  (IPTR) &val2,
		 DTA_TopHoriz,   (IPTR) &val3,
		 DTA_TotalHoriz, (IPTR) &val4,
		 DTA_VertUnit,   (IPTR) &val5,
		 DTA_HorizUnit,  (IPTR) &val6,
		 TAG_DONE) == 6)
   {
      topv = val1;
      totv = val2;
      toph = val3;
      toth = val4;
      unitv = val5;
      unith = val6;

      unitv = (unitv == 0) ? 1 : unitv;
      unith = (unith == 0) ? 1 : unith;

      if(GetDTAttrs(data->ag_Actual, DTA_Title, (IPTR) &title, TAG_DONE) == 0)
         if(GetDTAttrs(data->ag_Actual, DTA_Name, (IPTR) &title, TAG_DONE) == 0)
            title = "unknown";
      /* these values must be set explicitly
       * possible error in datatypesclass ?
       */
      si->si_VisVert  = (domain.Height - data->ag_NavHeight) / unitv;
      si->si_VisHoriz = domain.Width  / unith;

      DB(("topvert %ld, visvert %ld, totvert %ld\n",
          topv, si->si_VisVert, totv));
      if(msg->gpl_Initial)
      {
	 /* fix for a different version of the datatypesclass, normally
	  * this should be done by the datatypesclass itself */
	 si->si_TopVert  = -1;
	 si->si_TopHoriz = -1;
      } else
      {
#if 1
	 /* TODO: if wrapping is on this value maybe wrong after an layout */
	 /* remember last vertical top value */
	 si->si_TopVert = topv;
         si->si_TopHoriz = toph;
#endif
      }

#if 1
      si->si_TotVert  = totv;
      si->si_TotHoriz = toth;
#endif
   }

   /* layout done... */
   sosi->si_Flags &= ~DTSIF_LAYOUT;

   ReleaseSemaphore(&si->si_Lock);

   DB(("before async notify...\n"));

   /* Notify after we are done with status set to not doing layout and
      after having released the exclusive lock. */
   NotifyAttrs(obj, msg->gpl_GInfo, 0,
               GA_ID,          CAST_GAD(obj)->GadgetID,

               DTA_TopVert,    topv,
               DTA_TotalVert,  totv,
               DTA_VertUnit,   unitv,
               DTA_VisibleVert,si->si_VisVert,

               DTA_TopHoriz,   toph,
               DTA_TotalHoriz, toth,
               DTA_HorizUnit,  unith,
               DTA_VisibleHoriz,si->si_VisHoriz,

               DTA_Title,      title,

               DTA_Busy,       FALSE,
               DTA_Sync,       TRUE,
               TAG_DONE);

   return totv;
}

/****** amigaguide.datatype/DTM_TRIGGER **************************************

    NAME
	DTM_TRIGGER

    INPUTS
        struct dtTrigger
        {
        	ULONG                MethodID;
        	struct GadgetInfo   *dtt_GInfo;
        	ULONG                dtt_Function;
        	APTR                 dtt_Data;
        };

    FUNCTION
        Dispatches the function selected by dtt_Function. Use
        (dtt_Function & STMF_METHOD_MASK) to obtain the STM_* method ID.

        STM_RETRACE -- Returns to the previously viewed node.
        STM_HELP -- Opens the help node.
        STM_INDEX -- Opens the index node.
        STM_CONTENTS -- Opens the contents or main node.
        STM_BROWSE_PREV -- Opens the previous logical node, with a fallback
            to the previous physical node when no logical target is set.
        STM_BROWSE_NEXT -- Opens the next logical node, with a fallback
            to the next physical node when no logical target is set.

        STM_COMMAND -- Processes a null-terminated command string in
            dtt_Data when (dtt_Function & STMF_DATA_MASK) == STMD_STRPTR.
            The string must be writable because parsing temporarily
            modifies a delimiter. It must remain valid until the worker
            has consumed a queued command; queuing does not copy it.
            Use complete command names:
            link <nodename> -- Opens the named node.
            system <command> -- Runs the specified system command.
            rxs <arexx-string> -- Executes the specified ARexx command string.
            rx <arexx-script> -- Runs the specified ARexx script.

        STM_PREV_FIELD, STM_NEXT_FIELD, STM_ACTIVATE_FIELD -- Forwarded to
            the active child datatype when present. Their behavior depends
            on that datatype.

    RESULT
        For a queued request, supply valid dtt_GInfo and keep its referenced
        objects valid until the worker consumes the request.

        Outside the Guide worker, returns 0 regardless of whether
        queuing succeeds. In the worker, returns the navigation or
        forwarded method result where applicable, otherwise 0.

    SEE ALSO
        DTM_GOTO

******************************************************************************/


IPTR dtm_trigger(Class *cl, Object *obj, struct dtTrigger *msg)
{
   INSTDATA;
   IPTR rv = 0;

   /* make sure any trigger command is only executed in our external
    * process context!
    */
   if(data->ag_Process != (struct Process *) FindTask(NULL))
   {
      SendAGTrigger(cl, obj, msg);
      return 0;
   }

   DB(("do trigger command (proc=\"%s\") function=%lx\n",
       FindTask(NULL)->tc_Node.ln_Name, msg->dtt_Function));

   switch(msg->dtt_Function & STMF_METHOD_MASK)
   {
   case STM_RETRACE:
      if(data->ag_ActualObject != NULL &&
         data->ag_ActualObject->ago_Node.ln_Succ->ln_Succ != NULL)
      {
	 struct AmigaGuideObject *old = (struct AmigaGuideObject *) RemHead(&data->ag_Visited);
	 DB(("old is %lx (%s)\n", old, old->ago_Node.ln_Name));
         data->ag_Flags.GotoLine = TRUE;
	 ActivateAGObject(cl, obj, msg->dtt_GInfo,
			  (struct AmigaGuideObject *) data->ag_Visited.lh_Head);
	 FreeAGObject(cl, obj, old);
      }
      break;
   case STM_COMMAND:
      {
         ULONG cmdtype = CMDTYPE_UNKNOWN;
         STRPTR dest = "";
         STRPTR destend = NULL;
         LONG line = 0;
         UBYTE chr = '"';

         DB(("got trigger command\n"));
         switch(msg->dtt_Function & STMF_DATA_MASK)
         {
         case STMD_STRPTR: {
            STRPTR type, typeend;
            STRPTR ptr = (STRPTR) msg->dtt_Data;

            DB(("string is %s\n", ptr));
            type = ptr;
            while(*ptr != '\0' && *ptr != ' ' && *ptr != '\t')
               ++ptr;
            typeend = ptr;
            ptr = eatws(ptr);
            if(*ptr != '"')
            {
               dest = ptr;
               while(*ptr != '\0' && *ptr != ' ' && *ptr != '\t')
                  ++ptr;
               destend = ptr;
               chr = *destend;
               ptr = eatws(ptr);
               /* get line number to goto. */
               if(*ptr != '\0')
                  StrToLong(ptr, &line);
               *destend = '\0';
            } else
            {
               dest = ++ptr;
               while(*ptr != '\0' && *ptr != '"')
                  ptr++;
               destend = ptr;
               chr = *destend;
               if(*ptr == '"')
               {
                  ptr = eatws(ptr+1);
                  /* get line number to goto. */
                  if(*ptr != '\0')
                     StrToLong(ptr, &line);
               }
               *destend = '\0';
            }

            if(!Strnicmp(type, "link", typeend-type))
               cmdtype = CMDTYPE_LINK;
            else if(!Strnicmp(type, "system", typeend-type))
               cmdtype = CMDTYPE_SYSTEM;
            else if(!Strnicmp(type, "rxs", typeend-type) && (typeend-type) == 3)
               cmdtype = CMDTYPE_RXS;
            else if(!Strnicmp(type, "rx", typeend-type))
               cmdtype = CMDTYPE_RX;
            } break;
         }

         DB(("cmdtype %ld (dest=\"%s\") %ld\n", cmdtype, dest, line));
         if(*dest != '\0')
            switch(cmdtype)
            {
            case CMDTYPE_LINK:
               rv = GotoObject(cl, obj, msg->dtt_GInfo, dest, line);
               break;
            case CMDTYPE_SYSTEM:
               SystemCommand(cl, obj, dest);
               break;
            case CMDTYPE_RXS:
               SendRexxCommand(cl, obj, dest, AGRX_RXS);
               break;
            case CMDTYPE_RX:
               SendRexxCommand(cl, obj, dest, AGRX_RX);
               break;
            default:
               DB(("unknown command\n"));
            }
         if(destend != NULL)
            *destend = chr;
      }
      break;
   case STM_HELP:
      rv = GotoObjectTag(cl, obj, msg->dtt_GInfo, AGNA_Help);
      break;
   case STM_CONTENTS:
      rv = GotoObjectTag(cl, obj, msg->dtt_GInfo, AGNA_Contents);
      break;
   case STM_INDEX:
      rv = GotoObjectTag(cl, obj, msg->dtt_GInfo, AGNA_Index);
      break;
   case STM_BROWSE_PREV:
      rv = GotoObjectTag(cl, obj, msg->dtt_GInfo, AGNA_Previous);
      /* no object found try previous node in linked list */
      if(rv == 0)
      {
	 if(data->ag_ActualObject != NULL && data->ag_ActualObject->ago_AGNode != NULL &&
	    data->ag_ActualObject->ago_AGNode->agn_Node.ln_Pred->ln_Pred != NULL)
	    rv = GotoObject(cl, obj, msg->dtt_GInfo, data->ag_ActualObject->ago_AGNode->agn_Node.ln_Pred->ln_Name, 0);
      }
      break;
   case STM_BROWSE_NEXT:
      rv = GotoObjectTag(cl, obj, msg->dtt_GInfo, AGNA_Next);
      /* no object found try next node in linked list */
      if(rv == 0)
      {
	 if(data->ag_ActualObject != NULL && data->ag_ActualObject->ago_AGNode != NULL &&
	    data->ag_ActualObject->ago_AGNode->agn_Node.ln_Succ->ln_Succ != NULL)
	    rv = GotoObject(cl, obj, msg->dtt_GInfo, data->ag_ActualObject->ago_AGNode->agn_Node.ln_Succ->ln_Name, 0);
      }
      break;
   default:
      rv = DoMethodA(data->ag_Actual, (Msg) msg);
   }

   return rv;
}

/* Update navigator command availability from the active object's node and
 * Guide metadata. The navigator is optional: no gadget means no status
 * method or redraw notification. Called after ag_ActualObject is installed.
 */
static
void UpdateNavigator(Class *cl, Object *obj, struct GadgetInfo *ginfo)
{
   INSTDATA;
   struct AmigaGuideObject *agobj = data->ag_ActualObject;

   struct npChangeStatus chg;
   struct NavigatorStatus cmds[6];
   STRPTR toc = NULL;
   STRPTR index = NULL;
   STRPTR prev = NULL;
   STRPTR next = NULL;
   STRPTR help = NULL;

   /* Navigator creation is optional. A failed gadget allocation must not
    * prevent a successfully loaded document from becoming active. */
   if(data->ag_Gadget == NULL || agobj == NULL)
      return;

   GetDTAttrs(data->ag_Actual,
	      AGNA_Contents, (IPTR) &toc,
	      AGNA_Index,    (IPTR) &index,
	      AGNA_Previous, (IPTR) &prev,
	      AGNA_Next,     (IPTR) &next,
	      AGNA_Help,     (IPTR) &help,
	      TAG_DONE);

   if(help == NULL)
   {
      BOOL nodetype;
      BPTR lock = GetFileLock(cl, obj, "sys/amigaguide.guide", &nodetype);
      if(lock != BNULL)
      {
         UnLock(lock);
         help = "sys/amigaguide.guide/MAIN";
         SetAttrs(data->ag_Actual,
                  AGNA_Help, (IPTR) help,
                  TAG_DONE);
      }
   }
   cmds[0].ns_Command = STM_CONTENTS;
   cmds[0].ns_Status  = (toc == NULL && !Stricmp(agobj->ago_Node.ln_Name, "main")) ? NVS_DISABLE : NVS_ENABLE;
   cmds[1].ns_Command = STM_INDEX;
   cmds[1].ns_Status  = (index == NULL || !Stricmp(agobj->ago_Node.ln_Name, index)) ? NVS_DISABLE : NVS_ENABLE;
   cmds[2].ns_Command = STM_RETRACE;
   cmds[2].ns_Status  = (agobj->ago_Node.ln_Succ->ln_Succ == NULL) ? NVS_DISABLE : NVS_ENABLE;
   cmds[3].ns_Command = STM_BROWSE_PREV;
   cmds[3].ns_Status  = (prev == NULL && (agobj->ago_AGNode == NULL || agobj->ago_AGNode->agn_Node.ln_Pred->ln_Pred == NULL)) ? NVS_DISABLE : NVS_ENABLE;
   cmds[4].ns_Command = STM_BROWSE_NEXT;
   cmds[4].ns_Status  = (next == NULL && (agobj->ago_AGNode == NULL || agobj->ago_AGNode->agn_Node.ln_Succ->ln_Succ == NULL)) ? NVS_DISABLE : NVS_ENABLE;
   cmds[5].ns_Command = STM_HELP;
   cmds[5].ns_Status  = (help == NULL) ? NVS_DISABLE : NVS_ENABLE;

   chg.MethodID = NVM_CHANGESTATUS;
   chg.np_GInfo = ginfo;
   chg.np_NumCommands = 6;
   chg.np_Commands = cmds;

   if(DoMethodA(CAST_OBJ(data->ag_Gadget), (Msg) &chg))
   {
      NotifyAttrs(obj, ginfo, 0,
		  GA_ID,    CAST_GAD(obj)->GadgetID,
		  DTA_Sync, TRUE,
		  TAG_DONE);
   }
}

/* Install the selected object as current, switch the active file context
 * for Guide nodes, update navigation state when a gadget exists, mark the
 * document area for clearing, and invoke GM_LAYOUT.
 */
static
void ActivateAGObject(Class *cl, Object *obj, struct GadgetInfo *ginfo,
		      struct AmigaGuideObject *agobj)
{
   INSTDATA;
   struct gpLayout layout;
   struct IBox *domain;

   data->ag_Actual = agobj->ago_Object;
   data->ag_ActualObject = agobj;

   /* if the current object is an amigaguide node set the appropriate
      file structure into the global data section to find nodes within
      this AmigaGuide file again. */
   if(agobj->ago_AGNode != NULL)
      data->ag_File = agobj->ago_AGNode->agn_File;

   /* adjust state of navigation bar */
   UpdateNavigator(cl, obj, ginfo);

   /* clear object domain */
   data->ag_Flags.ClearArea = TRUE;

   /* now lets layout our and its sub object. */
   layout.MethodID    = GM_LAYOUT;
   layout.gpl_GInfo   = ginfo;
   layout.gpl_Initial = FALSE;
   DoMethodA(obj, (Msg) &layout);
}


/****** amigaguide.datatype/DTM_GOTO *****************************************

    NAME
	DTM_GOTO -- goto the given node/object.

    INPUTS
        struct dtGoto
        {
        	ULONG                MethodID;
        	struct GadgetInfo   *dtg_GInfo;
        	STRPTR               dtg_NodeName;
        	struct TagItem      *dtg_AttrList;
        };

    FUNCTION
        Displays the node or datatype object named by dtg_NodeName. The name
        can also identify a file, optionally followed by a node name:
        index.guide/B selects node B in index.guide. The optional
        dtg_AttrList is passed to a newly created AmigaGuide node object.
        For other datatypes or a reused node, only DTA_TopVert is used.

    TAGS
        DTA_TopVert -- vertical (line) position to go to.

    RESULT
        1 -- The requested node or object was loaded, or the method
            returned without navigating because the caller is not a process.
        -1 -- The node name is missing or loading failed. A missing
             object is not reported as zero.

    SEE ALSO
        DTM_TRIGGER

******************************************************************************/


IPTR dtm_goto(Class *cl, Object *obj, struct dtGoto *msg)
{
   CLASSBASE;
   INSTDATA;
   IPTR rv = 0;
   struct DataType *dt;
   struct AmigaGuideNode *agnode;
   struct AmigaGuideObject *agobj = NULL;
   Object *dtobj = NULL;
   LONG err = 0;

   UBYTE fontname[MAXFONTNAME];
   struct TextAttr ta;
   struct TextAttr *textattr = NULL;
   BOOL aginternal = TRUE;

   if(msg->dtg_NodeName == NULL || *msg->dtg_NodeName == '\0')
   {
      NotifyAttrs(obj, msg->dtg_GInfo, 0,
		  GA_ID, CAST_GAD(obj)->GadgetID,
		  DTA_Busy, FALSE,
		  DTA_ErrorString, "goto empty node name",
		  DTA_ErrorNumber, ERROR_REQUIRED_ARG_MISSING,
		  DTA_ErrorLevel, 1,
		  TAG_DONE);
      return -1;
   }

   if(data->ag_File->agf_Font != NULL)
   {
      ta.ta_Name = fontname;
      DB(("parse font %s\n", data->ag_File->agf_Font));
      if(ParseFontLine(cl, obj, data->ag_File->agf_Font, &ta, sizeof(fontname)))
         textattr = &ta;
   }

   DB(("try loading object \"%s\"\n", msg->dtg_NodeName));

   /* currently protected input.device task */
   if(FindTask(NULL)->tc_Node.ln_Type != NT_PROCESS)
   {
      DB(("goto object \"%s\" within input task\n", msg->dtg_NodeName));
      return 1;
   }

   /* TODO: check this work around...
    * don't notify loading title if its the main and initial node. There
    * are some asynchron notification problems. Sometimes this notification
    * is send to MultiView after the complete async layout method has
    * completed including all notifications (DTA_Busy == FALSE). Which is
    * then overwritten by this notification...
    */
   if(!data->ag_Flags.InAsyncLayout)
   {
      mysprintf(cb, data->ag_Message, sizeof(data->ag_Message),
                "Loading %s ...", msg->dtg_NodeName);

      NotifyAttrs(obj, msg->dtg_GInfo, 0,
   	          GA_ID, CAST_GAD(obj)->GadgetID,
   	          DTA_Busy, TRUE,
   	          DTA_Title, data->ag_Message,
   	          TAG_DONE);
   }
   agnode = GetAGNode(cl, obj, data->ag_File, msg->dtg_NodeName);
   if(agnode == NULL)
   {
      STRPTR file = CopyAGString(cl, obj, msg->dtg_NodeName);
      aginternal = FALSE;
      if(file != NULL)
      {
         BOOL nodetype = FALSE;
         BPTR lock = GetFileLock(cl, obj, file, &nodetype);

         DB(("node \"%s\" not found (lock=%lx)\n", file, lock));

         if(lock != BNULL)
         {
            if((dt = ObtainDataTypeA(DTST_FILE, (APTR) lock, NULL)) != NULL)
            {
               if(nodetype == TRUE && !Strnicmp(dt->dtn_Header->dth_Name, "AmigaGuide", 10))
               {
                  struct AmigaGuideFile *agf = (struct AmigaGuideFile *) data->ag_Files.lh_Head;

                  /* search current list of opened AG files */
                  while(agf->agf_Node.ln_Succ != NULL)
                  {
                     if(!agf->agf_Flags.ScanFailed &&
                        SameLock(agf->agf_Lock, lock) == LOCK_SAME)
                     {
                        /* found a previously opened AG file, so try to find node */
                        agnode = GetAGNode(cl, obj, agf, FilePart(msg->dtg_NodeName));
                        if(agnode != NULL)
                        {
                           /* set active AG file */
                           data->ag_File = agf;
                           break;
                        }
                     }
                     agf = (struct AmigaGuideFile *) agf->agf_Node.ln_Succ;
                  }

                  /* no ag file and node found so load it now */
                  if(agnode == NULL)
                  {
                     DB(("found amigaguide file\n"));
                     agf = AllocAGFile(cl, obj);
                     if(agf != NULL)
                     {
                        if((agf->agf_Handle = OpenFromLock(lock)) != BNULL)
                        {
                           agf->agf_Lock = DupLockFromFH(agf->agf_Handle);
                           agf->agf_Flags.CloseHandle = TRUE;
                           lock = BNULL;
                           if(ScanFile(cl, obj, agf))
                           {
                              data->ag_File = agf;
                              agnode = GetAGNode(cl, obj, data->ag_File, FilePart(msg->dtg_NodeName));
                           }
                        }
                     }
                  }
               } else
               {
                  STRPTR filename = AllocAGMem(cl, obj, 1024);
                  agobj = AllocAGObject(cl, obj);
                  if(agobj != NULL && filename != NULL)
                  {
                     NameFromLock(lock, filename, 1024);
                     DB(("try to open file \"%s\"\n", file));
                     DTL(msg->dtg_AttrList);
                     if(msg->dtg_AttrList != NULL)
                        agobj->ago_TopVert = GetTagData(DTA_TopVert, 0, msg->dtg_AttrList);
            	     agobj->ago_Object =
            	     dtobj = NewDTObject(filename,
                   	                GA_Immediate, TRUE,
                    		        GA_RelVerify, TRUE,
         	       		        GA_Top,           data->ag_SubObjDomain.Top,
         	          	        GA_Left,          data->ag_SubObjDomain.Left,
         		     	        GA_RelWidth,      CAST_GAD(obj)->Width,
         		                GA_RelHeight,     CAST_GAD(obj)->Height - data->ag_NavHeight,
         		                GA_ID,            CAST_GAD(obj)->GadgetID,
                                        ICA_TARGET,       (IPTR) data->ag_ICTarget,
                                        ICA_MAP,          (IPTR) data->ag_ICMap,
                                        DTA_TopVert,      agobj->ago_TopVert,
         			        (textattr != NULL) ? DTA_TextAttr : TAG_IGNORE, (IPTR) textattr,
         			        TAG_DONE);
                     data->ag_Flags.InitialLayout = TRUE;
                  } else
                  {
               	     rv = 0;
                  }

                  if(filename != NULL)
                     FreeAGMem(cl, obj, filename, 1024);
               }
               ReleaseDataType(dt);
            }
            UnLock(lock);
         }
         FreeAGVec(cl ,obj, file);
      }
   }

   if(agnode != NULL)
   {
      /* GEORGFIX: data->ag_ActualObject could be NULL here so added
         "data->ag_ActualObject" to checks (to make sure it is != NULL) */
	 
      if(data->ag_ActualObject && data->ag_ActualObject->ago_AGNode != NULL && aginternal &&
         !Stricmp(agnode->agn_Node.ln_Name, data->ag_ActualObject->ago_AGNode->agn_Node.ln_Name))
      {
         DB(("link within same node \"%s\"\n", agnode->agn_Node.ln_Name));
         agobj = AllocAGObject(cl, obj);
         if(agobj != NULL)
         {
            dtobj = agobj->ago_Object = data->ag_Actual;
            agobj->ago_AGNode = data->ag_ActualObject->ago_AGNode;
            agobj->ago_NoDispose = TRUE;
         }
      } else
      {
         agobj = AllocAGObjectNode(cl, obj, data->ag_File, agnode);
         if(agobj != NULL)
         {
   	    char buf[64];
            LONG i=0;
            do
            {
               mysprintf(cb, buf, sizeof(buf), "T:%s_%ld", FilePart(msg->dtg_NodeName), ++i);
               agobj->ago_TmpHandle = Open(buf, MODE_NEWFILE);
            } while(agobj->ago_TmpHandle == BNULL && i<100);
            if(agobj->ago_TmpHandle != BNULL)
            {
               Write(agobj->ago_TmpHandle, agobj->ago_Buffer, agobj->ago_BufferLen);
               Close(agobj->ago_TmpHandle);
               agobj->ago_TmpHandle = Lock(buf, SHARED_LOCK);
            }

            if(agnode->agn_Font != NULL)
            {
               ta.ta_Name = fontname;
               if(ParseFontLine(cl, obj, agnode->agn_Font, &ta, sizeof(fontname)))
                  textattr = &ta;
            }

            dt = ObtainDataTypeA(DTST_FILE, (APTR) agobj->ago_TmpHandle, NULL);
#if 0
           /* TODO: Currently MorphOS datatypes.library doesn't support DTST_MEMORY... */
     			        DTA_SourceType,   DTST_MEMORY,
   			        DTA_SourceAddress,agobj->ago_Buffer,
   			        DTA_SourceSize,   agobj->ago_BufferLen,
   			        TAG_DONE);
#endif
            DA(dt == NULL, ("can't determine datatype\n"));

            if(dt != NULL)
            {
               agobj->ago_Object =
               dtobj = NewObject(cb->cb_NodeClass, NULL,
                                 GA_Top,           data->ag_SubObjDomain.Top,
   	                         GA_Left,          data->ag_SubObjDomain.Left,
   		                 GA_RelWidth,      CAST_GAD(obj)->Width,
   		                 GA_RelHeight,     CAST_GAD(obj)->Height - data->ag_NavHeight,
   		                 GA_ID,            CAST_GAD(obj)->GadgetID,
   		                 DTA_DataType,     (IPTR) dt,
   		                 DTA_Name,         (IPTR) buf,
   		                 DTA_SourceType,   DTST_FILE,
   		                 DTA_Handle,       (IPTR) agobj->ago_TmpHandle,
                                 ICA_TARGET,       (IPTR) data->ag_ICTarget,
                                 ICA_MAP,          (IPTR) data->ag_ICMap,
                                 /* special attributes for amigagudienode class */
                                 AGNA_RootObject,  (IPTR) obj,
                                 AGNA_AGFile,      (IPTR) data->ag_File,

   		                 (textattr != NULL) ? DTA_TextAttr : TAG_IGNORE, (IPTR) textattr,
   		                 (msg->dtg_AttrList != NULL) ? TAG_MORE : TAG_DONE, (IPTR) msg->dtg_AttrList);
               if(dtobj != NULL)
               {
                  agobj->ago_TmpHandle = BNULL;
                  data->ag_Flags.InitialLayout = TRUE;
               }
               ReleaseDataType(dt);
            }
         }
      }
   }

   if(dtobj == NULL)
   {
      err = IoErr();
      DB(("couldn't create dtobj %ld for node=\"%s\"\n", err, msg->dtg_NodeName));
      if(agobj != NULL)
         FreeAGObject(cl, obj, agobj);
   } else
   {
      AddHead(&data->ag_Visited, &agobj->ago_Node);
      if(msg->dtg_AttrList != NULL)
         agobj->ago_TopVert = GetTagData(DTA_TopVert, 0, msg->dtg_AttrList);
      DB(("top vert is %ld\n", agobj->ago_TopVert));
      ActivateAGObject(cl, obj, msg->dtg_GInfo, agobj);
      rv = 1;
   }

   if(dtobj == NULL || err != 0)
   {
      DB(("error occured %ld for node=\"%s\"\n", err, msg->dtg_NodeName));

      NotifyAttrs(obj, msg->dtg_GInfo, 0,
		  GA_ID, CAST_GAD(obj)->GadgetID,
		  DTA_Busy, FALSE,
		  DTA_ErrorString, msg->dtg_NodeName,
		  DTA_ErrorNumber, err,
		  DTA_ErrorLevel, 1,
		  TAG_DONE);
      rv = -1;
   }

   return rv;
}

#ifdef __AROS__
/* For AROS, return 0 when an update loop is detected. Otherwise apply local
 * updates and return the sum of the local and superclass method results.
 * A nonzero result requests a redraw of a direct instance if a RastPort
 * can be obtained.
 */
IPTR om_update(Class *cl, Object *obj, struct opSet *msg)
{
    IPTR rv;
    
    /* avoid update loops */
    if(DoMethod(obj, ICM_CHECKLOOP))
	return 0;

    rv = _om_update(cl, obj, msg);
    rv += _om_set(cl, obj, msg);

    rv += (IPTR)DoSuperMethodA(cl, obj, (Msg) msg);

    DB(("set returned %ld\n", rv));
    /* this class is derived from the gadgetclass, check
     * if the gadget needs a refresh : */
    if(rv != 0 && (OCLASS (obj) == cl))
    {
	struct RastPort *rp;
	if((rp = ObtainGIRPort(CAST_SET(msg)->ops_GInfo)) != NULL)
	{
            struct gpRender render;
            render.MethodID  = GM_RENDER;
            render.gpr_GInfo = CAST_SET(msg)->ops_GInfo;
            render.gpr_RPort = rp;
            render.gpr_Redraw= GREDRAW_UPDATE;
	    DoMethodA(obj, (Msg) &render);

	    ReleaseGIRPort(rp);
	}
    }

    return rv;
}

/* For AROS, apply local attributes before superclass OM_SET and conditionally
 * repaint the gadget when the result requests an update.
 */
IPTR om_set(Class *cl, Object *obj, struct opSet *msg)
{
    IPTR rv = _om_set(cl, obj, CAST_SET(msg));

    rv += (ULONG)DoSuperMethodA(cl, obj, (Msg) msg);

    DB(("set returned %ld\n", rv));
    /* this class is derived from the gadgetclass, check
     * if the gadget needs a refresh : */
    if(rv != 0 && (OCLASS (obj) == cl))
    {
	struct RastPort *rp;
	if((rp = ObtainGIRPort(CAST_SET(msg)->ops_GInfo)) != NULL)
	{
            struct gpRender render;
            render.MethodID  = GM_RENDER;
            render.gpr_GInfo = CAST_SET(msg)->ops_GInfo;
            render.gpr_RPort = rp;
            render.gpr_Redraw= GREDRAW_UPDATE;
	    DoMethodA(obj, (Msg) &render);

	    ReleaseGIRPort(rp);
	}
    }
    
    return rv;
}

/* For AROS, invoke the superclass DTM_PROCLAYOUT, then return the result
 * of this datatype's asynchronous layout update.
 */
IPTR dtm_proclayout(Class *cl, Object *obj, struct gpLayout *msg)
{
    DoSuperMethodA(cl, obj, (Msg)msg);
    
    return dtm_asynclayout(cl, obj, msg);
}

#else /* !defined(__AROS__) */

/* On non-AROS targets, dispatch the datatype class method IDs to their local
 * handlers or the superclass.
 */
IPTR class_dispatcher(Class *cl, Object *obj, Msg msg)
{
   CLASSBASE;
   IPTR rv = 0;

   switch(msg->MethodID)
   {
   case OM_NEW:
      rv = om_new(cl, obj, CAST_SET(msg));
      break;
   case OM_DISPOSE:
      rv = om_dispose(cl, obj, msg);
      break;

   case OM_GET:
      rv = om_get(cl,obj,(struct opGet *) msg);
      break;

   case OM_UPDATE:
      /* avoid update loops */
      if(DoMethod(obj, ICM_CHECKLOOP))
	 break;

      rv = _om_update(cl, obj, CAST_SET(msg));
   case OM_SET:
      rv += _om_set(cl, obj, CAST_SET(msg));

      rv += DoSuperMethodA(cl, obj, (Msg) msg);

      DB(("set returned %ld\n", rv));
      /* this class is derived from the gadgetclass, check
       * if the gadget needs a refresh : */
      if(rv != 0 && (OCLASS (obj) == cl))
      {
	 struct RastPort *rp;
	 if((rp = ObtainGIRPort(CAST_SET(msg)->ops_GInfo)) != NULL)
	 {
            struct gpRender render;
            render.MethodID  = GM_RENDER;
            render.gpr_GInfo = CAST_SET(msg)->ops_GInfo;
            render.gpr_RPort = rp;
            render.gpr_Redraw= GREDRAW_UPDATE;
	    DoMethodA(obj, (Msg) &render);

	    ReleaseGIRPort(rp);
	 }
      }
      break;
   case GM_LAYOUT:
      rv = gm_layout(cl, obj, CAST_GPL(msg));
      break;
   case GM_RENDER:
      rv = gm_render(cl, obj, (struct gpRender *) msg);
      break;
   case GM_GOACTIVE:
   case GM_HANDLEINPUT:
      rv = gm_input(cl, obj, (struct gpInput *) msg);
      break;
   case DTM_REMOVEDTOBJECT:
      rv = dtm_removedtobject(cl, obj, msg);
      break;
   case DTM_PROCLAYOUT:
      rv = DoSuperMethodA(cl, obj, msg);
      /* fall through */
   case DTM_ASYNCLAYOUT:
      rv = dtm_asynclayout(cl, obj, CAST_GPL(msg));
      break;
   case DTM_TRIGGER:
      rv = dtm_trigger(cl, obj, (struct dtTrigger *) msg);
      break;
   case DTM_GOTO:
      rv = dtm_goto(cl, obj, (struct dtGoto *) msg);
      break;
   default:
      rv = DoSuperMethodA(cl,obj,msg);
   }

   return rv;
}

#endif /* __AROS__ */
