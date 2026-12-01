/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    posixc's locale objects and per-thread locales.

    Locale objects (newlocale(), duplocale()) belong to posixc.library,
    which keeps a record of every one it creates. Each has a reference
    count: newlocale() and duplocale() take a reference, freelocale()
    drops one, and so does a task that stops using an object through
    uselocale(). An object nobody refers to any more is destroyed the next
    time a posixc.library base is closed (not at once, so a pointer a
    program still holds by mistake stays readable for a while); whatever
    is left goes when the library is expunged. Identical objects are
    shared: an object is immutable, so a "copy" is another reference.

    A task's own locale (uselocale()) lives in the task storage slot whose
    number stdc.library publishes in StdCBase->__locale_slot: stdc reads it
    to find the calling task's current locale, posixc alone sets it. posixc
    records which task holds which object for which program (identified by
    its global locale, StdCBase->__locale_cur) through which posixc base, so
    the reference is dropped when that base is closed (the program ends).
    AROS runs Shell commands, and programs started with RunCommand(), in
    the caller's process: a program that opens posixc in a task whose slot
    holds another program's locale starts on its own global locale, and the
    other program's locale is put back when it is done.
*/

#include <aros/debug.h>
#include <aros/symbolsets.h>
#include <exec/lists.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <libraries/stdc.h>
#include <proto/exec.h>
#include <proto/task.h>

#include <errno.h>
#include <string.h>

#include LC_LIBDEFS_FILE

#include "__posixc_intbase.h"
#include "__locale.h"
#include "__posixc_locale.h"

extern APTR TaskResBase;

struct __posixc_lobj {
    struct MinNode      node;
    ULONG               refs;
    struct __locale     loc;
};

/* A task's own locale: one reference to loc, held for task while it runs
   the program whose global locale is prog, set through the posixc base
   owner */
struct __posixc_tloc {
    struct MinNode      node;
    struct Task         *task;
    struct __locale     *prog;
    APTR                owner;
    locale_t            loc;
};

static struct SignalSemaphore __posixc_lsem;
static struct MinList __posixc_lobjs;
static struct MinList __posixc_tlocs;

static LONG __posixc_lslot(void)
{
    struct StdCBase *StdCBase = __aros_getbase_StdCBase();

    return StdCBase ? StdCBase->__locale_slot : 0;
}

/* Called with __posixc_lsem held */
static struct __posixc_lobj *__posixc_lobj_find(locale_t loc)
{
    struct __posixc_lobj *o;

    if(loc == (locale_t)0 || loc == LC_GLOBAL_LOCALE)
        return NULL;
    ForeachNode(&__posixc_lobjs, o) {
        if(&o->loc == loc && o->refs)
            return o;
    }
    return NULL;
}

locale_t __posixc_locale_new(int mask, const char *name, locale_t base)
{
    struct __posixc_lobj *o, *same;

    if(!(o = AllocVec(sizeof(*o), MEMF_PUBLIC | MEMF_CLEAR))) {
        errno = ENOMEM;
        return (locale_t)0;
    }
    if(!__posixc_initlocale(&o->loc, mask, name, base)) {
        FreeVec(o);
        return (locale_t)0;
    }

    ObtainSemaphore(&__posixc_lsem);
    ForeachNode(&__posixc_lobjs, same) {
        if(same->refs && memcmp(same->loc.__lc_cat, o->loc.__lc_cat, sizeof(o->loc.__lc_cat)) == 0)
            break;
    }
    if(same->node.mln_Succ) {
        same->refs++;
        ReleaseSemaphore(&__posixc_lsem);
        FreeVec(o);
        return &same->loc;
    }
    o->refs = 1;
    AddTail((struct List *)&__posixc_lobjs, (struct Node *)o);
    ReleaseSemaphore(&__posixc_lsem);
    D(bug("[posixc] new locale object %p (%s)\n", &o->loc, o->loc.__lc_name));
    return &o->loc;
}

locale_t __posixc_locale_ref(locale_t loc)
{
    struct __posixc_lobj *o;

    ObtainSemaphore(&__posixc_lsem);
    if((o = __posixc_lobj_find(loc)))
        o->refs++;
    ReleaseSemaphore(&__posixc_lsem);
    if(!o) {
        errno = EINVAL;
        return (locale_t)0;
    }
    return loc;
}

