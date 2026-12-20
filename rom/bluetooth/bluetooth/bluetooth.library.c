/*
 *----------------------------------------------------------------------------
 *                     bluetooth.library main file
 *----------------------------------------------------------------------------
 *
 * The Bluetooth host stack for AROS. Structure and conventions follow
 * poseidon.library (Chris Hodges) so that the two stacks can be maintained
 * side by side; the locking, memory, string, event and configuration code
 * is a direct port.
 */

#include "debug.h"

#include "bluetooth.library.h"

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>
#include <proto/btclass.h>
#include <proto/timer.h>

#include <string.h>

#ifdef __AROS__
#include <aros/bootloader.h>
#include <proto/bootloader.h>
#endif

#define NewList(list) NEWLIST(list)

#define min(x,y) (((x) < (y)) ? (x) : (y))
#define max(x,y) (((x) > (y)) ? (x) : (y))

/* Static data */
const char GM_UNIQUENAME(libname)[]     = MOD_NAME_STRING;

#define BtClsBase bc->bc_ClassBase
#define DOSBase BluetoothBase->bt_DosBase
#define TimerBase BluetoothBase->bt_TimerIOReq.tr_node.io_Device

/* LibInit */
static int GM_UNIQUENAME(libInit)(LIBBASETYPEPTR BluetoothBase)
{
    KPRINTF(10, ("libInit BluetoothBase: 0x%p SysBase: 0x%p\n",
                 BluetoothBase, SysBase));

    BluetoothBase->bt_StackInit = FALSE;
    BluetoothBase->bt_UtilityBase = (struct UtilityBase *) OpenLibrary("utility.library", 39);

#define UtilityBase BluetoothBase->bt_UtilityBase

    if (UtilityBase) {
#ifdef __AROS__
        APTR BootLoaderBase = OpenResource("bootloader.resource");

        if (BootLoaderBase) {
            struct List *args = GetBootInfo(BL_Args);

            if (args) {
                struct Node *node;

                for (node = args->lh_Head; node->ln_Succ; node = node->ln_Succ) {
                    if (stricmp(node->ln_Name, "btdebug") == 0) {
                        BluetoothBase->bt_Flags |= BTF_KLOG;
                    } else if (stricmp(node->ln_Name, "btlehost") == 0) {
                        /* never hand LE reconnects to the controller's lists */
                        BluetoothBase->bt_Flags |= BTF_LEHOSTSCAN;
                    } else if (stricmp(node->ln_Name, "btlesc") == 0) {
                        /* offer LE Secure Connections (opt-in until proven) */
                        BluetoothBase->bt_Flags |= BTF_LESC;
                    }
                }
            }
        }
#endif

        NewList(&BluetoothBase->bt_Hardware);
        NewList(&BluetoothBase->bt_Classes);
        NewList(&BluetoothBase->bt_FirmwareLoaders);
        InitSemaphore(&BluetoothBase->bt_FirmwareLock);
        NewList(&BluetoothBase->bt_ErrorMsgs);
        NewList(&BluetoothBase->bt_EventHooks);
        memset(&BluetoothBase->bt_EventReplyPort, 0, sizeof(BluetoothBase->bt_EventReplyPort));
        BluetoothBase->bt_EventReplyPort.mp_Flags = PA_IGNORE;
        NewList(&BluetoothBase->bt_EventReplyPort.mp_MsgList);
        NewList(&BluetoothBase->bt_ConfigRoot);
        NewList(&BluetoothBase->bt_AlienConfigs);

        NewList(&BluetoothBase->bt_DeadlockDebug);
        NewList(&BluetoothBase->bt_ServiceRecords);
        NewList(&BluetoothBase->bt_GattNotifications);
        InitSemaphore(&BluetoothBase->bt_GattLock);
        BluetoothBase->bt_NextRecordHandle = 0x00010000;
        BluetoothBase->bt_NextGattHandle = 0x0001;

        InitSemaphore(&BluetoothBase->bt_ReentrantLock);

        if((BluetoothBase->bt_MemPool = CreatePool(MEMF_CLEAR|MEMF_PUBLIC|MEMF_SEM_PROTECTED, 16384, 1024))) {
            if((BluetoothBase->bt_SemaMemPool = CreatePool(MEMF_CLEAR|MEMF_PUBLIC, 16*sizeof(struct BtReadLock), sizeof(struct BtBorrowLock)))) {
                bInitSem(BluetoothBase, &BluetoothBase->bt_Lock, "BTBase");
                bInitSem(BluetoothBase, &BluetoothBase->bt_ConfigLock, "ConfigLock");
                KPRINTF(20, ("libInit: Done!\n"));
                return TRUE;
            }
            DeletePool(BluetoothBase->bt_MemPool);
        } else {
            KPRINTF(20, ("libInit: CreatePool() failed!\n"));
        }
        CloseLibrary((struct Library *) UtilityBase);
    } else {
        KPRINTF(20, ("libInit: OpenLibrary(\"utility.library\", 39) failed!\n"));
    }
    return FALSE;
}

/* LibOpen */
static int GM_UNIQUENAME(libOpen)(LIBBASETYPEPTR BluetoothBase)
{
    struct BtIFFContext *pic;

    KPRINTF(10, ("libOpen BluetoothBase: 0x%p\n", BluetoothBase));
    ObtainSemaphore(&BluetoothBase->bt_ReentrantLock);
    if(!BluetoothBase->bt_StackInit) {
        BluetoothBase->bt_TimerIOReq.tr_node.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        BluetoothBase->bt_TimerIOReq.tr_node.io_Message.mn_ReplyPort    = NULL;
        BluetoothBase->bt_TimerIOReq.tr_node.io_Message.mn_Length       = sizeof(struct timerequest);
        if(!OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *) &BluetoothBase->bt_TimerIOReq, 0)) {
            BluetoothBase->bt_TimerIOReq.tr_node.io_Message.mn_Node.ln_Name = "Bluetooth";
            BluetoothBase->bt_TimerIOReq.tr_node.io_Command = TR_ADDREQUEST;

            BluetoothBase->bt_ReleaseVersion = RELEASEVERSION;
            BluetoothBase->bt_OSVersion = MAKE_ID('A','R','O','S');

            pic = bAllocForm(BluetoothBase, NULL, IFFFORM_BTCFG);
            if((BluetoothBase->bt_GlobalCfg = btAllocVec(sizeof(struct BtGlobalCfg)))) {
                struct BtGlobalCfg *bgc = BluetoothBase->bt_GlobalCfg;
                bgc->bgc_ChunkID = AROS_LONG2BE(IFFCHNK_GLOBALCFG);
                bgc->bgc_Length = AROS_LONG2BE(sizeof(struct BtGlobalCfg)-8);
                bgc->bgc_LogInfo = TRUE;
                bgc->bgc_LogWarning = TRUE;
                bgc->bgc_LogError = TRUE;
                bgc->bgc_LogFailure = TRUE;
                bgc->bgc_BootDelay = 0;
                bgc->bgc_SubTaskPri = 5;
                bgc->bgc_PopupDeviceNew = BGCP_NEVER;
                bgc->bgc_PopupDeviceGone = FALSE;
                bgc->bgc_PopupPairing = TRUE;
                bgc->bgc_PopupCloseDelay = 5;
                bgc->bgc_PopupActivateWin = FALSE;
                bgc->bgc_PopupWinToFront = TRUE;
                bgc->bgc_Discoverable = FALSE;
                bgc->bgc_Connectable = TRUE;
                bgc->bgc_DiscoveryTime = 12;
                bgc->bgc_AutoConnect = TRUE;
                bgc->bgc_LocalName[0] = 0;
                bgc->bgc_PrefsVersion = 0; // is updated on writing
                BluetoothBase->bt_ConfigRead = FALSE;
                if(pic) {
                    pic = bAllocForm(BluetoothBase, pic, IFFFORM_BTSTACKCFG);
                    if(pic) {
                        bAddCfgChunk(BluetoothBase, pic, BluetoothBase->bt_GlobalCfg);
                    }
                }

                {
                    STRPTR tmpstr;
                    tmpstr = btCopyStr((STRPTR) VERSION_STRING);
                    if(tmpstr) {
                        tmpstr[strlen(tmpstr)-2] = 0;
                        btAddErrorMsg(RETURN_OK, (STRPTR) GM_UNIQUENAME(libname), "Welcome to %s (%p)!", tmpstr, BluetoothBase->bt_ReleaseVersion);
                        btFreeVec(tmpstr);
                    } else {
                        btAddErrorMsg(RETURN_OK, (STRPTR) GM_UNIQUENAME(libname), "Welcome to %s", VERSION_STRING);
                    }
                }

                KPRINTF(10, ("libOpen: Ok\n"));
                BluetoothBase->bt_StackInit = TRUE;
                ReleaseSemaphore(&BluetoothBase->bt_ReentrantLock);
                bStartEventHandler(BluetoothBase);

                return TRUE;
            } else {
                KPRINTF(20, ("libOpen: No memory for cfg!\n"));
            }
        } else {
            KPRINTF(20, ("libOpen: OpenDevice(timer.device) failed!\n"));
        }
        ReleaseSemaphore(&BluetoothBase->bt_ReentrantLock);
        return FALSE;
    }
    ReleaseSemaphore(&BluetoothBase->bt_ReentrantLock);
    KPRINTF(5, ("libOpen: openCnt = %ld\n", BluetoothBase->bt_Library.lib_OpenCnt));
    return TRUE;
}

int GM_UNIQUENAME(libExpunge)(LIBBASETYPEPTR BluetoothBase)
{
    struct BtHardware *bth = (struct BtHardware *) BluetoothBase->bt_Hardware.lh_Head;
    struct BtClass *bc = (struct BtClass *) BluetoothBase->bt_Classes.lh_Head;
    struct BtErrorMsg *bem = (struct BtErrorMsg *) BluetoothBase->bt_ErrorMsgs.lh_Head;
    struct BtIFFContext *pic = (struct BtIFFContext *) BluetoothBase->bt_ConfigRoot.lh_Head;
    KPRINTF(10, ("libExpunge BluetoothBase: 0x%p\n", BluetoothBase));
    while(bth->bth_Node.ln_Succ) {
        btRemHardware(bth);
        bth = (struct BtHardware *) BluetoothBase->bt_Hardware.lh_Head;
    }
    while(bc->bc_Node.ln_Succ) {
        btRemClass(bc);
        bc = (struct BtClass *) BluetoothBase->bt_Classes.lh_Head;
    }
    while(bem->bem_Node.ln_Succ) {
        btRemErrorMsg(bem);
        bem = (struct BtErrorMsg *) BluetoothBase->bt_ErrorMsgs.lh_Head;
    }

    while(pic->bic_Node.ln_Succ) {
        bFreeForm(BluetoothBase, pic);
        pic = (struct BtIFFContext *) BluetoothBase->bt_ConfigRoot.lh_Head;
    }

    bStopPopup(BluetoothBase);
    if(BluetoothBase->bt_EventHandler.bh_Task) {
        BluetoothBase->bt_EventHandler.bh_ReadySignal = SIGB_SINGLE;
        BluetoothBase->bt_EventHandler.bh_ReadySigTask = FindTask(NULL);
        Signal(BluetoothBase->bt_EventHandler.bh_Task, SIGBREAKF_CTRL_C);
        while(BluetoothBase->bt_EventHandler.bh_Task) {
            Wait(1L<<BluetoothBase->bt_EventHandler.bh_ReadySignal);
        }
        BluetoothBase->bt_EventHandler.bh_ReadySigTask = NULL;
    }
    bGarbageCollectEvents(BluetoothBase);

    if(BluetoothBase->bt_StackInit) {
        CloseDevice((struct IORequest *) &BluetoothBase->bt_TimerIOReq);
    }
    DeletePool(BluetoothBase->bt_SemaMemPool);
    DeletePool(BluetoothBase->bt_MemPool);

    KPRINTF(1, ("libExpunge: closelibrary utilitybase 0x%p\n",
                UtilityBase));
    CloseLibrary((struct Library *) UtilityBase);

    CloseLibrary(DOSBase);

    KPRINTF(1, ("libExpunge: removing library node 0x%p\n",
                &BluetoothBase->bt_Library.lib_Node));
    Remove(&BluetoothBase->bt_Library.lib_Node);

    return TRUE;
}
/* \\\ */

ADD2INITLIB(GM_UNIQUENAME(libInit), 0)
ADD2OPENLIB(GM_UNIQUENAME(libOpen), 0)
ADD2EXPUNGELIB(GM_UNIQUENAME(libExpunge), 0);

/*
 * ***********************************************************************
 * * Library functions                                                   *
 * ***********************************************************************
 */

/* *** Memory *** */

struct btMemHeader
{
    APTR  bmem_raw;  /* Pointer returned by AllocPooled() */
    ULONG size;      /* Size requested by caller */
};

