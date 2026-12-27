#!/usr/bin/env python3
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)
"""Exercise the 68k input.device bridge against an AROS source tree."""

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - invokes the chosen host compiler and test
import tempfile


FIXTURE = Path(__file__).resolve()
ROOT = FIXTURE.parents[5]


def definition(source, name):
    start = re.search(r"^\w[^\n]*\b" + name + r"\([^)]*\)\n\{", source, re.M)
    if start is None:
        raise ValueError(f"definition missing: {name}")
    end = source.index("\n}", start.end()) + 2
    return source[start.start():end]


def write_signal(written, intern, generated, output):
    # Signal is hand-written once it masks the emulator's private bit.
    signal_source = written if 'IPTR thunk_exec_Signal(' in written else generated
    handle_base = re.search(r'^\s*#define\s+M68KEMU_HANDLE_BASE\s+[^\n]+', intern, re.M)[0]
    signal_code = handle_base.strip() + '\n' + definition(written, 'm68k_native_task') + '\n'
    signal_code += definition(signal_source, 'thunk_exec_Signal')
    (output / 'input_signal.inc').write_text(signal_code)


def prepare(root, output):
    rom = root / 'rom/m68kemu'
    exec_headers = root / 'compiler/include/exec'
    devices = (rom / 'm68kemu_devices.c').read_text()
    intern = (rom / 'm68kemu_intern.h').read_text()
    thunks = (rom / 'm68kemu_thunks_gen.c').read_text()
    has_bridge = 'struct M68KInputHandler\n{' in devices
    setup = re.search(r'struct M68KIoMap\s*\{[^}]*\}', intern, re.S).group() + ';\n'
    setup += re.search(r'#define M68KEMU_MAX_IOREQS [^\n]+', intern)[0] + '\n'
    setup += re.search(r'(?ms)^struct M68KFakeLibBase\n\{.*?^\};', intern)[0] + '\n'
    setup += devices[devices.index('#define IO_MSGTYPE'):devices.index('/* devices whose request')]
    constants = (
        (intern, ('M68KEMU_HEAP_BASE', 'M68KEMU_ROM_BASE', 'M68KEMU_ROM_SIZE')),
        ((rom / 'm68kemu_chipset.h').read_text(),
         ('M68KEMU_CIA_BASE', 'M68KEMU_CIA_END', 'M68KEMU_CUSTOM_BASE', 'M68KEMU_CUSTOM_END')),
        ((exec_headers / 'memory.h').read_text(encoding='latin1'),
         ('MEMB_PUBLIC', 'MEMF_PUBLIC', 'MEMB_CLEAR', 'MEMF_CLEAR',
          'MEMB_NO_EXPUNGE', 'MEMF_NO_EXPUNGE')),
        ((exec_headers / 'ports.h').read_text(encoding='latin1'), ('PA_SIGNAL', 'PF_ACTION')),
    )
    for source, names in constants:
        setup += ''.join(re.search(r'^#define ' + name + r'\s+[^\n]+', source, re.M)[0] + '\n'
                         for name in names)
    if has_bridge:
        setup += '#define FIXTURE_INPUT_BRIDGE 1\n'
    if 'void m68k_input_init(' in devices:
        setup += '#define FIXTURE_INPUT_TIMED_HANDOFF 1\n'
    (output / 'input_setup.inc').write_text(setup)

    memory = ('m68k_in_mem', 'm68k_read16', 'm68k_read32', 'm68k_write_allowed',
              'm68k_write16', 'm68k_write32')
    (output / 'input_memory.inc').write_text('\n'.join(definition(intern, n) for n in memory))
    written = (rom / 'm68kemu_thunks.c').read_text()
    write_signal(written, intern, thunks, output)
    prepare_lock(rom, output, intern, written)

    tasks = (rom / 'm68kemu_tasks.c').read_text()
    moira = (rom / 'm68kemu_moira.cpp').read_text()
    port_constants = ('LN_TYPE', 'MP_FLAGS', 'MP_SIGBIT', 'MP_SIGTASK', 'MP_LIST')
    port_code = ''.join(re.search(r'^#define ' + name + r'\s+[^\n]+', tasks, re.M)[0] + '\n'
                        for name in port_constants)
    port_code += re.search(r'^static const char carrier_name\[\] = [^\n]+', tasks, re.M)[0] + '\n'
    port_code += re.search(r'^struct M68KCarrier\n\{[^}]+\};', tasks, re.M)[0] + '\n'
    port_functions = ('list_addtail', 'list_remhead', 'm68k_port_getmsg', 'deliver_carrier',
                      'sendpkt_overlap', 'sendpkt_span_valid', 'sendpkt_port_owned',
                      'input_port_signal', 'm68k_input_putmsg')
    port_code += '\n'.join(definition(tasks, n) for n in port_functions)
    (output / 'input_ports.inc').write_text(port_code + '\n')
    exec_memory = ('thunk_exec_AllocMem', 'imsg_copy_freed', 'thunk_exec_FreeMem',
                   'thunk_exec_AllocVec', 'thunk_exec_FreeVec')
    (output / 'input_exec_memory.inc').write_text(
        '\n'.join(definition(written, n) for n in exec_memory) + '\n')
    console = ('dev_AbortIO', 'console_base', 'con_RawKeyConvert')
    console_code = '\n'.join(definition(devices, n) for n in console) + '\n'
    console_code += re.search(r'(?ms)^static const struct M68KThunkEntry dev_console_tab\[\]'
                              r' = \{.*?^\};', devices)[0] + '\n'
    console_code += '\n'.join(definition(moira, n) for n in
                              ('thunk_input_PutMsg', 'input_thunk_entry')) + '\n'
    (output / 'input_console.inc').write_text(console_code)

    shadow = (rom / 'm68kemu_shadow.c').read_text()
    projection = ''
    if 'void m68k_input_refresh_mouse(' in shadow:
        projection = '\n'.join((
            definition(written, 'shadow_lookup'),
            definition(shadow, 'm68k_input_refresh_mouse'),
        ))
    (output / 'input_shadows.inc').write_text(projection)

    prepare_bridge(output, devices, intern, has_bridge)


