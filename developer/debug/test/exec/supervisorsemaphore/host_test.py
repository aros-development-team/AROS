#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
"""Exercise the production default semaphore context policy on the host."""

import argparse
import json
import pathlib
import shlex
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default='cc')
args = parser.parse_args()
source = pathlib.Path(__file__).resolve().parents[5] / 'rom/exec/checksemaphorecontext.c'

# Supply only the Exec/kernel boundary. Include the actual production source;
# the host cannot use an AROS target's register-call ABI or private ExecBase.
support = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef int32_t BOOL;
typedef uint32_t ULONG;
typedef void *APTR;
struct ExecBase { APTR kernel; };
struct SignalSemaphore;
struct Task;
static BOOL supervisor;
static unsigned queries;
static struct ExecBase base;
static BOOL is_super(struct ExecBase *sys)
{
    assert(sys == &base);
    queries++;
    return supervisor;
}
#define __EXEC_INTERN_H__
#define KernelBase (SysBase->kernel)
#define KrnIsSuper() is_super(SysBase)
'''

checks = r'''
int main(void)
{
    int kernel;
    _Static_assert(sizeof(APTR) == 4 || sizeof(APTR) == 8,
                   "requires 32-bit or 64-bit pointers");
    _Static_assert(sizeof(ULONG) == 4, "AROS ULONG remains 32-bit");
    if (sizeof(APTR) > sizeof(ULONG))
    {
        assert((uint64_t)(uintptr_t)&base > UINT32_MAX);
        assert((uint64_t)(uintptr_t)&kernel > UINT32_MAX);
    }

    /* Early boot: no kernel means there is no privilege query. */
    base.kernel = NULL;
    supervisor = 0;
    assert(CheckSemaphoreContext(&base));
    supervisor = 1;
    assert(CheckSemaphoreContext(&base));
    assert(queries == 0);

    base.kernel = &kernel;
    supervisor = 0;
    assert(CheckSemaphoreContext(&base));
    assert(queries == 1);
    supervisor = 1;
    assert(!CheckSemaphoreContext(&base));
    assert(queries == 2);
    assert(base.kernel == &kernel);
    printf("%zu-bit default semaphore context policy: passed\n", sizeof(APTR) * 8);
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='aros-semaphore-context-') as temporary:
    root = pathlib.Path(temporary)
    for header in ('aros/config.h', 'aros/types/spinlock_s.h'):
        path = root / header
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('/* Host boundary stub; this policy uses no spinlock types. */\n')
    unit = root / 'context_test.c'
    unit.write_text(support + '\n#include ' + json.dumps(str(source)) + '\n' + checks)
    for smp in (False, True):
        binary = root / ('context-smp' if smp else 'context-up')
        flags = ['-D__AROSEXEC_SMP__'] if smp else []
        subprocess.run(shlex.split(args.cc) + [
            '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
            '-I', str(root), '-I', str(source.parent), str(unit),
            '-o', str(binary)] + flags, check=True)
        subprocess.run([str(binary)], check=True)
        print(f'Host configuration SMP {smp}: passed', flush=True)
