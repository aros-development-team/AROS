/*
** $PROJECT: amigaguide.datatype
**
** $VER: navigator.c 50.1 (07.06.03)
**
** $AUTHOR: Stefan Ruppert <stefan@ruppert-it.de>
**
*/

/* ------------------------------- includes ------------------------------- */

#include <intuition/imageclass.h>
#include <graphics/gfxmacros.h>

/* no debugging output for navigation bar */
#undef DEBUG
#include "classbase.h"

#include "navigator.h"

#include <SDI/SDI_hook.h>

#undef INSTDATA
#define INSTDATA  struct NavigatorData *data = INST_DATA(cl,obj)


/* ----------------------------- definitions ------------------------------ */

struct NavigatorData
{
   struct NavigatorButton *nd_Buttons;
   Object *nd_Target;
   struct Region *nd_Region;
   UWORD nd_DomainWidth;
   UWORD nd_MaxWidth;
   WORD nd_Width;
   WORD nd_XDistance;
   UBYTE nd_NumButtons;
   UBYTE nd_Height;
   BYTE nd_Pressed;
   BYTE nd_Selected;

   BOOL nd_Updating;
};

#define LBUTTON_UP         (IECODE_LBUTTON | IECODE_UP_PREFIX)
#define LBUTTON_DOWN       (IECODE_LBUTTON)

/* number of pixel to add to max text width */
#define INNERSPACE         10

/* --------------------------- public interface --------------------------- */

DISPATCHERPROTO(navclass_dispatcher);


Class *MakeNavigatorClass(struct ClassBase *cb)
{
   Class *cl;

   if((cl = MakeClass(NULL,"gadgetclass",NULL,sizeof(struct NavigatorData),0)) != NULL)
   {
      cl->cl_Dispatcher.h_Entry = (HOOKFUNC)ENTRY(navclass_dispatcher);
      cl->cl_UserData = (IPTR) cb;
   }

   return cl;
}


BOOL FreeNavigatorClass(struct ClassBase *cb, Class *cl)
{
   return FreeClass(cl);
}

/* ---------------------------- implementation ---------------------------- */

static
struct Region *installregion(Class *cl, Object *obj, struct GadgetInfo *ginfo)
{
   CLASSBASE;
   INSTDATA;
   struct Rectangle rect;

   if((data->nd_Region = NewRegion()) != NULL)
   {
      rect.MinX = CAST_GAD(obj)->LeftEdge;
      rect.MinY = CAST_GAD(obj)->TopEdge;
      rect.MaxX = rect.MinX + data->nd_DomainWidth;
      rect.MaxY = rect.MinY + CAST_GAD(obj)->Height;

      return InstallClipRegionSafe(cb,ginfo, data->nd_Region, &rect);
   }

   return NULL;
}
static
void uninstallregion(Class *cl, Object *obj,
		     struct GadgetInfo *ginfo, struct Region *oldreg)
{
   CLASSBASE;
   struct NavigatorData *data = INST_DATA(cl,obj);

   UnInstallClipRegionSafe(cb, ginfo, oldreg);

   if(data->nd_Region != NULL)
      DisposeRegion(data->nd_Region);
}

static
void draw_button(Class *cl, Object *obj, struct GadgetInfo *ginfo,
		 struct RastPort *rp, ULONG idx)
{
   INSTDATA;

   struct TextExtent textext;
   UWORD *pens = ginfo->gi_DrInfo->dri_Pens;
   struct NavigatorButton *button = &data->nd_Buttons[idx];

   ULONG x = (data->nd_Width + data->nd_XDistance) * idx + CAST_GAD(obj)->LeftEdge;
   ULONG y = CAST_GAD(obj)->TopEdge;

   ULONG txtoffset;
   ULONG status;
   ULONG chrs;

   chrs = TextFit(rp,button->nb_Text,strlen(button->nb_Text),&textext,NULL,1,data->nd_Width-4,ginfo->gi_DrInfo->dri_Font->tf_YSize+1);
   txtoffset = (data->nd_Width - textext.te_Width) / 2;

   if(button->nb_Flags & NBF_DISABLED)
      status = IDS_DISABLED;
   else if(button->nb_Flags & NBF_SELECTED)
      status = IDS_SELECTED;
   else
      status = IDS_NORMAL;

   DrawImageState(rp, CAST_GAD(obj)->GadgetRender,x,y,status,ginfo->gi_DrInfo);

