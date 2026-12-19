/*
** $PROJECT: amigaguide.datatype
**
** $VER: util.c 50.3 (14.08.2026)
**
** $AUTHOR: Stefan Ruppert <stefan@ruppert-it.de>
**
*/

/* ------------------------------- includes ------------------------------- */

#include <graphics/gfxbase.h>
#include "classbase.h"
#include "../dtio64.h"

#ifdef __AROS__
/* dos64.library is optional; opened at module init when present */
DTIO_DOS64_SUPPORT()
#endif

#include <dos/dostags.h>

/* ------------------------- AmigaGuide commands -------------------------- */

static const struct AmigaGuideCmd globalcmds[] =
{
   {"$ver:",     CMD_VERSION},
   {"(c)",       CMD_COPYRIGHT},
   {"amigaguide",CMD_DATABASE},
   {"author",    CMD_AUTHOR},
   {"database",  CMD_DATABASE},
   {"dnode",     CMD_DNODE},
   {"font",      CMD_FONT},
   {"height",    CMD_HEIGHT},
   {"help",      CMD_HELP},
   {"index",     CMD_INDEX},
   {"macro",     CMD_MACRO},
   {"master",    CMD_MASTER},
   {"node",      CMD_NODE},
   {"onclose",   CMD_ONCLOSE},
   {"onopen",    CMD_ONOPEN},
   {"rem",       CMD_REMARK},
   {"remark",    CMD_REMARK},
   {"smartwrap", CMD_SMARTWRAP},
   {"tab",       CMD_TAB},
   {"toc",       CMD_TOC},
   {"width",     CMD_WIDTH},
   {"wordwrap",  CMD_WORDWRAP},
   {"worddelim", CMD_WORDDELIM},
   {NULL,~0}
};


static const struct AmigaGuideCmd nodecmds[] =
{
   {"endnode",   CMD_ENDNODE},
   {"font",      CMD_FONT},
   {"help",      CMD_HELP},
   {"index",     CMD_INDEX},
   {"keywords",  CMD_KEYWORDS},
   {"onclose",   CMD_ONCLOSE},
   {"onopen",    CMD_ONOPEN},
   {"next",      CMD_NEXT},
   {"node",      CMD_NODE},
   {"prev",      CMD_PREV},
   {"smartwrap", CMD_SMARTWRAP},
   {"tab",       CMD_TAB},
   {"title",     CMD_TITLE},
   {"toc",       CMD_TOC},
   {"wordwrap",  CMD_WORDWRAP},
   {NULL,-1}
};

/* ----------------- AmigaGuide command support functions ----------------- */

/* Find a case-insensitive command token with a valid delimiter, returning its
 * identifier and the argument start or -1 for no match.
 */
static
LONG GetCommand(struct ClassBase *cb,
		const struct AmigaGuideCmd *cmds,
		STRPTR cmd, STRPTR *args)
{
   const struct AmigaGuideCmd *cmdptr = cmds;

   while(cmdptr->agc_Id != -1)
   {
      int cmdlen = strlen(cmdptr->agc_Name);
      if(!Strnicmp(cmdptr->agc_Name, cmd, cmdlen) &&
         (cmd[cmdlen] == ' ' || cmd[cmdlen] == '\t' ||
          cmd[cmdlen] == '\n' || cmd[cmdlen] == '\0'))
      {
	 STRPTR ptr = cmd + cmdlen;
	 ptr = eatws(ptr);
	 *args = ptr;
	 return (LONG) cmdptr->agc_Id;
      }
      cmdptr++;
   }

   return -1;
}

/* Resolve a command in the global Guide command table, passing its argument
 * start back through args. Return -1 if not recognized.
 */
LONG GetGlobalCommand(struct ClassBase *cb,
		      STRPTR cmd, STRPTR *args)
{
   return GetCommand(cb, globalcmds, cmd, args);
}

/* Resolve a command in the node Guide command table, passing its argument
 * start back through args. Return -1 if not recognized.
 */
LONG GetNodeCommand(struct ClassBase *cb,
		    STRPTR cmd, STRPTR *args)
{
   return GetCommand(cb, nodecmds, cmd, args);
}


