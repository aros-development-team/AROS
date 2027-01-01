#!/usr/bin/env python3
"""Run the focused io-copied-requests regression against an AROS source tree."""
# Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile

from run_device_ioreqs_cleanup import console_units, definitions, event_classes, extract_function, submission_commands


def device_bridge(source, intern):
    # The fixture supplies the native Exec and device calls. The device map,
    # the submission, collection and close paths are the production code.
    # Input handler installation runs on input.device's own task and is
    # replaced by recording stubs in the fixture.
    names = r'SIGB_M68KEMU|IO_DRAIN_TICKS|EXEC_REMOVE_WAIT_TICKS'
    prelude = ''.join(line + '\n' for line in
                      re.findall(rf'^#define (?:{names}) [^\n]+', intern, re.M))
    bridge = source[source.index('void *shadow_lookup'):]
    start = bridge.index('/* The m68k InputEvent union')
    end = bridge.index('static struct InputEvent input_event;', start)
    return prelude + bridge[:start] + bridge[end:]


def prepare(root, output):
    source = (root / 'rom/m68kemu/m68kemu_devices.c').read_text()
    intern = (root / 'rom/m68kemu/m68kemu_intern.h').read_text()
    fields = re.search(r'struct M68KIoMap\s*\{[^}]*\}', intern, re.S).group()
    io = (root / 'compiler/include/exec/io.h').read_text(encoding='latin1')
    commands = ''.join(re.search(rf'^#define[ \t]+{name}[ \t]+.*$', io, re.M)[0] + '\n'
                       for name in ('CMD_READ', 'CMD_WRITE', 'CMD_UPDATE', 'CMD_CLEAR',
                                    'CMD_START'))
    (output / 'io_copy_map.inc').write_text(commands + submission_commands(root) + event_classes(root) + fields + ';\n')
    bridge = root / 'rom/m68kemu'
    lookup = ''.join(extract_function(bridge / 'm68kemu_shadow.c', name)
                     for name in ('is_window_shadow', 'm68k_windowptr_in'))
    lookup += extract_function(bridge / 'm68kemu_devices.c', 'input_has_xy')
    (output / 'io_copy_bridge.inc').write_text(
        lookup + console_units(root, output) + device_bridge(source, intern))
    thunks = (root / 'rom/m68kemu/m68kemu_thunks.c').read_text()
    shadow = (root / 'rom/m68kemu/m68kemu_shadow.c').read_text()
    offsets = definitions((bridge / 'm68kemu_offsets.h').read_text(),
                          ('M68K_WIN_MENUSTRIP', 'M68K_WIN_USERPORT',
                           'M68K_WIN_FLAGS', 'M68K_WIN_FLAGS_SYNC'))
    offsets += definitions(thunks, ('M68K_WIN_PROGRAM_FLAGS',))
    offsets += definitions((bridge / 'm68kemu_shadow.h').read_text(), ('M68K_SHADOW_WINDOW',))
    (output / 'console_thunks.inc').write_text(
        offsets + ''.join(extract_function(bridge / 'm68kemu_thunks.c', name) for name in (
            'thunk_intuition_CloseWindow', 'm68k_window_flags_in', 'thunk_exec_GetMsg',
            'thunk_exec_Wait_m', 'thunk_exec_WaitPort', 'sysrequest_window',
            'thunk_intuition_FreeSysRequest_m', 'idcmp_program_port', 'm68k_window_detach')))

    # Keep the window close arms of do_method without the unrelated
    # gadget, listbrowser and datatype methods.
    boopsi = bridge / 'm68kemu_boopsi.c'
    method = extract_function(boopsi, 'do_method')
    start = method.index('    case WM_CLOSE:')
    end = method.index('    case WM_OPEN:', start)
    headers = root / 'compiler/include'
    constants = ''
    for path, names in (
            ('utility/tagitem.h', ('TAG_USER',)),
            ('reaction/reaction.h', ('REACTION_Dummy',)),
            ('classes/window.h', ('WINDOW_Dummy', 'WINDOW_Window', 'WM_CLOSE', 'WM_ICONIFY')),
            ('intuition/classusr.h', ('OM_Dummy', 'OM_DISPOSE', 'OM_GET'))):
        constants += definitions((headers / path).read_text(encoding='latin1'), names)
    (output / 'console_method_defs.inc').write_text(constants)
    # Use both forwarding sites, omitting unrelated message conversion.
    dispatch = extract_function(boopsi, 'thunk_boopsi_dispatch')
    forward = dispatch.index('        struct WindowClose closed = {0};')
    dispose = dispatch.index('            case OM_DISPOSE:')
    (output / 'console_methods.inc').write_text(
        extract_function(boopsi, 'native_to_m68k') +
        re.search(r'^struct WindowClose\s*\{[^}]*\};', boopsi.read_text(), re.M)[0] + '\n' +
        extract_function(boopsi, 'object_dispose_active') +
        extract_function(boopsi, 'window_closes_next') +
        extract_function(boopsi, 'window_restore_port') +
        extract_function(boopsi, 'window_close_prepare') +
        extract_function(boopsi, 'window_dispose_refused') +
        extract_function(boopsi, 'window_super_ready') +
        extract_function(boopsi, 'window_unmap') +
        extract_function(boopsi, 'window_super_finish') +
        extract_function(boopsi, 'window_close_method') +
        extract_function(boopsi, 'window_close_finish') +
        method[:method.index('    case OM_SET:')] + method[start:end] +
        '    default: abort();\n    }\n' + method[method.rindex('    if (gadget)\n'):] +
        extract_function(boopsi, 'm68k_DisposeObject') +
        'static IPTR forward_close(struct M68KEmuContext *ctx, ULONG mo, Object *no, Msg nmsg, BOOL own)\n'
        '{\n    struct M68KTaskState *ts = m68k_ts(ctx);\n'
        '    Class *super = &window_class;\n    ULONG id = nmsg->MethodID;\n    IPTR r;\n'
        '    if (!own)\n    {\n' +
        dispatch[forward:dispatch.index('        if (method == OM_NEW)', forward)] +
        '        return r;\n    }\n    switch (id)\n    {\n' +
        dispatch[dispose:dispatch.index('            case OM_ADDTAIL:', dispose)] +
        '    default: abort();\n    }\n}\n')

    lifecycle = thunks[thunks.index('static IPTR thunk_exec_CreateIORequest_m('):
                       thunks.index('/* -282: AddTask(')]
    lifecycle += re.search(r'^#define ML_NATIVE.*$', thunks, re.M)[0] + '\n'
    lifecycle += thunks[thunks.index('static void ml_remove('):
                        thunks.index('/* exec -828: NewMinList')]
    lifecycle += thunks[thunks.index('static BOOL ml_slot_ok('):
                        thunks.index('/* exec -258: RemHead')]
    lifecycle += shadow[shadow.index('static void msgport_invalidate_aliases('):
                        shadow.index('/* ── Layout lookup by name')]
    (output / 'io_copy_lifecycle.inc').write_text(lifecycle)


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    exe = output / 'test_io_copied_requests'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_io_copied_requests.c')), '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    if subprocess.run(command).returncode:  # nosec B603 - developer-selected compiler
        print('io_copied_requests: FAIL: the fixture does not build against this source')
        return 1
    return subprocess.run([exe]).returncode  # nosec B603 - the fixture just built


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    if args.prepare_only:
        parser.error('--prepare-only requires --build-dir')
    with tempfile.TemporaryDirectory(prefix='m68kemu-test_io_copied_requests-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
