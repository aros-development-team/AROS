/*
    Copyright (C) 1995-2027, The AROS Development Team. All rights reserved.

    Desc: Internal types and stuff for dos
*/
#ifndef DOS_INTERN_H
#define DOS_INTERN_H

#include <aros/system.h>
#include <bootconsole.h>
#include <exec/io.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/exall.h>
#include <dos/dosextens.h>
#include <dos/dosasl.h>
#include <dos/filehandler.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/utility.h>

#include "fs_driver.h"

#include <libraries/security.h>
#include <proto/security.h>

/*
 * These bases are historically placed in public portion of DOSBase.
 * We won't change this.
 */
#undef TimerBase
#define TimerBase (DOSBase->dl_TimeReq->tr_node.io_Device)
#undef UtilityBase
#define UtilityBase (DOSBase->dl_UtilityBase)

/* Needed for close() */
#define expunge() \
AROS_LC0(BPTR, expunge, struct DosLibrary *, DOSBase, 3, Dos)

#define RDAF_ALLOCATED_BY_READARGS (1L << 31)

/* BCPL compatibility: At least LONG alignment required */

/* Load verification: with "verifyloads" on the boot command line, every
   block the ELF loader reads is read again and compared. Debug builds only. */
#if DEBUG > 0
#define DOS_VERIFYLOADS
#endif

struct IntDosBase
{
    struct DosLibrary           pub;
    struct Library              *debugBase;
    struct RootNode             rootNode  __attribute__((aligned(4)));
    struct ErrorString          errors  __attribute__((aligned(4)));
    struct SignalSemaphore      segsem;
    struct List                 segdata;
    struct SignalSemaphore      devprocsem;
    struct DevProcUse           *devprocs;      /* DevProcs that refer to an assign (devproc.c) */
    struct MinList              running;        /* struct RunningCommand, protected by segsem */
    struct Library              *securityBase;  /* security.library, only when resident in ROM */
#ifdef __arm__
    ULONG                       arm_Arch; /* ARM-specific info for ELF loader */
    BOOL                        arm_VFP;
    BOOL                        arm_VFP_v3;
#endif
#if defined(DOS_VERIFYLOADS)
    /* Last, so a file with its own DEBUG setting sees the same offsets */
    BOOL                        verifyLoads;
#endif
};

#define IDosBase(base) ((struct IntDosBase *)base)
#if defined(DOS_VERIFYLOADS)
#define VERIFY_LOADS(base) ((base) != NULL && IDosBase(base)->verifyLoads)
#endif
#define DebugBase IDosBase(DOSBase)->debugBase
/* Multi-user support: NULL unless security.library is part of the ROM */
#define secBase IDosBase(DOSBase)->securityBase
#define SECURITY_ACTIVE (IDosBase(DOSBase)->securityBase != NULL)

struct DAList
{
    STRPTR *ArgBuf;
    UBYTE  *StrBuf;
    STRPTR *MultVec;
    BOOL    FreeRDA;
};

#ifndef EOF
#define EOF -1
#endif
#include <dos_platform.h>
#ifndef PROC_STACKSIZE
#define PROC_STACKSIZE AROS_STACKSIZE
#endif
#ifndef PROC_MINSTACKSIZE
#define PROC_MINSTACKSIZE PROC_STACKSIZE
#endif
#ifndef IOBUFSIZE
#define IOBUFSIZE 4096
#endif

struct vfp
{
    BPTR               file;
    LONG               count;
    struct DosLibrary *DOSBase;
};

/* fh_Flags. The flags are AROS specific and therefore PRIVATE.. */
#include "dos_fhflags.h"

#define FPUTC(f,c) \
(((struct FileHandle *)BADDR(f))->fh_Flags&FHF_WRITE&& \
 ((struct FileHandle *)BADDR(f))->fh_Pos<((struct FileHandle *)BADDR(f))->fh_End? \
*((struct FileHandle *)BADDR(f))->fh_Pos++=c,0:FPutC(f,c))