/* Resolve a node command in the half-open source range [cmd, end). Return
 * its identifier and set args to the argument start, or return -1 without
 * changing args on no match.
 */
LONG GetNodeCommandBounded(struct ClassBase *cb,
                           STRPTR cmd, STRPTR end, STRPTR *args)
{
   const struct AmigaGuideCmd *entry = nodecmds;

   (void)cb;
   while(entry->agc_Id != -1)
   {
      /* nodecmds contains only NUL-terminated string literals. */
      LONG len = strlen(entry->agc_Name); /* Flawfinder: ignore */
      if(end - cmd >= len &&
         !Strnicmp(entry->agc_Name, cmd, len) &&
         (cmd + len == end || cmd[len] == ' ' || cmd[len] == '\t' ||
          cmd[len] == '\n' || cmd[len] == '\0'))
      {
         STRPTR ptr = cmd + len;
         while(ptr < end && (*ptr == ' ' || *ptr == '\t'))
            ++ptr;
         *args = ptr;
         return (LONG) entry->agc_Id;
      }
      ++entry;
   }
   return -1;
}

/* ----------------------- memory support functions ----------------------- */

/* Allocate a fixed-size block in the current Guide instance pool. Return NULL
 * if the pooled allocation fails.
 */
APTR AllocAGMem(Class *cl, Object *obj, ULONG size)
{
   INSTDATA;
   APTR mem;

   mem = AllocPooled(data->ag_Pool,size);
   return mem;
}
/* Free an allocation from the AmigaGuide instance pool using the original allocation size. */
void FreeAGMem(Class *cl, Object *obj, APTR mem, ULONG size)
{
   INSTDATA;
   FreePooled(data->ag_Pool, mem, size);
}

/* Allocate a variable-size block from the instance pool with a size header
 * for FreeAGVec; return NULL when allocation fails.
 */
APTR AllocAGVec(Class *cl, Object *obj, ULONG size)
{
   ULONG *mem;
   size += sizeof(ULONG);
   if((mem = AllocAGMem(cl, obj, size)) != NULL)
      *mem++= size;

   return mem;
}
/* Release a non-NULL instance-pool vector previously returned by AllocAGVec
 * using its stored size.
 */
void FreeAGVec(Class *cl, Object *obj, APTR mem)
{
   ULONG *m = ((ULONG *) mem) - 1;
   FreeAGMem(cl, obj, m, *m);
}

/* ----------------------- string support functions ----------------------- */

/* Copy an optionally quoted argument string up to newline, quote or NUL into
 * instance-owned storage. Return NULL on allocation failure.
 */
STRPTR CopyAGString(Class *cl, Object *obj, STRPTR args)
{
   STRPTR str;
   STRPTR ptr = args;
   STRPTR help = ptr;

   if(*ptr == '"')
      help = ++ptr;

   while(*ptr != '\n' && *ptr != '\0' && *ptr != '"')
      ptr++;

   if((str = AllocAGVec(cl, obj, ptr-help+1)) != NULL)
      strncpy(str, help, ptr-help);

   return str;
}

/* Copy one unquoted source line into an instance-owned vector; return NULL if
 * allocation fails. The copied text stops before newline or NUL.
 */
STRPTR CopyString(Class *cl, Object *obj, STRPTR args)
{
   STRPTR str;
   STRPTR ptr = args;

   while(*ptr != '\n' && *ptr != '\0')
      ptr++;

   if((str = AllocAGVec(cl, obj, ptr-args+1)) != NULL)
      strncpy(str, args, ptr-args);

   return str;
}

/* --------------------------- clipping support --------------------------- */

/* Install a temporary clipping region on the gadget layer while balancing
 * BeginUpdate and EndUpdate as needed; return the previous region.
 */
struct Region *InstallClipRegionSafe(struct ClassBase *cb, struct GadgetInfo *ginfo,
				     struct Region *reg, struct Rectangle *rect)
{
   struct Region *oldreg;
   struct Layer *l = ginfo->gi_Layer;
   BOOL update = FALSE;

   if(l->Flags & LAYERUPDATING)
   {
      EndUpdate(l,FALSE);
      update = TRUE;
   }

