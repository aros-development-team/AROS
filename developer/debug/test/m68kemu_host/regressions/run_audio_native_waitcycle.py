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
    # The requested fixture selects the checks. The worker layout only
    # determines which implementation to extract for those checks.
    controls = fixture != "waitcycle"
    source = (root / 'workbench/devs/audio/audio_commands.c').read_text(encoding='latin-1')
    start = source.index('struct AudioControl\n{') if 'struct AudioControl\n{' in source else -1
    candidate = '#define CYCLE_FINISH' in source
    extended = candidate or controls
    config = ('#define FIXTURE_AUDIO_EXTENDED 1\n' if extended else '')
    if candidate:
        config += '#define FIXTURE_AUDIO_CANDIDATE 1\n'
    elif controls:
        config += '#define FIXTURE_WAITCYCLE_BASE 1\n'
    (output / 'audio_worker_config.inc').write_text(config)
    if fixture == 'open-nowait':
        vectors = (root / 'workbench/devs/audio/libfunctions.c').read_text(encoding='latin-1')
        start = (vectors.index('static void FreeAudioSystem') if 'static void FreeAudioSystem' in vectors
                 else vectors.index('static int DevClose'))
        end = vectors.index('ADD2INITLIB', start)
        (output / 'audio_open_vectors.inc').write_text(vectors[start:end])
    if extended:
        names = ('UnitReWrite', 'audio_LOCK', 'audio_FINISH', 'audio_PERVOL',
                 'ReplyWaitCycles', 'audio_WAITCYCLE', 'wait_audio_cycle',
                 'audio_START', 'audio_STOP', '_CMD_READ', 'audio_READ',
                 '_CMD_FLUSH', 'audio_FLUSH',
                 'audio_FREE', 'audio_ALLOCATE', 'abort_unit_write',
                 'unlink_audio_request', 'abort_audio_request', 'audio_ABORTIO',
                 '_ADCMD_SETPREC', 'audio_SETPREC')
        if candidate:
            names += ('lock_audio', 'complete_audio_write', 'audio_cycle_command',
                      'audio_cycle_done', 'audio_transport')
            cycle = '''static void fixture_cycle_done(EUNIT *unit, ETASK *eta)
{
    audio_cycle_done(unit, eta, 0);
}
'''
        else:
            names += ('_ADCMD_LOCK', '_ADCMD_FINISH', '_ADCMD_PERVOL',
                      'StartWaiting', '_CMD_START', '_CMD_STOP')
            # Use the preceding worker's AHI reply body for the base run.
            start = source.index('                    if ((ioaudioreq = unit->eu_usingme))')
            end = source.index('\n                    }\n', start) + len('\n                    }')
            cycle = ('static void fixture_cycle_done(EUNIT *unit, ETASK *eta)\n{\n'
                     '    struct IOAudio *ioaudioreq;\n' + source[start:end] + '\n}\n')
        start = source.index('BYTE writechn[]')
        end = source.index('VOID free_ETask', start)
        definitions = sorted((function(source, name) for name in names),
                             key=source.index)
        (output / 'audio_worker.inc').write_text(
            source[start:end] + '\n'.join(definitions) + '\n' + cycle)
        return
    common = ('ReplyWaitCycles', 'FlushUnit', 'ResetUnit', 'process_UnitsCmd',
              'audio_WAITCYCLE', 'audio_ABORTIO')
    if start >= 0:
        # Segmented writes stop through two helpers defined before stop_audio_write.
        segments = tuple(name for name in ('segment_request', 'abort_segments')
                         if re.search(r"\b" + name + r"\([^\n]*\)\n\{", source))
        helpers = ('abort_audio_reply',) + segments + (
            'stop_audio_write', 'wait_audio_cycle',
            'abort_unit_write', 'unlink_audio_request', 'abort_audio_request')
        control = source[start:source.index('VOID process_UnitsCmd', start)]
    else:
        helpers = ('_ADCMD_WAITCYCLE', 'AbortIOUnit', '_CMD_ABORTIO')
        control = ''
    definitions = [function(source, name) for name in helpers]
    definitions.append(control)
    definitions.extend(function(source, name) for name in common)
    (output / 'audio_worker.inc').write_text('\n\n'.join(definitions) + '\n')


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
        if 'FIXTURE_WAITCYCLE_BASE' in (output / 'audio_worker_config.inc').read_text():
            command += ['-Wno-pointer-sign']  # The preceding worker's AllocateProc uses BYTE * for UBYTE data.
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
