#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
"""libnet's strerror() before and after bsdsocket.library is open.

Runs the actual function on the host with a modeled SocketBaseTagList(). The
control removes the check of SocketBase and must fail.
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
root = here.parents[4]
source = (root / 'workbench/network/common/lib/net/strerror.c').read_text('latin-1')
body = source[source.rindex('char *\nstrerror(int error)'):].replace('#endif\n', '', 1)
check = '''  if (SocketBase == NULL)
    return __stdc_strerror(error);
'''
harness = '''#include <assert.h>
#include <stdint.h>
#include <string.h>
#define strerror libnet_strerror
typedef uintptr_t IPTR;
struct TagItem { IPTR ti_Tag, ti_Data; };
#define TAG_END 0
#define SBTC_ERRNOSTRPTR 14
#define SBTM_GETVAL(code) (0x80000000u | (code) << 1)
static void *SocketBase;
static void SocketBaseTagList(struct TagItem *tags) {
    assert(SocketBase);
    assert(tags->ti_Tag == SBTM_GETVAL(SBTC_ERRNOSTRPTR) && tags->ti_Data == 16);
    tags->ti_Data = (IPTR)"network text";
}
static char *__stdc_strerror(int error) { assert(error == 16); return "C text"; }
char *libnet_strerror(int);
%s
int main(void) {
    assert(!strcmp(libnet_strerror(16), "C text"));
    SocketBase = &SocketBase;
    assert(!strcmp(libnet_strerror(16), "network text"));
    return 0;
}
'''
assert body.count(check) == 1
with tempfile.TemporaryDirectory() as directory:
    for name, text, passes in (('actual', body, True), ('control', body.replace(check, ''), False)):
        unit, binary = Path(directory, name + '.c'), Path(directory, name)
        unit.write_text(harness % text)
        subprocess.run(compiler + ['-Wall', '-Werror', '-Wno-unused-function'] + sanitizers + [str(unit), '-o', str(binary)], check=True)
        run = subprocess.run([str(binary)], capture_output=True)
        if (run.returncode == 0) != passes:
            raise SystemExit(f'FAIL {name}: exit {run.returncode}\n{run.stderr.decode()}')
print('PASS')