   ClearRegion(reg);
   if(rect != NULL)
      OrRectRegion(reg,rect);

   oldreg = InstallClipRegion(l, reg);

   if(update)
   {
      BeginUpdate(l);
   }

   return oldreg;
}
/* Restore the previous clipping region. If the layer is updating, end the
 * update before installing the region and begin it again afterward.
 */
void UnInstallClipRegionSafe(struct ClassBase *cb, struct GadgetInfo *ginfo,
			     struct Region *oldreg)
{
   struct Layer *l = ginfo->gi_Layer;
   BOOL update = FALSE;

   if(l->Flags & LAYERUPDATING)
   {
      EndUpdate(l,FALSE);
      update = TRUE;
   }

   InstallClipRegion(l,oldreg);

   if(update)
      BeginUpdate(l);
}

/* ----------------------------- tags support ----------------------------- */

#ifdef __AROS__
/* Dispatch OM_NOTIFY with the supplied tag sequence and GadgetInfo. The AROS
 * branch uses slow-stack tags; the legacy branch forwards a vararg tag list.
 */
IPTR NotifyAttrs(Object * o, void * ginfo, ULONG flags, Tag tag1, ...)
{
    AROS_SLOWSTACKTAGS_PRE(tag1)
    retval = DoMethod(o, OM_NOTIFY, AROS_SLOWSTACKTAGS_ARG(tag1), (IPTR)ginfo, flags);
    AROS_SLOWSTACKTAGS_POST
}
#else
/* Dispatch OM_NOTIFY with the supplied tag sequence and GadgetInfo. The AROS
 * branch uses slow-stack tags; the legacy branch forwards a vararg tag list.
 */
ULONG NotifyAttrs(Object * obj, void * ginfo, ULONG flags, ...)
{
    struct opUpdate notify;
    ULONG rc;
    va_list args;
    va_start(args, flags);

    notify.MethodID = OM_NOTIFY;
    notify.opu_AttrList = (struct TagItem *) args->overflow_arg_area;
    notify.opu_GInfo = ginfo;
    notify.opu_Flags = flags;

    rc = DoMethodA(obj, (Msg) &notify);

    va_end(args);

    return rc;
}
#endif



/* ----------------------- datatype object support ------------------------ */

/* Ask the superclass for DTA_Domain and copy its IBox to caller storage on a
 * successful attribute query.
 */
BOOL GetDTDomain(Class *cl, Object *obj, struct IBox *domain)
{
   struct IBox *tmp;
   struct opGet get;

   get.MethodID = OM_GET;
   get.opg_AttrID  = DTA_Domain;
   get.opg_Storage = (IPTR *) &tmp;

   /* CHECK: get domain from superclass, because we have overloaded
      the DTA_Domain attribute */
   if(DoSuperMethodA(cl, obj, (Msg) &get))
   {
      *domain = *tmp;
      return TRUE;
   }
   return FALSE;
}

/* ---------------------------- node functions ---------------------------- */

/* Search registered nodes and their comma-/whitespace-separated keywords by
 * case-insensitive name; return NULL when absent.
 */
struct AmigaGuideNode *GetAGNode(Class *cl, Object *obj,
                                 struct AmigaGuideFile *agf, STRPTR name)
{
   struct Node *n;

   /* search node list for the given name case insensitive. */
   for(n = agf->agf_Nodes.lh_Head; n->ln_Succ != NULL ; n = n->ln_Succ)
   {
      struct AmigaGuideNode *agn = (struct AmigaGuideNode *) n;
      if(!Stricmp(name, n->ln_Name))
	 return agn;

      if(agn->agn_Keywords != NULL)
      {
         STRPTR ptr = agn->agn_Keywords;
         STRPTR keyword;
         LONG len = strlen(name);
         do
         {
            ptr = eatws(ptr);
            keyword = ptr;
            while(*ptr != '\0' && *ptr != ' ' && *ptr != '\t' && *ptr != ',')
               ++ptr;
            if(ptr-keyword == len && !Strnicmp(name, keyword, len))
               return agn;
            while(*ptr == ',' || *ptr == '\t' || *ptr == '\t')
               ++ptr;
         } while(*ptr != '\0');
      }
   }

