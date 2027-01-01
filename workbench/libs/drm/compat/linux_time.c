/*
    Copyright 2009-2027, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <aros/symbolsets.h>
#include <proto/exec.h>
#include <proto/timer.h>
#include <proto/dos.h>
#include <exec/ports.h>
#include <devices/timer.h>

#include <linux/kernel.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/delay.h>
#include <linux/timer.h>
#include <linux/hrtimer.h>
#include <linux/workqueue.h>
#include <linux/sched.h>
#include <linux/random.h>
#include <proto/kernel.h>
#include <linux/spinlock.h>

/*
 * All time comes from timer.device: jiffies and ktime are the system
 * clock, delays are TR_ADDREQUEST on a per-caller port, and kernel timers
 * are requests answered on the timer process, which runs the callback.
 */

struct Device *TimerBase = NULL;
static struct MsgPort *timer_init_port = NULL;
static struct timerequest *timer_init_req = NULL;

static struct MsgPort *timer_proc_port = NULL;
static struct Process *timer_proc = NULL;
static struct Task *timer_parent = NULL;

/* Helper-process start-up handshake (linux_sched.c). */
struct compat_startup {
    struct Task *parent;
    LONG sig;
    volatile BOOL ready;
};
void compat_startup_prepare(struct compat_startup *s);
void compat_startup_signal(struct compat_startup *s);
void compat_startup_wait(struct compat_startup *s, const char *what);
static struct compat_startup timer_su;
static struct SignalSemaphore timer_lock;

static int init_timerbase(void)
{
    timer_init_port = CreateMsgPort();
    if (!timer_init_port)
        return FALSE;
    timer_init_req = CreateIORequest(timer_init_port, sizeof(struct timerequest));
    if (!timer_init_req) {
        DeleteMsgPort(timer_init_port);
        return FALSE;
    }
    if (OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *)timer_init_req, 0) != 0) {
        DeleteIORequest(timer_init_req);
        DeleteMsgPort(timer_init_port);
        return FALSE;
    }
    TimerBase = timer_init_req->tr_node.io_Device;
    InitSemaphore(&timer_lock);
    return TRUE;
}

static int exit_timerbase(void)
{
    if (timer_init_req) {
        CloseDevice((struct IORequest *)timer_init_req);
        DeleteIORequest(timer_init_req);
        DeleteMsgPort(timer_init_port);
        timer_init_req = NULL;
        TimerBase = NULL;
    }
    return TRUE;
}

ADD2INIT(init_timerbase, 5);
ADD2EXIT(exit_timerbase, 5);

/* an opened request other users copy to build their own */
struct timerequest *compat_timer_template(void)
{
    return timer_init_req;
}

/* --- clocks -------------------------------------------------------- */

/*
 * The monotonic clock, time since boot, as Linux's: userland deadlines
 * (syncobj waits) are built on CLOCK_MONOTONIC, which is the same
 * GetUpTime().
 */
ktime_t ktime_get(void)
{
    struct timeval tv;

    if (!TimerBase)
        return 0;
    GetUpTime(&tv);
    return (ktime_t)tv.tv_secs * NSEC_PER_SEC + (ktime_t)tv.tv_micro * NSEC_PER_USEC;
}

/* the wall clock */
ktime_t ktime_get_real(void)
{
    struct timeval tv;

    if (!TimerBase)
        return 0;
    GetSysTime(&tv);
    return (ktime_t)tv.tv_secs * NSEC_PER_SEC + (ktime_t)tv.tv_micro * NSEC_PER_USEC;
}

/* microseconds since boot, for the hidd's own diagnostics */
unsigned long drm_compat_usecs(void)
{
    return (unsigned long)(ktime_get() / NSEC_PER_USEC);
}

u64 compat_jiffies64(void)
{
    struct timeval tv;

    if (!TimerBase)
        return 0;
    GetSysTime(&tv);
    return (u64)tv.tv_secs * 1000ULL + tv.tv_micro / 1000;
}

