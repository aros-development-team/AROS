/*
** $PROJECT: amigaguide.datatype
**
** $VER: file.c 50.1 (10.09.03)
**
** $AUTHOR: Stefan Ruppert <stefan@ruppert-it.de>
**
*/

/* ------------------------------- includes ------------------------------- */

#include "classbase.h"
#include "../dtio64.h"

/* ------------------------------- defines -------------------------------- */

/* Allocate file metadata in the owner instance pool, initialize node and
 * macro lists, and attach the record to ag_Files; return NULL on allocation
 * failure.
 */
struct AmigaGuideFile *AllocAGFile(Class *cl, Object *obj)
{
   INSTDATA;
   struct AmigaGuideFile *agf;

   agf = AllocAGMem(cl, obj, sizeof(struct AmigaGuideFile));
   if(agf != NULL)
   {
      NewList(&agf->agf_Nodes);
      NewList(&agf->agf_Macros);
      agf->agf_Flags.ScanFailed = FALSE;

      /* default tabulator width is 8 spaces */
      agf->agf_TabWidth = 8;
      /* standard "terminal dimension */
      agf->agf_Width    = 80;
      agf->agf_Height   = 40;
      /* default word delimiters for this guide */
      agf->agf_WordDelim = "\t *-,<>()[]{};.\"";

      AddTail(&data->ag_Files, &agf->agf_Node);
   }
   return agf;
}

/* Install or replace one macro. On allocation failure no list entry or
 * existing macro value is changed. The list and all strings belong to the
 * AmigaGuide instance pool; return FALSE on allocation failure.
 */
static BOOL AddMacro(Class *cl, Object *obj, struct AmigaGuideFile *agf,
                     STRPTR name, ULONG namelen,
                     STRPTR macro, ULONG macrolen)
{
   struct AmigaGuideMacro *mac;
   struct Node *n;
   STRPTR macrostring;

   if(macrolen > 0xffffffffUL - sizeof(ULONG) - 1 ||
      namelen > 0xffffffffUL - sizeof(ULONG) - sizeof(struct AmigaGuideMacro) - 1)
   {
      SetIoErr(ERROR_NO_FREE_STORE);
      return FALSE;
   }
   macrostring = AllocAGVec(cl, obj, macrolen + 1);
   if(macrostring == NULL)
   {
      SetIoErr(ERROR_NO_FREE_STORE);
      return FALSE;
   }
   CopyMem(macro, macrostring, macrolen);
   macrostring[macrolen] = '\0';

   for(n = agf->agf_Macros.lh_Head; n->ln_Succ != NULL; n = n->ln_Succ)
   {
      /* AddMacro allocates name length + 1 and terminates each stored name. */
      if(!Strnicmp(n->ln_Name, name, namelen) &&
         strlen(n->ln_Name) == namelen) /* Flawfinder: ignore */
      {
         STRPTR old;
         mac = (struct AmigaGuideMacro *)n;
         old = mac->agm_Macro;
         mac->agm_Macro = macrostring;
         if(old != NULL)
            FreeAGVec(cl, obj, old);
         return TRUE;
      }
   }

   mac = AllocAGVec(cl, obj, sizeof(struct AmigaGuideMacro) + namelen + 1);
   if(mac == NULL)
   {
      FreeAGVec(cl, obj, macrostring);
      SetIoErr(ERROR_NO_FREE_STORE);
      return FALSE;
   }
   mac->agm_Node.ln_Name = (STRPTR)(mac + 1);
   CopyMem(name, mac->agm_Node.ln_Name, namelen);
   mac->agm_Node.ln_Name[namelen] = '\0';
   mac->agm_Macro = macrostring;
   AddHead(&agf->agf_Macros, &mac->agm_Node);
   return TRUE;
}

/* Parse a writable node declaration and append its name and source position
 * to the file node list. ScanFile records the length at ENDNODE. Return NULL
 * when node allocation fails.
 */