   return NULL;
}


/* Forward a DTM_TRIGGER message, including function and data, to the supplied
 * datatype object; return the object method result.
 */
ULONG DoTrigger(Class *cl, Object *obj, struct GadgetInfo *ginfo,
		ULONG function, APTR data)
{
   struct dtTrigger trigger;

   trigger.MethodID     = DTM_TRIGGER;
   trigger.dtt_GInfo    = ginfo;
   trigger.dtt_Function = function;
   trigger.dtt_Data     = data;

   return DoMethodA(obj, (Msg) & trigger);
}

/* Request navigation with an initial vertical line and return the DTM_GOTO
 * result. Clear GotoLine if navigation does not return 1. A NULL name returns
 * zero without changing the existing flag.
 */
ULONG GotoObject(Class *cl, Object *obj, struct GadgetInfo *ginfo, STRPTR name, LONG line)
{
   ULONG rv = 0;
   if(name != NULL)
   {
      INSTDATA;

      struct dtGoto msg;
      struct TagItem attrs[] = { {DTA_TopVert, line}, {TAG_DONE, 0} };

      data->ag_Flags.GotoLine = TRUE;

      msg.MethodID     = DTM_GOTO;
      msg.dtg_GInfo    = ginfo;
      msg.dtg_NodeName = name;
      msg.dtg_AttrList = attrs;

      rv = DoMethodA(obj, (Msg) &msg);
      /* No successful navigation means no pending goto-line adjustment.
       * The layout callback only consumes this flag after activation. */
      if(rv != 1)
         data->ag_Flags.GotoLine = FALSE;
   }
   return rv;
}

/* Resolve a navigation target from the active child, then the root object,
 * and call GotoObject. Return zero if neither supplies the tag.
 */
ULONG GotoObjectTag(Class *cl, Object *obj, struct GadgetInfo *ginfo, Tag tag)
{
   INSTDATA;
   STRPTR gobj = NULL;

   /* try to get the object to goto from the actual object */
   GetAttr(tag, data->ag_Actual, (IPTR *) &gobj);

   /* no object found. so try global object. */
   if(gobj == NULL)
      GetAttr(tag, obj, (IPTR *) &gobj);

   if(gobj == NULL)
      return 0;

   /* an object to goto found try to load it. */
   return GotoObject(cl, obj, ginfo, gobj, 0);
}

/* Allocate an instance-pool wrapper for a displayed datatype. Return NULL and
 * set ERROR_NO_FREE_STORE if allocation fails.
 */
struct AmigaGuideObject *AllocAGObject(Class *cl, Object *obj)
{
   struct AmigaGuideObject *agobj;
   agobj = AllocAGMem(cl, obj, sizeof(struct AmigaGuideObject));
   if(agobj == NULL)
      SetIoErr(ERROR_NO_FREE_STORE);
   else
      agobj->ago_Node.ln_Name = "DTObject";
   return agobj;
}

/* Allocate a node display wrapper and load its bounded source bytes from the
 * Guide handle. Release partial allocations on failure.
 */
struct AmigaGuideObject *AllocAGObjectNode(Class *cl, Object *obj,
                                           struct AmigaGuideFile *agf,
					   struct AmigaGuideNode *agnode)
{
   struct AmigaGuideObject *agobj;
   LONG err = 0;

   agobj = AllocAGMem(cl, obj, sizeof(struct AmigaGuideObject));
   if(agobj == NULL)
   {
      err = ERROR_NO_FREE_STORE;
   } else
   {
      agobj->ago_Node.ln_Name = agnode->agn_Node.ln_Name;
      agobj->ago_AGNode = agnode;
      agobj->ago_Buffer = AllocAGMem(cl, obj, agnode->agn_Length);
      agobj->ago_BufferLen = agnode->agn_Length;

      if(agobj->ago_Buffer == NULL)
      {
	 FreeAGMem(cl, obj, agobj, sizeof(struct AmigaGuideObject));
	 err = ERROR_NO_FREE_STORE;
	 agobj = NULL;
      } else
      {
	 DTIO_Seek64(agf->agf_Handle, OFFSET_BEGINNING, agnode->agn_Pos);
	 if(Read(agf->agf_Handle, agobj->ago_Buffer, agnode->agn_Length) != agnode->agn_Length)
	 {
	    FreeAGMem(cl, obj, agobj->ago_Buffer, agobj->ago_BufferLen);
	    FreeAGMem(cl, obj, agobj, sizeof(struct AmigaGuideObject));
	    agobj = NULL;
	 }
      }
   }