unsigned long compat_jiffies(void)
{
    return (unsigned long)compat_jiffies64();
}

u32 get_random_u32(void)
{
    static u32 seed = 0x2545f491;
    struct timeval tv;

    if (TimerBase) {
        GetSysTime(&tv);
        seed ^= tv.tv_micro;
    }
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

/* --- delays -------------------------------------------------------- */

/*
 * A delay is a timer request on a port that lives on the caller's stack.
 * Very short waits spin on the clock instead: a request round trip
 * costs more than the wait itself.
 */
static void timed_wait(unsigned long usecs)
{
    struct timerequest req;
    struct MsgPort port;

    if (!TimerBase)
        return;

    /* not SIGF_SINGLE: that bit carries the sleep/wake protocol */
    memset(&port, 0, sizeof(port));
    port.mp_Node.ln_Type = NT_MSGPORT;
    port.mp_Flags = PA_SIGNAL;
    port.mp_SigBit = AllocSignal(-1);
    port.mp_SigTask = FindTask(NULL);
    NEWLIST(&port.mp_MsgList);
    if (port.mp_SigBit == (UBYTE)-1) {
        ktime_t end = ktime_get() + (ktime_t)usecs * NSEC_PER_USEC;
        while (ktime_get() < end)
            ;
        return;
    }

    req = *timer_init_req;
    req.tr_node.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    req.tr_node.io_Message.mn_ReplyPort = &port;
    req.tr_node.io_Command = TR_ADDREQUEST;
    req.tr_time.tv_secs = usecs / 1000000;
    req.tr_time.tv_micro = usecs % 1000000;

    DoIO((struct IORequest *)&req);
    FreeSignal(port.mp_SigBit);
}

/*
 * Set while the shutdown reset callback unloads the card: a wait that
 * yields there would let the callback chain advance to the platform
 * reset in the middle of the unload, so every wait spins instead.
 */
int drm_compat_atomic;

/* Linux busy-waits these, and callers rely on that (they hold spinlocks) */
static void spin_wait(unsigned long usecs)
{
    ktime_t end = ktime_get() + (ktime_t)usecs * NSEC_PER_USEC;

    if (!TimerBase)
        return;
    while (ktime_get() < end)
        ;
}

void udelay(unsigned long usecs)
{
    spin_wait(usecs);
}

void ndelay(unsigned long nsecs)
{
    spin_wait((nsecs + 999) / 1000);
}

void mdelay(unsigned long msecs)
{
    spin_wait(msecs * 1000);
}

/* these may sleep */
void msleep(unsigned int msecs)
{
    if (drm_compat_atomic)
        spin_wait((unsigned long)msecs * 1000);
    else
        timed_wait((unsigned long)msecs * 1000);
}

unsigned long msleep_interruptible(unsigned int msecs)
{
    msleep(msecs);
    return 0;
}

void usleep_range(unsigned long min, unsigned long max)
{
    if (min < 20 || drm_compat_atomic)
        spin_wait(min);
    else
        timed_wait(min);
}


/*
 * TEMPORARY DIAGNOSTIC: how long a short timer.device wait really takes
 * on this platform. Reported once at notice level.
 */
void drm_compat_time_check(void)
{
    static const unsigned long tests[] = { 50, 200, 1000, 5000 };
    char line[160];
    int n = 0, i;

    for (i = 0; i < 4; i++) {
        ktime_t t0 = ktime_get();
        timed_wait(tests[i]);
        n += snprintf(line + n, sizeof(line) - n, " %luus->%lldus", tests[i], (long long)((ktime_get() - t0) / 1000));
    }
    printk(KERN_NOTICE "[drm] timer check:%s\n", line);
}

/* --- kernel timers ---------------------------------------------------- */

/*
 * Linux code arms and cancels timers with spinlocks held and from interrupt
 * handlers, so mod_timer() and del_timer() may never sleep: they only link
 * the timer into the list of armed timers, under a kernel spinlock, and
 * signal the timer process. That process owns the one timer.device request
 * there is, set to the earliest expiry, and runs the callbacks.
 */
static struct MinList timer_armed;              /* timer_list.node, unsorted */
static struct { volatile unsigned int lock; unsigned int pad; void *s_Owner; } timer_spin;
static struct timer_list *volatile timer_running;   /* its callback is being run */
static ULONG timer_kicksig = (ULONG)-1;

static inline void timer_spin_lock(void)
{
    Disable();
    if (KernelBase)
        KrnSpinLock((void *)&timer_spin, NULL, SPINLOCK_MODE_WRITE);
}

static inline void timer_spin_unlock(void)
{
    if (KernelBase)
        KrnSpinUnLock((void *)&timer_spin);
    Enable();
}

static void timer_proc_main(void)
{
    struct timerequest req;
    BOOL req_sent = FALSE;

    timer_proc_port = CreateMsgPort();
    timer_kicksig = AllocSignal(-1);
    compat_startup_signal(&timer_su);
    if (!timer_proc_port || timer_kicksig == (ULONG)-1)
        return;

    for (;;) {
        struct timer_list *t, *due;
        unsigned long now, next = 0;
        BOOL have_next = FALSE;

        /* run what has expired, one callback at a time, outside the lock */
        do {
            struct MinNode *n;

            due = NULL;
            have_next = FALSE;
            now = jiffies;
            timer_spin_lock();
            ForeachNode(&timer_armed, n) {
                t = container_of(n, struct timer_list, node);
                if (!time_after(t->expires, now)) {
                    due = t;
                    break;
                }
                if (!have_next || time_before(t->expires, next)) {
                    next = t->expires;
                    have_next = TRUE;
                }
            }
            if (due) {
                REMOVE((struct Node *)&due->node);
                due->pending = FALSE;
                timer_running = due;
            }
            timer_spin_unlock();

            if (due) {
                if (due->function)
                    due->function(due);
                timer_spin_lock();
                timer_running = NULL;
                timer_spin_unlock();
            }
        } while (due);

        /* sleep until the earliest expiry, or until the list changes */
        if (req_sent) {
            AbortIO((struct IORequest *)&req);
            WaitIO((struct IORequest *)&req);
            /* WaitIO() does not wait for a request that is answered already,
             * so its signal can still be set and would end the Wait() below
             * at once - which aborts the next request, and so on. */
            SetSignal(0, 1UL << timer_proc_port->mp_SigBit);
            req_sent = FALSE;
        }
        if (have_next) {
            unsigned long usecs;

            now = jiffies;
            usecs = jiffies_to_usecs(time_after(next, now) ? next - now : 0);
            req = *timer_init_req;
            req.tr_node.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
            req.tr_node.io_Message.mn_ReplyPort = timer_proc_port;
            req.tr_node.io_Command = TR_ADDREQUEST;
            req.tr_time.tv_secs = usecs / 1000000;
            req.tr_time.tv_micro = usecs % 1000000;
            SendIO((struct IORequest *)&req);
            req_sent = TRUE;
        }
        Wait((1UL << timer_proc_port->mp_SigBit) | (1UL << timer_kicksig));
    }
}

static BOOL timer_proc_start(void)
{
    if (timer_proc)
        return TRUE;

    ObtainSemaphore(&timer_lock);
    if (!timer_proc) {
        timer_parent = FindTask(NULL);
        NEWLIST((struct List *)&timer_armed);
        compat_startup_prepare(&timer_su);
        timer_proc = CreateNewProcTags(
            NP_Name, (IPTR)"DRM Timers",
            NP_Priority, 21,     /* kernel timer callbacks must outrank waiters, like the workqueues */
            NP_Entry, (IPTR)timer_proc_main,
            NP_StackSize, 64 * 1024,
            TAG_DONE);
        if (timer_proc)
            compat_startup_wait(&timer_su, "DRM Timers");
        else if (timer_su.sig >= 0)
            FreeSignal(timer_su.sig);
    }
    ReleaseSemaphore(&timer_lock);
    return timer_proc && timer_kicksig != (ULONG)-1;
}

/* Starts the timer process from a context that may sleep (driver start-up) */
BOOL drm_compat_timers_start(void)
{
    return timer_proc_start();
}

void timer_setup(struct timer_list *t, void (*func)(struct timer_list *), unsigned int flags)
{
    memset(t, 0, sizeof(*t));
    t->function = func;
}

int timer_pending(const struct timer_list *t)
{
    return t->pending;
}

int mod_timer(struct timer_list *t, unsigned long expires)
{
    int was;

    if (!timer_proc_start())
        return 0;

    timer_spin_lock();
    was = t->pending;
    if (!was)
        ADDTAIL((struct List *)&timer_armed, (struct Node *)&t->node);
    t->expires = expires;
    t->pending = TRUE;
    timer_spin_unlock();

    Signal((struct Task *)timer_proc, 1UL << timer_kicksig);
    return was;
}

void add_timer(struct timer_list *t)
{
    mod_timer(t, t->expires);
}

int del_timer(struct timer_list *t)
{
    int was;

    if (!timer_proc)
        return 0;

    timer_spin_lock();
    was = t->pending;
    if (was) {
        REMOVE((struct Node *)&t->node);
        t->pending = FALSE;
    }
    timer_spin_unlock();
    return was;
}

/* As del_timer(), and the callback is not running when this returns */
int del_timer_sync(struct timer_list *t)
{
    int was = del_timer(t);

    if (timer_proc && FindTask(NULL) != (struct Task *)timer_proc)
        while (timer_running == t)
            udelay(50);
    return was;
}

/* --- hrtimers, at timer granularity ------------------------------------ */

static void hrtimer_fire(struct timer_list *tl)
{
    struct hrtimer *timer = container_of(tl, struct hrtimer, timer);

    if (timer->function && timer->function(timer) == HRTIMER_RESTART)
        hrtimer_start(timer, timer->expires, HRTIMER_MODE_ABS);
}

void hrtimer_init(struct hrtimer *timer, int which_clock, enum hrtimer_mode mode)
{
    memset(timer, 0, sizeof(*timer));
    timer_setup(&timer->timer, hrtimer_fire, 0);
}

void hrtimer_setup(struct hrtimer *timer, enum hrtimer_restart (*function)(struct hrtimer *), int clock, enum hrtimer_mode mode)
{
    hrtimer_init(timer, clock, mode);
    timer->function = function;
}

void hrtimer_start(struct hrtimer *timer, ktime_t tim, const enum hrtimer_mode mode)
{
    ktime_t now = ktime_get();
    ktime_t expires = (mode & HRTIMER_MODE_REL) ? now + tim : tim;
    s64 delta_ns = expires > now ? expires - now : 0;

    timer->expires = expires;
    timer->node.expires = expires;
    mod_timer(&timer->timer, jiffies + nsecs_to_jiffies(delta_ns));
}

/*
 * Move the expiry of a timer that has run out past the present, in steps of
 * interval. Returns the number of intervals added: more than one means
 * that periods were missed.
 */
u64 hrtimer_forward_now(struct hrtimer *timer, ktime_t interval)
{
    ktime_t now = ktime_get();
    u64 orun;

    if (interval <= 0 || now < timer->expires)
        return 0;

    orun = (u64)(now - timer->expires) / (u64)interval + 1;
    timer->expires += orun * interval;
    timer->node.expires = timer->expires;
    return orun;
}

int hrtimer_cancel(struct hrtimer *timer)
{
    return del_timer_sync(&timer->timer);
}

int hrtimer_try_to_cancel(struct hrtimer *timer)
{
    return del_timer(&timer->timer);
}