#define DOS_FH_MAGIC    AROS_MAKE_ID('F','h','n','d')
#define ISFILEHANDLE(f) \
    ((((struct FileHandle *)BADDR(f))->fh_Func2) == DOS_FH_MAGIC)

/* Softlink handling */
STRPTR ResolveSoftlink(BPTR cur, struct DevProc *dvp, CONST_STRPTR name, struct DosLibrary *DOSBase);
LONG RootDir(struct DevProc *dvp, struct DosLibrary *DOSBase);
/* Retry an operation that ran into a soft link on the link's target (lock.c) */
typedef LONG (*SoftlinkFunc)(CONST_STRPTR name, LONG accessMode, APTR handle, LONG soft_nesting, struct DosLibrary *DOSBase);
LONG FollowSoftlink(BPTR cur, struct DevProc *dvp, CONST_STRPTR name, SoftlinkFunc func,
    LONG accessMode, APTR handle, LONG soft_nesting, struct DosLibrary *DOSBase);

/* DevProcs and the assigns they refer to (devproc.c) */
BOOL devproc_use(const struct DevProc *dp, struct DosList *dl, struct DosLibrary *DOSBase);
BPTR devproc_setlock(const struct DevProc *dp, BPTR lock, struct DosLibrary *DOSBase);
void devproc_free(struct DevProc *dp, struct DosLibrary *DOSBase);
void assign_unlock(BPTR lock, struct DosLibrary *DOSBase);
void assign_free(struct DosList *dl, struct DosLibrary *DOSBase);

/* Packet I/O */
struct DosPacket *allocdospacket(void);
void freedospacket(struct DosPacket *dp);
SIPTR dopacket(SIPTR *res2, struct MsgPort *port, LONG action, SIPTR arg1, SIPTR arg2, SIPTR arg3, SIPTR arg4, SIPTR arg5, SIPTR arg6, SIPTR arg7);
void internal_SendPkt(struct DosPacket *dp, struct MsgPort *port, struct MsgPort *replyport);
struct DosPacket *internal_WaitPkt(struct MsgPort *msgPort);
void internal_ReplyPkt(struct DosPacket *dp, struct MsgPort *replyPort, SIPTR res1, LONG res2);
SIPTR handleNIL(LONG action, SIPTR arg1, SIPTR arg2, SIPTR arg3);

/* dopacket() with arg6 and arg7 zero, which is all that C callers need */
SIPTR dopacket5f(SIPTR *res2, struct MsgPort *port, LONG action, SIPTR arg1, SIPTR arg2, SIPTR arg3, SIPTR arg4, SIPTR arg5);
/* dopacket() without res2 and with arg3 to arg7 zero */
SIPTR dopacket2f(struct MsgPort *port, LONG action, SIPTR arg1, SIPTR arg2);

#define dopacket5(base, res2, port, action, arg1, arg2, arg3, arg4, arg5) dopacket5f(res2, port, action, (SIPTR)(arg1), (SIPTR)(arg2), (SIPTR)(arg3), (SIPTR)(arg4), (SIPTR)(arg5))
#define dopacket4(base, res2, port, action, arg1, arg2, arg3, arg4)       dopacket5f(res2, port, action, (SIPTR)(arg1), (SIPTR)(arg2), (SIPTR)(arg3), (SIPTR)(arg4), 0)
#define dopacket3(base, res2, port, action, arg1, arg2, arg3)             dopacket5f(res2, port, action, (SIPTR)(arg1), (SIPTR)(arg2), (SIPTR)(arg3), 0, 0)
#define dopacket2(base, res2, port, action, arg1, arg2)                   dopacket5f(res2, port, action, (SIPTR)(arg1), (SIPTR)(arg2), 0, 0, 0)
#define dopacket1(base, res2, port, action, arg1)                         dopacket5f(res2, port, action, (SIPTR)(arg1), 0, 0, 0, 0)
#define dopacket0(base, res2, port, action)                               dopacket5f(res2, port, action, 0, 0, 0, 0, 0)
/* The same for callers that do not want res2 */
#define dopacket2n(base, port, action, arg1, arg2)                        dopacket2f(port, action, (SIPTR)(arg1), (SIPTR)(arg2))
#define dopacket1n(base, port, action, arg1)                              dopacket2f(port, action, (SIPTR)(arg1), 0)
#define dopacket0n(base, port, action)                                    dopacket2f(port, action, 0, 0)