   if(err != 0)
      SetIoErr(err);
   return agobj;
}

/* Dispose an owned child datatype and attempt to remove its temporary file
 * when its name can be obtained. Release any held lock and buffer and free
 * the display wrapper. A NULL wrapper is ignored.
 */
void FreeAGObject(Class *cl, Object *obj, struct AmigaGuideObject *agobj)
{
   if(agobj != NULL)
   {
      if(agobj->ago_Object != NULL && !agobj->ago_NoDispose)
      {
         STRPTR name = AllocAGMem(cl, obj, 1024);
         /* if this is a amigaguidenode object delete tempory file */
         if(agobj->ago_AGNode != NULL && name != NULL)
         {
            BPTR handle = BNULL;
            if(GetDTAttrs(agobj->ago_Object, DTA_Handle, (IPTR) &handle, TAG_DONE) == 1 &&
               handle != BNULL)
            {
               NameFromFH(handle, name, 1024);
            }
         }
         /* nodes are created with NewObject() instead of NewDTObject() */
         if(agobj->ago_AGNode != NULL)
            DisposeObject(agobj->ago_Object);
         else
            DisposeDTObject(agobj->ago_Object);
         if(name != NULL)
         {
            if(*name != '\0')
            {
               DB(("delete file %s\n", name));
               DeleteFile(name);
            }
            FreeAGMem(cl, obj, name, 1024);
         }
      }
      if(agobj->ago_TmpHandle != BNULL)
	 UnLock(agobj->ago_TmpHandle);
      if(agobj->ago_Buffer != NULL)
	 FreeAGMem(cl, obj, agobj->ago_Buffer, agobj->ago_BufferLen);
      FreeAGMem(cl, obj, agobj, sizeof(struct AmigaGuideObject));
   }
}

/* Parse a Guide font description into caller-provided storage.
 * Return FALSE without changing ta or the target buffer for invalid or
 * oversized inputs. nameCapacity includes the terminating NUL.
 */
BOOL ParseFontLine(Class *cl, Object *obj, STRPTR args,
                   struct TextAttr *ta, ULONG nameCapacity)
{
   STRPTR fontname;
   ULONG nameLength = 0;
   ULONG suffixLength;
   STRPTR ptr;
   LONG size = 8;

   if(args == NULL || ta == NULL || ta->ta_Name == NULL || nameCapacity == 0)
      return FALSE;

   fontname = ta->ta_Name;
   ptr = args;
   while(*ptr != '\0' && *ptr != ' ' && *ptr != '\t' &&
         *ptr != '\n' && *ptr != '\r')
   {
      if(nameLength == nameCapacity - 1)
         return FALSE;
      ++nameLength;
      ++ptr;
   }
   if(nameLength == 0)
      return FALSE;

   /* Preserve the original >5-character rule for adding .font. */
   suffixLength = (nameLength > 5 &&
                   strncmp(args + nameLength - 5, ".font", 5)) ? 5 : 0;
   if(nameCapacity <= suffixLength ||
      nameLength > nameCapacity - suffixLength - 1)
      return FALSE;

   ptr = eatws(ptr);
   if(*ptr != '\0' && *ptr != '\n' && *ptr != '\r')
   {
      if(StrToLong(ptr, &size) <= 0 || size <= 0 || size > 65535)
         return FALSE;
   }

   /* nameLength, the optional suffix and NUL were checked against
    * nameCapacity; all callers provide separate input and output buffers.
    */
   memcpy(fontname, args, nameLength); /* Flawfinder: ignore */
   if(suffixLength != 0)
      /* The suffix occupies only bytes reserved by the capacity check. */
      memcpy(fontname + nameLength, ".font", suffixLength); /* Flawfinder: ignore */
   fontname[nameLength + suffixLength] = '\0';
   ta->ta_YSize = size;
   ta->ta_Style = FS_NORMAL;
   ta->ta_Flags = 0;
   return TRUE;
}

