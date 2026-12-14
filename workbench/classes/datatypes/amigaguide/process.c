/*
** $PROJECT: amigaguide.datatype
**
** $VER: process.c 50.2 (14.08.26)
**
** $AUTHOR: Stefan Ruppert <stefan@ruppert-it.de>
**
*/

/* ------------------------------- includes ------------------------------- */

#include "classbase.h"

#include <dos/dostags.h>

/* ---------------------------- arexx autodoc ----------------------------- */

/****** amigaguide.datatype/--arexx-- ****************************************

    NAME
	ARexx interface

    FUNCTION
        Each AmigaGuide object attempts to create an ARexx port. The base
        name comes from DTA_ARexxPortName or defaults to "AMIGAGUIDE".
        The datatype appends ".1" to that name, then tries ".2", ".3",
        and so on until it finds an available port name. For example,
        MultiView may supply "MULTIVIEW.1"; the datatype then tries
        "MULTIVIEW.1.1" first.

    AREXX COMMANDS

        Navigation and script triggers require an attached window.
        Command replies do not guarantee that navigation completed.

        BEEP -- DisplayBeep().

        CLOSE -- Signals the creating task with SIGBREAKF_CTRL_C; the
            datatype does not close the object directly.

        CONTENTS -- Go to the contents node in the database. Same as pressing
            the "Contents" button.

        GETNODECOUNT -- Returns the number of nodes in the database using the
            RESULT variable.

        HELP -- Go to the help node in the database. Same as pressing the
            "Help" button.

        INDEX -- Go to the index node in the database. Same as pressing the
            "Index" button.

        LINK <node name> -- Go to the named node.

        NEXT -- Same as pressing the "Browse >" button: follow the logical
            next node, falling back to the physical next node when no logical
            target is set.

        PREVIOUS -- Same as pressing the "Browse <" button: follow the logical
            previous node, falling back to the physical previous node when no
            logical target is set. New for V40.

        PRINT -- Recognized but not implemented by the current ARexx
            command dispatcher; it does not print the current node.

        QUIT -- Same as CLOSE.

        RETRACE -- Go to the previous viewed node in the database. Same as
            pressing the "Retrace" button.

        RX <script> -- Launch the specified ARexx script.

    SEE ALSO

******************************************************************************/

/* -------------------------- AG privat message --------------------------- */

struct AmigaGuideDTMsg
{
   struct Message agm_Msg;
   ULONG agm_Type;

   union
   {
      struct
      {
         ULONG Trigger;
         APTR Data;
      } Trigger;
      struct
      {
         BOOL Initial;
      } Layout;
   } agm_Data;

   struct GadgetInfo agm_GInfo;
};

/* --------------------------- static functions --------------------------- */

/* Send a datatype trigger through DoDTMethod only when the owning window has
 * been attached; otherwise no trigger is dispatched.
 */
static
void DoRexxTrigger(Class *cl, Object *obj, ULONG function, APTR trigger_data)
{
   INSTDATA;

   if(data->ag_Window != NULL)
   {
      struct dtTrigger dtt;

      dtt.MethodID = DTM_TRIGGER;
      dtt.dtt_GInfo = NULL;
      dtt.dtt_Function = function;
      dtt.dtt_Data = trigger_data;

      DoDTMethodA(obj, data->ag_Window, NULL,  (Msg) &dtt);
   }
}

/* Parse one incoming ARexx command and dispatch supported actions. PRINT is
 * recognized but remains a no-op; the caller owns the RexxMsg reply.
 */