#ifdef __mc68000
extern void BCPL_Fixup(struct Process *me);
extern struct DosPacket *BCPL_WaitPkt(struct Process *me);
#else
#define BCPL_Fixup(p) do { } while (0)
#endif

ULONG CallEntry(STRPTR argptr, ULONG argsize, LONG_FUNC entry, struct Process *me);

/*
 * A RunCommand() that has not returned yet. The command can give its own
 * seglist to a new process (NP_Seglist with NP_Entry), as a program does that
 * detaches itself. When that process ends first, RunCommand() unloads the
 * seglist, because the command still runs code of it.
 */
struct RunningCommand
{
    struct MinNode  rc_Node;
    struct Process *rc_Process;
    struct MinList  rc_Held;    /* struct HeldSegList */
};

struct HeldSegList
{
    struct MinNode  hs_Node;
    BPTR            hs_SegList;
    BOOL            hs_Unload;  /* the process that owned it has ended */
};

BOOL internal_HoldSegList(BPTR seglist, struct DosLibrary *DOSBase);
void internal_UnLoadProcessSeg(BPTR seglist, struct DosLibrary *DOSBase);

struct MsgPort *RunHandler(struct DeviceNode *deviceNode, const char *path, struct DosLibrary *DOSBase);
BOOL namefrom_internal(struct DosLibrary *DOSBase, BPTR lock, STRPTR buffer, LONG length);

/* Platform-overridable boot sequence */
void __dos_Boot(struct DosLibrary *DOSBase, ULONG BootFlags, UBYTE Flags);
BOOL __dos_IsBootable(struct DosLibrary *DOSBase, BPTR Lock);

/* Cli dependent SetProgramName() for use in CreateNewProc() */
BOOL internal_SetProgramName(struct CommandLineInterface *cli,
    CONST_STRPTR name, struct DosLibrary *DOSBase);
/* Store a C string in / fetch one from a BSTR field of the CLI structure */
BOOL internal_SetCliString(BSTR dest, CONST_STRPTR name);
BOOL internal_GetCliString(struct Process *me, BSTR src, STRPTR buf, LONG len);
/* Duplicate a cli_CommandDir BPTR list */
BPTR internal_CopyPath(BPTR boldpath, struct DosLibrary * DOSBase);


/* Pattern matching function used by MatchPattern() and MatchPatternNoCase() */
BOOL patternMatch(CONST_STRPTR pat, CONST_STRPTR str, BOOL useCase,
                  struct DosLibrary *DOSBase);

/* Pattern parsing function used by ParsePattern() and ParsePatternNoCase() */
LONG patternParse(CONST_STRPTR Source, STRPTR Dest, LONG DestLength,
    BOOL useCase, struct DosLibrary *DOSBase);


LONG InternalSeek
( 
    struct FileHandle *fh, 
    LONG               position, 
    LONG               mode, 
    struct DosLibrary *DOSBase 
);
LONG InternalFlush( struct FileHandle *fh, struct DosLibrary *DOSBase );

                  
/* match_misc.c */

struct AChain *Match_AllocAChain(LONG extrasize, struct DosLibrary *DOSBase);
void Match_FreeAChain(struct AChain *ac, struct DosLibrary *DOSBase);
LONG Match_BuildAChainList(CONST_STRPTR pattern, struct AnchorPath *ap,
                           struct AChain **retac, struct DosLibrary *DOSBase);
LONG Match_MakeResult(struct AnchorPath *ap, struct DosLibrary *DOSBase);

void addprocesstoroot(struct Process * , struct DosLibrary *);
void removefromrootnode(struct Process *, struct DosLibrary *);