static
struct AmigaGuideNode *
ParseNodeLine(Class *cl, Object *obj, struct AmigaGuideFile *agf,
	      STRPTR args, LONG linelen)
{
   struct AmigaGuideNode *agn;
   ULONG size = sizeof(struct AmigaGuideNode);
   STRPTR name;
   STRPTR ptr=args;

   if(*ptr == '"')
   {
      name = ++ptr;
      while(*ptr != '\0' && *ptr != '"' && *ptr != '\n')
	 ptr++;
   } else
   {
      name = ptr;
      while(*ptr != '\0' && *ptr != ' ' && *ptr != '\t' && *ptr != '\n')
	 ptr++;
   }
   *ptr++ = '\0';
   size += ptr - name;

   if((agn = AllocAGVec(cl, obj, size)) != NULL)
   {
      agn->agn_Node.ln_Name = (STRPTR) (agn + 1);
      strcpy(agn->agn_Node.ln_Name, name);

      /* CHECK: possible Flush(fh) ? */
#ifdef __AROS__
      /* stegerg: definitely needed for AROS */
      Flush(agf->agf_Handle);
#endif      
      agn->agn_Pos = DTIO_GetFilePosition(agf->agf_Handle) - linelen;
      agn->agn_File = agf;
      ++agf->agf_NodeCount;
      AddTail(&agf->agf_Nodes, &agn->agn_Node);

#if 0
      DB(("node found : %s\n",name));
      DB(("pos : %ld\n",agn->agn_Pos));
#endif
   }
   return agn;
}


/* Return FALSE if storing a macro fails; ScanFile owns failure propagation. */
static
BOOL ParseMacroLine(Class *cl, Object *obj,
                    struct AmigaGuideFile *agf, STRPTR args)
{
   STRPTR ptr  = args;
   STRPTR name = ptr;
   ULONG namelen;
   STRPTR macro;

   while(*ptr != '\0' && *ptr != ' ' && *ptr != '\t' && *ptr != '\n')
      ptr++;
   namelen = ptr - name;
   ptr = eatws(ptr);

   if(*ptr == '"')
      ptr++;
   macro = ptr;

   while(*ptr != '\0' && *ptr != '\n' && *ptr != '"')
   {
      if(*ptr == '\\' && ptr[1] != '\0')
	 if(*(++ptr) == '\n')
	    break;
      ptr++;
   }

   if(*ptr == '"' && ptr[1] != '\n' && ptr[1] != '\0')
   {
      ptr = eatws(++ptr);
      if(*ptr != '\n' && *ptr != '\0')
      {
	 while(*ptr != '\0' && *ptr != '\n')
	    ptr++;
	 *ptr = '\0';

#ifndef __AROS__ /* debug output requires sysbase */
	 DB(("Macro string wrong: \"%s\"!\n",macro));
#endif
	 macro = "";
	 ptr   = macro;
      }
   }

   if(macro == NULL)
      return FALSE;
   return AddMacro(cl, obj, agf, name, namelen, macro, ptr-macro);
}