   SetABPenDrMd(rp,pens[TEXTPEN],0,JAM1);
   Move(rp,x + txtoffset,y + ginfo->gi_DrInfo->dri_Font->tf_Baseline + 1);
   Text(rp,button->nb_Text,chrs);

   if(status == IDS_DISABLED)
   {
      const UWORD pattern[2] = {0x1111,0x4444};
      SetAfPt(rp,(UWORD *) &pattern[0],1);
      RectFill(rp,x+2,y+1,x+data->nd_Width-2,y+rp->TxHeight+1);
      SetAfPt(rp,NULL,0);
   }

   button->nb_Flags &= ~(NBF_NEEDRENDERING);
}
static
BOOL gi_draw_button(Class *cl, Object *obj,
		    struct GadgetInfo *ginfo,
		    ULONG idx)
{
   struct RastPort *rp;

   if((rp = ObtainGIRPort(ginfo)) != NULL)
   {
      struct Region *oldreg;

      oldreg = installregion(cl,obj,ginfo);

      draw_button(cl,obj,ginfo,rp,idx);

      uninstallregion(cl,obj,ginfo,oldreg);

      ReleaseGIRPort(rp);
   }

   return (BOOL) (rp != NULL);
}

static
IPTR om_new(Class *cl, Object *obj, struct opSet *msg)
{
   INSTDATA;
   IPTR rv = 0;

   CAST_GAD(obj)->Flags |= GFLG_RELSPECIAL;

   data->nd_Target     = (Object *) GetTagData(NA_Target,0,CAST_SET(msg)->ops_AttrList);
   data->nd_XDistance  = GetTagData(NA_Distance,10,CAST_SET(msg)->ops_AttrList);
   data->nd_MaxWidth   = 0;
   data->nd_Pressed    = -1;
   data->nd_Selected   = -1;

   if((data->nd_Buttons    = (struct NavigatorButton *)
       GetTagData(NA_Buttons,0,CAST_SET(msg)->ops_AttrList)) != NULL)
   {
      if((CAST_GAD(obj)->GadgetRender = NewObject(NULL,"frameiclass",
						IA_FrameType,FRAME_BUTTON,
						TAG_DONE)) != NULL)
      {
	 rv = (IPTR) obj;
      }
   }

   return rv;
}

