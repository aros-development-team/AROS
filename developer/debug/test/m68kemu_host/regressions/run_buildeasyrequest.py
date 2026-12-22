#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)
import argparse
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer explicitly selects a compiler
import tempfile

from run_openlibrary_versions import extract_function


def destroy_requesters(directory, manual):
    """The requester cleanup, and whether the real teardown runs it in time."""
    if 'void m68k_sysrequest_cleanup(' not in manual:
        return ('#define FX_DESTROY_ORDER_OK 0\n'
                'static void fx_destroy_requesters(struct M68KEmuContext *ctx) { (void)ctx; }\n')
    memory = (directory / 'm68kemu_memory.c').read_text()
    destroy = extract_function(memory, 'M68KEmu_DestroyContext', 'm68kemu_memory.c')
    call = destroy.find('m68k_sysrequest_cleanup(ctx);')
    # before the kept-engine return and before the program's memory is freed
    in_time = 0 <= call < destroy.find('ctx->eng_kept') and call < destroy.find('FreeMem(ctx->mem')
    devices = (directory / 'm68kemu_devices.c').read_text()
    return (re.search(r'^enum \{[^}]*\bDEV_AUDIO\b[^}]*\};\n', devices, re.M)[0] +
            extract_function(devices, 'm68k_devices_need_window', 'm68kemu_devices.c') +
            extract_function(manual, 'm68k_sysrequest_cleanup') +
            f'#define FX_DESTROY_ORDER_OK {int(in_time)}\n'
            'static void fx_destroy_requesters(struct M68KEmuContext *ctx)\n'
            '{ m68k_sysrequest_cleanup(ctx); }\n')


def extract(root):
    directory = root / 'rom/m68kemu'
    sources = {}
    rows = {}
    for kind, filename in [('gen', 'm68kemu_thunks_gen.c'), ('manual', 'm68kemu_thunks.c')]:
        source = (directory / filename).read_text()
        table = source.split(f'm68kemu_thunks_intuition_{kind}[] = {{', 1)[1].split('};', 1)[0]
        rows.update((int(lvo), (filename, name))
                    for lvo, name in re.findall(r'\{\s*(\d+),\s*(\w+)\s*\}', table))
        sources[filename] = source

    manual = sources['m68kemu_thunks.c']
    intern = (directory / 'm68kemu_intern.h').read_text()
    parts = [extract_function(intern, name, 'm68kemu_intern.h')
             for name in ('m68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_to_host', 'm68k_to_host_or_shadow')]
    parts.append(extract_function(manual, 'm68k_to_native_fmt_stream'))
    if 'static BOOL prepare_easy_request(' in manual:
        parts.extend(extract_function(manual, name)
                     for name in ('prepare_easy_request', 'sysrequest_window'))
    if 360 in rows and rows[360][0] == 'm68kemu_thunks.c':
        parts.append('struct M68KSysRequestText\n' +
                     manual.split('struct M68KSysRequestText\n', 1)[1].split('};', 1)[0] + '};\n')
        parts.extend(extract_function(manual, name) for name in
                     ('translate_intuitext', 'free_intuitext_chain', 'free_sysrequest_text'))
    parts.append(destroy_requesters(directory, manual))
    entries = []
    for lvo in (588, 594, 600, 360, 372):
        if lvo in rows:
            filename, name = rows[lvo]
            parts.append(extract_function(sources[filename], name, filename))
            entries.append(f'    [{lvo} / 6] = {name},')
    return '\n'.join(parts + ['static FixtureThunk const fixture_thunks[101] = {']
                     + entries + ['};\n'])


def main():
    parser = argparse.ArgumentParser(description='Exercise the Intuition requester thunks.')
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--cc', default='cc')
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='m68kemu-buildeasyrequest-') as tmp:
        output = Path(tmp)
        (output / 'buildeasyrequest.inc').write_text(extract(args.source_root))
        binary = output / 'test_buildeasyrequest'
        command = shlex.split(args.cc) + [
            '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-I', tmp,
        ]
        if args.sanitize:
            command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
        command += [str(Path(__file__).with_name('test_buildeasyrequest.c')), '-o', str(binary)]
        subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
        return subprocess.run([str(binary)]).returncode  # nosec B603 - the fixture just built above


if __name__ == '__main__':
    raise SystemExit(main())
