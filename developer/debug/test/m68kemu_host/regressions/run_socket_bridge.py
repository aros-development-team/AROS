#!/usr/bin/env python3
"""Compile and run the bsdsocket bridge host test against the production source."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - developer selects the compiler
import tempfile

from run_exec_ports import function


ACCESSORS = ('m68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_write_allowed', 'm68k_guest_write_guarded',
             'm68k_write16', 'm68k_write32')


def extract_function(source, name):
    """Return the one definition of name in source, from its first line to its closing brace."""
    m = re.search(r'(?m)^static inline [^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)\s*\{', source)
    if not m:
        raise ValueError('definition of %s not found' % name)
    depth, i = 0, source.index('{', m.start())
    while True:
        depth += {'{': 1, '}': -1}.get(source[i], 0)
        i += 1
        if depth == 0:
            return source[m.start():i] + '\n'


def prepare(root, out):
    """Write the production includes the fixture compiles."""
    bridge = (root / 'rom/m68kemu/m68kemu_socket.c').read_text(encoding='latin-1')
    intern = (root / 'rom/m68kemu/m68kemu_intern.h').read_text(encoding='latin-1')
    body = ''.join(l for l in bridge.splitlines(True) if not l.lstrip().startswith('#include'))
    (out / 'socket_bridge.inc').write_text(body, encoding='latin-1')
    (out / 'accessors.inc').write_text(''.join(extract_function(intern, n) for n in ACCESSORS), encoding='latin-1')

    headers = ('compiler/include/utility/tagitem.h',
               'workbench/network/common/include/bsdsocket/socketbasetags.h',
               'rom/m68kemu/m68kemu_offsets.h')
    constants = ('TAG_DONE', 'TAG_IGNORE', 'TAG_MORE', 'TAG_SKIP', 'TAG_USER',
                 'SBTF_REF', 'SBTF_SET', 'SBTB_CODE', 'SBTS_CODE', 'SBTM_CODE',
                 'SBTM_GETREF', 'SBTM_GETVAL', 'SBTM_SETREF', 'SBTM_SETVAL',
                 'SBTC_ERRNO', 'SBTC_ERRNOBYTEPTR', 'SBTC_ERRNOWORDPTR',
                 'SBTC_ERRNOLONGPTR', 'SBTC_LOGTAGPTR', 'SBTC_BREAKMASK',
                 'SBTC_HERRNOLONGPTR', 'SBTC_HERRNO', 'SBTC_DTABLESIZE',
                 'SBTC_ERRNOSTRPTR', 'SBTC_HERRNOSTRPTR',
                 'SBTC_SIGIOMASK', 'SBTC_SIGURGMASK', 'SBTC_SIGEVENTMASK',
                 'M68K_LIB_VERSION')
    text = '\n'.join((root / p).read_text(encoding='latin-1') for p in headers)
    macros = []
    for name in constants:
        match = re.search(r'^#define[ \t]+' + name + r'\b[^\n]*'
                          r'(?:\n[ \t]+\(TAG_USER[^\n]*)?', text, re.M)
        assert match, name
        macros.append(match[0].split('/*')[0].rstrip())
    (out / 'constants.inc').write_text('\n'.join(macros) + '\n')

    thunks = root / 'rom/m68kemu/m68kemu_thunks.c'
    (out / 'exec_library.inc').write_text('\n'.join(function(thunks, name) for name in
        ('open_library', 'thunk_exec_OpenLibrary', 'thunk_exec_OldOpenLibrary',
         'thunk_exec_CloseLibrary')))


def run(args, out, test_name):
    """Prepare, compile and run the fixture; return its exit status."""
    out.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, out)
    if args.prepare_only:
        return 0
    binary = out / test_name
    cmd = shlex.split(args.cc) + ['-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter', '-g', '-O1',
                                  '-I' + str(out), str(Path(__file__).with_name(test_name + '.c')), '-o', str(binary)]
    if args.sanitize:
        cmd += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(cmd, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    return subprocess.run([str(binary)], env=env).returncode  # nosec B603


def main(test_name='test_socket_bridge'):
    """Parse the options and run."""
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    p.add_argument('--build-dir', type=Path)
    p.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    p.add_argument('--sanitize', action='store_true')
    p.add_argument('--prepare-only', action='store_true')
    args = p.parse_args()
    if args.build_dir:
        raise SystemExit(run(args, args.build_dir.resolve(), test_name))
    with tempfile.TemporaryDirectory(prefix='m68kemu-socket-bridge-') as d:
        raise SystemExit(run(args, Path(d), test_name))


if __name__ == '__main__':
    main()
