#!/usr/bin/env python3
"""Run the production IntuiMessage copy on messages with and without a reply port, then reply, PutMsg() and free the copies."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# imsg_to_m68k, its reply port helper and the exec message thunks come verbatim from m68kemu_thunks.c; exec, the heap and
# the shadow layouts are fixture doubles. The window port, port twin and port lifetime functions come from the files in BRIDGE.
import argparse
import importlib.util
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer explicitly selects a compiler
import tempfile

TABLE = ('shadow_register', 'shadow_lookup', 'shadow_remove')
REQUIRED = ('imsg_to_m68k',
            'thunk_exec_ReplyMsg', 'thunk_exec_PutMsg_m', 'thunk_exec_FreeVec', 'thunk_exec_FreeMem')
GADGETS = ('gt_gadget_native', 'gadget_m68k', 'gadget_index', 'gadget_first', 'gadgets_sync_back',
           'gt_generic_free', 'thunk_gadtools_FreeGadgets_g')
OPTIONAL = ('imsg_copy_freed', 'gt_strinfo_stride')
OFFSETS = ('M68K_IMSG_IDCMPWINDOW', 'M68K_WIN_MOUSEY', 'M68K_WIN_MOUSEX', 'M68K_WIN_USERPORT',
           'M68K_WIN_MENUSTRIP', 'M68K_WIN_IDCMPFLAGS', 'M68K_SIZEOF_MSGPORT', 'M68K_SIZEOF_WINDOW_SHADOW')
CONSTANTS = (('m68kemu_shadow.h', ('M68K_SHADOW_WINDOW',)),
             ('m68kemu_intern.h', ('SIGB_M68KEMU', 'SIGF_M68KEMU')),
             ('m68kemu_devices.c', ('SHADOW_PORT_TWIN',)),
             ('m68kemu_thunks.c', ('ML_NATIVE', 'SHADOW_CLASSIC_REQUESTER')))
BRIDGE = (('m68kemu_intern.h', ('m68k_in_mem', 'm68k_write_allowed')),
          ('../intuition/sysrequest_intern.c', ('sysreqhandler_getmsg',)),
          ('m68kemu_devices.c', ('m68k_port_twin', 'm68k_port_has_twin', 'm68k_port_is_twin', 'm68k_port_twin_pin',
                                 'io_port_task', 'm68k_port_twins_freed')),
          ('m68kemu_thunks.c', (
              'ml_addhead', 'ml_addtail', 'ml_remove', 'ml_slot_ok', 'ml_guest_linked', 'thunk_exec_Remove_m',
              'window_userport_in', 'window_userport_sync', 'm68k_window_shadow', 'program_window_shadow',
              'notifymsg_to_m68k', 'idcmp_verify', 'idcmp_take', 'idcmp_program_port', 'idcmp_strip',
              'idcmp_restore', 'idcmp_linked', 'idcmp_collected', 'idcmp_head', 'idcmp_retire',
              'idcmp_retire_window', 'idcmp_release_window', 'm68k_window_detach', 'm68k_idcmp_delete', 'idcmp_publish',
              'thunk_exec_GetMsg', 'thunk_exec_WaitPort', 'thunk_exec_Wait_m', 'thunk_exec_SetSignal',
              'thunk_gfx_WaitTOF_m', 'thunk_dos_Delay', 'thunk_dos_Delay_m',
              'thunk_intuition_ModifyIDCMP_p', 'thunk_intuition_CloseWindow',
              'thunk_gadtools_GT_GetIMsg_t', 'thunk_gadtools_GT_ReplyIMsg_t')),
          ('m68kemu_shadow.c', ('msgport_invalidate_aliases', 'm68k_msgport_own', 'm68k_msgport_destroy')))


def definition(helper, source, name, filename='m68kemu_thunks.c'):
    """The definition that starts a line: other functions call these in an if (...) followed by a brace."""
    match = re.search(r'^[A-Za-z][^\n;{}()]*\b' + name + r'\s*\([^;{}]*\)\s*\{', source, re.M)
    if not match:
        raise ValueError(f'definition of {name} not found')
    text = helper.extract_function(source[match.start():], name, filename)
    line = source[:match.start()].count('\n')
    return re.sub(r'^#line (\d+)', lambda m: f'#line {int(m[1]) + line}', text, count=1)


def run(args, output):
    here = Path(__file__).resolve().parent
    spec = importlib.util.spec_from_file_location('openlibrary_test_functions', here / 'run_openlibrary_versions.py')
    helper = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(helper)
    bridge = args.source_root / 'rom/m68kemu'
    source = (bridge / 'm68kemu_thunks.c').read_text()
    offsets = (bridge / 'm68kemu_offsets.h').read_text()
    output.mkdir(parents=True, exist_ok=True)
    text = ''
    for name in OFFSETS:
        match = re.search(r'^#define[ \t]+' + name + r'[ \t]+([^\n]+)', offsets, re.M)
        if not match:
            raise ValueError(f'definition of {name} not found')
        text += f'#define {name} {match[1]}\n'
    constants = text
    for filename, names in CONSTANTS:
        header = (bridge / filename).read_text()
        for name in names:
            constants += re.search(r'^#define[ \t]+' + name + r'\b[^\n]*', header, re.M)[0] + '\n'
    (output / 'imsg_constants.inc').write_text(constants)
    text += definition(helper, source, 'imsg_reply_port')
    # a helper the tree under test may not have yet is left out, not stubbed
    for name in OPTIONAL:
        if re.search(r'^static [A-Za-z ]+\*?\s*' + name + r'\s*\(', source, re.M):
            text += helper.extract_function(source, name)
    text += ''.join(definition(helper, source, name) for name in TABLE)
    text += ''.join(definition(helper, source, name) for name in GADGETS)
    text += ''.join(helper.extract_function(source, name) for name in REQUIRED)
    for filename, names in BRIDGE:
        extra = (bridge / filename).read_text()
        text += ''.join(definition(helper, extra, name, filename) for name in names)
    (output / 'imsg_reply_port.inc').write_text(text)
    if args.prepare_only:
        return
    sanitizer = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if args.sanitize else []
    command = shlex.split(args.cc) + ['-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
                                       '-g', '-O1', '-I' + str(output), str(here / 'test_intuimessage_reply_port.c'),
                                       '-o', str(output / 'test_intuimessage_reply_port')] + sanitizer
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler argv
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    subprocess.run([str(output / 'test_intuimessage_reply_port')], check=True, env=env)  # nosec B603 - binary built above


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        run(args, args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-imsg-reply-port-') as path:
            run(args, Path(path))


if __name__ == '__main__':
    main()