def prepare_lock(rom, output, intern, written):
    # The program lock is the real FIFO queue of m68kemu_tasks.c. The guest
    # side's obtain and release are doubles, as the fixture has no scheduler.
    tasks = (rom / 'm68kemu_tasks.c').read_text()
    gil_type = intern[intern.index('struct M68KGil\n{'):intern.index('#ifndef SIGB_M68KEMU')]
    header = (rom.parents[1] / 'compiler/include/exec/tasks.h').read_text(encoding='latin1')
    for name in ('TS_WAIT', 'TS_READY', 'TS_RUN', 'SIGF_INTUITION'):
        gil_type += re.search(rf'^#define {name}\s+[^\n]+', header, re.M)[0] + '\n'
    max_tasks = re.search(r'^#define M68KEMU_MAX_TASKS\b[^\n]*', intern, re.M)[0]
    lifetime = ('m68k_ts_drop', 'm68k_forget_entry', 'm68k_process_forget')
    (output / 'input_lifetime.inc').write_text('\n'.join(
        [definition(written, 'shadow_remove')] + [definition(tasks, n) for n in lifetime]))
    signal = re.search(r'^#ifndef SIGB_M68KEMU\n.*?^#endif', intern, re.M | re.S)[0]
    (output / 'input_gil_type.inc').write_text(gil_type + '\n' + signal + '\n' + max_tasks + '\n')
    waiter = re.search(r'^struct M68KGilWaiter\n\{[^}]+\};', tasks, re.M)[0]
    names = ['gil_lock', 'gil_unlock', 'gil_enqueue', 'gil_give', 'timer_reap']
    # Take the input lock operations and their private helpers in source order.
    bid = tasks[tasks.index('void m68k_gil_unhold('):tasks.index('void m68k_gil_yield(')]
    (output / 'input_gil.inc').write_text(
        waiter + '\n' + '\n'.join(definition(tasks, n) for n in names) + '\n' + bid)
    moira = (rom / 'm68kemu_moira.cpp').read_text()
    cadence = definition(moira, 'gil_poll_due') if 'bool gil_poll_due(' in moira else ''
    (output / 'input_yield.inc').write_text(definition(tasks, 'm68k_gil_yield') + '\n' + cadence)


def prepare_bridge(output, devices, intern, has_bridge):
    start = devices.index('enum {\n    IE_NEXT' if has_bridge else 'static struct InputEvent input_events')
    end = devices.index('/* exec -456:', start)
    body = devices[start:end]
    body = re.search(r'^#define IO_DRAIN_TICKS [^\n]+', intern, re.M)[0] + '\n' + body
    if has_bridge:
        body = definition(devices, 'input_handler_command') + '\n' + body
    body = definition(devices, 'io_wait_drained') + '\n' + body
    body = definition(devices, 'io_slot_done') + '\n' + body
    drain = ('port_targets_other', 'input_reply_may_be_linked',
             'io_disarm_reply_ports', 'io_drain_bounded')
    names = ('m68k_ioreq_getmsg', *drain, 'm68k_CloseDevice', 'dev_BeginIO', 'm68k_DoIO',
             'm68k_SendIO', 'm68k_CheckIO', 'm68k_WaitIO')
    body += '\n'.join(definition(devices, n) for n in names)
    (output / 'input_bridge.inc').write_text(body + '\n')


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    exe = output / 'test_input_handlers'
    cc = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-cast-function-type',
        '-Wno-unused-function', '-g', '-O1', '-I' + str(output),
        '-I' + str(FIXTURE.parent.parent / 'stubs'),
        '-I' + str(ROOT / 'compiler/include'), '-I' + str(ROOT / 'rom/m68kemu'),
        str(FIXTURE.with_name('test_input_handlers.c')), '-o', str(exe),
    ]
    if args.sanitize:
        cc += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(cc, check=True)  # nosec B603 - developer-selected compiler
    return subprocess.run([exe]).returncode  # nosec B603 - executable built above


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=ROOT)
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        return run(args, args.build_dir)
    if args.prepare_only:
        parser.error('--prepare-only requires --build-dir')
    with tempfile.TemporaryDirectory(prefix='m68kemu-input-handlers-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
