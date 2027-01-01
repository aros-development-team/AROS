#!/usr/bin/env python3
"""Exercise the installed FileHandle and Exec packet thunks with recording DOS."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects a compiler
import tempfile

from run_exec_ports import function
from run_lock_boundary import extract_define, extract_struct, file_record


def port_twin_function(bridge, projected):
    """The device layer's twin check, from a tree that has it."""
    devices = bridge / 'm68kemu_devices.c'
    if projected and 'BOOL m68k_port_has_twin(' in devices.read_text(encoding='latin1'):
        return function(devices, 'm68k_port_has_twin')
    return ''


def runtime_function_names(runtime, thunks, projected, file_ports):
    """The handle and lock functions of the runtime that this tree has."""
    runtime_text = runtime.read_text()
    names = ('m68k_bptr_out', 'm68k_bptr_in', 'handle_slot_release', 'm68k_bptr_drop',
             'm68k_bptr_drop_native')
    # the program's last hold on a lock slot ends through these, when the
    # tree has them (a lent lock or one a process still uses keeps its slot)
    if re.search(r'(?m)^static\s+void\s+lock_hold_end\s*\(', runtime_text):
        names = names[:-2] + ('lock_slot_end', 'lock_hold_end') + names[-2:]
    if 'BPTR m68k_fh_in(' in runtime_text:
        names += ('fh_refused_line', 'm68k_fh_in')
    if projected:
        names += ('m68k_fh_project', 'm68k_fh_stream', 'm68k_fh_close')
    if file_ports:
        names += ('m68k_fh_port', 'm68k_port_in')
    if 'thunk_dos_ErrorReport_m' in thunks.read_text():
        names += ('m68k_lock_read', 'lock_refused_line', 'm68k_lock_read_refused')
    return names


def sendpkt_ports(bridge, shadow, task_source, output):
    """What the SendPkt regression adds to ports.inc; writes its teardown."""
    functions = ()
    text = ''
    if 'BOOL m68k_sendpkt_program(' in task_source:
        functions = ('sendpkt_overlap', 'sendpkt_span_valid',
                     'sendpkt_queue_valid', 'sendpkt_port_owned',
                     'm68k_sendpkt_program')
        text = function(shadow, 'msgport_is_embedded_proc_port')
    # Use the FileHandle and handle-table teardown from the real context exit.
    cleanup = function(bridge / 'm68kemu_memory.c', 'M68KEmu_DestroyContext')
    start = cleanup.index('    while (ctx->files)')
    end = cleanup.index('    m68k_boopsi_cleanup(ctx);', start)
    (output / 'sendpkt_cleanup.inc').write_text(cleanup[start:end])
    return functions, text


