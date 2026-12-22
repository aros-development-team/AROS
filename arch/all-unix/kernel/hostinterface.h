#ifndef _HOSTINTERFACE_H
#define _HOSTINTERFACE_H

#include <stdint.h>

#define HOSTINTERFACE_VERSION 6
/*
 * The Linux x86_64 bootstrap also offers the hosted SMP interface (smp
 * below) and reports this version. A kernel that does not use it accepts
 * the bootstrap as before (Version >= HOSTINTERFACE_VERSION). struct
 * HostedIPI is private to a bootstrap and kernel built together: the SMP
 * kernel accepts only this exact version.
 */
#define HOSTINTERFACE_SMP_VERSION 7

struct HostedExecState;

/* Private bootstrap transport for hosted SMP: CPU threads, IPI, timers. */
struct HostedIPI
{
    unsigned int (*cpu)(void);
    int (*acquire)(unsigned int cpu);
    void (*release)(unsigned int cpu);
    void (*wake)(unsigned int cpu);
    unsigned int (*disable)(void);
    void (*restore)(unsigned int flags);
    unsigned int *(*supervisor)(void);
    void (*on_exit)(void (*deactivate)(void));
    int *(*context_errno)(void);
    struct HostedExecState *(*exec_state)(void);
    /* Guest CPUs the bootstrap runs, 0 .. n-1, the boot CPU being 0 */
    unsigned int (*cpu_count)(void);
    int (*install_boot_stack)(void);
    /*
     * Returns 1 with the IPI port running, 0 when SMP is turned off, -1 on
     * failure. on_return is called after the directed signal drain has
     * restored the interrupted errno.
     */
    int (*start_with_return)(void (*drain)(void), void (*on_return)(void *));
    int (*arm_quantum)(unsigned int ns, void (*expire)(void));
    int (*disarm_quantum)(void);
    int (*start_online)(unsigned int cpu, void (*entry)(void *), void *arg);
    int (*wait_online)(void);
    /* TRUE if the calling thread has the IPI signal blocked */
    int (*ipi_masked)(void);
    /* Withdraws the CPU and gives up every CPU above it */
    int (*stop_online)(unsigned int cpu);
};

struct HostInterface
{
    char *System;
    unsigned int Version;

    void *(*hostlib_Open)(const char *, char **);
    int   (*hostlib_Close)(void *, char **);
    void *(*hostlib_GetPointer)(void *, const char *, char **);
    int   (*KPutC)(int chr);
    int   (*host_GetTime)(int, uint64_t *, uint64_t *);
    struct MinList **ModListPtr;
    void  (*jit_write_protect)(int enabled);  /* W^X toggle for MAP_JIT (NULL if not needed) */

    /* Cocoa display (darwin-aarch64 only, NULL otherwise) */
    void *(*cocoa_display_init)(int w, int h);
    int   (*cocoa_display_get_pitch)(void);
    void  (*cocoa_display_refresh)(void);
    void  (*cocoa_runloop_step)(void);
    void  *cocoa_fb_base;   /* Framebuffer pixel base address */
    int    cocoa_fb_width;
    int    cocoa_fb_height;
    int    cocoa_fb_pitch;

    /* Input event ring buffer (written by Cocoa, read by AROS) */
    #define COCOA_EVENT_RING_SIZE 64
    #define COCOA_EVENT_MOUSE_MOVE   1
    #define COCOA_EVENT_MOUSE_PRESS  2
    #define COCOA_EVENT_MOUSE_RELEASE 3
    #define COCOA_EVENT_KEY_PRESS    4
    #define COCOA_EVENT_KEY_RELEASE  5
    volatile int cocoa_event_write;
    volatile int cocoa_event_read;
    /* button: the mouse button, or for key events the keyboard type (1 = ISO) */
    struct { int type; int x, y; int button; int keycode; } cocoa_events[COCOA_EVENT_RING_SIZE];

    /* Linux x86_64 hosted SMP, since HOSTINTERFACE_SMP_VERSION */
    const struct HostedIPI *smp;
};

#endif /* !_HOSTINTERFACE_H */
