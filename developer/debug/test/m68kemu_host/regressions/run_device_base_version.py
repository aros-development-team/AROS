#!/usr/bin/env python3
"""Check native library lookups and versions for device, CIA and library bases."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - developer-selected compiler
import sys
import tempfile

from device_commands import clipboard_request
from run_device_ioreqs_cleanup import console_units


def masked(source):
    return re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0]),
        source)


def extract_function(path, name):
    source = path.read_text(encoding='latin1')
    text = masked(source)
    match = re.search(r'(?m)^\w[^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)[^;{}]*\{', text)
    if not match:
        return None
    end = text.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return '#line %d "%s"\n%s\n' % (line, path.name, source[match.start():end])


def prepare(root, output):
    bridge = root / 'rom/m68kemu'
    devices = bridge / 'm68kemu_devices.c'
    memory = bridge / 'm68kemu_memory.c'
    thunks = bridge / 'm68kemu_thunks.c'
    thunk_h = (bridge / 'm68kemu_thunks.h').read_text(encoding='latin1')
    intern = bridge / 'm68kemu_intern.h'
    offsets = bridge / 'm68kemu_offsets.h'

    devices_t = devices.read_text(encoding='latin1')
    intern_t = intern.read_text(encoding='latin1')
    offsets_t = offsets.read_text(encoding='latin1')

    constants = re.findall(
        r'^[ \t]*#define (?:M68KEMU_(?:MAX_LIBS|MAX_IOREQS|MAX_LVO|LIBBASE_REGION|LIBBASE_SIZE)|'
        r'M68K_SIZEOF_(?:LIBRARY|EXECBASE)|M68K_(?:JT_SLOT_SIZE|OP_ALINE|OP_NOP|'
        r'LIB_VERSION|LIB_REVISION)|IO_[A-Z0-9_]+|IOA_[A-Z0-9_]+|DEV_[A-Z0-9_]+)(?=[ (\t])[^\n]*',
        '\n'.join((intern_t, offsets_t, devices_t)), re.M)
    dev_enum = re.search(r'(?m)^enum \{[^\n]*DEV_CONSOLE[^\n]*\};', devices_t)
    known = re.search(
        r'(?ms)^static const struct \{ const char \*name; UBYTE kind; \} known_devices\[\] = \{.*?^\};',
        devices_t)
    if not dev_enum or not known:
        raise ValueError('%s: DEV_* enum or known_devices not found' % devices)
    fake_lib = re.search(r'(?ms)^struct M68KFakeLibBase\n\{.*?^\};', intern_t)[0]
    entry = re.search(r'(?ms)^struct M68KThunkEntry\n\{.*?^\};', thunk_h)[0]
    ptr = re.search(r'(?m)^#define THUNK_PTR\(n\).*$', thunk_h)[0]
    (output / 'declarations.inc').write_text(
        '\n'.join([*constants, dev_enum[0], entry, ptr, fake_lib]) + '\n')

    # Keep the whole base construction block together with its private helpers.
    mem = memory.read_text(encoding='latin1')
    start = mem.index('\n}', mem.index('ULONG M68KEmu_LoadHunks(')) + 2
    defs = [known[0], mem[start:mem.index('ULONG M68KEmu_FindLibBase(', start)]]
    defs.append(console_units(root, output))
    # Vector sizing needs the real LVOs. The program never calls the CIA handlers here.
    source = thunks.read_text(encoding='latin1')
    for tab in ('cia_a_tab', 'cia_b_tab'):
        start = source.index('static const struct M68KThunkEntry ' + tab + '[]')
        table = source[start:source.index('\n};', start) + 3]
        defs.append(re.sub(r'\bcia[ab]_\w+', 'NULL', table))
    for path, name in (
        (memory, 'M68KEmu_FindLibBase'),
        (thunks, 'm68k_lib_vectors'),
        (thunks, 'thunk_exec_OpenResource'),
        (bridge / 'm68kemu_shadow.c', 'is_window_shadow'),
        (bridge / 'm68kemu_shadow.c', 'm68k_windowptr_in'),
        (devices, 'io_find'),
        (devices, 'm68k_OpenDevice'),
    ):
        fn = extract_function(path, name)
        if fn is None:
            raise ValueError('%s: %s not found' % (path, name))
        defs.append(fn)
    (output / 'definitions.inc').write_text(clipboard_request(root) + '\n'.join(defs) + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.prepare_only and not args.build_dir:
        parser.error('--prepare-only requires --build-dir')

    def run_in(output):
        output.mkdir(parents=True, exist_ok=True)
        prepare(args.source_root, output)
        if args.prepare_only:
            return 0
        exe = output / 'test_device_base_version'
        cmd = shlex.split(args.cc) + [
            '-std=c99', '-Wall', '-Wextra', '-Werror',
            '-Wno-unused-parameter', '-Wno-unused-function',
            '-O1', '-g', '-I' + str(output),
            str(Path(__file__).with_name('test_device_base_version.c')),
            '-o', str(exe),
        ]
        if args.sanitize:
            cmd += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
        subprocess.run(cmd, check=True)  # nosec B603 - developer-selected compiler
        env = os.environ.copy()
        env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
        return subprocess.run([str(exe)], env=env).returncode  # nosec B603

    if args.build_dir:
        return run_in(args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-device-base-version-') as path:
        return run_in(Path(path))


if __name__ == '__main__':
    sys.exit(main())