struct marker
{
    UBYTE type; /* 0: Split 1: MP_NOT */
    CONST_STRPTR pat; /* Pointer into pattern */
    CONST_STRPTR str; /* Pointer into string */
};

struct markerarray
{
    struct markerarray *next;
    struct markerarray *prev;
    struct marker marker[128];
};

/* Used by patternMatch() only; marker_next() is in patternmatching.c */
#define PUSH(t,p,s)                                                     \
{                                                                       \
    if(macnt==128)                                                      \
    {                                                                   \
        struct markerarray *manext = marker_next(macur);                \
        if(manext==NULL)                                                \
            ERROR(ERROR_NO_FREE_STORE);                                 \
        macur=manext;                                                   \
        macnt=0;                                                        \
    }                                                                   \
    macur->marker[macnt].type=(t);                                      \
    macur->marker[macnt].pat=(p);                                       \
    macur->marker[macnt].str=(s);                                       \
    macnt++;                                                            \
}

#define POP(t,p,s)                      \
{                                       \
    macnt--;                            \
    if(macnt<0)                         \
    {                                   \
        macnt=127;                      \
        macur=macur->prev;              \
        if(macur==NULL)                 \
            ERROR(0);                   \
    }                                   \
    (t)=macur->marker[macnt].type;      \
    (p)=macur->marker[macnt].pat;       \
    (s)=macur->marker[macnt].str;       \
}

#define MP_ESCAPE               0x81 /* Before characters in [0x81;0x8a] */
#define MP_MULT                 0x82 /* _#(_a) */
#define MP_MULT_END             0x83 /* #(a_)_ */
#define MP_NOT                  0x84 /* _~(_a) */
#define MP_NOT_END              0x85 /* ~(a_)_ */
#define MP_OR                   0x86 /* _(_a|b) */
#define MP_OR_NEXT              0x87 /* (a_|_b) */
#define MP_OR_END               0x88 /* (a|b_)_ */
#define MP_SINGLE               0x89 /* ? */
#define MP_ALL                  0x8a /* #? or * */
#define MP_SET                  0x8b /* _[_ad-g] */
#define MP_NOT_SET              0x8c /* _[~_ad-g] */
#define MP_DASH                 0x8d /* [ad_-g_] */
#define MP_SET_END              0x8e /* [ad-g_]_ */

/* Whether MatchFirst/MatchNext/MatchEnd in case of the base
   AChain should just take the currentdir lock pointer, or
   make a real duplicate with DupLock() */

#define MATCHFUNCS_NO_DUPLOCK   0

#define  __is_task(task)  (((struct Task *)task)->tc_Node.ln_Type == NT_TASK)
#define  __is_process(task)  (((struct Task *)task)->tc_Node.ln_Type == NT_PROCESS)

struct seginfo
{
    struct MinNode node;
    APTR           addr;
    char           name[32];
};

struct debug_segnode
{
    struct MinNode node;
    UBYTE          name[200];
    BPTR           seglist;
    IPTR           start_address; // start address of loaded executable segment
    struct MinList seginfos;
};

struct InternalExAllControl
{
    struct ExAllControl   eac;
    /* Used for ExAll emulation. If non null, it means
       ExAll emulation is being performed.  */
    struct FileInfoBlock *fib;
};    


typedef struct FileHandle* FileHandlePtr;

void vbuf_free(FileHandlePtr fh);
APTR vbuf_alloc(FileHandlePtr fh, STRPTR buf, ULONG size);
BOOL vbuf_inject(BPTR fh, CONST_STRPTR argptr, ULONG argsize);
LONG vbuf_fetch(BPTR file, UBYTE * buffer, ULONG fetchsize, struct DosLibrary *DOSBase);

LONG FWriteChars(BPTR file, CONST UBYTE* buffer, ULONG length, struct DosLibrary *DOSBase);


#ifdef AROS_FAST_BSTR

#define CMPBSTR(x, y)       Stricmp(BADDR(x), BADDR(y))
#define CMPNICBSTR(x, y, n) Strnicmp(x, BADDR(y), n)
#define BSTR2C(s)           ((STRPTR)BADDR(s))
#define FreeCSTR(s)