static
ULONG agdtm_rexxcmd(Class *cl, Object *obj, struct RexxMsg *msg)
{
   CLASSBASE;
   INSTDATA;
   STRPTR cmd;

   DB(("command received : %s\n",msg->rm_Args[0]));

   cmd = CopyString(cl, obj, (STRPTR)msg->rm_Args[0]);
   if(cmd != NULL)
   {
      STRPTR ptr = cmd;
      STRPTR cmdend;
      UBYTE chr ;
      while(*ptr != '\0' && *ptr != ' ' && *ptr != '\t')
         ++ptr;
      cmdend = ptr;
      chr = *ptr;
      if(*ptr != '\0')
         *ptr = '\0';

      if(!Stricmp(cmd, "PRINT"))
      {
         /* TODO implement printing ARexx command. */
      } else if(!Stricmp(cmd, "QUIT") || !Stricmp(cmd, "CLOSE"))
      {
         Signal(data->ag_Creator, SIGBREAKF_CTRL_C);
      } else if(!Stricmp(cmd, "RETRACE"))
      {
         DoRexxTrigger(cl, obj, STM_RETRACE, NULL);
      } else if(!Stricmp(cmd, "PREVIOUS"))
      {
         DoRexxTrigger(cl, obj, STM_BROWSE_PREV, NULL);
      } else if(!Stricmp(cmd, "NEXT"))
      {
         DoRexxTrigger(cl, obj, STM_BROWSE_NEXT, NULL);
      } else if(!Stricmp(cmd, "INDEX"))
      {
         DoRexxTrigger(cl, obj, STM_INDEX, NULL);
      } else if(!Stricmp(cmd, "CONTENTS"))
      {
         DoRexxTrigger(cl, obj, STM_CONTENTS, NULL);
      } else if(!Stricmp(cmd, "HELP"))
      {
         DoRexxTrigger(cl, obj, STM_HELP, NULL);
      } else if(!Stricmp(cmd, "LINK") ||
                !Stricmp(cmd, "RXS") || !Stricmp(cmd, "RX"))
      {
         *cmdend = chr;
         DoRexxTrigger(cl, obj, STM_COMMAND | STMD_STRPTR, cmd);
      } else if(!Stricmp(cmd, "GETNODECOUNT"))
      {
         UBYTE numbuf[32];
         mysprintf(cb, numbuf, sizeof(numbuf), "%ld", data->ag_File->agf_NodeCount);
	 msg->rm_Result2 = (IPTR) CreateArgstring(numbuf,strlen(numbuf));
      } else if(!Stricmp(cmd, "BEEP"))
      {
         DisplayBeep(NULL);
      }

      FreeAGVec(cl, obj, cmd);
   }

   return 0;
}

struct ProcMessage
{
   struct Message pm_Message;
   struct ClassBase *pm_ClassBase;
   Class *pm_Class;
   Object *pm_Object;
   struct Task *pm_Parent;
};

/* Worker process entry: create message/ARexx ports, process layout and
 * trigger messages, and drain pending Rexx replies during shutdown.
 */