/* ------------------------- locate file functions ------------------------- */

/* Detect a volume-qualified name before its first directory separator; a
 * leading parent-volume colon is not treated as an absolute path.
 */
static BOOL AbsolutePath(STRPTR path)
{
   if(*path == ':')
      return FALSE;

   while(*path != '\0' && *path != '/')
   {
      if(*path == ':')
	 return TRUE;
      path++;
   }

   return FALSE;
}

/* lock file, also testing if an amigaguide nodename is in the path */
/* Lock a Guide path relative to a temporary directory, retrying its parent
 * path when a final node component is indicated.
 */
static BPTR MyLock(struct ClassBase *cb,STRPTR file, BOOL *nodetype, BPTR dir)
{
   BPTR fh;
   BPTR olddir = BNULL;

   if(dir != BNULL)
      olddir = CurrentDir(dir);

   fh = Lock(file,SHARED_LOCK);

   DB(("test : %s\n",file));

   if(fh == BNULL && nodetype != NULL)
   {
      STRPTR ptr = PathPart(file);

      if(ptr != file)
      {
	 UBYTE chr = *ptr;
	 *ptr = '\0';

	 DB(("test PathPart() : %s\n",file));

	 if((fh = Lock(file,SHARED_LOCK)) != BNULL)
	    *nodetype = TRUE;

	 *ptr = chr;
      }
   }

   if(olddir != BNULL)
      if(CurrentDir(olddir) == dir)
         UnLock(dir);
   DB(("lock : %lx\n",fh));
   return fh;
}


/* Derive an owned parent lock for a file-backed datatype source according to
 * its DataType classification; return BNULL when unavailable.
 */
static BPTR GetObjectDir(Class *cl, Object *obj)
{
   struct DataType *dt;
   BPTR handle;
   ULONG type;
   BPTR dir = BNULL;

   IPTR val;

   if(GetDTAttrs(obj,DTA_DataType,  (IPTR) &dt,
		     DTA_SourceType,(IPTR) &val,
		     DTA_Handle,    (IPTR) &handle,
		     TAG_DONE) == 3)
   {
      type = val;

      if(handle != BNULL && type == DTST_FILE)
      {
         DB(("handle : %lx, type : %ld\n",handle,type));

         switch(dt->dtn_Header->dth_Flags & DTF_TYPE_MASK)
         {
         case DTF_BINARY:
         case DTF_ASCII:
	    dir = ParentOfFH(handle);
	    break;
         case DTF_IFF:
	    dir = ParentOfFH((BPTR)((struct IFFHandle *) handle)->iff_Stream);
	    break;
         case DTF_MISC:
	    dir = DupLock(handle);
	    break;
         }
      }
   }
   return dir;
}

/* Locate an external Guide file and return its lock, or BNULL on failure.
 * The caller releases a returned lock. The writable file name can be
 * temporarily shortened; nodetype, if supplied, is set TRUE when that
 * shortened path is locked, and is otherwise left unchanged.
 */