/* Called with __posixc_lsem held */
static int __posixc_unref_locked(locale_t loc)
{
    struct __posixc_lobj *o = __posixc_lobj_find(loc);

    if(!o)
        return 0;
    o->refs--;
    return 1;
}

int __posixc_locale_unref(locale_t loc)
{
    int ok;

    ObtainSemaphore(&__posixc_lsem);
    ok = __posixc_unref_locked(loc);
    ReleaseSemaphore(&__posixc_lsem);
    if(!ok)
        errno = EINVAL;
    return ok;
}

locale_t __posixc_thread_locale(void)
{
    LONG slot = __posixc_lslot();

    return slot > 0 ? (locale_t)GetTaskStorageSlot(slot) : (locale_t)0;
}

/* Set the calling task's own locale for the program whose stdc base is
   StdCBase, through the posixc base owner */
static int __posixc_set_tloc(APTR owner, struct StdCBase *StdCBase, locale_t loc)
{
    struct Task *me = FindTask(NULL);
    struct __posixc_tloc *t, *rec = NULL;
    LONG slot = StdCBase ? StdCBase->__locale_slot : 0;
    struct __posixc_lobj *o = NULL;

    if(slot <= 0) {
        errno = ENOSYS;
        return 0;
    }

    ObtainSemaphore(&__posixc_lsem);
    if(loc && !(o = __posixc_lobj_find(loc))) {
        ReleaseSemaphore(&__posixc_lsem);
        errno = EINVAL;
        return 0;
    }
    ForeachNode(&__posixc_tlocs, t) {
        if(t->task == me && t->owner == owner && t->prog == StdCBase->__locale_cur) {
            rec = t;
            break;
        }
    }
    if(loc && !rec) {
        if(!(rec = AllocVec(sizeof(*rec), MEMF_PUBLIC | MEMF_CLEAR))) {
            ReleaseSemaphore(&__posixc_lsem);
            errno = ENOMEM;
            return 0;
        }
        rec->task = me;
        rec->owner = owner;
        rec->prog = StdCBase->__locale_cur;
        AddTail((struct List *)&__posixc_tlocs, (struct Node *)rec);
    }
    if(!SetTaskStorageSlot(slot, (IPTR)loc)) {
        if(rec && !rec->loc) {
            Remove((struct Node *)rec);
            FreeVec(rec);
        }
        ReleaseSemaphore(&__posixc_lsem);
        errno = ENOMEM;
        return 0;
    }
    if(o)
        o->refs++;
    if(rec) {
        if(rec->loc)
            __posixc_unref_locked(rec->loc);
        if(loc)
            rec->loc = loc;
        else {
            Remove((struct Node *)rec);
            FreeVec(rec);
        }
    }
    ReleaseSemaphore(&__posixc_lsem);
    return 1;
}

int __posixc_set_thread_locale(locale_t loc)
{
    return __posixc_set_tloc(__aros_getbase_PosixCBase(), __aros_getbase_StdCBase(), loc);
}

/*****i**********************************************************************

    NAME
        locale_t __posixc_curlocale(

    SYNOPSIS
        void)

    FUNCTION
        The calling task's own locale, for the <ctype.h> functions.

    RESULT
        The locale uselocale() gave the calling task, or 0 if it uses the
        global locale.

******************************************************************************/
locale_t __posixc_curlocale(void)
{
    return __posixc_thread_locale();
}

/*****i**********************************************************************

    NAME
        int __posixc_mb_cur_max(

    SYNOPSIS
        void)

    FUNCTION
        MB_CUR_MAX: the most bytes a character takes in the calling
        thread's locale.

******************************************************************************/
int __posixc_mb_cur_max(void)
{
    return (int)__stdc_curlocale()->__lc_mb_max;
}

static int __posixc_locale_init(struct PosixCIntBase *PosixCBase)
{
    InitSemaphore(&__posixc_lsem);
    NEWLIST((struct List *)&__posixc_lobjs);
    NEWLIST((struct List *)&__posixc_tlocs);
    return 1;
}

