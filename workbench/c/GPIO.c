/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Fabian Schmieder (@metaneutrons)

    Desc: Universal GPIO CLI command for AROS (C:GPIO).
*/

/******************************************************************************

    NAME

        GPIO

    SYNOPSIS

        PIN/A/N,SET/N,GET/S,MODE/K,PULL/K,WAIT/K,DEBOUNCE/K/N

    LOCATION

        C:

    FUNCTION

        Controls and queries hardware GPIO pins via gpio.resource.

    INPUTS

        PIN   -- (Required) Target GPIO pin number (e.g. 12).
        SET   -- Set pin output value to 0 (LOW) or 1 (HIGH).
        GET   -- Read and print current digital input level (0 or 1).
        MODE  -- Configure pin mode: IN (Input), OUT (Output), ALT (Alternate).
        PULL  -- Configure pull resistor: NONE, UP, DOWN.
        WAIT  -- Wait for an edge: RISING, FALLING or BOTH (pins 0-27),
                 then print the level. CTRL-C aborts with WARN.
        DEBOUNCE -- Milliseconds the pin must stay quiet after an edge
                 before WAIT accepts it (default 20, 0 = off). A level that
                 does not match the edge (e.g. a release for FALLING) is
                 ignored. Resolution is 1/50 s.

    EXAMPLES

        GPIO 12 MODE OUT
        GPIO 12 SET 1
        GPIO 12 GET
        GPIO 13 PULL UP
        GPIO 17 MODE IN PULL UP WAIT FALLING

******************************************************************************/

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <aros/libcall.h>
#include <exec/interrupts.h>
#include <string.h>

#define GPIOSet(pin, val) \
    AROS_LC2NR(void, GPIOSet, \
        AROS_LCA(unsigned int, (pin), D0), \
        AROS_LCA(unsigned int, (val), D1), \
        struct Library *, GPIOBase, 1, Gpio)

#define GPIOSetFunc(pin, val) \
    AROS_LC2NR(void, GPIOSetFunc, \
        AROS_LCA(unsigned int, (pin), D0), \
        AROS_LCA(unsigned int, (val), D1), \
        struct Library *, GPIOBase, 2, Gpio)

#define GPIOGet(pin) \
    AROS_LC1(unsigned int, GPIOGet, \
        AROS_LCA(unsigned int, (pin), D0), \
        struct Library *, GPIOBase, 3, Gpio)

#define GPIOSetPull(pin, pull) \
    AROS_LC2NR(void, GPIOSetPull, \
        AROS_LCA(unsigned int, (pin), D0), \
        AROS_LCA(unsigned int, (pull), D1), \
        struct Library *, GPIOBase, 4, Gpio)

#define GPIOAddIntHandler(pin, edges, is) \
    AROS_LC3(BOOL, GPIOAddIntHandler, \
        AROS_LCA(unsigned int, (pin), D0), \
        AROS_LCA(unsigned int, (edges), D1), \
        AROS_LCA(struct Interrupt *, (is), A0), \
        struct Library *, GPIOBase, 6, Gpio)

#define GPIORemIntHandler(pin, is) \
    AROS_LC2NR(void, GPIORemIntHandler, \
        AROS_LCA(unsigned int, (pin), D0), \
        AROS_LCA(struct Interrupt *, (is), A0), \
        struct Library *, GPIOBase, 7, Gpio)

#define GPIO_EDGE_RISING  1
#define GPIO_EDGE_FALLING 2
#define GPIO_EDGE_BOTH    3

static const char version_tag[] = "$VER: GPIO 0.3 (04.12.2026) by Fabian Schmieder\r\n";

#define TEMPLATE "PIN/A/N,SET/N,GET/S,MODE/K,PULL/K,WAIT/K,DEBOUNCE/K/N"

enum {
    ARG_PIN,
    ARG_SET,
    ARG_GET,
    ARG_MODE,
    ARG_PULL,
    ARG_WAIT,
    ARG_DEBOUNCE,
    NUM_ARGS
};

struct WaitData {
    struct Task *task;
    ULONG sigmask;
};

AROS_INTH1(edge_handler, struct WaitData *, wd)
{
    AROS_INTFUNC_INIT

    Signal(wd->task, wd->sigmask);
    return FALSE;

    AROS_INTFUNC_EXIT
}

