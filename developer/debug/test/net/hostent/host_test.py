#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
"""Exercise the resolver's actual hostent packers with distant buffers."""
import argparse
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default='cc')
parser.add_argument('--source', type=Path)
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
resolver = root / "workbench/network/stacks/AROSTCP/bsdsocket/api/gethostnamadr.c"
source = (args.source or resolver).read_text()
types = source[source.index("#define HOSTENT "):source.index("static struct hostent *makehostent(")]
start = source.rindex("static struct hostent *makehostent(")
if "static void pack_hostent(" in source:
    start = source.index("static void pack_hostent(")
functions = source[start:source.index("/*\n * hostent_copyout_r")]

prelude = r"""
#include <assert.h>
#include <errno.h>
#include <netdb.h>
#include <stdint.h>
#include <stdio.h>
#include <strings.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
typedef int32_t LONG;
struct buffer { void *db_Addr; int bytes; };
struct SocketBase { struct buffer hostents; };
#define FALSE 0
#define writeErrnoValue(base, value) (errno = (value))
static int res_allocdatabuffer(struct buffer *b, int bytes) {
    b->bytes = bytes;
    return b->db_Addr != NULL;
}
"""

test = r"""
static void check(struct hostent *h, char *data, int width, int aliases) {
    assert(h->h_name == data && !strcmp(h->h_name, "test"));
    assert(h->h_aliases == (char **)(data + 64));
    if (aliases)
        assert(h->h_aliases[0] == data + 8 && !strcmp(h->h_aliases[0], "alias"));
    assert(!h->h_aliases[aliases] && !h->h_addr_list[2]);
    for (int i = 0; i < 2; i++) {
        assert(h->h_addr_list[i] == data + 28 + i * width);
        for (int j = 0; j < width; j++)
            assert(h->h_addr_list[i][j] == 1 + i * width + j);
    }
}

static void exercise(struct hoststruct *s, char *out, int width, int aliases) {
    memset(s, 0, sizeof(*s));
    s->host.h_name = strcpy(s->hostbuf, "test");
    if (aliases)
        s->host_aliases[0] = strcpy(s->hostbuf + 8, "alias");
    s->host_alias_count = aliases + 1;
    s->h_addr_count = 3;
    for (int i = 0; i < 2; i++)
        s->h_addr_ptrs[i] = s->hostbuf + 28 + i * width;
    for (int j = 0; j < 2 * width; j++)
        s->hostbuf[28+j] = j + 1;
    char *end = s->hostbuf + 61;
    int total = 64 + (aliases + 4) * sizeof(char *);
    struct SocketBase base = {0};
    assert(makehostent(&base, s, end) == NULL && errno == ENOMEM);
    base.hostents.db_Addr = out;
    struct hostent *h = makehostent(&base, s, end);
    assert(h == (struct hostent *)out && base.hostents.bytes == sizeof(*h) + total);
    check(h, (char *)(h + 1), width, aliases);
    struct hostent result = {0};
    memset(out, 0x55, total + 1);
    assert(makehostent_r(s, end, &result, out, total-1) == ERANGE);
    assert(out[0] == 0x55 && !result.h_name);
    assert(makehostent_r(s, end, &result, out, total) == 0);
    assert(out[total] == 0x55);
    check(&result, out, width, aliases);
}

int main(void) {
    _Static_assert(sizeof(void *) == 8, "64-bit host required");
    size_t page = sysconf(_SC_PAGESIZE), gap = UINT64_C(1) << 32;
    /* Reserve the gap without allocating physical memory for it. */
    char *lo = mmap(NULL, gap + page, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    assert(lo != MAP_FAILED);
    char *hi = lo + gap;
    assert(!mprotect(lo, page, PROT_READ | PROT_WRITE));
    assert(!mprotect(hi, page, PROT_READ | PROT_WRITE));
    for (int width = 4; width <= 16; width *= 4)
        for (int aliases = 0; aliases <= 1; aliases++) {
            exercise((struct hoststruct *)lo, hi, width, aliases);
            exercise((struct hoststruct *)hi, lo, width, aliases);
        }
    assert(!munmap(lo, gap + page));
    puts("PASS hostent, both APIs, IPv4/IPv6, aliases, +/-4 GiB, ENOMEM and ERANGE");
}
"""

with tempfile.TemporaryDirectory() as temp:
    binary = Path(temp) / "hostent"
    subprocess.run(compiler + ["-std=gnu11", "-O2", "-Wall", "-Werror"] + sanitizers + [
                    "-x", "c", "-", "-o", binary],
                   input=prelude + types + functions + test, text=True, check=True)
    subprocess.run([binary], check=True, cwd=temp)