/* A base opened in a task whose slot holds another program's locale (a
   program run in the caller's process): the new program starts on its own
   global locale. A vfork() child carries on with its parent's. Runs after
   __posixc_publish_stdbases() (90) has set up the stdc base. */
static int __posixc_locale_open(struct PosixCIntBase *PosixCBase)
{
    struct StdCBase *StdCBase = __aros_getbase_StdCBase();
    struct PosixCIntBase *parent = (struct PosixCIntBase *)__GM_GetBaseParent(PosixCBase);
    struct Task *me = FindTask(NULL);
    struct __posixc_tloc *t;
    LONG slot = StdCBase ? StdCBase->__locale_slot : 0;
    locale_t cur;

    if(slot <= 0)
        return 1;

    if(parent && (parent->flags & VFORK_PARENT)) {
        Forbid();
        cur = (locale_t)GetParentTaskStorageSlot(slot);
        Permit();
        if(cur)
            __posixc_set_tloc(PosixCBase, StdCBase, cur);
        return 1;
    }

    if(!(cur = (locale_t)GetTaskStorageSlot(slot)))
        return 1;
    ObtainSemaphore(&__posixc_lsem);
    ForeachNode(&__posixc_tlocs, t) {
        if(t->task == me && t->loc == cur && t->prog == StdCBase->__locale_cur)
            break;
    }
    /* Not this program's: start on the global locale */
    if(!t->node.mln_Succ)
        SetTaskStorageSlot(slot, 0);
    ReleaseSemaphore(&__posixc_lsem);
    return 1;
}

/* A posixc base closed (its program ends): drop the task locales set
   through it, give the task back the locale of the program it returns to
   (if that one had one), then destroy the objects nobody refers to any
   more. */
static void __posixc_locale_close(struct PosixCIntBase *PosixCBase)
{
    struct StdCBase *StdCBase = __aros_getbase_StdCBase();
    struct Task *me = FindTask(NULL);
    struct __posixc_tloc *t, *tt;
    struct __posixc_lobj *o, *oo;
    LONG slot = StdCBase ? StdCBase->__locale_slot : 0;
    int cleared = 0;

    ObtainSemaphore(&__posixc_lsem);
    ForeachNodeSafe(&__posixc_tlocs, t, tt) {
        if(t->owner == (APTR)PosixCBase) {
            if(t->task == me && slot > 0 && GetTaskStorageSlot(slot) == (IPTR)t->loc) {
                SetTaskStorageSlot(slot, 0);
                cleared = 1;
            }
            __posixc_unref_locked(t->loc);
            Remove((struct Node *)t);
            FreeVec(t);
        }
    }
    if(cleared) {
        /* The most recent other program running in this task */
        for(t = (struct __posixc_tloc *)__posixc_tlocs.mlh_TailPred;
                t->node.mln_Pred; t = (struct __posixc_tloc *)t->node.mln_Pred) {
            if(t->task == me) {
                SetTaskStorageSlot(slot, (IPTR)t->loc);
                break;
            }
        }
    }
    ForeachNodeSafe(&__posixc_lobjs, o, oo) {
        if(o->refs == 0) {
            D(bug("[posixc] destroying locale object %p (%s)\n", &o->loc, o->loc.__lc_name));
            Remove((struct Node *)o);
            FreeVec(o);
        }
    }
    ReleaseSemaphore(&__posixc_lsem);
}

static int __posixc_locale_expunge(struct PosixCIntBase *PosixCBase)
{
    struct Node *n, *nn;

    ForeachNodeSafe(&__posixc_tlocs, n, nn) {
        FreeVec(n);

    }
    ForeachNodeSafe(&__posixc_lobjs, n, nn) {
        FreeVec(n);
    }
    NEWLIST((struct List *)&__posixc_tlocs);
    NEWLIST((struct List *)&__posixc_lobjs);
    return 1;
}

ADD2INITLIB(__posixc_locale_init, 0);
ADD2EXPUNGELIB(__posixc_locale_expunge, 0);
/* After __posixc_publish_stdbases() (90) opens the stdc base */
ADD2OPENLIB(__posixc_locale_open, 95);
/* Before __posixc_close_stdbases() (-110) closes the stdc base */
ADD2CLOSELIB(__posixc_locale_close, 0);