#else

BOOL CMPBSTR(BSTR, BSTR);
BOOL CMPNICBSTR(CONST_STRPTR, BSTR, UBYTE);
char *BSTR2C(BSTR);

#define FreeCSTR(s) FreeVec(s)

#endif

#ifdef AROS_FAST_BSTR
#define C2BSTR(x)       ((char *)(x))
#define FREEC2BSTR(x)   do { } while (0)
#define CMPCBSTR(a,b)   strcmp(a,b)
#define CMPICBSTR(a,b)  Stricmp(a,b)
#else
BSTR C2BSTR(CONST_STRPTR);
#define FREEC2BSTR(bstr) FreeVec(BADDR(bstr))
BOOL CMPCBSTR(CONST_STRPTR, BSTR);
BOOL CMPICBSTR(CONST_STRPTR, BSTR);
#endif

void fixfib(struct FileInfoBlock*);

struct PacketHelperStruct
{
        BSTR name;
        struct MsgPort *port;
        BPTR lock;
        struct DevProc *dp;
};

BOOL getpacketinfo(struct DosLibrary *DOSBase, CONST_STRPTR, struct PacketHelperStruct*);
BOOL getdevpacketinfo(struct DosLibrary *DOSBase, CONST_STRPTR devname, CONST_STRPTR name, struct PacketHelperStruct *phs);
void freepacketinfo(struct DosLibrary *DOSBase, struct PacketHelperStruct*);
/* Send a packet about the object 'name' to its handler (packethelper.c) */
SIPTR pathpacket(struct DosLibrary *DOSBase, CONST_STRPTR name, LONG action, BOOL lead, SIPTR a, SIPTR b);

/* The LockDosList() flags for di_DevLock, di_EntryLock and di_DeleteLock,
 * in that order (lockdoslist.c) */
extern const UBYTE Dos_ListLockFlags[3];

/* Assign helpers (assignlock.c, assignlate.c): install 'newdl' in place of
 * any assign called 'name', or create and install an assign of 'type' that
 * holds a copy of 'path' */
BOOL assign_path(CONST_STRPTR name, CONST_STRPTR path, LONG type, struct DosLibrary *DOSBase);

#ifndef __SRCFILENAME__
#define __SRCFILENAME__ __FILE__
#endif /* !__SRCFILENAME__ */

/* Reports a damaged FileLock on the debug output (unlock.c) */
void dos_BogusFileLock(struct FileLock *fl, const char *func, const char *file, int line);

#define ASSERT_VALID_FILELOCK(lock) do { \
        struct FileLock *fl = BADDR(lock); \
        if (fl && fl->fl_Access != SHARED_LOCK && fl->fl_Access != EXCLUSIVE_LOCK) { \
            dos_BogusFileLock(fl, __func__, __SRCFILENAME__, __LINE__); \
        } \
    } while (0);

/* Shell utilities */
BPTR internal_OpenBootConsole(BOOL quiet, struct BootConsole *state,
    struct DosLibrary *DOSBase);
void internal_CloseBootConsole(struct BootConsole *state,
    struct DosLibrary *DOSBase);
BPTR internal_OpenConsoleOutput(struct DosLibrary *DOSBase);
#define BOOT_CONSOLE_NAME "CON:////AROS/AUTO/CLOSE/SMART/BOOT"
BPTR findseg_cli(BOOL isBoot, struct DosLibrary *DOSBase);
#ifdef DOS_REUSE_BOOT_PROCESS
LONG internal_RunBootShell(BPTR shellseg, BPTR sis, BPTR sos, BPTR script, struct DosLibrary *DOSBase);
#endif

BPTR findseg_shell(BOOL isBoot, struct DosLibrary *DOSBase);

/* Helper for IN:, OUT:, ERR:, STDIN:, STDOUT:, STDERR:
 */
BOOL pseudoLock(CONST_STRPTR name, LONG lockMode, BPTR *lock, LONG *ret, struct DosLibrary *DOSBase);

#endif /* DOS_INTERN_H */