/****** amigaguide.datatype/--commands-- ***********************************

    NAME
	AmigaGuide commands

    FUNCTION
        The following commands can be used within the global section of an
        AmigaGuide database.

    GLOBAL COMMANDS

        @$VER: <string> -- version string stored for the database.

        @(C) <string> -- Copyright notice for the AmigaGuide database

        @AMIGAGUIDE <name> -- sets the database name.

        @AUTHOR <string> -- string describing the author of this AmigaGuide
            database.
        @DATABASE <name> -- sets the database name, like @AMIGAGUIDE.

        @DNODE -- recognized but not implemented.

        @FONT <name> <size> -- specifies the font to be used for the whole
            AmigaGuide database.

        @HEIGHT <lines> -- specifies the nominal height in text lines, used
            to calculate DTA_NominalVert.

        @HELP <file/node> -- specifies the help file or node for this
            AmigaGuide database.

        @INDEX <file/node> -- specifies the index file or node for this
            AmigaGuide database.

        @MACRO <name> <macro> -- defines a macro for this AmigaGuide database.
            This macro can be used as a normal AmigaGuide attribute. It
            supports arguments which can be accessed through "$1", "$2", etc.
            Supports up to 10 arguments. Expansion is limited to 32
            active macro calls.

        @MASTER <file> -- recognized but ignored by the current datatype.

        @NODE <name> [<title>] -- defines a new node named <name> within the
            AmigaGuide database. The title is optional.

        @ONCLOSE <file> -- stores a database close-script name. The current
            datatype does not execute this command during disposal.

        @ONOPEN <file> -- submits a database open script to the ARexx port
            when the object is created (unless secure mode suppresses it).
            Failure to submit can abort creation; the script result is not
            awaited and cannot veto an already created object.

        @REM <string> -- comment line that is ignored.

        @REMARK <string> -- comment line that is ignored.

        @SMARTWRAP -- enables smart wrapping for all nodes in the database.

        @TAB <num> -- sets the default tab width in spaces (1 to 65535).
            Other values leave the existing width unchanged.

        @TOC <file/node> -- specifies the contents file or node for this
            AmigaGuide database.

        @WIDTH <chars> -- specifies the nominal width in characters, used
            to calculate DTA_NominalHoriz.

        @WORDWRAP -- enables word wrapping for all nodes in the database.

        @WORDDELIM -- specifies word-delimiter characters for this database.
            Default is "\t *-,<>()[]{};.\"". New for V50.

    NODE COMMANDS

        @ENDNODE -- indicates the end of a node.

        @FONT <name> <size> -- specifies the font to be used for this node.

        @HELP <file/node> -- specifies the help file or node for this node.

        @INDEX <file/node> -- specifies the index file or node for this node.

        @KEYWORDS <keywords> -- whitespace or comma separated list of keywords
            which are used to find this node during a DTM_GOTO method.

        @NEXT <file/node> -- specifies the next logical file or node for this
            node.

        @ONCLOSE <file> -- recognized for a node but not executed by the
            current node parser or navigation path.

        @ONOPEN <file> -- recognized for a node but not executed by the
            current node parser or navigation path.

        @PREV <file/node> -- specifies the previous logical file or node for
            this node.

        @REM <string> -- comment line that is ignored.

        @REMARK <string> -- comment line that is ignored.

        @SMARTWRAP -- turns smart-wrapping for this node on.

        @TAB <num> -- sets this node's tab width in spaces (1 to 65535).
            Other values leave the existing width unchanged.

        @TITLE <title> -- specifies the title for this node.

        @TOC <file/node> -- specifies the contents file or node for this node.

        @WORDWRAP -- enables word wrapping for this node.

    SEE ALSO
        --attributes--

******************************************************************************/

/* Read a full Guide line, distinguishing end-of-file from I/O failure.
 * Return 1 for a line, 0 for clean EOF, -1 for an I/O/allocation failure.
 * The supplied buffer remains caller-owned across growth and failure.
 */
static LONG ReadGuideLine(Class *cl, Object *obj, BPTR fh,
                          STRPTR *buffer, ULONG *capacity, ULONG *length)
{
   ULONG used = 0;

   for(;;)
   {
      UBYTE chr;
      LONG nread;

      if(used + 1 >= *capacity)
      {
         STRPTR next;
         ULONG newsize;
         if(*capacity > 0x7fffffffUL / 2)
         {
            SetIoErr(ERROR_NO_FREE_STORE);
            return -1;
         }
         newsize = *capacity * 2;
         next = AllocAGMem(cl, obj, newsize);
         if(next == NULL)
         {
            SetIoErr(ERROR_NO_FREE_STORE);
            return -1;
         }
         CopyMem(*buffer, next, used);
         FreeAGMem(cl, obj, *buffer, *capacity);
         *buffer = next;
         *capacity = newsize;
      }

      /* AROS FRead() may report an underlying Read() failure as zero.
       * Check the DOS error state before accepting end-of-file. */
      nread = FRead(fh, &chr, 1, 1);
      if(nread < 0)
         return -1;
      if(nread == 0)
      {
         if(IoErr() != 0)
            return -1;
         if(used == 0)
            return 0;
         (*buffer)[used] = '\0';
         *length = used;
         return 1;
      }
      (*buffer)[used++] = chr;
      (*buffer)[used] = '\0';
      if(chr == '\n')
      {
         *length = used;
         return 1;
      }
   }
}

