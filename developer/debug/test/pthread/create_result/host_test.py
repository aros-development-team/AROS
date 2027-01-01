#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
"""Call pthread_create() of compiler/pthread off-target and let the new thread
end, or another creator take the slot, as soon as thread_sem is released.

From that moment the thread record belongs to somebody else: the creator must
neither read it to learn whether the process was created nor write to it.
Each rule is dropped once and must then be noticed.
"""
import argparse
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default='cc')
parser.add_argument('--require-sanitizers', action='store_true',
                    help='fail when the host compiler cannot build with ASan/UBSan')
args = parser.parse_args()
here = Path(__file__).resolve().parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(here.parents[1]))
from host_sanitizers import sanitizer_options
compiler = shlex.split(args.cc)
sanitizers = sanitizer_options(compiler, args.require_sanitizers)

SOURCE = here.parents[4] / 'compiler/pthread/pthread_create.c'
HOST = r'''
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* The host's own pthread types and functions must not be involved */
#define pthread_t aros_pthread_t
#define pthread_attr_t aros_pthread_attr_t
#define pthread_create aros_pthread_create
#define pthread_attr_init aros_pthread_attr_init

#define NAMELEN 32
#define PTHREAD_THREADS_MAX 4
#define PTHREAD_CANCEL_ENABLE 0
#define PTHREAD_CANCEL_DEFERRED 0
#define PTHREAD_CREATE_DETACHED 1
#define D(x)
#define NEWLIST(l) ((void)(l))
#define _pthread_free_affinity(mask)
enum { MEMF_ANY = 0, MEMF_CLEAR = 1 };
enum { TAG_DONE, TAG_IGNORE, NP_Entry, NP_StackSize, NP_UserData, NP_Name };

typedef unsigned pthread_t;
typedef unsigned long IPTR;
typedef struct { int detachstate; void *stackaddr; size_t stacksize; } pthread_attr_t;
struct List { int unused; };
struct Task { int unused; };
typedef struct
{
    void *(*start)(void *);
    void *arg;
    struct Task *parent, *task;
    pthread_attr_t attr;
    struct List cleanup;
    int cancelstate, canceltype, detached;
} ThreadInfo;

static struct Task creator, child, other;
static ThreadInfo slot, *threads[PTHREAD_THREADS_MAX];
static unsigned threads_used;
static int thread_sem;
static int no_slot, no_memory, no_process;
static enum { NOTHING, THREAD_ENDS, SLOT_TAKEN } on_release;

#define GET_THIS_TASK (&creator)
static void ObtainSemaphore(int *s) { assert(!*s); *s = 1; }
/* What another task may do once the semaphore is free */
static void ReleaseSemaphore(int *s)
{
    assert(*s);
    *s = 0;
    if (on_release == NOTHING)
        return;
    memset(&slot, 0, sizeof(slot));
    if (on_release == SLOT_TAKEN)
        slot.parent = &other;
}
static pthread_t GetThreadId(struct Task *t) { assert(!t && thread_sem); return no_slot ? PTHREAD_THREADS_MAX : 0; }
static ThreadInfo *GetThreadInfo(pthread_t t) { assert(t == 0); return &slot; }
static void *AllocVec(size_t size, int flags)
{
    assert(size == sizeof(slot) && (flags & MEMF_CLEAR));
    return no_memory ? NULL : memset(&slot, 0, size);
}
static void pthread_attr_init(pthread_attr_t *a) { memset(a, 0, sizeof(*a)); }
static void StarterFunc(void) {}
static struct Task *CreateNewProcTags(int tag, ...) { (void)tag; assert(thread_sem); return no_process ? NULL : &child; }

int pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start)(void *), void *arg)
@CREATE@

static void *entry(void *arg) { return arg; }
static pthread_t id;
static int create(const pthread_attr_t *attr)
{
    int err;

    id = 99;
    err = pthread_create(&id, attr, entry, NULL);
    assert(!thread_sem);
    return err;
}

int main(void)
{
    pthread_attr_t detached = { .detachstate = PTHREAD_CREATE_DETACHED };

    /* A detached thread that has ended before the creator goes on */
    threads_used = 1;
    on_release = THREAD_ENDS;
    assert(create(&detached) == 0 && id == 0 && "created");

    /* No process: the slot may have a new owner already */
    no_process = 1;
    on_release = SLOT_TAKEN;
    assert(create(NULL) == EAGAIN && id == 99);
    assert(slot.parent == &other && "record of the new owner");
    on_release = NOTHING;
    slot.parent = NULL;
    assert(create(NULL) == EAGAIN && !slot.parent && !slot.task);
    no_process = 0;

    no_slot = 1;
    assert(create(NULL) == EAGAIN && id == 99);
    no_slot = 0;
    threads_used = 0;
    no_memory = 1;
    assert(create(NULL) == EAGAIN && id == 99 && threads_used == 0);
    assert(pthread_create(NULL, NULL, entry, NULL) == EINVAL && !thread_sem);
    puts("PASS");
    return 0;
}
'''


def one(text, old, new):
    assert text.count(old) == 1, old
    return text.replace(old, new)


text = SOURCE.read_text(encoding='latin-1')
create = text[text.rindex('\n{') + 1:text.rindex('\n}') + 2]
release = '        ReleaseSemaphore(&thread_sem);\n        _pthread_free_affinity(affinity);\n        return EAGAIN;\n    }\n    /*'
cases = {'production': (create, None),
         'record-read-after-release': (one(create, '    *thread = threadnew;', '    if (!inf->task)\n        return EAGAIN;\n    *thread = threadnew;'), 'created'),
         'record-written-after-release': (one(create, release, release.replace(';\n', ';\n        inf->parent = NULL;\n', 1)), 'record of the new owner')}
with tempfile.TemporaryDirectory(prefix='create-result-') as tmp:
    for name, (body, message) in cases.items():
        f = Path(tmp) / (name + '.c')
        f.write_text(HOST.replace('@CREATE@', body))
        subprocess.run(compiler + ['-std=gnu11', '-Wall', '-Wextra', '-Werror'] + sanitizers + ['-g', str(f), '-o', str(f.with_suffix(''))], check=True)
        r = subprocess.run([str(f.with_suffix(''))], capture_output=True, text=True, timeout=10)
        assert (r.returncode == 0) == (message is None) and (message or '') in r.stderr, (name, r.stderr)
        print(name, 'rejected' if message else 'PASS')