static
IPTR om_get(Class *cl, Object *obj, struct opGet *msg)
{
   INSTDATA;

   switch(msg->opg_AttrID)
   {
   case NVA_Selected:
      *msg->opg_Storage = data->nd_Selected;
      break;
   default:
      return DoSuperMethodA(cl,obj,(Msg) msg);
   }
   return 1;
}
static
IPTR gm_input(Class *cl, Object *obj, struct gpInput *msg)
{
   struct InputEvent *ie = msg->gpi_IEvent;
   IPTR rv;

   /* GM_GOACTIVE may have no triggering event (ActivateGadget()).
    * This pointer-only navigator cannot activate without one. */
   if(ie == NULL)
      return GMR_NOREUSE;

   if(ie->ie_Class == IECLASS_RAWMOUSE)
   {
      INSTDATA;

      LONG width  = data->nd_Width + data->nd_XDistance;
      LONG mx     = msg->gpi_Mouse.X;
      LONG my     = msg->gpi_Mouse.Y;
      LONG bt     = -1;
      LONG btx    = data->nd_Pressed * width;
      ULONG command = 0;
      BOOL domethod = FALSE;

      /* Mouse coordinates can lie outside the gadget while it is active.
       * Never form a button pointer from an unchecked coordinate. */
      if(width > 0 && mx >= 0)
      {
         LONG index = mx / width;
         if(index < data->nd_NumButtons)
            bt = index;
      }

      switch(ie->ie_Code)
      {
      case LBUTTON_UP:
         if(data->nd_Selected >= 0 && data->nd_Selected < data->nd_NumButtons)
         {
            LONG selected = data->nd_Selected;
            struct NavigatorButton *button = &data->nd_Buttons[selected];

            button->nb_Flags &= ~NBF_SELECTED;
            gi_draw_button(cl, obj, msg->gpi_GInfo, selected);

            /* A release outside the selected button cancels the press.
             * The command always belongs to the selected button, not to
             * the pointer's possibly different release coordinate. */
            if(bt == selected && my > 0 && my < data->nd_Height &&
               mx > selected * width && mx < selected * width + data->nd_Width &&
               !(button->nb_Flags & NBF_DISABLED))
            {
               command = button->nb_Command;
               domethod = TRUE;
            }
         }
         data->nd_Selected = -1;
         data->nd_Pressed = -1;
         rv = GMR_NOREUSE;
         break;
      case LBUTTON_DOWN:
         data->nd_Pressed = bt;
         btx = bt * width;
         /* fall through: select a valid pressed button */
      default:
         if(bt >= 0 && data->nd_Pressed >= 0 && bt == data->nd_Pressed &&
            my > 0 && my < data->nd_Height &&
            mx > btx && mx < btx + data->nd_Width)
         {
            struct NavigatorButton *button = &data->nd_Buttons[bt];
            if(bt != data->nd_Selected && !(button->nb_Flags & NBF_DISABLED))
            {
               button->nb_Flags |= NBF_SELECTED;
               gi_draw_button(cl, obj, msg->gpi_GInfo, bt);
               data->nd_Selected = bt;
            }
         }
         else if(data->nd_Selected >= 0 && data->nd_Selected < data->nd_NumButtons)
         {
            LONG selected = data->nd_Selected;
            data->nd_Buttons[selected].nb_Flags &= ~NBF_SELECTED;
            gi_draw_button(cl, obj, msg->gpi_GInfo, selected);
            data->nd_Selected = -1;
         }
         rv = GMR_MEACTIVE;
      }

      if(domethod)
      {
         NotifyAttrs(obj,msg->gpi_GInfo,0,
                     NA_Command, command,
                     TAG_DONE);
      }
   }
   else
      rv = DoSuperMethodA(cl,obj,(Msg) msg);

   return rv;
}
static
IPTR gm_layout(Class *cl, Object *obj, struct gpLayout *msg)
{
   INSTDATA;

   struct GadgetInfo *ginfo = msg->gpl_GInfo;
   struct IBox *domain;

   /* Domain dimensions are signed.  Never turn a zero or negative width
    * into an unsigned near-64K navigator span.  Keep the previous width if
    * no domain is available, as before. */
   if(GetAttr(DTA_Domain, data->nd_Target, (IPTR *) &domain) && domain != NULL)
      data->nd_DomainWidth = (domain->Width > 1) ? domain->Width - 1 : 0;

   /* change left edge according to master object */
   CAST_GAD(obj)->TopEdge  = CAST_GAD(data->nd_Target)->TopEdge;
   CAST_GAD(obj)->LeftEdge = CAST_GAD(data->nd_Target)->LeftEdge;

   DB(("Domain Width : %lx , %ld\n", (IPTR) data->nd_Target, data->nd_DomainWidth));

   if(msg->gpl_Initial)
   {
      struct RastPort trp;
      struct NavigatorButton *buttons = data->nd_Buttons;
      struct TextFont *font = ginfo->gi_DrInfo->dri_Font;
      ULONG width;
      ULONG max = 0;

      InitRastPort(&trp);
      SetFont(&trp,font);

      CAST_GAD(obj)->Height = font->tf_YSize + 3;
      data->nd_Height  = font->tf_YSize + 2;
      data->nd_NumButtons = 0;

      while(buttons->nb_Text != NULL)
      {
	 width = TextLength(&trp,buttons->nb_Text,strlen(buttons->nb_Text));
	 if(width > max)
	    max = width;
	 buttons++;
	 data->nd_NumButtons++;
      }

      data->nd_MaxWidth = max + INNERSPACE;
      data->nd_Width    = data->nd_MaxWidth;
   }

   data->nd_XDistance = 2;
   data->nd_Width =  (data->nd_DomainWidth - (2 * data->nd_NumButtons)) /
		    ((data->nd_NumButtons == 0) ? 1 : data->nd_NumButtons);
   if(data->nd_Width < 20)
      data->nd_Width = 20;

   SetAttrs(CAST_GAD(obj)->GadgetRender,
	    IA_Width,  data->nd_Width,
	    IA_Height, data->nd_Height,
	    TAG_DONE);

   return 0;
}
static
IPTR gm_render(Class *cl, Object *obj, struct gpRender *msg)
{
   INSTDATA;

   struct GadgetInfo *ginfo = msg->gpr_GInfo;
   struct Region *oldreg;
   ULONG idx = 0;

   oldreg = installregion(cl,obj,ginfo);

   SetFont(msg->gpr_RPort, ginfo->gi_DrInfo->dri_Font);

   while(idx < data->nd_NumButtons)
   {
      if(msg->gpr_Redraw == GREDRAW_REDRAW || (data->nd_Buttons[idx].nb_Flags & NBF_NEEDRENDERING))
	 draw_button(cl,obj,ginfo,msg->gpr_RPort,idx);
      idx++;
   }

   uninstallregion(cl,obj,ginfo,oldreg);

   return 0;
}
static
ULONG nvm_changestatus(Class *cl,Object *obj,struct npChangeStatus *msg)
{
   INSTDATA;
   struct NavigatorButton *button;
   ULONG idx = 0;
   LONG rv = 0;
   LONG i;

   for(i = 0; i < msg->np_NumCommands ; i++)
   {
      /* idx is local to each command; it indexes the button array. */
      idx = 0;
#ifndef __AROS__ /* debug output requires sysbase */   
      DB(("change status for %ld\n", msg->np_Commands[i].ns_Command));
#endif

      button = data->nd_Buttons;
      while(button->nb_Text != NULL)
      {
	 if(button->nb_Command == msg->np_Commands[i].ns_Command)
	 {
	    BOOL render = FALSE;
	    LONG status = msg->np_Commands[i].ns_Status;

#ifndef __AROS__ /* debug output requires sysbase */   
	    DB(("%ld[%ld] flags : %ld , change to %ld\n",
		msg->np_Commands[i].ns_Command, i, button->nb_Flags, status));
#endif

	    if((status & NVS_MASK) == NVS_ENABLE)
	    {
	       render = (button->nb_Flags & NBF_DISABLED);
	       button->nb_Flags &= ~NBF_DISABLED;
	    } else if((status & NVS_MASK) == NVS_DISABLE)
	    {
	       render = !(button->nb_Flags & NBF_DISABLED);
	       button->nb_Flags |= NBF_DISABLED;
	    }

#ifndef __AROS__ /* debug output requires sysbase */   
	    DB(("render : %ld flags now : %ld\n",
		render, button->nb_Flags));
#endif

	    if(render != FALSE)
	    {
	       if((status & NVF_RENDER))
	       {
		  if(!gi_draw_button(cl,obj,msg->np_GInfo,idx))
		     ++rv;
	       } else
	       {
		  button->nb_Flags |= NBF_NEEDRENDERING;
		  ++rv;
	       }

#ifndef __AROS__ /* debug output requires sysbase */   
	       DB(("nav button need rendering : \"%s\"%s rendered !\n",
		   button->nb_Text, (rv == 1) ? "" : " not"));
#endif
	    }
	    break;
	 }
	 idx++;
	 button++;
      }
   }

   return rv;
}
static
ULONG nvm_changed(Class *cl, Object *obj, Msg msg)
{
   INSTDATA;
   struct NavigatorButton *button = data->nd_Buttons;
   LONG rv = 0;

   while(button->nb_Text != NULL)
   {
      if(button->nb_Flags & NBF_NEEDRENDERING)
	 rv++;
      button++;
   }

   return rv;
}