def run(args, output):
    root = args.source_root
    bridge = root / 'rom/m68kemu'
    header, runtime, tasks, thunks, generated = (
        bridge / name for name in ('m68kemu_intern.h', 'm68kemu_runtime.c',
                                   'm68kemu_tasks.c', 'm68kemu_thunks.c',
                                   'm68kemu_thunks_gen.c'))
    offsets = bridge / 'm68kemu_offsets.h'
    shadow = bridge / 'm68kemu_shadow.c'
    utility = root / 'compiler/include/utility/tagitem.h'
    dos = root / 'compiler/include/dos'
    projected = 'ULONG m68k_fh_project(' in runtime.read_text()
    file_ports = 'struct MsgPort *m68k_port_in(' in runtime.read_text()
    constants = (
        (header, ('M68KEMU_HANDLE_BASE', 'M68KEMU_MAX_HANDLES', 'M68KEMU_LOCK_OWNED', 'M68KEMU_LOCK_BORROWED', 'M68KEMU_HEAP_BASE')),
        (tasks, ('LN_TYPE', 'MP_FLAGS', 'MP_SIGBIT', 'MP_SIGTASK', 'MP_LIST')),
        (utility, ('TAG_DONE', 'TAG_IGNORE', 'TAG_MORE', 'TAG_SKIP', 'TAG_USER')),
        (dos / 'dostags.h', ('NP_Dummy', 'NP_CurrentDir', 'NP_ConsoleTask',
                             'NP_ExitCode', 'NP_ExitData', 'SYS_Dummy', 'SYS_Input',
                             'SYS_Output', 'SYS_Error', 'SYS_ScriptInput', 'SYS_CliNumPtr',
                             'SYS_DupStream')),
        (dos / 'dos.h', ('DOSFALSE', 'DOSTRUE', 'ERROR_ACTION_NOT_KNOWN',
                         'ERROR_BAD_NUMBER', 'ERROR_INVALID_LOCK', 'ERROR_NO_FREE_STORE',
                         'ERROR_OBJECT_IN_USE', 'ERROR_SEEK_ERROR')),
        (dos / 'dosextens.h', ('ACTION_READ', 'ACTION_WRITE', 'ACTION_SEEK',
                              'ACTION_SET_FILE_SIZE', 'ACTION_END', 'REPORT_STREAM',
                              'REPORT_LOCK', 'REPORT_VOLUME', 'REPORT_INSERT',
                              'REPORT_TASK')),
    )
    if projected:
        constants += ((offsets, ('M68K_SIZEOF_MSGPORT', 'M68K_SIZEOF_MESSAGE',
                                 'M68K_SIZEOF_DOSPACKET', 'M68K_SIZEOF_FILEHANDLE',
                                 'M68K_FH_PORT', 'M68K_FH_TYPE', 'M68K_FH_ARG1',
                                 'M68K_DP_LINK', 'M68K_DP_PORT', 'M68K_DP_TYPE',
                                 'M68K_DP_RES1', 'M68K_DP_RES2', 'M68K_DP_ARG1',
                                 'M68K_DP_ARG2', 'M68K_DP_ARG3', 'M68K_PR_MSGPORT')),
                      (bridge / 'm68kemu_devices.c', ('SHADOW_PORT_TWIN',)))

    entries = {
        'exec': (thunks, {366: 'PutMsg_m', 372: 'GetMsg', 384: 'WaitPort'}),
        'dos': (thunks, {30: 'Open', 36: 'Close', 42: 'Read', 48: 'Write',
                         54: 'Input', 60: 'Output', 66: 'Seek', 606: 'SystemTagList'}),
        'dos_gen': (generated, {216: 'IsInteractive', 264: 'AbortPkt', 438: 'ReadLink',
                                456: 'SetFileSize'}),
    }
    api = []
    if args.sendpkt:
        constants += (
            (tasks, ('MN_REPLY',)),
            (header, ('M68KEMU_ROM_BASE', 'M68KEMU_ROM_SIZE')),
            (bridge / 'm68kemu_chipset.h', ('M68KEMU_CIA_BASE', 'M68KEMU_CIA_END',
                                          'M68KEMU_CUSTOM_BASE', 'M68KEMU_CUSTOM_END')),
        )
        entries['dos'][1][246] = 'SendPkt'
        api.append(function(thunks, 'dos_native_object'))
    # A manual thunk installed in the dos table takes the vector from the
    # generated one; the test calls either by the plain name.
    manual_body = thunks.read_text().split('m68kemu_thunks_dos[] = {', 1)[1].split('};', 1)[0]
    if 'static IPTR dos_handler_out(' in thunks.read_text():
        api += [function(thunks, 'dos_handler_out'), function(thunks, 'dos_handler_set')]
    for offset, name in ((480, 'ErrorReport'), (510, 'GetConsoleTask'), (516, 'SetConsoleTask'),
                         (522, 'GetFileSysTask'), (528, 'SetFileSysTask')):
        if re.search(r'\{\s*' + str(offset) + r'\s*,\s*thunk_dos_' + name + r'_m\s*\}', manual_body):
            if name == 'ErrorReport' and 'static struct DosList *m68k_doslist_copy_in(' in thunks.read_text():
                api.append(extract_define(thunks.read_text(encoding='latin1'), 'SHADOW_DOSLIST', thunks.name)
                           .split('/*', 1)[0].rstrip() + '\n' + function(thunks, 'm68k_doslist_copy_in'))
            api.append(f'#define thunk_dos_{name} thunk_dos_{name}_m\n' +
                       function(thunks, f'thunk_dos_{name}_m'))
        else:
            entries['dos_gen'][1][offset] = name
    for table, (path, vectors) in entries.items():
        source = path.read_text()
        body = source.split(f'm68kemu_thunks_{table}[] = {{', 1)[1].split('};', 1)[0]
        for offset, name in vectors.items():
            thunk = f"thunk_{table.split('_')[0]}_{name}"
            if not re.search(r'\{\s*' + str(offset) + r'\s*,\s*' + thunk + r'\s*\}', body):
                raise ValueError(f'{table} vector -{offset} does not install {thunk}')
            api.append(function(path, thunk))

    output.mkdir(parents=True, exist_ok=True)
    (output / 'constants.inc').write_text(
        f'#define HAVE_FILE_PROJECTION {int(projected)}\n' +
        f'#define HAVE_FILE_PORTS {int(file_ports)}\n' +
        ''.join(extract_define(path.read_text(encoding='latin1'), name, path.name)
                .split('/*', 1)[0].rstrip() + '\n'
                for path, names in constants for name in names))
    accessors = ('m68k_to_host', 'm68k_to_host_or_shadow', 'm68k_in_mem', 'm68k_read32', 'm68k_write_allowed',
                 'm68k_guest_write_guarded', 'm68k_write32')
    (output / 'accessors.inc').write_text(''.join(function(header, n) for n in accessors))
    (output / 'file-record.inc').write_text(file_record(header))
    runtime_functions = runtime_function_names(runtime, thunks, projected, file_ports)
    (output / 'handles.inc').write_text(''.join(function(runtime, n) for n in runtime_functions))
    shadow_text = shadow.read_text(encoding='latin1')
    typed = 'm68k_to_native_taglist_typed'
    (output / 'tags.inc').write_text(
        (function(shadow, typed) if re.search(r'(?m)^struct TagItem \*' + typed + r'\s*\(', shadow_text) else '') +
        function(shadow, 'm68k_to_native_taglist'))
    task_source = tasks.read_text()
    carrier = ''.join(re.search(r'^static const char ' + n + r'\[\] = .+;$',
                                task_source, re.M)[0] + '\n'
                      for n in ('carrier_name', 'wbcarrier_name'))
    carrier += ''.join(extract_struct(task_source, n, tasks.name)
                       for n in ('M68KCarrier', 'M68KWBCarrier'))
    task_functions = ('list_addtail', 'list_remhead', 'm68k_port_is_68k', 'm68k_port_getmsg',
                      'm68k_port_wait', 'deliver_carrier', 'm68k_deliver')
    if projected:
        task_functions += ('fh_reply_port_valid', 'm68k_fh_putmsg')
    if args.sendpkt:
        functions, text = sendpkt_ports(bridge, shadow, task_source, output)
        task_functions += functions
        carrier += text
    task_functions += ('m68k_msg_from_native',)
    carrier += port_twin_function(bridge, projected)
    (output / 'ports.inc').write_text(carrier + ''.join(function(tasks, n) for n in task_functions))
    (output / 'thunks.inc').write_text(''.join(api))
    if args.prepare_only:
        return
    return build_and_run(args, output)


def build_and_run(args, output):
    exe = output / 'test_filehandle_packets'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-O1', '-g', '-I' + str(output),
        str(Path(__file__).with_name('test_filehandle_packets.c')), '-o', str(exe)]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    if args.sendpkt:
        command += ['-DTEST_SENDPKT']
    subprocess.run(command, check=True)  # nosec B603 - explicit compiler argument list
    env = os.environ.copy()
    if not args.sendpkt:
        env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    return subprocess.run([str(exe)], env=env).returncode  # nosec B603 - local fixture


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--prepare-only', action='store_true')
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--sendpkt', action='store_true', help='run the SendPkt regression')
    args = parser.parse_args()
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    elif args.prepare_only:
        parser.error('--prepare-only requires --build-dir')
    else:
        with tempfile.TemporaryDirectory(prefix='m68kemu-filehandle-packets-') as tmp:
            return run(args, Path(tmp))


if __name__ == '__main__':
    raise SystemExit(main())