static LONG wait_edge(struct Library *GPIOBase, ULONG pin, CONST_STRPTR edge_str, ULONG debounce_ms)
{
    struct WaitData wd;
    struct Interrupt is;
    ULONG edges = GPIO_EDGE_BOTH;
    LONG sig, ret = RETURN_OK;

    if (edge_str[0] == 'R' || edge_str[0] == 'r') edges = GPIO_EDGE_RISING;
    else if (edge_str[0] == 'F' || edge_str[0] == 'f') edges = GPIO_EDGE_FALLING;

    if ((sig = AllocSignal(-1)) < 0)
        return RETURN_FAIL;

    wd.task = FindTask(NULL);
    wd.sigmask = 1UL << sig;
    memset(&is, 0, sizeof(is));
    is.is_Node.ln_Type = NT_INTERRUPT;
    is.is_Node.ln_Name = "GPIO";
    is.is_Code = (VOID_FUNC)edge_handler;
    is.is_Data = &wd;

    /* Both edges, so every bounce restarts the quiet period */
    if (!GPIOAddIntHandler(pin, debounce_ms ? GPIO_EDGE_BOTH : edges, &is)) {
        PutStr("ERROR: no interrupt for this pin (in use, out of range or unsupported).\n");
        ret = RETURN_FAIL;
    } else {
        ULONG ticks = (debounce_ms * TICKS_PER_SECOND + 999) / 1000;
        ULONG level;

        for (;;) {
            if (!(Wait(wd.sigmask | SIGBREAKF_CTRL_C) & wd.sigmask)) {
                ret = RETURN_WARN;
                break;
            }
            /* wait until no edge arrives for a whole period; a pin that never
               settles must still let Ctrl-C through */
            while (ticks) {
                SetSignal(0, wd.sigmask);
                Delay(ticks);
                if (SetSignal(0, 0) & SIGBREAKF_CTRL_C)
                    break;
                if (!(SetSignal(0, 0) & wd.sigmask))
                    break;
            }
            if (SetSignal(0, 0) & SIGBREAKF_CTRL_C) {
                ret = RETURN_WARN;
                break;
            }
            level = GPIOGet(pin);
            if (!debounce_ms || edges == GPIO_EDGE_BOTH ||
                level == ((edges == GPIO_EDGE_RISING) ? 1 : 0)) {
                PutStr(level ? "1\n" : "0\n");
                break;
            }
        }
        GPIORemIntHandler(pin, &is);
    }

    FreeSignal(sig);
    return ret;
}

int main(int argc, char **argv)
{
    struct RDArgs *rdargs;
    IPTR args[NUM_ARGS] = {0};
    LONG ret = RETURN_OK;

    rdargs = ReadArgs(TEMPLATE, args, NULL);
    if (!rdargs) {
        PrintFault(IoErr(), "GPIO");
        return RETURN_ERROR;
    }

    struct Library *GPIOBase = (struct Library *)OpenResource("gpio.resource");
    if (!GPIOBase) {
        PutStr("ERROR: gpio.resource is not available on this platform.\n");
        FreeArgs(rdargs);
        return RETURN_FAIL;
    }

    ULONG pin = *(LONG *)args[ARG_PIN];

    /* Mode configuration */
    if (args[ARG_MODE]) {
        CONST_STRPTR mode_str = (CONST_STRPTR)args[ARG_MODE];
        ULONG mode = 0; /* GPIO_FUNC_INPUT */
        if (mode_str[0] == 'O' || mode_str[0] == 'o') mode = 1; /* GPIO_FUNC_OUTPUT */
        else if (mode_str[0] == 'A' || mode_str[0] == 'a') mode = 2; /* GPIO_FUNC_ALT */

        GPIOSetFunc(pin, mode);
    }

    /* Pull configuration */
    if (args[ARG_PULL]) {
        CONST_STRPTR pull_str = (CONST_STRPTR)args[ARG_PULL];
        ULONG pull = 0; /* NONE */
        if (pull_str[0] == 'U' || pull_str[0] == 'u') pull = 1; /* UP */
        else if (pull_str[0] == 'D' || pull_str[0] == 'd') pull = 2; /* DOWN */

        GPIOSetPull(pin, pull);
    }

    /* Set level */
    if (args[ARG_SET]) {
        LONG val = *(LONG *)args[ARG_SET];
        GPIOSet(pin, (val != 0) ? 1 : 0);
    }

    /* Wait for an edge */
    if (args[ARG_WAIT])
        ret = wait_edge(GPIOBase, pin, (CONST_STRPTR)args[ARG_WAIT],
                        args[ARG_DEBOUNCE] ? *(LONG *)args[ARG_DEBOUNCE] : 20);

    /* Get level */
    else if (args[ARG_GET] || (!args[ARG_SET] && !args[ARG_MODE] && !args[ARG_PULL])) {
        ULONG val = GPIOGet(pin);
        if (val) PutStr("1\n");
        else PutStr("0\n");
    }

    FreeArgs(rdargs);
    return ret;
}