/* /// "btAllocVec()" */
/*****************************************************************************
    NAME
        APTR btAllocVec(

    SYNOPSIS
        ULONG size)

    FUNCTION
        Allocate cleared public memory from the Bluetooth library pool.
        The returned address meets AROS_WORSTALIGN.

    INPUTS
        size - Requested byte count.

    RESULT
        Allocated memory, or NULL if allocation fails.

    NOTES
        Release the exact returned address with btFreeVec(), not FreeVec().
        Keep bluetooth.library open until all allocations are released.
        A zero-size request may return a pointer, but provides no usable
        bytes. Call from task context.

    BUGS
        Allocation overhead is added without overflow checking. Requests
        near the ULONG limit can return a block smaller than requested;
        do not use this function to validate externally supplied sizes.

    SEE ALSO
        btFreeVec(), btCopyStr()

*****************************************************************************/
AROS_LH1(APTR, btAllocVec,
         AROS_LHA(ULONG, size, D0),
         LIBBASETYPEPTR, BluetoothBase, 5, bt)
{
    AROS_LIBFUNC_INIT
    struct btMemHeader *hdr;
    APTR raw;
    ULONG alloc_size;
    UBYTE *p;
    UBYTE *aligned;
    IPTR mask;

    KPRINTF(1, ("btAllocVec(%ld)\n", size));

    alloc_size = size + sizeof(struct btMemHeader) + (AROS_WORSTALIGN - 1);

    raw = AllocPooled(BluetoothBase->bt_MemPool, alloc_size);
    if (raw)
    {
        p    = (UBYTE *)raw + sizeof(struct btMemHeader);
        mask = (IPTR)AROS_WORSTALIGN - 1;

        aligned = (UBYTE *)(((IPTR)p + mask) & ~mask);
        hdr     = (struct btMemHeader *)(aligned - sizeof(struct btMemHeader));

        hdr->bmem_raw = raw;
        hdr->size     = size;

        BluetoothBase->bt_MemAllocated += size;
        return (APTR)aligned;
    }

    return NULL;
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* /// "btFreeVec()" */
/*****************************************************************************
    NAME
        VOID btFreeVec(

    SYNOPSIS
        APTR memptr)

    FUNCTION
        Release memory allocated by btAllocVec() or an API that specifies
        btFreeVec() as its release function.

    INPUTS
        memptr - Exact allocation address, or NULL for no operation.

    RESULT
        None.

    NOTES
        Release each allocation once, through the same library instance.
        Interior pointers and memory from other allocators are invalid.
        The allocation must no longer be in use. Call from task context.

    SEE ALSO
        btAllocVec(), btCopyStrFmtA()

*****************************************************************************/
AROS_LH1(void, btFreeVec,
         AROS_LHA(APTR, pmem, A1),
         LIBBASETYPEPTR, BluetoothBase, 6, bt)
{
    AROS_LIBFUNC_INIT
    struct btMemHeader *hdr;
    ULONG size;
    ULONG alloc_size;

    KPRINTF(1, ("btFreeVec(%p)\n", pmem));

    if (pmem)
    {
        hdr  = ((struct btMemHeader *)pmem) - 1;
        size = hdr->size;

        BluetoothBase->bt_MemAllocated -= size;
        alloc_size = size + sizeof(struct btMemHeader) + (AROS_WORSTALIGN - 1);
        FreePooled(BluetoothBase->bt_MemPool, hdr->bmem_raw, alloc_size);
    }

    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* *** Library base locking *** */

/* /// "bDebugSemaInfo()" */
static void bDebugSemaInfo(LIBBASETYPEPTR BluetoothBase, struct BtSemaInfo *bsi)
{
    struct BtReadLock *brl;
    btAddErrorMsg(RETURN_OK, (STRPTR) GM_UNIQUENAME(libname),
                   "Semaphore %p %s (Excl/SharedLockCount %ld/%ld) (Owner: %s):",
                   bsi->bsi_LockSem,
                   bsi->bsi_LockSem->bls_Node.ln_Name,
                   bsi->bsi_LockSem->bls_ExclLockCount,
                   bsi->bsi_LockSem->bls_SharedLockCount,
                   bsi->bsi_LockSem->bls_Owner ? (const char *)bsi->bsi_LockSem->bls_Owner->tc_Node.ln_Name : "None");

    brl = (struct BtReadLock *) bsi->bsi_LockSem->bls_WaitQueue.lh_Head;
    while(brl->brl_Node.ln_Succ) {
        btAddErrorMsg(RETURN_OK, (STRPTR) GM_UNIQUENAME(libname),
                       "  Waiting Task: %p (%s) %s",
                       brl->brl_Task, brl->brl_Task->tc_Node.ln_Name,
                       brl->brl_IsExcl ? "Excl" : "Shared");
        brl = (struct BtReadLock *) brl->brl_Node.ln_Succ;
    }
    brl = (struct BtReadLock *) bsi->bsi_LockSem->bls_ReadLocks.lh_Head;
    while(brl->brl_Node.ln_Succ) {
        btAddErrorMsg(RETURN_OK, (STRPTR) GM_UNIQUENAME(libname),
                       "  Readlock Task: %p (%s), Count %ld",
                       brl->brl_Task, brl->brl_Task->tc_Node.ln_Name,
                       brl->brl_Count);
        brl = (struct BtReadLock *) brl->brl_Node.ln_Succ;
    }
}
/* \\\ */

/* /// "bInitSem()" */
void bInitSem(LIBBASETYPEPTR BluetoothBase, struct BtLockSem *bls, STRPTR name)
{
    struct BtSemaInfo *bsi = NULL;
    NewList(&bls->bls_WaitQueue);
    NewList(&bls->bls_ReadLocks);
    bls->bls_Node.ln_Name = name;
    bls->bls_Owner = NULL;
    bls->bls_ExclLockCount = 0;
    bls->bls_SharedLockCount = 0;
    bls->bls_Dead = FALSE;

    Forbid();
    bsi = (struct BtSemaInfo *) AllocPooled(BluetoothBase->bt_SemaMemPool, sizeof(struct BtSemaInfo));
    if(!bsi) {
        Permit();
        return;
    }
    bsi->bsi_LockSem = bls;
    AddTail(&BluetoothBase->bt_DeadlockDebug, &bsi->bsi_Node);
    Permit();
}
/* \\\ */

/* /// "bDeleteSem()" */
void bDeleteSem(LIBBASETYPEPTR BluetoothBase, struct BtLockSem *bls)
{
    struct BtSemaInfo *bsi;
    Forbid();
    bls->bls_Dead = TRUE;
    bsi = (struct BtSemaInfo *) BluetoothBase->bt_DeadlockDebug.lh_Head;
    while(bsi->bsi_Node.ln_Succ) {
        if(bsi->bsi_LockSem == bls) {
            if(bls->bls_SharedLockCount + bls->bls_ExclLockCount) {
                btAddErrorMsg0(RETURN_ERROR, (STRPTR) GM_UNIQUENAME(libname), "Semaphore still locked when attempting to delete it!\n");
                bDebugSemaInfo(BluetoothBase, bsi);
            } else {
                Remove(&bsi->bsi_Node);
                FreePooled(BluetoothBase->bt_SemaMemPool, bsi, sizeof(struct BtSemaInfo));
            }
            break;
        }
        bsi = (struct BtSemaInfo *) bsi->bsi_Node.ln_Succ;
    }
    Permit();
}
/* \\\ */

/* /// "bLockSemExcl()" */
void bLockSemExcl(LIBBASETYPEPTR BluetoothBase, struct BtLockSem *bls)
{
    struct BtReadLock waitbrl;
    struct Task *thistask = FindTask(NULL);

    waitbrl.brl_Task = thistask;
    waitbrl.brl_IsExcl = TRUE;

    Forbid();
    do {
        // it's already mine!!
        if(thistask == bls->bls_Owner) {
            break;
        }
        if(!bls->bls_ExclLockCount) {
            // easy case: no shared locks, no exclusive locker
            if(!bls->bls_SharedLockCount) {
                break;
            }
            // sole readlock promotion case
            if((bls->bls_SharedLockCount == 1) && ((struct BtReadLock *) bls->bls_ReadLocks.lh_Head)->brl_Task == thistask) {
                KPRINTF(1, ("Promoting read lock (%p) to write lock!\n", thistask));
                break;
            }
        }

        // okay, bad luck, we've got to wait somehow
        AddHead(&bls->bls_WaitQueue, &waitbrl.brl_Node);
        thistask->tc_SigRecvd &= ~SIGF_SINGLE;

        Wait(SIGF_SINGLE);

        Remove(&waitbrl.brl_Node);
    } while(TRUE);
    bls->bls_Owner = thistask;
    bls->bls_ExclLockCount++;
    Permit();
}
/* \\\ */

/* /// "bLockSemShared()" */
void bLockSemShared(LIBBASETYPEPTR BluetoothBase, struct BtLockSem *bls)
{
    struct BtReadLock *brl;
    struct Task *thistask = FindTask(NULL);

    Forbid();
    // is this already locked exclusively by me?
    if(thistask == bls->bls_Owner) {
        // yes? then just increase exclusive lock count
        bls->bls_ExclLockCount++;
        Permit();
        return;
    }

    // find existing readlock
    brl = (struct BtReadLock *) bls->bls_ReadLocks.lh_Head;
    while(brl->brl_Node.ln_Succ) {
        if(brl->brl_Task == thistask) {
            KPRINTF(1, ("Increasing ReadLock (%p) count to %ld\n", thistask, brl->brl_Count));
            brl->brl_Count++;
            Permit();
            return;
        }
        brl = (struct BtReadLock *) brl->brl_Node.ln_Succ;
    }

    // this is a new readlock, generate context
    if(!(brl = (struct BtReadLock *) AllocPooled(BluetoothBase->bt_SemaMemPool, sizeof(struct BtReadLock)))) {
        KPRINTF(20, ("No mem for shared lock! context (%p) on %p\n", thistask, bls));
        // try exclusive lock as fallback (needs no memory)
        Permit();
        bLockSemExcl(BluetoothBase, bls);
        return;
    }

    KPRINTF(1, ("New ReadLockShared context (%p) on %p\n", thistask, bls));
    brl->brl_Task = thistask;
    brl->brl_Count = 0;
    brl->brl_IsExcl = FALSE;

    // if it's exclusively locked, wait for this lock to vanish
    while(bls->bls_Owner) {
        AddTail(&bls->bls_WaitQueue, &brl->brl_Node);
        thistask->tc_SigRecvd &= ~SIGF_SINGLE;

        Wait(SIGF_SINGLE);

        Remove(&brl->brl_Node);
    }

    if(brl->brl_IsExcl) {
        // we got promoted by BorrowLocks during the process! So we don't need the shared stuff anymore
        FreePooled(BluetoothBase->bt_SemaMemPool, brl, sizeof(struct BtReadLock));
        bls->bls_Owner = thistask;
        bls->bls_ExclLockCount++;
    } else {
        // got the lock!
        AddHead(&bls->bls_ReadLocks, &brl->brl_Node);
        brl->brl_Count++;
        bls->bls_SharedLockCount++;
    }
    Permit();
    return;
}
/* \\\ */

/* /// "bUnlockSem()" */
void bUnlockSem(LIBBASETYPEPTR BluetoothBase, struct BtLockSem *bls)
{
    struct BtReadLock *brl;
    struct Task *thistask = FindTask(NULL);
    BOOL gotit = FALSE;

    Forbid();
    if(bls->bls_Owner) {
        // exclusively locked, this means unlocking task must be owner
        if(bls->bls_Owner != thistask) {
            Permit();
            btDebugSemaphores();
            btAddErrorMsg(RETURN_WARN, (STRPTR) GM_UNIQUENAME(libname),
                           "Attempt to unlock exclusive semaphore %p not owned by task %s!",
                           bls, thistask->tc_Node.ln_Name);
            return;

        }
        if(--bls->bls_ExclLockCount) {
            // still locked
            Permit();
            return;
        }
        bls->bls_Owner = NULL;
        // otherwise drop through and notify
    } else {
        if(!bls->bls_SharedLockCount) {
            Permit();
            btDebugSemaphores();
            btAddErrorMsg(RETURN_WARN, (STRPTR) GM_UNIQUENAME(libname),
                           "Attempt to unlock (free) semaphore %p once too often by task %s!",
                           bls, thistask->tc_Node.ln_Name);
            return;
        }
        // find readlock
        brl = (struct BtReadLock *) bls->bls_ReadLocks.lh_Head;
        while(brl->brl_Node.ln_Succ) {
            if(brl->brl_Task == thistask) {
                if(--brl->brl_Count) {
                    // can't be the last lock, so just reduce count and return
                    Permit();
                    return;
                }
                // remove read lock, it's no longer needed
                KPRINTF(1, ("Removing read lock context (%p) on %p!\n", thistask, bls));
                Remove(&brl->brl_Node);
                FreePooled(BluetoothBase->bt_SemaMemPool, brl, sizeof(struct BtReadLock));
                gotit = TRUE;
                // losing a designated lock
                bls->bls_SharedLockCount--;
                break;
            }
            brl = (struct BtReadLock *) brl->brl_Node.ln_Succ;
        }
        if(!gotit) {
            Permit();
            btDebugSemaphores();
            btAddErrorMsg(RETURN_WARN, (STRPTR) GM_UNIQUENAME(libname),
                           "Attempt to unlock (shared) semaphore %p once too often by task %s!",
                           bls, thistask->tc_Node.ln_Name);
            return;
        }
    }

    // notify waiting tasks
    brl = (struct BtReadLock *) bls->bls_WaitQueue.lh_Head;
    while(brl->brl_Node.ln_Succ) {
        Signal(brl->brl_Task, SIGF_SINGLE);
        brl = (struct BtReadLock *) brl->brl_Node.ln_Succ;
    }
    Permit();
}
/* \\\ */

/* /// "btDebugSemaphores()" */
/*****************************************************************************
    NAME
        VOID btDebugSemaphores(

    SYNOPSIS
        )

    FUNCTION
        Append diagnostic records for registered Bluetooth locks to the
        Bluetooth error-message list. Include owners, nesting counts,
        waiting tasks and reader records.

    INPUTS
        None.

    RESULT
        None. Individual message allocation failures are not reported.

    NOTES
        Call from task context. Records use RETURN_OK and can be suppressed
        by the information-log setting. Logging can allocate memory, emit
        events and perform configured debug output. This does not acquire
        the reported locks, resolve a deadlock or validate lock ownership.

    SEE ALSO
        btAddErrorMsgA()

*****************************************************************************/
AROS_LH0(void, btDebugSemaphores,
         LIBBASETYPEPTR, BluetoothBase, 85, bt)
{
    AROS_LIBFUNC_INIT
    struct Task *thistask = FindTask(NULL);
    struct BtSemaInfo *bsi;

    btAddErrorMsg(RETURN_OK, (STRPTR) GM_UNIQUENAME(libname),
                   "Debug Semaphores (%p)", thistask);

    Forbid();
    bsi = (struct BtSemaInfo *) BluetoothBase->bt_DeadlockDebug.lh_Head;
    while(bsi->bsi_Node.ln_Succ) {
        bDebugSemaInfo(BluetoothBase, bsi);
        bsi = (struct BtSemaInfo *) bsi->bsi_Node.ln_Succ;
    }
    Permit();
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* /// "btLockReadBase()" */
/*****************************************************************************
    NAME
        VOID btLockReadBase(

    SYNOPSIS
        )

    FUNCTION
        Acquire shared access to the Bluetooth library base. The calling task
        may nest acquisitions.

    INPUTS
        None.

    RESULT
        None. Return indicates that access has been acquired.

    NOTES
        Call from task context. The call may wait indefinitely and uses
        SIGB_SINGLE while waiting. Balance every acquisition with one
        btUnlockBase() in the same task. A read acquisition made by the
        exclusive owner increases its exclusive nesting count.

        If a reader record cannot be allocated, the call acquires exclusive
        access instead. Do not depend on another reader entering while this
        lock is held. No reader/writer fairness guarantee is provided.

    SEE ALSO
        btLockWriteBase(), btUnlockBase(), btBorrowLocksWait()

*****************************************************************************/
AROS_LH0(void, btLockReadBase,
         LIBBASETYPEPTR, BluetoothBase, 8, bt)
{
    AROS_LIBFUNC_INIT
    KPRINTF(2, ("btLockReadBase(%p)\n", FindTask(NULL)));
    bLockSemShared(BluetoothBase, &BluetoothBase->bt_Lock);
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* /// "btLockWriteBase()" */
/*****************************************************************************
    NAME
        VOID btLockWriteBase(

    SYNOPSIS
        )

    FUNCTION
        Acquire exclusive access to the Bluetooth library base. Repeated
        acquisitions by the owner increase the nesting count.

    INPUTS
        None.

    RESULT
        None. Return indicates that exclusive access has been acquired.

    NOTES
        Call from task context. The call may wait indefinitely and uses
        SIGB_SINGLE while waiting. Balance every acquisition with one
        btUnlockBase() in the same task.

        An existing read lock can be promoted when this task is the only
        reader. The read acquisition remains and needs its own unlock after
        the exclusive acquisition is released. Do not attempt concurrent
        read-to-write upgrades: waiting while retaining shared access can
        deadlock with another upgrading reader.

    SEE ALSO
        btLockReadBase(), btUnlockBase(), btBorrowLocksWait()

*****************************************************************************/
AROS_LH0(void, btLockWriteBase,
         LIBBASETYPEPTR, BluetoothBase, 7, bt)
{
    AROS_LIBFUNC_INIT
    KPRINTF(2, ("btLockWriteBase(%p)\n", FindTask(NULL)));
    bLockSemExcl(BluetoothBase, &BluetoothBase->bt_Lock);
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* /// "btUnlockBase()" */
/*****************************************************************************
    NAME
        VOID btUnlockBase(

    SYNOPSIS
        )

    FUNCTION
        Release one lock acquisition held by the calling task on the Bluetooth library base.

    INPUTS
        None.

    RESULT
        None. Ownership errors are logged, not returned.

    NOTES
        Release exclusive acquisitions before any underlying shared
        acquisitions. The last acquisition of a mode releases that mode and
        wakes waiting tasks; it does not guarantee which waiter proceeds.
        An unlock by a non-owner or without an acquisition leaves the lock
        unchanged and can add diagnostic messages. Do not use this call
        as an ownership test. Call from task context.

    SEE ALSO
        btLockReadBase(), btLockWriteBase()

*****************************************************************************/
AROS_LH0(void, btUnlockBase,
         LIBBASETYPEPTR, BluetoothBase, 9, bt)
{
    AROS_LIBFUNC_INIT
    KPRINTF(2, ("btUnlockBase(%p)\n", FindTask(NULL)));
    bUnlockSem(BluetoothBase, &BluetoothBase->bt_Lock);
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* /// "btBorrowLocksWait()" */
/*****************************************************************************
    NAME
        ULONG btBorrowLocksWait(

    SYNOPSIS
        struct Task *task, ULONG signals)

    FUNCTION
        Temporarily lend the calling task's tracked Bluetooth locks to
        another task while waiting for a signal, then restore the caller's
        acquisitions. A target already waiting for a lock may be allowed
        to acquire it instead of receiving its ownership directly.

    INPUTS
        task - Live, cooperating target task, distinct from the caller.
        signals - Nonzero Exec signal mask to wait for in the calling task.

    RESULT
        Signal mask returned by Wait(). Restoring the locks may delay
        return beyond receipt of the signal.

    NOTES
        Call from task context. This applies only to locks registered with
        bluetooth.library, not arbitrary Exec semaphores. With no tracked
        locks held, it is equivalent to Wait(signals).

        Arrange a completion handshake before calling. The target must
        balance its own acquisitions, leave borrowed acquisitions intact
        and keep the protected objects and locks alive until restoration.
        The target and entry code must remain valid through the handshake.
        There is no timeout or cancellation result. Do not use a stale
        signal as evidence that the target has finished.

    BUGS
        Allocation failure can leave some locks with the caller while it
        waits, without an error result. A target needing those locks can
        then deadlock. Lending is not an atomic all-or-nothing operation.

    SEE ALSO
        btLockReadBase(), btLockWriteBase(), btSpawnSubTask(), exec.library/Wait()

*****************************************************************************/
AROS_LH2(ULONG, btBorrowLocksWait,
         AROS_LHA(struct Task *, task, A1),
         AROS_LHA(ULONG, signals, D0),
         LIBBASETYPEPTR, BluetoothBase, 74, bt)
{
    AROS_LIBFUNC_INIT
    struct Task *thistask = FindTask(NULL);
    ULONG cnt = 0;
    ULONG sigmask;
    struct BtSemaInfo *bsi;
    struct BtLockSem *bls;
    struct BtReadLock *brl;
    struct BtBorrowLock *bbl;
    struct List borrows;
    struct List reclaims;
    BOOL moveowner;

    XPRINTF(10, ("Borrowing locks from %p (%s) to %p (%s)!\n",
                 thistask, thistask->tc_Node.ln_Name, task, task->tc_Node.ln_Name));

    Forbid();
    bsi = (struct BtSemaInfo *) BluetoothBase->bt_DeadlockDebug.lh_Head;
    while(bsi->bsi_Node.ln_Succ) {
        bls = bsi->bsi_LockSem;
        if(bls->bls_Owner == thistask) {
            cnt++;
        }
        if(bls->bls_SharedLockCount) {
            struct BtReadLock *brl = (struct BtReadLock *) bls->bls_ReadLocks.lh_Head;
            do {
                if(brl->brl_Task == thistask) {
                    cnt++;
                    break;
                }
            } while((brl = (struct BtReadLock *) brl->brl_Node.ln_Succ)->brl_Node.ln_Succ);
        }
        bsi = (struct BtSemaInfo *) bsi->bsi_Node.ln_Succ;
    }
    if(!cnt) {
        Permit();
        XPRINTF(10, ("Nothing to borrow!\n"));
        return(Wait(signals));
    }

    NewList(&borrows);
    NewList(&reclaims);
    XPRINTF(10, ("Borrowing %ld locks\n", cnt));

    bsi = (struct BtSemaInfo *) BluetoothBase->bt_DeadlockDebug.lh_Head;
    while(bsi->bsi_Node.ln_Succ) {
        moveowner = TRUE;
        bls = bsi->bsi_LockSem;
        if(bls->bls_Owner == thistask) {
            brl = (struct BtReadLock *) bls->bls_WaitQueue.lh_Head;
            while(brl->brl_Node.ln_Succ) {
                if(brl->brl_Task == task) {
                    if(!brl->brl_IsExcl) {
                        brl->brl_IsExcl = TRUE;
                        XPRINTF(10, ("Promo waiting lock to excl\n"));
                    }
                    Remove(&brl->brl_Node);
                    AddHead(&bls->bls_WaitQueue, &brl->brl_Node);
                    if((bbl = (struct BtBorrowLock *) AllocPooled(BluetoothBase->bt_SemaMemPool, sizeof(struct BtBorrowLock)))) {
                        bbl->bbl_LockSem = bls;
                        bbl->bbl_ExclLockCount = bls->bls_ExclLockCount;
                        AddTail(&reclaims, &bbl->bbl_Node);

                        bls->bls_ExclLockCount = 0;
                        bls->bls_Owner = NULL;
                        Signal(task, SIGF_SINGLE);
                        XPRINTF(10, ("Waiting lock %p transfer\n", bls));
                    }
                    moveowner = FALSE;
                    break;
                }
                brl = (struct BtReadLock *) brl->brl_Node.ln_Succ;
            }
            if(moveowner) {
                if((bbl = (struct BtBorrowLock *) AllocPooled(BluetoothBase->bt_SemaMemPool, sizeof(struct BtBorrowLock)))) {
                    bbl->bbl_LockSem = bls;
                    bbl->bbl_ExclLockCount = bls->bls_ExclLockCount;
                    AddTail(&borrows, &bbl->bbl_Node);
                    bls->bls_Owner = task;
                    XPRINTF(10, ("Lock %p transfer\n", bls));
                }
            }
        }
        if(bls->bls_SharedLockCount) {
            brl = (struct BtReadLock *) bls->bls_ReadLocks.lh_Head;
            do {
                if(brl->brl_Task == thistask) {
                    struct BtReadLock *brl2 = (struct BtReadLock *) bls->bls_WaitQueue.lh_Head;
                    while(brl2->brl_Node.ln_Succ) {
                        if(brl2->brl_Task == task) {
                            Remove(&brl2->brl_Node);
                            AddHead(&bls->bls_WaitQueue, &brl2->brl_Node);
                            if((bbl = (struct BtBorrowLock *) AllocPooled(BluetoothBase->bt_SemaMemPool, sizeof(struct BtBorrowLock)))) {
                                bbl->bbl_LockSem = bls;
                                bbl->bbl_ReadLock = brl;
                                bbl->bbl_Count = brl->brl_Count;
                                AddHead(&reclaims, &bbl->bbl_Node);

                                Remove(&brl->brl_Node);
                                FreePooled(BluetoothBase->bt_SemaMemPool, brl, sizeof(struct BtReadLock));
                                bls->bls_SharedLockCount--;
                                Signal(task, SIGF_SINGLE);
                            }
                            moveowner = FALSE;
                            XPRINTF(10, ("Waiting shared lock %p transfer\n", bls));
                            break;
                        }
                        brl2 = (struct BtReadLock *) brl2->brl_Node.ln_Succ;
                    }
                    if(moveowner) {
                        brl2 = (struct BtReadLock *) bls->bls_ReadLocks.lh_Head;
                        do {
                            if(brl2->brl_Task == task) {
                                if((bbl = (struct BtBorrowLock *) AllocPooled(BluetoothBase->bt_SemaMemPool, sizeof(struct BtBorrowLock)))) {
                                    bbl->bbl_LockSem = bls;
                                    bbl->bbl_ReadLock = brl2;
                                    bbl->bbl_Count = brl->brl_Count;
                                    AddTail(&borrows, &bbl->bbl_Node);

                                    Remove(&brl->brl_Node);
                                    FreePooled(BluetoothBase->bt_SemaMemPool, brl, sizeof(struct BtReadLock));
                                    bls->bls_SharedLockCount--;
                                    brl2->brl_Count += bbl->bbl_Count;
                                }
                                XPRINTF(10, ("Already locked %p transfer\n", bls));
                                moveowner = FALSE;
                                break;
                            }
                        } while((brl2 = (struct BtReadLock *) brl2->brl_Node.ln_Succ)->brl_Node.ln_Succ);
                    }
                    if(moveowner) {
                        if((bbl = (struct BtBorrowLock *) AllocPooled(BluetoothBase->bt_SemaMemPool, sizeof(struct BtBorrowLock)))) {
                            bbl->bbl_LockSem = bls;
                            bbl->bbl_ReadLock = brl;
                            bbl->bbl_Count = brl->brl_Count;
                            AddTail(&borrows, &bbl->bbl_Node);
                            brl->brl_Task = task;
                            XPRINTF(10, ("Std lock %p transfer\n", bls));
                        }
                    }
                    break;
                }
            } while((brl = (struct BtReadLock *) brl->brl_Node.ln_Succ)->brl_Node.ln_Succ);
        }
        bsi = (struct BtSemaInfo *) bsi->bsi_Node.ln_Succ;
    }

    sigmask = Wait(signals);

    // try to get moved locks back first
    bbl = (struct BtBorrowLock *) borrows.lh_Head;
    while(bbl->bbl_Node.ln_Succ) {
        Remove(&bbl->bbl_Node);
        bls = bbl->bbl_LockSem;
        if(bbl->bbl_ExclLockCount) {
            if(bbl->bbl_ExclLockCount == bls->bls_ExclLockCount) {
                bls->bls_Owner = thistask;
                FreePooled(BluetoothBase->bt_SemaMemPool, bbl, sizeof(struct BtBorrowLock));
            } else {
                bls->bls_ExclLockCount -= bbl->bbl_ExclLockCount;
                AddTail(&reclaims, &bbl->bbl_Node);
            }
        } else {
            if(bls->bls_Owner == task) {
                if(bbl->bbl_Count == bbl->bbl_ReadLock->brl_Count) {
                    Remove(&bbl->bbl_ReadLock->brl_Node);
                    FreePooled(BluetoothBase->bt_SemaMemPool, bbl->bbl_ReadLock, sizeof(struct BtReadLock));
                    bbl->bbl_ReadLock = NULL;
                    bls->bls_SharedLockCount--; // should turn to 0
                } else {
                    bbl->bbl_ReadLock->brl_Count -= bbl->bbl_Count;
                    bbl->bbl_ReadLock = NULL;
                }
                AddHead(&reclaims, &bbl->bbl_Node);
            } else {
                if(bbl->bbl_Count == bbl->bbl_ReadLock->brl_Count) {
                    bbl->bbl_ReadLock->brl_Task = thistask;
                    FreePooled(BluetoothBase->bt_SemaMemPool, bbl, sizeof(struct BtBorrowLock));
                } else {
                    bbl->bbl_ReadLock->brl_Count -= bbl->bbl_Count;
                    bbl->bbl_ReadLock = NULL;
                    AddHead(&reclaims, &bbl->bbl_Node);
                }
            }
        }
        bbl = (struct BtBorrowLock *) borrows.lh_Head;
    }

    // try to reclaim released locks
    bbl = (struct BtBorrowLock *) reclaims.lh_Head;
    while(bbl->bbl_Node.ln_Succ) {
        Remove(&bbl->bbl_Node);
        bls = bbl->bbl_LockSem;
        while(bbl->bbl_Count) {
            bLockSemShared(BluetoothBase, bls);
            --bbl->bbl_Count;
        }
        while(bbl->bbl_ExclLockCount) {
            bLockSemExcl(BluetoothBase, bls);
            --bbl->bbl_ExclLockCount;
        }
        FreePooled(BluetoothBase->bt_SemaMemPool, bbl, sizeof(struct BtBorrowLock));
        bbl = (struct BtBorrowLock *) reclaims.lh_Head;
    }
    Permit();

    return(sigmask);
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* *** Support *** */

/* /// "btCopyStr()" */
/*****************************************************************************
    NAME
        STRPTR btCopyStr(

    SYNOPSIS
        CONST_STRPTR name)

    FUNCTION
        Allocate a copy of a NUL-terminated string, including its terminator.

    INPUTS
        name - Non-NULL source string, valid for the duration of the call.

    RESULT
        Independent string copy, or NULL on allocation failure.

    NOTES
        Release with btFreeVec(). Keep the library open until the copy is
        freed. The source is not retained. Call from task context. The
        string length and allocation overhead must fit the allocator's
        ULONG size range.

    SEE ALSO
        btFreeVec(), btAllocVec(), btCopyStrFmtA()

*****************************************************************************/
AROS_LH1(STRPTR, btCopyStr,
         AROS_LHA(CONST_STRPTR, name, A0),
         LIBBASETYPEPTR, BluetoothBase, 10, bt)
{
    AROS_LIBFUNC_INIT
    STRPTR rs = btAllocVec((ULONG) strlen(name)+1);
    KPRINTF(1, ("btCopyStr(%s)\n", name));
    if(rs) {
        strcpy(rs, name);
    }
    return(rs);
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* /// "btSafeRawDoFmtA()" */
/*****************************************************************************
    NAME
        VOID btSafeRawDoFmtA(

    SYNOPSIS
        STRPTR buf, ULONG len, CONST_STRPTR fmtstr, RAWARG fmtdata)

    FUNCTION
        Format a RawDoFmt argument stream into a bounded buffer. Retain
        at most len - 1 output bytes and terminate the result when len
        is nonzero.

    INPUTS
        buf - Writable buffer of at least len bytes.
        len - Capacity including the terminating NUL; zero writes nothing
            and does not inspect the format or arguments.
        fmtstr - NUL-terminated RawDoFmt format, not a printf format.
        fmtdata - Argument stream in the target's RawDoFmt layout. It may
            be NULL only when the format consumes no arguments.

    RESULT
        None. Truncation and the required output length are not reported.

    NOTES
        For nonzero len, the format and all referenced arguments must remain
        valid throughout formatting. Filling the buffer does not stop
        format processing or argument access. Do not overlap the output
        with the format, argument stream or referenced strings. Inputs are
        not retained. A one-byte buffer receives only a NUL.

    SEE ALSO
        btCopyStrFmtA(), exec.library/RawDoFmt()

*****************************************************************************/
AROS_LH4(void, btSafeRawDoFmtA,
         AROS_LHA(STRPTR, buf, A0),
         AROS_LHA(ULONG, len, D0),
         AROS_LHA(CONST_STRPTR, fmtstr, A1),
         AROS_LHA(RAWARG, fmtdata, A2),
         LIBBASETYPEPTR, BluetoothBase, 40, bt)
{
    AROS_LIBFUNC_INIT
    struct BtRawDoFmt rdf;

    if(len > 0) {
        rdf.rdf_Len = len;
        rdf.rdf_Buf = buf;
        RawDoFmt(fmtstr, fmtdata, (void (*)()) bPutChar, &rdf);
        buf[len-1] = 0;
    }
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* /// "bPutChar()" */
AROS_UFH2(void, bPutChar,
          AROS_UFHA(char, ch, D0),
          AROS_UFHA(struct BtRawDoFmt *, rdf, A3))
{
    AROS_USERFUNC_INIT
    if(rdf->rdf_Len) {
        rdf->rdf_Len--;
        *rdf->rdf_Buf++ = ch;
    }
    AROS_USERFUNC_EXIT
}
/* \\\ */

/* /// "btCopyStrFmtA()" */
/*****************************************************************************
    NAME
        STRPTR btCopyStrFmtA(

    SYNOPSIS
        CONST_STRPTR fmtstr, RAWARG fmtdata)

    FUNCTION
        Allocate a string containing formatted RawDoFmt output.

    INPUTS
        fmtstr - Non-NULL, NUL-terminated RawDoFmt format.
        fmtdata - Matching RawDoFmt argument stream; NULL is valid only
            when no arguments are consumed.

    RESULT
        Allocated terminated string, or NULL on allocation failure.

    NOTES
        The format is evaluated twice, first to measure and then to write.
        Keep the argument stream and all referenced data unchanged through
        both passes. The result is independent of those inputs. Release it
        with btFreeVec() before closing the library. Call from task context.
        Output length, terminators and allocation overhead must fit ULONG;
        length arithmetic is not checked for overflow.

    SEE ALSO
        btSafeRawDoFmtA(), btFreeVec(), exec.library/RawDoFmt()

*****************************************************************************/
AROS_LH2(STRPTR, btCopyStrFmtA,
         AROS_LHA(CONST_STRPTR, fmtstr, A0),
         AROS_LHA(RAWARG, fmtdata, A1),
         LIBBASETYPEPTR, BluetoothBase, 41, bt)
{
    AROS_LIBFUNC_INIT
    ULONG len = 0;
    STRPTR buf;

    RawDoFmt(fmtstr, fmtdata, (void (*)()) bRawFmtLength, &len);
    buf = btAllocVec(len+1);
    if(buf) {
        btSafeRawDoFmtA(buf, len+1, fmtstr, fmtdata);
    }
    return(buf);
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* /// "bRawFmtLength()" */
AROS_UFH2(void, bRawFmtLength,
          AROS_UFHA(char, ch, D0),
          AROS_UFHA(ULONG *, len, A3))
{
    AROS_USERFUNC_INIT
    (*len)++;
    AROS_USERFUNC_EXIT
}
/* \\\ */

/* /// "btDelayMS()" */
/*****************************************************************************
    NAME
        VOID btDelayMS(

    SYNOPSIS
        ULONG milli)

    FUNCTION
        Submit a timer.device delay and wait for its completion.

    INPUTS
        milli - Requested delay in milliseconds.

    RESULT
        None. Timer errors are not returned.

    NOTES
        Call from task context with bluetooth.library open. The wait uses
        SIGB_SINGLE in the calling task; do not use that signal concurrently
        for another protocol. Scheduling may extend the elapsed delay.
        Zero still submits a zero-duration timer request; this is not a
        precision timing or cancellation interface.

*****************************************************************************/
AROS_LH1(void, btDelayMS,
         AROS_LHA(ULONG, milli, D0),
         LIBBASETYPEPTR, BluetoothBase, 11, bt)
{
    AROS_LIBFUNC_INIT
    struct MsgPort mp;
    struct timerequest tr;

    memset(&mp, 0, sizeof(mp));

    KPRINTF(1, ("btDelayMS(%ld)\n", milli));
    mp.mp_Flags = PA_SIGNAL;
    mp.mp_SigBit = SIGB_SINGLE;
    mp.mp_SigTask = FindTask(NULL);
    NewList(&mp.mp_MsgList);
    CopyMem(&BluetoothBase->bt_TimerIOReq, &tr, sizeof(tr));
    tr.tr_node.io_Message.mn_ReplyPort = &mp;
    tr.tr_time.tv_secs  = milli / 1000;
    tr.tr_time.tv_micro = (milli % 1000) * 1000;
    DoIO((struct IORequest *) &tr);
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* /// "btSpawnSubTask()" */
/*****************************************************************************
    NAME
        struct Task * btSpawnSubTask(

    SYNOPSIS
        STRPTR name, APTR initpc, APTR userdata)

    FUNCTION
        Start a worker using the configured Bluetooth subtask priority and
        AROS_STACKSIZE. Create a DOS process when dos.library can be opened;
        otherwise create an Exec task.

    INPUTS
        name - Non-NULL, NUL-terminated task name; copied during creation.
        initpc - Non-NULL entry point compatible with both possible startup
            environments. It receives no ordinary C argument from this call.
        userdata - Borrowed pointer installed in the worker's tc_UserData.
            The worker can retrieve it through FindTask(NULL).

    RESULT
        Task pointer, or NULL if required arguments are NULL or creation
        fails. The result can point to a Process. It is not an initialization
        completion notification or a lifetime reference.

    NOTES
        Call from task context. The worker may run or exit before the caller
        resumes. Establish an explicit startup and shutdown handshake before
        using the returned pointer. Keep userdata and entry code alive until
        the worker finishes; neither is copied or freed by this function.
        A DOS process does not copy the caller's local variables (NP_CopyVars
        is FALSE). An Exec task must not assume a DOS process environment.
        The caller must keep libraries used by the worker open.

    SEE ALSO
        btBorrowLocksWait(), exec.library/FindTask(), dos.library/CreateNewProc()

*****************************************************************************/
AROS_LH3(struct Task *, btSpawnSubTask,
         AROS_LHA(STRPTR, name, A0),
         AROS_LHA(APTR, initpc, A1),
         AROS_LHA(APTR, userdata, A2),
         LIBBASETYPEPTR, BluetoothBase, 37, bt)
{
    AROS_LIBFUNC_INIT
#define SUBTASKSTACKSIZE AROS_STACKSIZE
    struct {
        struct MemList mrm_ml;
        struct MemEntry mtm_me[2];
    } memlist;

    struct MemList *newmemlist;
    struct MemEntry *me;
    struct Task *nt;
    struct Process *subtask;

    if(!(name && initpc)) {
        return(NULL);
    }

    /* If there's dos available, create a process instead of a task */
    if(bOpenDOS(BluetoothBase)) {
        subtask = CreateNewProcTags(NP_Entry, initpc,
                                    NP_StackSize, SUBTASKSTACKSIZE,
                                    NP_Priority, BluetoothBase->bt_GlobalCfg->bgc_SubTaskPri,
                                    NP_Name, name,
                                    NP_CopyVars, FALSE,
                                    NP_UserData, userdata,
                                    TAG_END);
        return((struct Task *) subtask);
    }

    memlist.mrm_ml.ml_Node.ln_Type = NT_MEMORY;
    memlist.mrm_ml.ml_Node.ln_Pri = 0;
    memlist.mrm_ml.ml_Node.ln_Name = NULL;
    memlist.mrm_ml.ml_NumEntries = 3;
    me = &memlist.mrm_ml.ml_ME[0];
    me[1].me_Un.meu_Reqs = memlist.mrm_ml.ml_ME[0].me_Un.meu_Reqs = MEMF_CLEAR|MEMF_PUBLIC;
    me[0].me_Length = sizeof(struct Task);
    me[1].me_Length = SUBTASKSTACKSIZE;
    me[2].me_Un.meu_Reqs = MEMF_PUBLIC;
    me[2].me_Length = strlen(name) + 1;

    newmemlist = NewAllocEntry(&memlist.mrm_ml, NULL);
    if (!newmemlist)
    {
        return(NULL);
    }
    me = &newmemlist->ml_ME[0];
    nt = me[0].me_Un.meu_Addr;
    nt->tc_Node.ln_Name = me[2].me_Un.meu_Addr;
    strcpy(nt->tc_Node.ln_Name, name);
    nt->tc_Node.ln_Type = NT_TASK;
    nt->tc_Node.ln_Pri = BluetoothBase->bt_GlobalCfg->bgc_SubTaskPri;
    nt->tc_SPLower = me[1].me_Un.meu_Addr;
    nt->tc_SPUpper = nt->tc_SPReg = (APTR) ((IPTR) nt->tc_SPLower + SUBTASKSTACKSIZE);
    nt->tc_UserData = userdata;
    NewList(&nt->tc_MemEntry);
    AddTail(&nt->tc_MemEntry, (struct Node *) newmemlist);
    if((nt = AddTask(nt, initpc, NULL))) {
        XPRINTF(10, ("Started task %p (%s)\n", nt, name));
        return(nt);
    }
    FreeEntry(newmemlist);
    return(NULL);
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* /// "bHaveDOS()" */
BOOL bHaveDOS(LIBBASETYPEPTR BluetoothBase)
{
    if(DOSBase) {
        return TRUE;
    }
    return FALSE;
}
/* \\\ */

/* /// "bOpenDOS()" */
BOOL bOpenDOS(LIBBASETYPEPTR BluetoothBase)
{
    if(DOSBase) {
        return TRUE;
    }
    if((DOSBase = OpenLibrary("dos.library", 39))) {
        return TRUE;
    }
    return FALSE;
}
/* \\\ */

/* /// "bFindName()" */
struct Node * bFindName(LIBBASETYPEPTR BluetoothBase, struct List *list, STRPTR name)
{
    struct Node *res = NULL;

    Forbid();
    while(*name) {
        res = FindName(list, name);
        if(res) {
            break;
        }
        do {
            if((*name == '/') || (*name == ':')) {
                ++name;
                break;
            }
        } while(*(++name));
    }
    Permit();
    return(res);
}
/* \\\ */

/* /// "bStripString()" */
void bStripString(LIBBASETYPEPTR BluetoothBase, STRPTR str)
{
    STRPTR srcptr = str;
    STRPTR tarptr = str;
    STRPTR lastgoodchar = str;
    BOOL leadingspaces = TRUE;
    UBYTE ch;
    ULONG len = 0;

    while((ch = *srcptr++)) {
        len++;
        if(ch == ' ') {
            if(!leadingspaces) {
                *tarptr++ = ch;
            }
        } else {
            *tarptr++ = ch;
            lastgoodchar = tarptr;
            leadingspaces = FALSE;
        }
    }
    *lastgoodchar = 0;
    if((str == lastgoodchar) && (len > 6)) {
        strcpy(str, "<empty>");
    }
}
/* \\\ */

/* *** Address / UUID helpers *** */

/* /// "bAddrToStr()" */
void bAddrToStr(const UBYTE *addr, STRPTR buf)
{
    static const char hex[] = "0123456789ABCDEF";
    WORD i;
    /* addresses are stored little endian on the wire; print human order */
    for(i = 5; i >= 0; i--) {
        *buf++ = hex[addr[i] >> 4];
        *buf++ = hex[addr[i] & 15];
        if(i) {
            *buf++ = ':';
        }
    }
    *buf = 0;
}
/* \\\ */

/* /// "bStrToAddr()" */
BOOL bStrToAddr(CONST_STRPTR str, UBYTE *addr)
{
    WORD i;
    for(i = 5; i >= 0; i--) {
        UBYTE v = 0;
        WORD n;
        for(n = 0; n < 2; n++) {
            UBYTE c = *str++;
            v <<= 4;
            if((c >= '0') && (c <= '9')) {
                v |= c - '0';
            } else if((c >= 'a') && (c <= 'f')) {
                v |= c - 'a' + 10;
            } else if((c >= 'A') && (c <= 'F')) {
                v |= c - 'A' + 10;
            } else {
                return(FALSE);
            }
        }
        addr[i] = v;
        if(i) {
            if((*str != ':') && (*str != '-')) {
                return(FALSE);
            }
            str++;
        }
    }
    return(TRUE);
}
/* \\\ */

/* /// "bUUID16To128()" */
/* Bluetooth base UUID 00000000-0000-1000-8000-00805F9B34FB, big endian */
static const UBYTE btBaseUUID[16] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                                      0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB };

void bUUID16To128(UWORD uuid16, UBYTE *uuid128)
{
    memcpy(uuid128, btBaseUUID, 16);
    uuid128[2] = uuid16 >> 8;
    uuid128[3] = uuid16 & 0xff;
}
/* \\\ */

/* /// "bUUID128To16()" */
BOOL bUUID128To16(const UBYTE *uuid128, UWORD *uuid16)
{
    if((uuid128[0] == 0) && (uuid128[1] == 0) && (memcmp(&uuid128[4], &btBaseUUID[4], 12) == 0)) {
        *uuid16 = ((UWORD) uuid128[2] << 8) | uuid128[3];
        return(TRUE);
    }
    return(FALSE);
}
/* \\\ */

/* /// "bUUIDToStr()" */
void bUUIDToStr(const UBYTE *uuid128, STRPTR buf)
{
    static const char hex[] = "0123456789abcdef";
    UWORD i;
    for(i = 0; i < 16; i++) {
        *buf++ = hex[uuid128[i] >> 4];
        *buf++ = hex[uuid128[i] & 15];
        if((i == 3) || (i == 5) || (i == 7) || (i == 9)) {
            *buf++ = '-';
        }
    }
    *buf = 0;
}
/* \\\ */

/* *** Attributes *** */

/* /// "Packtables for btGetAttrs() and btSetAttrs() " */
/* Pack table for BtBase */
static const ULONG BtBasePT[] = {
    PACK_STARTTABLE(BSA_Dummy),
    PACK_ENTRY(BSA_Dummy, BSA_ConfigRead, BtBase, bt_ConfigRead, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BSA_Dummy, BSA_GlobalConfig, BtBase, bt_GlobalCfg, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSA_Dummy, BSA_MemPoolUsage, BtBase, bt_MemAllocated, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSA_Dummy, BSA_CurrConfigHash, BtBase, bt_ConfigHash, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSA_Dummy, BSA_SavedConfigHash, BtBase, bt_SavedConfigHash, PKCTRL_ULONG|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BSA_Dummy, BSA_ReleaseVersion, BtBase, bt_ReleaseVersion, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSA_Dummy, BSA_OSVersion, BtBase, bt_OSVersion, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSA_Dummy, BSA_LEAdvertising, BtBase, bt_LEAdvertising, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSA_Dummy, BSA_EIRServices, BtBase, bt_EIRServices, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSA_Dummy, BSA_LEConnInterval, BtBase, bt_LEConnInterval, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENDTABLE
};

/* Pack table for BtErrorMsg */
static const ULONG BtErrorMsgPT[] = {
    PACK_STARTTABLE(BEMA_Dummy),
    PACK_ENTRY(BEMA_Dummy, BEMA_Level, BtErrorMsg, bem_Level, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEMA_Dummy, BEMA_Origin, BtErrorMsg, bem_Origin, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEMA_Dummy, BEMA_Msg, BtErrorMsg, bem_Msg, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENDTABLE
};

/* Pack table for BtClass */
static const ULONG BtClassPT[] = {
    PACK_STARTTABLE(BCA_Dummy),
    PACK_ENTRY(BCA_Dummy, BCA_ClassBase, BtClass, bc_ClassBase, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BCA_Dummy, BCA_ClassName, BtClass, bc_ClassName, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BCA_Dummy, BCA_FullPath, BtClass, bc_FullPath, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BCA_Dummy, BCA_UseCount, BtClass, bc_UseCnt, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENDTABLE
};

/* Pack table for BtHardware */
static const ULONG BtHardwarePT[] = {
    PACK_STARTTABLE(BHA_Dummy),
    PACK_ENTRY(BHA_Dummy, BHA_DeviceName, BtHardware, bth_DevName, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_DeviceUnit, BtHardware, bth_Unit, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_ProductName, BtHardware, bth_ProductName, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_Manufacturer, BtHardware, bth_Manufacturer, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_Description, BtHardware, bth_Description, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_Copyright, BtHardware, bth_Copyright, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_Version, BtHardware, bth_Version, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_Revision, BtHardware, bth_Revision, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_DriverVersion, BtHardware, bth_DriverVers, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_NumDevices, BtHardware, bth_NumDevices, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_State, BtHardware, bth_State, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_LocalName, BtHardware, bth_LocalName, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_ClassOfDevice, BtHardware, bth_ClassOfDevice, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_HCIVersion, BtHardware, bth_HCIVersion, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_HCIRevision, BtHardware, bth_HCIRevision, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_LMPVersion, BtHardware, bth_LMPVersion, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_LMPSubversion, BtHardware, bth_LMPSubversion, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_ManufacturerID, BtHardware, bth_ManufacturerID, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_ACLMaxPktSize, BtHardware, bth_ACLMaxPktSize, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_ACLNumPkts, BtHardware, bth_ACLNumPkts, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_SCOMaxPktSize, BtHardware, bth_SCOMaxPktSize, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_SCONumPkts, BtHardware, bth_SCONumPkts, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_LEACLMaxPktSize, BtHardware, bth_LEACLMaxPktSize, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_LEACLNumPkts, BtHardware, bth_LEACLNumPkts, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_ErrorCount, BtHardware, bth_ErrorCount, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BHA_Dummy, BHA_LastHCIError, BtHardware, bth_LastHCIError, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_WORDBIT(BHA_Dummy, BHA_IsClassic, BtHardware, bth_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BTHF_CLASSIC),
    PACK_WORDBIT(BHA_Dummy, BHA_IsLE, BtHardware, bth_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BTHF_LE),
    PACK_WORDBIT(BHA_Dummy, BHA_IsDiscovering, BtHardware, bth_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BTHF_DISCOVERING),
    PACK_WORDBIT(BHA_Dummy, BHA_Discoverable, BtHardware, bth_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BTHF_DISCOVERABLE),
    PACK_WORDBIT(BHA_Dummy, BHA_Connectable, BtHardware, bth_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BTHF_CONNECTABLE),
    PACK_ENDTABLE
};

/* Pack table for BtDevice */
static const ULONG BtDevicePT[] = {
    PACK_STARTTABLE(BDA_Dummy),
    PACK_ENTRY(BDA_Dummy, BDA_AddressType, BtDevice, bd_AddrType, PKCTRL_UBYTE|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_Name, BtDevice, bd_Name, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_OrigName, BtDevice, bd_OrigName, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_ClassOfDevice, BtDevice, bd_ClassOfDevice, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_Appearance, BtDevice, bd_Appearance, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_RSSI, BtDevice, bd_RSSI, PKCTRL_LONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_ConnHandle, BtDevice, bd_ConnHandle, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_Role, BtDevice, bd_Role, PKCTRL_UBYTE|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_LinkType, BtDevice, bd_LinkType, PKCTRL_UBYTE|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_BondFlags, BtDevice, bd_Keys.bkc_Flags, PKCTRL_UBYTE|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_Hardware, BtDevice, bd_Hardware, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_Binding, BtDevice, bd_DevBinding, PKCTRL_IPTR|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BDA_Dummy, BDA_BindingClass, BtDevice, bd_ClsBinding, PKCTRL_IPTR|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BDA_Dummy, BDA_NumServices, BtDevice, bd_NumServices, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_IDString, BtDevice, bd_IDString, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_VendorID, BtDevice, bd_VendorID, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_ProductID, BtDevice, bd_ProductID, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_ProductVersion, BtDevice, bd_ProductVersion, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_VendorIDSource, BtDevice, bd_VendorIDSource, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_LMPVersion, BtDevice, bd_LMPVersion, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_ManufacturerID, BtDevice, bd_ManufacturerID, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_AdvDataLength, BtDevice, bd_AdvDataLen, PKCTRL_UBYTE|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_PairingState, BtDevice, bd_PairingState, PKCTRL_UBYTE|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_PairingRequest, BtDevice, bd_PairingRequest, PKCTRL_UBYTE|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_PairingPasskey, BtDevice, bd_PairingPasskey, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_IsNewToMe, BtDevice, bd_IsNewToMe, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BDA_Dummy, BDA_InhibitPopup, BtDevice, bd_PoPoCfg.bpc_InhibitPopup, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BDA_Dummy, BDA_InhibitClassBind, BtDevice, bd_PoPoCfg.bpc_NoClassBind, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BDA_Dummy, BDA_AutoConnect, BtDevice, bd_PoPoCfg.bpc_AutoConnect, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BDA_Dummy, BDA_Trusted, BtDevice, bd_PoPoCfg.bpc_Trusted, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_WORDBIT(BDA_Dummy, BDA_IsClassic, BtDevice, bd_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BDFF_CLASSIC),
    PACK_WORDBIT(BDA_Dummy, BDA_IsLE, BtDevice, bd_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BDFF_LE),
    PACK_WORDBIT(BDA_Dummy, BDA_IsDiscovered, BtDevice, bd_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BDFF_DISCOVERED),
    PACK_WORDBIT(BDA_Dummy, BDA_IsRegistered, BtDevice, bd_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BDFF_REGISTERED),
    PACK_WORDBIT(BDA_Dummy, BDA_IsBonded, BtDevice, bd_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BDFF_BONDED),
    PACK_WORDBIT(BDA_Dummy, BDA_IsConnected, BtDevice, bd_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BDFF_CONNECTED),
    PACK_WORDBIT(BDA_Dummy, BDA_IsEncrypted, BtDevice, bd_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BDFF_ENCRYPTED),
    PACK_WORDBIT(BDA_Dummy, BDA_IsDead, BtDevice, bd_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BDFF_DEAD),
    PACK_WORDBIT(BDA_Dummy, BDA_HasAppBinding, BtDevice, bd_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BDFF_APPBINDING),
    PACK_WORDBIT(BDA_Dummy, BDA_ServicesKnown, BtDevice, bd_Flags, PKCTRL_BIT|PKCTRL_UNPACKONLY, BDFF_SERVICESKNOWN),
    PACK_ENDTABLE
};

/* Pack table for BtService */
static const ULONG BtServicePT[] = {
    PACK_STARTTABLE(BSVA_Dummy),
    PACK_ENTRY(BSVA_Dummy, BSVA_Device, BtService, bsv_Device, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_UUID16, BtService, bsv_UUID16, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_Name, BtService, bsv_Name, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_Protocol, BtService, bsv_Protocol, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_PSM, BtService, bsv_PSM, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_RFCOMMChannel, BtService, bsv_RFCOMMChannel, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_RecordHandle, BtService, bsv_RecordHandle, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_StartHandle, BtService, bsv_StartHandle, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_EndHandle, BtService, bsv_EndHandle, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_Version, BtService, bsv_Version, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_IsPrimary, BtService, bsv_IsPrimary, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_Binding, BtService, bsv_SvcBinding, PKCTRL_IPTR|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BSVA_Dummy, BSVA_BindingClass, BtService, bsv_ClsBinding, PKCTRL_IPTR|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BSVA_Dummy, BSVA_IDString, BtService, bsv_IDString, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_NumEndpoints, BtService, bsv_NumEPs, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_ServiceClassIDs, BtService, bsv_ServiceClassIDs, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_HIDDescriptor, BtService, bsv_HidDescriptor, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_HIDDescriptorLen, BtService, bsv_HidDescriptorLen, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSVA_Dummy, BSVA_Incoming, BtService, bsv_Incoming, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENDTABLE
};

/* Pack table for BtEndpoint */
static const ULONG BtEndpointPT[] = {
    PACK_STARTTABLE(BEA_Dummy),
    PACK_ENTRY(BEA_Dummy, BEA_CanRead, BtEndpoint, bep_CanRead, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_CanWrite, BtEndpoint, bep_CanWrite, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_Service, BtEndpoint, bep_Service, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_Type, BtEndpoint, bep_Type, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_PSM, BtEndpoint, bep_PSM, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_CID, BtEndpoint, bep_CID, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_RFCOMMChannel, BtEndpoint, bep_RFCOMMChannel, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_Handle, BtEndpoint, bep_Handle, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_UUID16, BtEndpoint, bep_UUID16, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_Properties, BtEndpoint, bep_Properties, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_MaxPktSize, BtEndpoint, bep_MaxPktSize, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_Name, BtEndpoint, bep_Name, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_ReportID, BtEndpoint, bep_ReportID, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_ReportType, BtEndpoint, bep_ReportType, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_CCCDHandle, BtEndpoint, bep_CCCDHandle, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BEA_Dummy, BEA_ReportRefHandle, BtEndpoint, bep_RefHandle, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENDTABLE
};

/* Pack table for BtChannel */
static const ULONG BtChannelPT[] = {
    PACK_STARTTABLE(BCHA_Dummy),
    PACK_ENTRY(BCHA_Dummy, BCHA_Endpoint, BtChannel, bch_Endpoint, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BCHA_Dummy, BCHA_Error, BtChannel, bch_Error, PKCTRL_LONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BCHA_Dummy, BCHA_Actual, BtChannel, bch_Actual, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BCHA_Dummy, BCHA_Device, BtChannel, bch_Device, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BCHA_Dummy, BCHA_Timeout, BtChannel, bch_Timeout, PKCTRL_ULONG|PKCTRL_PACKUNPACK),
    PACK_WORDBIT(BCHA_Dummy, BCHA_AutoConnect, BtChannel, bch_Flags, PKCTRL_BIT|PKCTRL_PACKUNPACK, BCHF_AUTOCONNECT),
    PACK_WORDBIT(BCHA_Dummy, BCHA_NoWait, BtChannel, bch_Flags, PKCTRL_BIT|PKCTRL_PACKUNPACK, BCHF_NOWAIT),
    PACK_ENDTABLE
};

/* Pack table for BtAppBinding */
static const ULONG BtAppBindingPT[] = {
    PACK_STARTTABLE(BABA_Dummy),
    PACK_ENTRY(BABA_Dummy, BABA_ReleaseHook, BtAppBinding, bab_ReleaseHook, PKCTRL_IPTR|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BABA_Dummy, BABA_Device, BtAppBinding, bab_Device, PKCTRL_IPTR|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BABA_Dummy, BABA_UserData, BtAppBinding, bab_UserData, PKCTRL_IPTR|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BABA_Dummy, BABA_Task, BtAppBinding, bab_Task, PKCTRL_IPTR|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BABA_Dummy, BABA_ForceRelease, BtAppBinding, bab_ForceRelease, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENDTABLE
};

/* Pack table for BtEventNote */
static const ULONG BtEventNotePT[] = {
    PACK_STARTTABLE(BENA_Dummy),
    PACK_ENTRY(BENA_Dummy, BENA_EventID, BtEventNote, ben_Event, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BENA_Dummy, BENA_Param1, BtEventNote, ben_Param1, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BENA_Dummy, BENA_Param2, BtEventNote, ben_Param2, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BENA_Dummy, BENA_Data, BtEventNote, ben_Data, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BENA_Dummy, BENA_DataLength, BtEventNote, ben_DataLength, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BENA_Dummy, BENA_Device, BtEventNote, ben_Device, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENDTABLE
};

/* Pack table for BtGlobalCfg */
static const ULONG BtGlobalCfgPT[] = {
    PACK_STARTTABLE(BGCA_Dummy),
    PACK_ENTRY(BGCA_Dummy, BGCA_LogInfo, BtGlobalCfg, bgc_LogInfo, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_LogWarning, BtGlobalCfg, bgc_LogWarning, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_LogError, BtGlobalCfg, bgc_LogError, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_LogFailure, BtGlobalCfg, bgc_LogFailure, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_SubTaskPri, BtGlobalCfg, bgc_SubTaskPri, PKCTRL_WORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_BootDelay, BtGlobalCfg, bgc_BootDelay, PKCTRL_ULONG|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_PopupDeviceNew, BtGlobalCfg, bgc_PopupDeviceNew, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_PopupDeviceGone, BtGlobalCfg, bgc_PopupDeviceGone, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_PopupPairing, BtGlobalCfg, bgc_PopupPairing, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_PopupCloseDelay, BtGlobalCfg, bgc_PopupCloseDelay, PKCTRL_ULONG|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_PopupActivateWin, BtGlobalCfg, bgc_PopupActivateWin, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_PopupWinToFront, BtGlobalCfg, bgc_PopupWinToFront, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_Discoverable, BtGlobalCfg, bgc_Discoverable, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_Connectable, BtGlobalCfg, bgc_Connectable, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_DiscoveryTime, BtGlobalCfg, bgc_DiscoveryTime, PKCTRL_ULONG|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_AutoConnect, BtGlobalCfg, bgc_AutoConnect, PKCTRL_UWORD|PKCTRL_PACKUNPACK),
    PACK_ENTRY(BGCA_Dummy, BGCA_PrefsVersion, BtGlobalCfg, bgc_PrefsVersion, PKCTRL_ULONG|PKCTRL_UNPACKONLY),
    PACK_ENDTABLE
};

/* Pack table for BtServiceRecord */
static const ULONG BtServiceRecordPT[] = {
    PACK_STARTTABLE(BSRA_Dummy),
    PACK_ENTRY(BSRA_Dummy, BSRA_UUID16, BtServiceRecord, bsr_UUID16, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSRA_Dummy, BSRA_Protocol, BtServiceRecord, bsr_Protocol, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSRA_Dummy, BSRA_RFCOMMChannel, BtServiceRecord, bsr_Channel, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSRA_Dummy, BSRA_PSM, BtServiceRecord, bsr_PSM, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSRA_Dummy, BSRA_Name, BtServiceRecord, bsr_Name, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSRA_Dummy, BSRA_NumCharacteristics, BtServiceRecord, bsr_NumChars, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSRA_Dummy, BSRA_Owner, BtServiceRecord, bsr_Owner, PKCTRL_IPTR|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSRA_Dummy, BSRA_LEConnInterval, BtServiceRecord, bsr_LEConnInterval, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSRA_Dummy, BSRA_Enabled, BtServiceRecord, bsr_Enabled, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSRA_Dummy, BSRA_FirstHandle, BtServiceRecord, bsr_FirstHandle, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENTRY(BSRA_Dummy, BSRA_LastHandle, BtServiceRecord, bsr_LastHandle, PKCTRL_UWORD|PKCTRL_UNPACKONLY),
    PACK_ENDTABLE
};

static const ULONG *BtPTArray[BGA_LAST+1] = {
    NULL,
    BtBasePT,       /* BGA_STACK */
    BtClassPT,      /* BGA_BTCLASS */
    BtHardwarePT,   /* BGA_HARDWARE */
    BtDevicePT,     /* BGA_DEVICE */
    BtServicePT,    /* BGA_SERVICE */
    BtEndpointPT,   /* BGA_ENDPOINT */
    BtErrorMsgPT,   /* BGA_ERRORMSG */
    BtChannelPT,       /* BGA_CHANNEL */
    BtAppBindingPT, /* BGA_APPBINDING */
    BtEventNotePT,  /* BGA_EVENTNOTE */
    BtGlobalCfgPT,  /* BGA_STACKCFG */
    BtServiceRecordPT /* BGA_SERVICERECORD */
};
/* \\\ */

/* /// "btGetAttrsA()" */
/*****************************************************************************
    NAME
        LONG btGetAttrsA(

    SYNOPSIS
        ULONG type, APTR btstruct, struct TagItem *taglist)

    FUNCTION
        Read attributes of a Bluetooth object into caller-provided result storage.

    INPUTS
        type - BGA_* object type listed under TAGS.
        btstruct - Live object of that type. Ignored for BGA_STACK and
            BGA_STACKCFG, which use the library's current objects.
        taglist - Query tags, or NULL. Each ti_Data is a result address,
            not the value to retrieve.

    TAGS
        Supported tags follow, grouped by object type. Enum and flag values
        are defined in <libraries/bluetooth.h>. All table results use IPTR
        storage, including pointer-valued and narrow numeric attributes.

        BGA_STACK:

            Pointer or IPTR values:
                BSA_GlobalConfig.

            Unsigned values and booleans:
                BSA_ConfigRead, BSA_MemPoolUsage, BSA_CurrConfigHash,
                BSA_SavedConfigHash, BSA_ReleaseVersion, BSA_OSVersion,
                BSA_LEAdvertising, BSA_EIRServices, BSA_LEConnInterval.

            BSA_HardwareList, BSA_ClassList, BSA_ErrorMsgList,
            BSA_ServiceRecordList - borrowed struct List pointers.
            BSA_LENotifyPayload - ULONG result; minimum nonzero cached adapter
                payload, with a floor of 20 bytes. A snapshot, not a reservation.

        BGA_BTCLASS:

            Pointer or IPTR values:
                BCA_ClassBase, BCA_ClassName, BCA_FullPath.

            Unsigned values and booleans:
                BCA_UseCount.

        BGA_HARDWARE:

            Pointer or IPTR values:
                BHA_DeviceName, BHA_ProductName, BHA_Manufacturer,
                BHA_Description, BHA_Copyright, BHA_LocalName.

            Unsigned values and booleans:
                BHA_DeviceUnit, BHA_Version, BHA_Revision,
                BHA_DriverVersion, BHA_NumDevices, BHA_State,
                BHA_ClassOfDevice, BHA_HCIVersion, BHA_HCIRevision,
                BHA_LMPVersion, BHA_LMPSubversion, BHA_ManufacturerID,
                BHA_ACLMaxPktSize, BHA_ACLNumPkts, BHA_SCOMaxPktSize,
                BHA_SCONumPkts, BHA_LEACLMaxPktSize, BHA_LEACLNumPkts,
                BHA_ErrorCount, BHA_LastHCIError, BHA_IsClassic, BHA_IsLE,
                BHA_IsDiscovering, BHA_Discoverable, BHA_Connectable.

            BHA_DeviceList - borrowed struct List pointer.
            BHA_Address - borrowed BD_ADDR pointer.
            BHA_AddressString, BHA_ManufacturerName - borrowed strings.
            BHA_Features, BHA_LEFeatures - borrowed eight-byte feature arrays.
            BHA_LECaps, BHA_AcceptListSize, BHA_ResolvingListSize,
            BHA_LEReconnect, BHA_IsReady - IPTR results.

        BGA_DEVICE:

            Pointer or IPTR values:
                BDA_Name, BDA_OrigName, BDA_Hardware, BDA_Binding,
                BDA_BindingClass, BDA_IDString.

            Signed values:
                BDA_RSSI.

            Unsigned values and booleans:
                BDA_AddressType, BDA_ClassOfDevice, BDA_Appearance,
                BDA_ConnHandle, BDA_Role, BDA_LinkType, BDA_BondFlags,
                BDA_NumServices, BDA_VendorID, BDA_ProductID,
                BDA_ProductVersion, BDA_VendorIDSource, BDA_LMPVersion,
                BDA_ManufacturerID, BDA_AdvDataLength, BDA_PairingState,
                BDA_PairingRequest, BDA_PairingPasskey, BDA_IsNewToMe,
                BDA_InhibitPopup, BDA_InhibitClassBind, BDA_AutoConnect,
                BDA_Trusted, BDA_IsClassic, BDA_IsLE, BDA_IsDiscovered,
                BDA_IsRegistered, BDA_IsBonded, BDA_IsConnected,
                BDA_IsEncrypted, BDA_IsDead, BDA_HasAppBinding,
                BDA_ServicesKnown.

            BDA_ServiceList - borrowed struct List pointer.
            BDA_Address - borrowed BD_ADDR pointer.
            BDA_AddressString - borrowed string.
            BDA_AdvData - borrowed byte array; length is BDA_AdvDataLength.
            BDA_LastSeen, BDA_FirstSeen - borrowed DateStamp pointers.

        BGA_SERVICE:

            Pointer or IPTR values:
                BSVA_Device, BSVA_Name, BSVA_Binding, BSVA_BindingClass,
                BSVA_IDString, BSVA_ServiceClassIDs, BSVA_HIDDescriptor.

            Unsigned values and booleans:
                BSVA_UUID16, BSVA_Protocol, BSVA_PSM, BSVA_RFCOMMChannel,
                BSVA_RecordHandle, BSVA_StartHandle, BSVA_EndHandle,
                BSVA_Version, BSVA_IsPrimary, BSVA_NumEndpoints,
                BSVA_HIDDescriptorLen, BSVA_Incoming.

            BSVA_EndpointList - borrowed struct List pointer.
            BSVA_UUID - borrowed 16-byte UUID.
            BSVA_UUIDString - the borrowed service ID string, also returned
                by BSVA_IDString; not a separately formatted UUID string.

        BGA_ENDPOINT:

            Pointer or IPTR values:
                BEA_Service, BEA_Name.

            Unsigned values and booleans:
                BEA_CanRead, BEA_CanWrite, BEA_Type, BEA_PSM, BEA_CID,
                BEA_RFCOMMChannel, BEA_Handle, BEA_UUID16, BEA_Properties,
                BEA_MaxPktSize, BEA_ReportID, BEA_ReportType,
                BEA_CCCDHandle, BEA_ReportRefHandle.

            BEA_UUID - borrowed 16-byte UUID.
            BEA_IsOpen - IPTR boolean; tests the endpoint's channel pointer.

        BGA_ERRORMSG:

            Pointer or IPTR values:
                BEMA_Origin, BEMA_Msg.

            Unsigned values and booleans:
                BEMA_Level.

            BEMA_DateStamp - borrowed DateStamp pointer.

        BGA_CHANNEL:

            Pointer or IPTR values:
                BCHA_Endpoint, BCHA_Device.

            Signed values:
                BCHA_Error.

            Unsigned values and booleans:
                BCHA_Actual, BCHA_Timeout, BCHA_AutoConnect, BCHA_NoWait.

            BCHA_MaxPktSize - IPTR result from the endpoint, or zero for a
                channel without an endpoint.

        BGA_APPBINDING:

            Pointer or IPTR values:
                BABA_ReleaseHook, BABA_Device, BABA_UserData, BABA_Task.

            Unsigned values and booleans:
                BABA_ForceRelease.

        BGA_EVENTNOTE:

            Pointer or IPTR values:
                BENA_Param1, BENA_Param2, BENA_Data, BENA_Device.

            Unsigned values and booleans:
                BENA_EventID, BENA_DataLength.

        BGA_STACKCFG:

            Signed values:
                BGCA_SubTaskPri.

            Unsigned values and booleans:
                BGCA_LogInfo, BGCA_LogWarning, BGCA_LogError,
                BGCA_LogFailure, BGCA_BootDelay, BGCA_PopupDeviceNew,
                BGCA_PopupDeviceGone, BGCA_PopupPairing,
                BGCA_PopupCloseDelay, BGCA_PopupActivateWin,
                BGCA_PopupWinToFront, BGCA_Discoverable, BGCA_Connectable,
                BGCA_DiscoveryTime, BGCA_AutoConnect, BGCA_PrefsVersion.

            BGCA_LocalName - borrowed string in the global configuration.

        BGA_SERVICERECORD:

            Pointer or IPTR values:
                BSRA_Name, BSRA_Owner.

            Unsigned values and booleans:
                BSRA_UUID16, BSRA_Protocol, BSRA_RFCOMMChannel, BSRA_PSM,
                BSRA_NumCharacteristics, BSRA_LEConnInterval, BSRA_Enabled,
                BSRA_FirstHandle, BSRA_LastHandle.

            BSRA_UUID128 - borrowed 16-byte UUID, or NULL when the record
                does not use a 128-bit UUID.

    RESULT
        Number of recognized attributes written, or -1 for an unsupported
        type. Zero means no requested attribute was handled. Unknown tags
        leave their destination untouched. Only the first occurrence of each
        recognized tag is used; the count is not the tag-list length.

    NOTES
        Use an aligned IPTR slot for each table-derived result, even when
        the underlying value is a byte, word or ULONG. Signed fields are
        sign-extended; interpret their result as SIPTR when needed. For the
        explicit pointer results listed under TAGS, supply the address of a
        pointer of the stated type. BSA_LENotifyPayload is the exception
        among scalar results: its destination must be ULONG storage.

        No destination may be NULL for a recognized query. For types other
        than STACK and STACKCFG, the object must match type and remain live;
        there is no runtime handle validation. Pointer-valued attributes may return NULL.

        Returned strings, arrays, lists and object pointers are borrowed.
        Do not modify or free them. Coordinate object lifetime and updates;
        return does not acquire a reference or copy pointed-to data. Traverse
        base-owned lists under the base read lock and device-owned lists under
        the appropriate device lock. Event data is valid only until ReplyMsg().

        Call from task context with bluetooth.library open. Apart from the
        payload calculation's internal base lock, this function does not lock
        objects or provide an atomic snapshot across attributes. Copy needed
        data while its owner is protected. Service and endpoint pointers can
        be invalidated by remote service refresh.

    SEE ALSO
        btSetAttrsA(), btLockReadBase(), btLockReadDevice(), UnpackStructureTags()

*****************************************************************************/
AROS_LH3(LONG, btGetAttrsA,
         AROS_LHA(ULONG, type, D0),
         AROS_LHA(APTR, btstruct, A0),
         AROS_LHA(struct TagItem *, tags, A1),
         LIBBASETYPEPTR, BluetoothBase, 21, bt)
{
    AROS_LIBFUNC_INIT
    struct TagItem *ti;
    ULONG count = 0;
    ULONG *packtab = NULL;

    KPRINTF(1, ("btGetAttrsA(%ld, %p, %p)\n", type, btstruct, tags));

    if(type <= BGA_LAST) {
        packtab = (ULONG *) BtPTArray[type];
    }

    switch(type) {
    case BGA_STACK:
        btstruct = BluetoothBase;
        if((ti = FindTagItem(BSA_HardwareList, tags))) {
            *((struct List **) ti->ti_Data) = &BluetoothBase->bt_Hardware;
            count++;
        }
        if((ti = FindTagItem(BSA_ClassList, tags))) {
            *((struct List **) ti->ti_Data) = &BluetoothBase->bt_Classes;
            count++;
        }
        if((ti = FindTagItem(BSA_LENotifyPayload, tags))) {
            struct BtHardware *bth;
            ULONG payload = 0;

            btLockReadBase();
            for(bth = (struct BtHardware *) BluetoothBase->bt_Hardware.lh_Head;
                bth->bth_Node.ln_Succ; bth = (struct BtHardware *) bth->bth_Node.ln_Succ) {
                UWORD p = bth->bth_LENotifyPayload;
                if(p && (!payload || (p < payload))) {
                    payload = p;
                }
            }
            btUnlockBase();
            *((ULONG *) ti->ti_Data) = (payload > 20) ? payload : 20;
            count++;
        }
        if((ti = FindTagItem(BSA_ErrorMsgList, tags))) {
            *((struct List **) ti->ti_Data) = &BluetoothBase->bt_ErrorMsgs;
            count++;
        }
        if((ti = FindTagItem(BSA_ServiceRecordList, tags))) {
            *((struct List **) ti->ti_Data) = &BluetoothBase->bt_ServiceRecords;
            count++;
        }
        break;

    case BGA_SERVICERECORD:
        if((ti = FindTagItem(BSRA_UUID128, tags))) {
            struct BtServiceRecord *bsr = (struct BtServiceRecord *) btstruct;
            *((UBYTE **) ti->ti_Data) = (bsr->bsr_UUIDLen == 16) ? bsr->bsr_UUID128 : NULL;
            count++;
        }
        break;

    case BGA_STACKCFG:
        btstruct = BluetoothBase->bt_GlobalCfg;
        if((ti = FindTagItem(BGCA_LocalName, tags))) {
            *((STRPTR *) ti->ti_Data) = (STRPTR) BluetoothBase->bt_GlobalCfg->bgc_LocalName;
            count++;
        }
        break;

    case BGA_HARDWARE: {
        struct BtHardware *bth = (struct BtHardware *) btstruct;
        if((ti = FindTagItem(BHA_DeviceList, tags))) {
            *((struct List **) ti->ti_Data) = &bth->bth_Devices;
            count++;
        }
        if((ti = FindTagItem(BHA_Address, tags))) {
            *((BD_ADDR **) ti->ti_Data) = &bth->bth_Address;
            count++;
        }
        if((ti = FindTagItem(BHA_AddressString, tags))) {
            *((STRPTR *) ti->ti_Data) = (STRPTR) bth->bth_AddrString;
            count++;
        }
        if((ti = FindTagItem(BHA_Features, tags))) {
            *((UBYTE **) ti->ti_Data) = bth->bth_Features;
            count++;
        }
        if((ti = FindTagItem(BHA_LEFeatures, tags))) {
            *((UBYTE **) ti->ti_Data) = bth->bth_LEFeatures;
            count++;
        }
        if((ti = FindTagItem(BHA_LECaps, tags))) {
            *((IPTR *) ti->ti_Data) = bth->bth_LECaps;
            count++;
        }
        if((ti = FindTagItem(BHA_AcceptListSize, tags))) {
            *((IPTR *) ti->ti_Data) = bth->bth_AcceptListSize;
            count++;
        }
        if((ti = FindTagItem(BHA_ResolvingListSize, tags))) {
            *((IPTR *) ti->ti_Data) = bth->bth_ResolvingListSize;
            count++;
        }
        if((ti = FindTagItem(BHA_LEReconnect, tags))) {
            *((IPTR *) ti->ti_Data) = bth->bth_LEReconnect;
            count++;
        }
        if((ti = FindTagItem(BHA_ManufacturerName, tags))) {
            *((STRPTR *) ti->ti_Data) = btNumToStr(BNTS_MANUFACTURER, bth->bth_ManufacturerID, "unknown");
            count++;
        }
        if((ti = FindTagItem(BHA_IsReady, tags))) {
            *((IPTR *) ti->ti_Data) = (bth->bth_State == BHS_READY);
            count++;
        }
        break;
    }

    case BGA_DEVICE: {
        struct BtDevice *bd = (struct BtDevice *) btstruct;
        if((ti = FindTagItem(BDA_ServiceList, tags))) {
            *((struct List **) ti->ti_Data) = &bd->bd_Services;
            count++;
        }
        if((ti = FindTagItem(BDA_Address, tags))) {
            *((BD_ADDR **) ti->ti_Data) = &bd->bd_Address;
            count++;
        }
        if((ti = FindTagItem(BDA_AddressString, tags))) {
            *((STRPTR *) ti->ti_Data) = (STRPTR) bd->bd_AddrString;
            count++;
        }
        if((ti = FindTagItem(BDA_AdvData, tags))) {
            *((UBYTE **) ti->ti_Data) = bd->bd_AdvData;
            count++;
        }
        if((ti = FindTagItem(BDA_LastSeen, tags))) {
            *((struct DateStamp **) ti->ti_Data) = &bd->bd_LastSeen;
            count++;
        }
        if((ti = FindTagItem(BDA_FirstSeen, tags))) {
            *((struct DateStamp **) ti->ti_Data) = &bd->bd_FirstSeen;
            count++;
        }
        break;
    }

    case BGA_SERVICE: {
        struct BtService *bsv = (struct BtService *) btstruct;
        if((ti = FindTagItem(BSVA_EndpointList, tags))) {
            *((struct List **) ti->ti_Data) = &bsv->bsv_Endpoints;
            count++;
        }
        if((ti = FindTagItem(BSVA_UUID, tags))) {
            *((UBYTE **) ti->ti_Data) = bsv->bsv_UUID;
            count++;
        }
        if((ti = FindTagItem(BSVA_UUIDString, tags))) {
            /* returns a static per-service buffer built from the UUID */
            *((STRPTR *) ti->ti_Data) = bsv->bsv_IDString;
            count++;
        }
        break;
    }

    case BGA_ENDPOINT: {
        struct BtEndpoint *bep = (struct BtEndpoint *) btstruct;
        if((ti = FindTagItem(BEA_UUID, tags))) {
            *((UBYTE **) ti->ti_Data) = bep->bep_UUID;
            count++;
        }
        if((ti = FindTagItem(BEA_IsOpen, tags))) {
            *((IPTR *) ti->ti_Data) = (bep->bep_Chan != NULL);
            count++;
        }
        break;
    }

    case BGA_ERRORMSG:
        if((ti = FindTagItem(BEMA_DateStamp, tags))) {
            *((struct DateStamp **) ti->ti_Data) = &(((struct BtErrorMsg *) btstruct)->bem_DateStamp);
            count++;
        }
        break;

    case BGA_CHANNEL: {
        struct BtChannel *bch = (struct BtChannel *) btstruct;
        if((ti = FindTagItem(BCHA_MaxPktSize, tags))) {
            *((IPTR *) ti->ti_Data) = bch->bch_Endpoint ? bch->bch_Endpoint->bep_MaxPktSize : 0;
            count++;
        }
        break;
    }
    }
    if(packtab) {
        return((LONG) (UnpackStructureTags(btstruct, (ULONG *) packtab, tags)+count));
    } else {
        return(-1);
    }
    AROS_LIBFUNC_EXIT
}
/* \\\ */

/* /// "btSetAttrsA()" */
/*****************************************************************************
    NAME
        LONG btSetAttrsA(

    SYNOPSIS
        ULONG type, APTR btstruct, struct TagItem *taglist)

    FUNCTION
        Set writable attributes of a Bluetooth object.

    INPUTS
        type - BGA_* object type.
        btstruct - Live object of that type. Ignored for BGA_STACK and
            BGA_STACKCFG, which use the library's current objects.
        taglist - Assignment tags, or NULL. ti_Data contains the value;
            string and object values are pointers, not output addresses.

    TAGS
        BGA_STACK:
            BSA_ConfigRead - Stored UWORD configuration-loaded flag.
            BSA_SavedConfigHash - Stored ULONG saved-configuration hash.
            BSA_LEAdvertising - Boolean LE advertising policy.
            BSA_EIRServices - Boolean classic service-advertising policy.
            BSA_LEConnInterval - Preferred peripheral connection interval
                in 1.25 ms units; 0 leaves selection to the central, and
                values above 1199 are limited to 1199.

        BGA_HARDWARE:
            BHA_LocalName - NUL-terminated name; NULL requests an empty name.
            BHA_ClassOfDevice - ULONG class-of-device value.
            BHA_Discoverable, BHA_Connectable - Boolean classic scan modes.
                An omitted mode keeps its current flag value.

        BGA_DEVICE:
            BDA_Name - Nonempty NUL-terminated custom name, copied. NULL,
                empty and identical names are counted without replacing it.
            BDA_InhibitPopup, BDA_InhibitClassBind, BDA_AutoConnect,
            BDA_Trusted - Stored UWORD policy fields; use zero or one.
            BDA_Binding, BDA_BindingClass - Direct binding pointers. No claim,
                release callback or usage-count adjustment is performed.

        BGA_SERVICE:
            BSVA_Binding, BSVA_BindingClass - Direct binding pointers, with
                no binding lifecycle management.

        BGA_CHANNEL:
            BCHA_Timeout - Stored ULONG timeout in milliseconds; setting it
                does not establish that a request path enforces the timeout.
            BCHA_AutoConnect, BCHA_NoWait - Boolean channel flags. Their
                effect depends on the request and transport.

        BGA_APPBINDING:
            BABA_ReleaseHook, BABA_Device, BABA_Task - Borrowed pointers.
            BABA_UserData - IPTR callback data.
            BABA_ForceRelease - Stored UWORD flag. Assigning it does not
                release anything. Use btClaimAppBindingA() to make a claim.

        BGA_STACKCFG:
            BGCA_LogInfo, BGCA_LogWarning, BGCA_LogError, BGCA_LogFailure,
            BGCA_PopupDeviceNew, BGCA_PopupDeviceGone, BGCA_PopupPairing,
            BGCA_PopupActivateWin, BGCA_PopupWinToFront, BGCA_Discoverable,
            BGCA_Connectable, BGCA_AutoConnect - UWORD flags; use zero or one.
            BGCA_SubTaskPri - Signed WORD priority for subsequently spawned
                subtasks; values are not validated against scheduler limits.
            BGCA_BootDelay - ULONG delay in seconds used during stack startup.
            BGCA_PopupCloseDelay - ULONG popup close-delay setting.
            BGCA_DiscoveryTime - ULONG default discovery duration in seconds.
            BGCA_LocalName - Copied into the 64-byte global name buffer;
                supply at most 63 bytes plus NUL. NULL clears the name. The
                radios take a changed name, or when cleared the default
                (HOSTNAME, else "AROS"), from the event handler, as they do
                for a loaded or imported configuration.

        BGA_SERVICERECORD:
            BSRA_Enabled - Boolean local service availability. Updates the
                relevant advertising sequence and, for GATT, interval policy.

        BGA_BTCLASS, BGA_ENDPOINT, BGA_ERRORMSG and BGA_EVENTNOTE have no
        writable attributes. Other tags, including read-only fields and
        creation-only service-record tags, are ignored.

    RESULT
        Number of recognized assignments, or -1 for an unsupported type.
        Zero means no writable tag was handled. Only the first occurrence of
        each recognized tag is used. The count does not confirm allocation,
        controller-command success, persistence or completion of side effects.

    NOTES
        Assignments are not transactional or processed in tag-list order.
        Manual handlers run before table assignments. Numeric table values
        are narrowed to their stored field width without range checks.
        Pointer fields are assigned directly, without copying or retaining
        objects; only the documented string setters copy their input.

        Coordinate object lifetime and concurrent writers. No general object
        lock is taken. Change channel attributes only while the channel is
        idle. Direct binding setters are for code that already owns the
        binding protocol; use claim/release APIs for normal binding changes.

        Hardware assignments wait for the hardware task using SIGF_SINGLE;
        call from another task without locks that worker needs. No caller
        timeout is provided. Device and global configuration updates can
        also acquire configuration locks. Keep all input pointers and the
        library valid until return.

        Device name/policy changes update in-memory configuration, without a
        disk save. STACKCFG updates its configuration chunk and checks for
        changes even with an empty tag list. Applying global defaults does
        not synchronously reconfigure every adapter. Advertising and interval
        changes are consumed later; no negotiated radio setting is promised.

    BUGS
        Hardware command errors are discarded although their tags are counted.
        Device-name replacement frees the old name before allocating its copy;
        failure loses the old value. A replacement must not alias that storage.
        BGCA_LocalName copies at most 63 bytes without explicitly writing the
        last byte of the buffer. A short terminated input avoids depending on
        that byte's prior contents; truncation is not reported.

    SEE ALSO
        btGetAttrsA(), btClaimAppBindingA(), btSaveCfgToDisk(), PackStructureTags()

*****************************************************************************/
AROS_LH3(LONG, btSetAttrsA,
         AROS_LHA(ULONG, type, D0),
         AROS_LHA(APTR, btstruct, A0),
         AROS_LHA(struct TagItem *, tags, A1),
         LIBBASETYPEPTR, BluetoothBase, 22, bt)
{
    AROS_LIBFUNC_INIT
    struct TagItem *ti;
    ULONG count = 0;
    ULONG *packtab = NULL;
    BOOL savepopocfg = FALSE;
    BOOL checkcfgupdate = FALSE;
    LONG res;

    KPRINTF(1, ("btSetAttrsA(%ld, %p, %p)\n", type, btstruct, tags));

    if(type <= BGA_LAST) {
        packtab = (ULONG *) BtPTArray[type];
    }

    switch(type) {
    case BGA_DEVICE: {
        struct BtDevice *bd = (struct BtDevice *) btstruct;
        if(FindTagItem(BDA_InhibitPopup, tags) || FindTagItem(BDA_InhibitClassBind, tags) ||
           FindTagItem(BDA_AutoConnect, tags) || FindTagItem(BDA_Trusted, tags)) {
            savepopocfg = TRUE;
        }
        if((ti = FindTagItem(BDA_Name, tags))) {
            STRPTR newname = (STRPTR) ti->ti_Data;
            if(newname && *newname && (!bd->bd_Name || strcmp(bd->bd_Name, newname))) {
                btFreeVec(bd->bd_Name);
                bd->bd_Name = btCopyStr(newname);
                bd->bd_Node.ln_Name = bd->bd_Name;
                savepopocfg = TRUE;
            }
            count++;
        }
        break;
    }

    case BGA_HARDWARE: {
        struct BtHardware *bth = (struct BtHardware *) btstruct;
        LONG err = 0;
        if((ti = FindTagItem(BHA_LocalName, tags))) {
            bSubmitCtrl(BluetoothBase, bth, NULL, BTPRI_SETLOCALNAME, BTNAME_APPLICATION, 0, (APTR) ti->ti_Data,
                        ti->ti_Data ? strlen((STRPTR) ti->ti_Data) : 0, &err);
            count++;
        }
        if((ti = FindTagItem(BHA_ClassOfDevice, tags))) {
            ULONG cod = ti->ti_Data;
            bSubmitCtrl(BluetoothBase, bth, NULL, BTPRI_SETCOD, 0, 0, &cod, sizeof(cod), &err);
            count++;
        }
        if(FindTagItem(BHA_Discoverable, tags) || FindTagItem(BHA_Connectable, tags)) {
            UWORD disc = (bth->bth_Flags & BTHF_DISCOVERABLE) ? 1 : 0;
            UWORD conn = (bth->bth_Flags & BTHF_CONNECTABLE) ? 1 : 0;
            if((ti = FindTagItem(BHA_Discoverable, tags))) {
                disc = ti->ti_Data ? 1 : 0;
                count++;
            }
            if((ti = FindTagItem(BHA_Connectable, tags))) {
                conn = ti->ti_Data ? 1 : 0;
                count++;
            }
            bSubmitCtrl(BluetoothBase, bth, NULL, BTPRI_SETSCANMODE, disc, conn, NULL, 0, &err);
        }
        break;
    }

    case BGA_STACK:
        btstruct = BluetoothBase;
        if((ti = FindTagItem(BSA_LEAdvertising, tags))) {
            /* the radio tasks pick the change up with their next tick */
            BluetoothBase->bt_LEAdvertising = ti->ti_Data ? TRUE : FALSE;
            BluetoothBase->bt_LEAdvSeq++;
            count++;
        }
        if((ti = FindTagItem(BSA_LEConnInterval, tags))) {
            /* peripheral links ask for it with their next tick */
            /* The fixed 3 s supervision timeout must be strictly greater
               than twice the maximum interval: 1200 units is already 3 s. */
            BluetoothBase->bt_LEConnInterval = (ti->ti_Data >= 1200) ? 1199 : (ULONG) ti->ti_Data;
            bUpdateLEConnInterval(BluetoothBase);
            count++;
        }
        if((ti = FindTagItem(BSA_EIRServices, tags))) {
            BluetoothBase->bt_EIRServices = ti->ti_Data ? TRUE : FALSE;
            BluetoothBase->bt_EIRSeq++;
            count++;
        }
        break;

    case BGA_SERVICERECORD: {
        struct BtServiceRecord *bsr = (struct BtServiceRecord *) btstruct;
        if((ti = FindTagItem(BSRA_Enabled, tags))) {
            bsr->bsr_Enabled = ti->ti_Data ? TRUE : FALSE;
            /* the service list the radios broadcast follows */
            if(bsr->bsr_Protocol == BSVP_ATT) {
                BluetoothBase->bt_LEAdvSeq++;
                bUpdateLEConnInterval(BluetoothBase);
            } else {
                BluetoothBase->bt_EIRSeq++;
            }
            count++;
        }
        break;
    }

    case BGA_STACKCFG:
        btstruct = BluetoothBase->bt_GlobalCfg;
        if((ti = FindTagItem(BGCA_LocalName, tags))) {
            STRPTR src = (STRPTR) ti->ti_Data;
            if(src) {
                strncpy((char *) BluetoothBase->bt_GlobalCfg->bgc_LocalName, src, sizeof(BluetoothBase->bt_GlobalCfg->bgc_LocalName)-1);
            } else {
                BluetoothBase->bt_GlobalCfg->bgc_LocalName[0] = 0;
            }
            count++;
        }
        checkcfgupdate = TRUE;
        break;
    }
    if(packtab) {
        res = (LONG) (PackStructureTags(btstruct, packtab, tags)+count);
    } else {
        res = -1;
    }
    if(savepopocfg) {
        /* per-device settings (name, popup/bind/connect policy): in memory
           only, the prefs' Save/Use writes them - as Poseidon does */
        bStoreDevConfig(BluetoothBase, (struct BtDevice *) btstruct, FALSE);
    }
    if(checkcfgupdate) {
        struct BtIFFContext *pic;
        bLockSemExcl(BluetoothBase, &BluetoothBase->bt_ConfigLock);
        pic = btFindCfgForm(NULL, IFFFORM_BTSTACKCFG);
        if(pic) {
            bAddCfgChunk(BluetoothBase, pic, BluetoothBase->bt_GlobalCfg);
        }
        bUnlockSem(BluetoothBase, &BluetoothBase->bt_ConfigLock);
        bCheckCfgChanged(BluetoothBase);
    }
    return(res);
    AROS_LIBFUNC_EXIT
}
/* \\\ */