#ifdef __AROS__
AROS_UFH3S(void, asyncmethodfunc,
    AROS_UFHA(STRPTR, argptr_unused, A0),
    AROS_UFHA(ULONG, argsize_unused, D0),
    AROS_UFHA(struct ExecBase *, SysBase, A6))
{
    AROS_USERFUNC_INIT
#else
#undef SysBase
static
RegCall GetA4 void asyncmethodfunc(void)
{
   struct Library *SysBase = *((struct Library **) 4L);
#endif
   struct Process *proc = (struct Process *) FindTask(NULL);
   struct ClassBase *cb = NULL;
   struct ProcMessage *pmsg;
   struct AmigaGuideData *data;
   struct MsgPort *port,*rexxport;
   Class *cl = NULL;
   Object *obj = NULL;
   ULONG procmask, rexxmask = 0;
   ULONG rcvd;


   WaitPort(&proc->pr_MsgPort);
   pmsg   = (struct ProcMessage *) GetMsg(&proc->pr_MsgPort);
   cb = pmsg->pm_ClassBase;
   cl = pmsg->pm_Class;
   obj = pmsg->pm_Object;
   data = INST_DATA(cl, obj);
   data->ag_Process  = proc;
   data->ag_ProcPort = port = CreateMsgPort();
   data->ag_RexxPort = rexxport = CreateMsgPort();
   if(rexxport != NULL)
   {
      LONG i=0;
      Forbid();
      do
      {
         mysprintf(cb, data->ag_RexxName, sizeof(data->ag_RexxName),
                   "%s.%ld", data->ag_ARexxPortName, ++i);
      } while(FindPort(data->ag_RexxName) != NULL);

      rexxport->mp_Node.ln_Name = data->ag_RexxName;
      AddPort(rexxport);
      Permit();
      DB(("arexx port is %s\n", data->ag_RexxName));
   }

   Signal(pmsg->pm_Parent, SIGBREAKF_CTRL_F);

   if(port != NULL)
   {
      procmask = (1<<port->mp_SigBit);
      if(rexxport != NULL)
         rexxmask = (1<<rexxport->mp_SigBit);
      do
      {
	 rcvd = Wait(SIGBREAKF_CTRL_F | procmask | rexxmask);
	 if(rcvd & SIGBREAKF_CTRL_F)
	    break;

	 if(rcvd & procmask)
	 {
	    struct AmigaGuideDTMsg *msg;

	    while((msg = (struct AmigaGuideDTMsg *) GetMsg(port)) != NULL)
	    {
	       switch(msg->agm_Type)
	       {
	       case AGMT_TRIGGER:
		  DoTrigger(cl, obj,
                            &msg->agm_GInfo, msg->agm_Data.Trigger.Trigger,
                            msg->agm_Data.Trigger.Data);
		  break;
               case AGMT_LAYOUT:
                  {
                     struct DTSpecialInfo *si = (struct DTSpecialInfo *) CAST_GAD(obj)->SpecialInfo;
                     INSTDATA;
                     struct gpLayout layout;

                     layout.MethodID    = DTM_ASYNCLAYOUT;
                     layout.gpl_GInfo   = &msg->agm_GInfo;
                     layout.gpl_Initial = msg->agm_Data.Layout.Initial;

                     ObtainSemaphore(&si->si_Lock);

                     do
                     {
                        si->si_Flags &= ~DTSIF_NEWSIZE;
                        DoMethodA(obj, (Msg) &layout);
                     } while(si->si_Flags & DTSIF_NEWSIZE);
                     si->si_Flags &= ~DTSIF_LAYOUT;

                     if(data->ag_Flags.GotoLine)
                     {
                        /* ag_ActualObject stays NULL if the goto failed,
                           ie. if no node could be activated at all. */
                        if(data->ag_ActualObject != NULL)
                        {
                           /* set possible new vertical top position. */
                           SetAttrs(obj, DTA_TopVert, data->ag_ActualObject->ago_TopVert, TAG_DONE);
                           /* and also tell others... */
                           NotifyAttrs(obj, &msg->agm_GInfo, 0,
                  	                 GA_ID,       CAST_GAD(obj)->GadgetID,
                                       DTA_TopVert, data->ag_ActualObject->ago_TopVert,
                                       TAG_DONE);
                        }
                        data->ag_Flags.GotoLine = FALSE;
                     }
                     BOOL redraw = data->ag_Flags.Redraw;
                     ReleaseSemaphore(&si->si_Lock);
                     if (redraw)
                     {
                         /* If the renderer has skipped drawing while we owned
                            the lock, give it a chance to synchronize */
                         NotifyAttrs(obj, &msg->agm_GInfo, 0,
                                     GA_ID,    CAST_GAD(obj)->GadgetID,
                                     DTA_Sync, TRUE,
                                     TAG_DONE);
                     }
                  }
                  break;
	       }
	       FreeAGMem(cl, obj, msg, sizeof(struct AmigaGuideDTMsg));
	    }
	 }

         if(rcvd & rexxmask)
         {
            struct RexxMsg *rxmsg;

            while((rxmsg = (struct RexxMsg *) GetMsg(rexxport)) != NULL)
            {
	       if(rxmsg->rm_Node.mn_Node.ln_Type == NT_REPLYMSG)
	       {
	          DB(("command returned : %s\n",rxmsg->rm_Args[0]));
	       	  if(rxmsg->rm_Stdout != BNULL)
	             Close(rxmsg->rm_Stdout);

	          /* delete commandstring */
		  DeleteArgstring((STRPTR)rxmsg->rm_Args[0]);

		  DeleteRexxMsg(rxmsg);

		  --data->ag_RexxOutstanding;
	       } else
	       {
      	          struct DTSpecialInfo *si = CAST_GAD(obj)->SpecialInfo;

                  ObtainSemaphore(&si->si_Lock);
	          agdtm_rexxcmd(cl, obj, rxmsg);
      	          ReleaseSemaphore(&si->si_Lock);

	          ReplyMsg((struct Message *) rxmsg);
	       }
            }
         }
      } while(TRUE);
   }

   Forbid();
   data->ag_RexxPort = NULL;
   if(rexxport != NULL)
   {
      RemPort(rexxport);

      while(data->ag_RexxOutstanding > 0)
      {
         struct RexxMsg *rxmsg;

         WaitPort(rexxport);
         while((rxmsg = (struct RexxMsg *) GetMsg(rexxport)) != NULL)
         {
            if(rxmsg->rm_Node.mn_Node.ln_Type == NT_REPLYMSG)
            {
	       if(rxmsg->rm_Stdout != BNULL)
	          Close(rxmsg->rm_Stdout);

	       /* delete commandstring */
	       DeleteArgstring((STRPTR)rxmsg->rm_Args[0]);

	       DeleteRexxMsg(rxmsg);

	       --data->ag_RexxOutstanding;
            } else
            {
	       ReplyMsg((struct Message *) rxmsg);
            }
         }
      }
      DeleteMsgPort(rexxport);
   }
   data->ag_ProcPort = NULL;
   if(data->ag_Parent != NULL)
      Signal(data->ag_Parent, SIGBREAKF_CTRL_F);
   Permit();
   DeleteMsgPort(port);

   return;
   
#ifdef __AROS__
    AROS_USERFUNC_EXIT
#endif       
}
#ifndef __AROS__
#define SysBase ((struct ExecBase *)cb->cb_SysBase)
#endif

/* --------------------------- public functions --------------------------- */

/* Queue a trigger on the active worker port using a shallow GadgetInfo copy.
 * The caller supplies a valid GadgetInfo and keeps its referenced objects
 * and trigger data valid until dispatch. Return FALSE on allocation failure.
 */
BOOL SendAGTrigger(Class *cl, Object *obj, struct dtTrigger *dtt)
{
   INSTDATA;
   struct AmigaGuideDTMsg *msg;

   msg = AllocAGMem(cl, obj, sizeof(struct AmigaGuideDTMsg));
   if(msg != NULL)
   {
      msg->agm_Msg.mn_Node.ln_Type = NT_MESSAGE;
      msg->agm_Type    = AGMT_TRIGGER;
      msg->agm_Data.Trigger.Trigger = dtt->dtt_Function;
      msg->agm_Data.Trigger.Data    = dtt->dtt_Data;
      msg->agm_GInfo   = *dtt->dtt_GInfo;
      PutMsg(data->ag_ProcPort, &msg->agm_Msg);
   }

   return (msg != NULL) ? TRUE : FALSE;
}

/* Queue a layout request on the active worker port using a shallow
 * GadgetInfo copy. Its referenced objects must remain valid until dispatch.
 * Return FALSE on allocation failure.
 */
BOOL SendAGLayout(Class *cl, Object *obj, struct gpLayout *gpl)
{
   INSTDATA;
   struct AmigaGuideDTMsg *msg;

   msg = AllocAGMem(cl, obj, sizeof(struct AmigaGuideDTMsg));
   if(msg != NULL)
   {
      msg->agm_Msg.mn_Node.ln_Type = NT_MESSAGE;
      msg->agm_Type    = AGMT_LAYOUT;
      msg->agm_GInfo   = *gpl->gpl_GInfo;
      msg->agm_Data.Layout.Initial = gpl->gpl_Initial;
      PutMsg(data->ag_ProcPort, &msg->agm_Msg);
   }

   return (msg != NULL) ? TRUE : FALSE;
}


/* Start the Guide worker process with the selected AROS/legacy entrypoint and
 * handshake with its parent; return the created process or NULL.
 */
struct Process *CreateAGProcess(Class *cl, Object *obj)
{
   CLASSBASE;
   struct ProcMessage msg;
#ifndef __AROS__
   struct EmulLibEntry GATE_ProcFunc = {TRAP_LIB, 0, (void (*)(void)) asyncmethodfunc};
#endif
   struct Process *proc;

   msg.pm_Message.mn_Node.ln_Type = NT_MESSAGE;
   msg.pm_ClassBase = cb;
   msg.pm_Class = cl;
   msg.pm_Object = obj;
   msg.pm_Parent = FindTask(NULL);

#ifdef __AROS__
   if((proc = CreateNewProcTags(NP_Entry, (IPTR)AROS_ASMSYMNAME(asyncmethodfunc),
				NP_StackSize, 2*8192,
				NP_Name, (IPTR) "AmigaGuide process",
				TAG_DONE)) != NULL)
#else
   if((proc = CreateNewProcTags(NP_Entry, (ULONG) &GATE_ProcFunc,
				NP_StackSize, 2*8192,
				NP_Name, (ULONG) "AmigaGuide process",
				TAG_DONE)) != NULL)
#endif
   {
      PutMsg(&proc->pr_MsgPort, &msg.pm_Message);
      Wait(SIGBREAKF_CTRL_F);
   }

   return proc;
}

/* Request worker termination and wait for the shutdown handshake when a process is active. */
void DeleteAGProcess(Class *cl, Object *obj)
{
   INSTDATA;

   if(data->ag_Process != NULL)
   {
      data->ag_Parent = FindTask(NULL);
      /* simple handshaking using CTRL-F signal between AG and current process */
      Signal(&data->ag_Process->pr_Task, SIGBREAKF_CTRL_F);
      Wait(SIGBREAKF_CTRL_F);
   }
}