DISPATCHER(navclass_dispatcher)
{
   IPTR rv = 0;

   switch(msg->MethodID)
   {
   case OM_NEW:
      if((rv = DoSuperMethodA(cl,obj,msg)) != 0)
      {
	 Object *newobj = (Object *) rv;

	 if((rv = om_new(cl, newobj, CAST_SET(msg))) == 0)
	    CoerceMethod(cl, newobj, OM_DISPOSE);
      }
      break;
   case OM_DISPOSE:
      DisposeObject(CAST_GAD(obj)->GadgetRender);
      rv = DoSuperMethodA(cl, obj, msg);
      break;
   case OM_GET:
      rv = om_get(cl, obj, (struct opGet *) msg);
      break;
   case GM_GOACTIVE:
   case GM_HANDLEINPUT:
      rv = gm_input(cl, obj, (struct gpInput *) msg);
      break;
   case GM_LAYOUT:
      rv = gm_layout(cl, obj, (struct gpLayout *) msg);
      break;
   case GM_RENDER:
      rv = gm_render(cl, obj, (struct gpRender *) msg);
      break;
   case NVM_CHANGESTATUS:
      rv = nvm_changestatus(cl, obj, (struct npChangeStatus *) msg);
      break;
   case NVM_CHANGED:
      rv = nvm_changed(cl, obj, msg);
      break;
   default:
      rv = DoSuperMethodA(cl, obj, msg);
   }

   return rv;
}

