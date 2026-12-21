/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: The watchdog's canary tasks of the esp32p4-riscv target.

    One task per hart, bound to it, above every ordinary task, that waits
    half a second on timer.device and then reports that it woke
    (krnWdtCanaryBeat(), kernel_wdt.c). The watchdog feeder stops feeding
    when a canary has not woken for three seconds. The wake takes the whole
    path of a task becoming ready: the timer interrupt, exec's VBlank
    server, the reply, the signal and, for hart 1, the inter-hart interrupt,
    and then the dispatcher has to pick the task. A hart that takes
    interrupts but runs no task fails that, and so does a task that holds
    Forbid() for good.

    Cold-started after dos.library, like the other late services: before
    that the tick alone is the sign of life.
*/

#define __NOLIBBASE__

#include <aros/asmcall.h>
#include <devices/timer.h>
#include <exec/io.h>
#include <exec/ports.h>
#include <exec/resident.h>
#include <exec/tasks.h>
#include <proto/exec.h>
#include <utility/tagitem.h>

#include <proto/kernel.h>

#include "hardware.h"
#include "kernel_intern.h"

#define CANARY_PRIORITY     100
#define CANARY_STACK        8192
#define CANARY_PERIOD_US    500000

static struct Library *KernelBase;

static void canary_task(struct ExecBase *SysBase)
{
    unsigned long hart;
    struct MsgPort *port;
    struct timerequest *tr;
    BOOL reported = FALSE;

    asm volatile("csrr %0, mhartid" : "=r"(hart));

    port = CreateMsgPort();
    tr = port ? (struct timerequest *)CreateIORequest(port, sizeof(*tr)) : NULL;
    if (!tr || OpenDevice((CONST_STRPTR)"timer.device", UNIT_VBLANK,
                          (struct IORequest *)tr, 0))
    {
        krnP4PutStr("[wdt] canary of hart ");
        krnP4PutDec((uint32_t)hart);
        krnP4PutStr(" could not open timer.device; this hart has the tick only\n");
#ifdef P4_FLASH_LAYOUT_AB
        krnP4ABFail("A/B watchdog canary could not open timer.device");
#endif
        if (tr)
            DeleteIORequest((struct IORequest *)tr);
        if (port)
            DeleteMsgPort(port);
        return;
    }

    for (;;)
    {
        tr->tr_node.io_Command = TR_ADDREQUEST;
        tr->tr_time.tv_secs = 0;
        tr->tr_time.tv_micro = CANARY_PERIOD_US;
        if (DoIO((struct IORequest *)tr))
        {
            krnP4PutStr("[timer] request failed on hart ");
            krnP4PutDec((uint32_t)hart);
            krnP4PutStr("\n");
#ifdef P4_FLASH_LAYOUT_AB
            krnP4ABFail("A/B watchdog canary timer request failed");
#endif
            break;
        }
        if (krnWdtCanaryBeat((unsigned int)hart) && hart == 0 && !reported)
        {
            /* Report from one hart to keep simultaneous console writes
             * from dropping either half of the two-hart boot evidence. */
            krnP4PutStr("[timer] VBlank requests completed on both harts\n");
            reported = TRUE;
        }
#ifdef P4_FLASH_LAYOUT_AB
        if (hart == 0 && reported)
            (void)krnP4ABConfirm();
#endif
    }
    CloseDevice((struct IORequest *)tr);
    DeleteIORequest((struct IORequest *)tr);
    DeleteMsgPort(port);
}

static BOOL start_canary(struct ExecBase *SysBase, unsigned int hart)
{
    void *aff = KrnAllocCPUMask();
    char *name = hart ? "WDT canary 1" : "WDT canary 0";

    if (!aff)
        return FALSE;
    KrnGetCPUMask(hart, aff);
    return NewCreateTask(TASKTAG_NAME, (IPTR)name,
                         TASKTAG_AFFINITY, (IPTR)aff,
                         TASKTAG_PRI, CANARY_PRIORITY,
                         TASKTAG_STACKSIZE, CANARY_STACK,
                         TASKTAG_PC, (IPTR)canary_task,
                         TASKTAG_ARG1, (IPTR)SysBase,
                         TAG_DONE) != NULL;
}

extern const struct Resident krnP4WdtCanaryResident;

AROS_UFH3(static APTR, canary_init,
          AROS_UFPA(void *, dummy, D0),
          AROS_UFPA(BPTR, segList, A0),
          AROS_UFPA(struct ExecBase *, SysBase, A6))
{
    AROS_USERFUNC_INIT

    unsigned int hart;
    ULONG online;

    if (!krnWdtArmed())
    {
#ifdef P4_FLASH_LAYOUT_AB
        krnP4ABFail("A/B watchdog canaries require the main watchdog");
#endif
        return NULL;
    }

    KernelBase = OpenResource("kernel.resource");
    if (!KernelBase)
    {
#ifdef P4_FLASH_LAYOUT_AB
        krnP4ABFail("A/B watchdog canaries could not open kernel.resource");
#endif
        return NULL;
    }

    online = __atomic_load_n(&__p4_harts_online, __ATOMIC_ACQUIRE);
    for (hart = 0; hart < 2; hart++)
    {
        if (!(online & (1UL << hart)))
            continue;
        if (!start_canary(SysBase, hart))
        {
            krnP4PutStr("[wdt] canary of hart ");
            krnP4PutDec(hart);
            krnP4PutStr(" not created\n");
#ifdef P4_FLASH_LAYOUT_AB
            krnP4ABFail("A/B watchdog canary task could not be created");
#endif
        }
    }
    return NULL;

    AROS_USERFUNC_EXIT
}

/* Start once Exec and the higher-priority timer resident are initialized. */
const struct Resident krnP4WdtCanaryResident =
{
    RTC_MATCHWORD,
    (struct Resident *)&krnP4WdtCanaryResident,
    (APTR)((const char *)&krnP4WdtCanaryResident + sizeof(struct Resident)),
    RTF_COLDSTART,
    1,
    NT_TASK,
    -124,
    "esp32p4 watchdog canary",
    "esp32p4 watchdog canary 1.0",
    &canary_init
};