/* Index a Guide file and capture its global/node metadata. TRUE means
 * clean EOF with no allocation or read errors. On FALSE ScanFailed is set;
 * callers must not expose or cache the partially scanned database. The
 * file handle stays with the owning AmigaGuideFile object in both cases.
 */
BOOL ScanFile(Class *cl, Object *obj, struct AmigaGuideFile *agf)
{
   CLASSBASE;
   STRPTR buf;
   ULONG capacity = AG_BUFSIZE_LINE;
   ULONG linelen = 0;
   LONG status;

   if((buf = AllocAGMem(cl, obj, capacity)) != NULL)
   {
      struct AmigaGuideNode *agn = NULL;
      BOOL global = TRUE;
      BPTR fh = agf->agf_Handle;
      STRPTR ptr;

      while((status = ReadGuideLine(cl, obj, fh, &buf, &capacity, &linelen)) > 0)
      {
         ptr = buf;
	 if(*ptr == '@' && ptr[1] != '{')
	 {
	    ptr++;

	    if(global)
	    {
	       STRPTR args = NULL;
	       LONG val = 0;

	       switch(GetGlobalCommand(cb, ptr, &args))
	       {
	       case CMD_NODE:
		  global = FALSE; /* first node terminates global section */
		  agn = ParseNodeLine(cl, obj, agf, args, linelen);
                  if(agn == NULL)
                  {
                     SetIoErr(ERROR_NO_FREE_STORE);
                     status = -1;
                  }
		  break;
	       case CMD_MACRO:
                  if(!ParseMacroLine(cl, obj, agf, args))
                     status = -1;
		  break;
	       case CMD_HELP:
		  if((agf->agf_Help = CopyAGString(cl, obj, args)) == NULL)
		  {
		     SetIoErr(ERROR_NO_FREE_STORE);
		     status = -1;
		  }
		  break;
	       case CMD_INDEX:
		  if((agf->agf_Index = CopyAGString(cl, obj, args)) == NULL)
		  {
		     SetIoErr(ERROR_NO_FREE_STORE);
		     status = -1;
		  }
		  break;
	       case CMD_TOC:
		  if((agf->agf_TOC = CopyAGString(cl, obj, args)) == NULL)
		  {
		     SetIoErr(ERROR_NO_FREE_STORE);
		     status = -1;
		  }
		  break;
	       case CMD_COPYRIGHT:
		  if((agf->agf_Copyright = CopyAGString(cl, obj, args)) == NULL)
		  {
		     SetIoErr(ERROR_NO_FREE_STORE);
		     status = -1;
		  }
		  break;
	       case CMD_VERSION:
		  if((agf->agf_Version = CopyAGString(cl, obj, args)) == NULL)
		  {
		     SetIoErr(ERROR_NO_FREE_STORE);
		     status = -1;
		  }
		  break;
	       case CMD_AUTHOR:
		  if((agf->agf_Author = CopyAGString(cl, obj, args)) == NULL)
		  {
		     SetIoErr(ERROR_NO_FREE_STORE);
		     status = -1;
		  }
		  break;
	       case CMD_DATABASE:
		  if((agf->agf_Name = CopyAGString(cl, obj, args)) == NULL)
		  {
		     SetIoErr(ERROR_NO_FREE_STORE);
		     status = -1;
		  }
		  break;
	       case CMD_FONT:
                  if((agf->agf_Font = CopyAGString(cl, obj, args)) == NULL)
                  {
                     SetIoErr(ERROR_NO_FREE_STORE);
                     status = -1;
                  }
                  if(status >= 0)
                     DB(("global font: %s\n", agf->agf_Font));
		  break;
               case CMD_WORDDELIM:
                  if((agf->agf_WordDelim = CopyAGString(cl, obj, args)) == NULL)
                  {
                     SetIoErr(ERROR_NO_FREE_STORE);
                     status = -1;
                  }
                  break;
	       case CMD_MASTER:
		  break;
	       case CMD_ONCLOSE:
                  if((agf->agf_OnClose = CopyAGString(cl, obj, args)) == NULL)
                  {
                     SetIoErr(ERROR_NO_FREE_STORE);
                     status = -1;
                  }
		  break;
	       case CMD_ONOPEN:
                  if((agf->agf_OnOpen = CopyAGString(cl, obj, args)) == NULL)
                  {
                     SetIoErr(ERROR_NO_FREE_STORE);
                     status = -1;
                  }
		  break;
               case CMD_WIDTH:
		  if(StrToLong(args, &val) > 0)
		     agf->agf_Width = val;
                  break;
               case CMD_HEIGHT:
		  if(StrToLong(args, &val) > 0)
		     agf->agf_Height = val;
                  break;
	       case CMD_REMARK:
		  break;
	       case CMD_WORDWRAP:
		  DB(("set wordwrap !\n"));
		  agf->agf_Flags.WordWrap  = TRUE;
		  break;
	       case CMD_SMARTWRAP:
		  DB(("set smartwrap !\n"));
		  agf->agf_Flags.SmartWrap = TRUE;
		  break;
	       case CMD_TAB:
		  if(StrToLong(args, &val) > 0 && val > 0 && val <= 65535)
		     agf->agf_TabWidth = val;
                  DB(("gloval tabwidth=%ld\n", agf->agf_TabWidth));
		  break;
	       default:
		  DB(("\"%s\" unknown command!\n",ptr));
	       }
	    } else if(!Strnicmp(ptr, "node", 4) &&
                    (ptr[4] == ' ' || ptr[4] == '\t' ||
                     ptr[4] == '\n' || ptr[4] == '\0'))
	    {
	       ptr += 4;
	       ptr = eatws(ptr);

	       agn = ParseNodeLine(cl, obj, agf, ptr, linelen);
               if(agn == NULL)
               {
                  SetIoErr(ERROR_NO_FREE_STORE);
                  status = -1;
               }
	    } else if(agn != NULL)
	    {
	       STRPTR args = NULL;

	       switch(GetNodeCommand(cb, ptr, &args))
	       {
	       case CMD_ENDNODE:
		  /* CHECK: possible Flush(fh); ? */
		  /* calculate length of node */
#ifdef __AROS__
      	    	  /* stegerg: definitely needed for AROS */
		  Flush(fh);
#endif
		  agn->agn_Length = DTIO_GetFilePosition(fh) - agn->agn_Pos - linelen - 1;
		  agn = NULL;
		  break;
	       case CMD_KEYWORDS:
		  if((agn->agn_Keywords = CopyAGString(cl, obj, args)) == NULL)
		  {
		     SetIoErr(ERROR_NO_FREE_STORE);
		     status = -1;
		  }
		  break;
               case CMD_FONT:
                  if((agn->agn_Font = CopyAGString(cl, obj, args)) == NULL)
                  {
                     SetIoErr(ERROR_NO_FREE_STORE);
                     status = -1;
                  }
                  if(status >= 0)
                     DB(("node font: %s\n", agn->agn_Font));
                  break;
	       }
	    }
	 }
         /* Do not treat a partial database as a successful scan. */
         if(status < 0)
            break;
      }

      FreeAGMem(cl, obj, buf, capacity);
      if(status != 0)
         agf->agf_Flags.ScanFailed = TRUE;
      return status == 0;
   }
   agf->agf_Flags.ScanFailed = TRUE;
   SetIoErr(ERROR_NO_FREE_STORE);
   return FALSE;
}