BPTR GetFileLock(Class *cl, Object *obj,
                 STRPTR file, BOOL *nodetype)
{
   CLASSBASE;
   INSTDATA;
   struct Process *thisproc = (struct Process *) FindTask(NULL);
   BPTR lock = BNULL;
   APTR winptr = thisproc->pr_WindowPtr;

   if(file == NULL)
      return BNULL;

   /* disable possible unknown assign requester */
   thisproc->pr_WindowPtr = (APTR) -1;

   if(AbsolutePath(file))
   {
      lock = MyLock(cb, file, nodetype, BNULL);
   } else
   {
      UBYTE path[128];
      UBYTE language[64];
      BPTR dir;


      if (GetVar("language", language, sizeof(language), GVF_GLOBAL_ONLY) > 0)
      {
        /* Continue only if language is set. Otherwise PROGDIR:Help from MultiView actually
          maps to SYS:Utilities/Help program and a file lock is used as a directory lock
          causing random problems */
        mysprintf(cb, path, sizeof(path), "PROGDIR:Help/%s", language);
        {
           dir = Lock(path, SHARED_LOCK);
           if(dir != BNULL)
           {
              lock = MyLock(cb, file, nodetype, dir);
           }

           if(lock == BNULL)
           {
              mysprintf(cb, path, sizeof(path), "Help:%s", language);
              dir = Lock(path, SHARED_LOCK);
              if(dir != BNULL)
              {
                 lock = MyLock(cb, file, nodetype, dir);
              }
           }
        }
      }

      if(lock == BNULL)
      {
         /* use current dir */
         lock = MyLock(cb, file, nodetype, BNULL);

         if(lock == BNULL)
         {
            dir = GetObjectDir(cl, obj);
            if(dir != BNULL)
            {
               lock = MyLock(cb, file, nodetype, dir);
            }

            if(lock == BNULL)
            {
               /* ag_ActualObject is still NULL as long as no node could be
                  activated, ie. while the initial node is being looked up. */
               if(data->ag_ActualObject != NULL &&
                  data->ag_ActualObject->ago_AGNode != NULL)
               {
                  dir = ParentDir(data->ag_ActualObject->ago_AGNode->agn_File->agf_Lock);
                  if(dir != BNULL)
                  {
                     lock = MyLock(cb, file, nodetype, dir);
                  }
               }

               if(lock == BNULL)
               {
      	          /* amigaguide compatibility!!!*/
      	          if((dir = Lock(":", SHARED_LOCK)) != BNULL)
      	          {
      	             lock = MyLock(cb, file, nodetype, dir);
      	          }
               }
   	    }
         }
      }
   }

   DB(("lock : %lx\n",lock));
   thisproc->pr_WindowPtr = winptr;

   return lock;
}

/* ------------------------------- sprintf -------------------------------- */
#if defined(__MORPHOS__) || defined(__AROS__)
/* RawDoFmt output hook for the bounded formatting buffer; writes only while
 * capacity remains under the selected implementation branch.
 */
static APTR mysprintf_hook(APTR s, UBYTE chr)
{
   STRPTR buf = (STRPTR) s;
   /* only write character until stop byte */
   if(*buf == 0)
   {
      *buf++ = chr;
      *buf = '\0';
   }
   return buf;
}
/* Format into a caller-provided buffer of len bytes, with len greater than
 * zero. Return the length of the resulting NUL-terminated string.
 */
LONG mysprintf(struct ClassBase *cb, STRPTR buf, LONG len, STRPTR format,...)
{
   va_list ap;
   va_start(ap, format);
   memset(buf, 0, len);
   buf[len-1] = 127;
   VNewRawDoFmt(format, (VOID_FUNC)mysprintf_hook, buf, ap);
   buf[len-1] = 0;
   va_end(ap);
   return strlen(buf);
}

#else

struct spf
{
   STRPTR buf;
   STRPTR end;
};
LibCall
/* Legacy RawDoFmt output callback; writes the character at the current
 * output cursor and advances the cursor.
 */
static void mysprintf_hook((REG(d0, UBYTE chr), REG(a3, struct spf *spf)))
{
   *(spf->buf++) = chr;
}

/* Legacy RawDoFmt formatting. The caller must provide space for the
 * complete formatted string. Return its length excluding the NUL.
 */
LONG mysprintf(struct ClassBase *cb, STRPTR buf, LONG len, STRPTR format,...)
{
   struct spf data;
   va_list ap;

   data.buf = buf;
   data.end = buf+len-1;

   va_start(ap, format);

   RawDoFmt(format,ap,(void (*)()) mysprintf_hook, &data);

   va_end(ap);

   return strlen(buf);
}
#endif


/* Submit an ARexx command asynchronously when the port and Rexx service
 * exist; RC_OK means queued (or suppressed by secure mode), not successful
 * script execution.
 */
