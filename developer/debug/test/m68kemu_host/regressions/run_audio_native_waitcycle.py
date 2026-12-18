#!/usr/bin/env python3
"""Run native audio.device regressions against an AROS source tree."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - this developer test runs a selected compiler
import tempfile


def function(source, name):
    """Extract one top-level AROS C definition, including its body."""
    start = re.search(r"^\w[^\n]*\b" + name + r"\([^\n]*\)\n\{", source, re.M)
    if start is None:
        raise ValueError(f"definition missing: {name}")
    end = source.index("\n}", start.end()) + 2
    return source[start.start():end]


def prepare(root, output, fixture):
    device = root / 'workbench/devs/audio'
    source = (device / 'audio_commands.c').read_text(encoding='latin-1')
    header = (device / 'audio_intern.h').read_text(encoding='latin-1')
    task = (root / 'rom/task/task.h').read_text(encoding='latin-1')
    macro_sources = (
        (task, ('TNA_REMOVED',)),
        (header, ('PROCESS_STACK', 'OKEY', 'KEYO', 'IONOERROR', 'DEVF_DELEXP',
                  'CMD_ABORTIO', 'CMD_CLOSE', 'UNIT_STOP')),
        ((root / 'compiler/include/dos/dos.h').read_text(encoding='latin-1'),
         ('SIGBREAKB_CTRL_C', 'SIGBREAKF_CTRL_C')),
        ((root / 'compiler/include/exec/libraries.h').read_text(encoding='latin-1'),
         ('LIBF_DELEXP',)),
        ((root / 'compiler/include/exec/ports.h').read_text(encoding='latin-1'),
         ('PF_ACTION', 'PA_SIGNAL', 'PA_SOFTINT', 'PA_IGNORE', 'PA_CALL')),
        ((root / 'compiler/include/utility/tagitem.h').read_text(encoding='latin-1'),
         ('TAG_DONE', 'TAG_USER')),
        ((root / 'compiler/include/dos/dostags.h').read_text(encoding='latin-1'),
         ('NP_Dummy', 'NP_Entry', 'NP_Name', 'NP_Priority', 'NP_StackSize')),
    )
    macros = [re.search(r'^#define[ \t]+' + name + r'\b[^\n]*', body, re.M)[0]
              .split('/*', 1)[0].rstrip()
              for body, names in macro_sources for name in names]
    types = [header[header.index('struct ' + name + '\n{'):].split('\n};', 1)[0] + '\n};'
             for name in ('AudioAck', 'TaskSys', 'EmaSys', 'audiobase')]
    types.append(task[task.index('struct TaskNotifyMsg\n{'):].split('\n};', 1)[0] + '\n};')
    (output / 'audio_worker_config.inc').write_text('\n'.join(macros + types) + '\n')
    names = ('UnitReWrite', 'audio_LOCK', 'audio_FINISH', 'audio_PERVOL',
             'ReplyWaitCycles', 'audio_WAITCYCLE', 'wait_audio_cycle',
             'audio_START', 'audio_STOP', '_CMD_READ', 'audio_READ',
             '_CMD_FLUSH', 'audio_FLUSH', 'audio_FREE', 'audio_ALLOCATE',
             'abort_unit_write', 'unlink_audio_request', 'abort_audio_request',
             'audio_ABORTIO', '_ADCMD_SETPREC', 'audio_SETPREC', 'lock_audio',
             'complete_audio_write', 'audio_cycle_command', 'audio_cycle_done',
             'audio_transport', 'process_audio_writes', '_CMD_CLOSE', 'audio_CLOSE',
             'audio_CloseChannels', 'audio_WRITE', '_CMD_CLEAR', '_CMD_UPDATE',
             'audio_CLEAR', 'audio_UPDATE')
    if fixture == 'open-nowait':
        entry = source.index('LONG TaskBody(void)')
        start = source.index('\n', source.index('    BOOL close = TRUE;', entry)) + 1
        end = source.index('    SignalAudioAck(&ematsys0.ts_start);', start)
        end = source.index('\n', end)
        (output / 'audio_startup.inc').write_text(source[start:end] + '\n')
        vectors = (device / 'libfunctions.c').read_text(encoding='latin-1')
        start = vectors.index('static void SetAudioAdmission')
        end = vectors.index('ADD2INITLIB', start)
        (output / 'audio_open_vectors.inc').write_text(vectors[start:end])
        lifecycle = (device / 'audio_esys.c').read_text(encoding='latin-1')
        start = lifecycle.index('STRPTR PROCESS_NAME')
        end = lifecycle.index('WORD GetMultiple', start)
        (output / 'audio_lifecycle.inc').write_text(lifecycle[start:end])
    start = source.index('BYTE writechn[]')
    end = source.index('VOID free_ETask', start)
    definitions = sorted((function(source, name) for name in names), key=source.index)
    cycle = """static void fixture_cycle_done(EUNIT *unit, ETASK *eta)
{
    audio_cycle_done(unit, eta, 0);
}
"""
    (output / 'audio_worker.inc').write_text(
        source[start:end] + '\n'.join(definitions) + '\n' + cycle)


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output, args.fixture)
    if args.prepare_only:
        return 0
    exe = output / ('test_audio_native_' + args.fixture.replace('-', '_'))
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_audio_native_waitcycle.c')), '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    if args.fixture != "waitcycle":
        command += ['-DFIXTURE_TEST_CONTROLS=1']
        if args.fixture == 'stop-start':
            command += ['-DFIXTURE_TEST_STOP_START=1']
    if args.fixture == 'open-nowait':
        command += ['-DFIXTURE_TEST_OPEN_NOWAIT=1']
    if args.fixture == 'stop-waitcycle':
        command += ['-DFIXTURE_TEST_STOP_WAITCYCLE=1']
    if args.fixture == 'pervol':
        command += ['-DFIXTURE_TEST_PERVOL=1']
    subprocess.run(command, check=True)  # nosec B603 - developer-selected compiler or the fixture just built
    return subprocess.run([exe]).returncode  # nosec B603 - developer-selected compiler or the fixture just built


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--fixture',
                        choices=('waitcycle', 'cycle-controls', 'stop-start',
                                 'open-nowait', 'stop-waitcycle', 'pervol'),
                        default='stop-start', help='select the native audio.device regression (default: %(default)s)')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    if args.prepare_only:
        parser.error('--prepare-only requires --build-dir')
    with tempfile.TemporaryDirectory(prefix='m68kemu-test_audio_native_waitcycle-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