ULONG SendRexxCommand(Class *cl, Object *obj, STRPTR command, ULONG mode)
{
   INSTDATA;

   struct MsgPort *rxport;
   struct MsgPort *arexxport;
   struct RexxMsg *rxmsg;
   ULONG retval = RC_ERROR;
   BPTR olddir = BNULL;
   BPTR dir;

   DB(("rexx cmd: %s\n",command));

   /* just ignore any rexx commands in secure mode */
   if(data->ag_Flags.Secure)
      return RC_OK;

   dir = GetObjectDir(cl, obj);
   if(dir != BNULL)
      olddir = CurrentDir(dir);

   if((rxport = data->ag_RexxPort) != NULL)
   {
      Forbid();
      if((arexxport = FindPort(RXSDIR)) != NULL)
      {
	 DB(("replyport : %lx\n",rxport));

	 if(RexxSysBase != NULL)
	    if((rxmsg = CreateRexxMsg(rxport, "rexx" ,rxport->mp_Node.ln_Name)) != NULL)
	    {
	       if(mode == AGRX_RX)
		  rxmsg->rm_Action = RXCOMM | RXFF_RESULT;
	       else
		  rxmsg->rm_Action = RXCOMM | RXFF_STRING;

	       if((rxmsg->rm_Args[0] = (IPTR)CreateArgstring(command, strlen(command))))
	       {
		  if(FindTask(NULL)->tc_Node.ln_Type == NT_PROCESS && mode == AGRX_RX)
		     rxmsg->rm_Stdout = Open("CON:////AmigaGuide ARexx/AUTO/WAIT/CLOSE", MODE_NEWFILE);
		  else
		     rxmsg->rm_Stdout = BNULL;

		  data->ag_RexxOutstanding++;
		  PutMsg(arexxport,(struct Message *) rxmsg);

		  retval = RC_OK;
	       } else
		  DeleteRexxMsg(rxmsg);
	    }
      }
      Permit();
   }

   if(dir != BNULL)
      UnLock(CurrentDir(olddir));
   return retval;
}

/* Run a system command from the datatype source directory, using a temporary
 * output CON: when available; return the System command result.
 */
ULONG SystemCommand(Class *cl, Object *obj, STRPTR command)
{
   struct TagItem tags[] = { {SYS_Output, 0}, {TAG_DONE, 0} };
   ULONG rc = 0;
   BPTR dir = GetObjectDir(cl, obj);
   BPTR olddir = BNULL;
   BPTR cos;

   if(dir != BNULL)
      olddir = CurrentDir(dir);

   if((cos = Open("CON:////Output/WAIT/CLOSE/AUTO", MODE_NEWFILE)) != BNULL)
      tags[0].ti_Data = (IPTR) cos;
   else
      tags[0].ti_Tag = TAG_IGNORE;

   rc = System(command, tags);

   if(cos != BNULL)
      Close(cos);

   DB(("System() returned with %ld\n",rc));

   if(dir != BNULL)
   {
      CurrentDir(olddir);
      UnLock(dir);
   }

   return rc;
}

/* Store the font width and height in x and y on success. Use the default
 * graphics font for a NULL description; otherwise try the requested disk
 * font and then topaz 8. Return FALSE without changing x or y if neither
 * font can be opened.
 */
BOOL GetFontDimension(Class *cl, Object *obj, STRPTR font, WORD *x, WORD *y)
{
   struct TextFont *tf;
   UBYTE fontname[128];
   struct TextAttr ta;
   if(font == NULL)
   {
      tf = GfxBase->DefaultFont;
      *x = tf->tf_XSize;
      *y = tf->tf_YSize;
      return TRUE;
   }

   ta.ta_Name = fontname;
   if(ParseFontLine(cl, obj, font, &ta, sizeof(fontname)))
   {
      if((tf = OpenDiskFont(&ta)) != NULL)
      {
         *x = tf->tf_XSize;
         *y = tf->tf_YSize;
         CloseFont(tf);
         return TRUE;
      }
   }

   ta.ta_Name = "topaz";
   ta.ta_YSize = 8;
   ta.ta_Style = FS_NORMAL;
   ta.ta_Flags = 0;

   if((tf = OpenFont(&ta)) != NULL)
   {
      *x = tf->tf_XSize;
      *y = tf->tf_YSize;
      CloseFont(tf);
      return TRUE;
   }

   return FALSE;
}

