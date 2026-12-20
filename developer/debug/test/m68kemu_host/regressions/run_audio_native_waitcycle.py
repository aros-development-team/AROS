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


def prepare(root, output, fixture):
    device = root / 'workbench/devs/audio'
    include = root / 'compiler/include'
    ahi = root / 'workbench/devs/AHI/Include/C/devices/ahi.h'
    source = (device / 'audio_commands.c').read_text(encoding='latin-1')
    header = (device / 'audio_intern.h').read_text(encoding='latin-1')
    task = root / 'rom/task/task.h'
    macro_sources = (
        (task, r'TNA_REMOVED'),
        (include / 'exec/io.h', r'CMD_[A-Z]+|IOF_QUICK'),
        (include / 'exec/errors.h', r'IOERR_[A-Z]+'),
        (include / 'exec/nodes.h', r'NT_MESSAGE|NT_REPLYMSG|NT_FREEMSG'),
        (include / 'exec/memory.h', r'MEM[BF]_(?:PUBLIC|CLEAR)'),
        (include / 'dos/dos.h', r'SIGBREAK[BF]_CTRL_C'),
        (include / 'exec/libraries.h', r'LIB[BF]_DELEXP'),
        (include / 'exec/ports.h', r'PF_ACTION|PA_SIGNAL|PA_SOFTINT|PA_IGNORE|PA_CALL'),
        (include / 'utility/tagitem.h', r'TAG_DONE|TAG_USER'),
        (include / 'dos/dostags.h', r'NP_(?:Dummy|Entry|Name|Priority|StackSize)'),
        (include / 'devices/audio.h', r'AD(?:CMD|IOB|IOF|IOERR|ALLOC)_[A-Z]+'),
        (include / 'devices/timer.h', r'TIMERNAME|UNIT_MICROHZ|TR_ADDREQUEST'),
        (include / 'graphics/gfxbase.h', r'PAL'),
        (ahi, r'AHIST_S32S|AHI_DEFAULT_UNIT'),
    )
    macros = []
    for path, names in macro_sources:
        pattern = r'^#define[ \t]+(?:' + names + r')\b[^\n]*'
        macros.extend(match[0].split('/*', 1)[0].rstrip()
                      for match in re.finditer(pattern, path.read_text(encoding='latin-1'), re.M))
    (output / 'audio_worker_config.inc').write_text('\n'.join(macros) + '\n')

    layouts = (
        (include / 'exec/io.h', ('IORequest', 'IOStdReq')),
        (include / 'devices/audio.h', ('IOAudio',)),
        (include / 'devices/timer.h', ('timerequest',)),
        (include / 'utility/tagitem.h', ('TagItem',)),
        (ahi, ('AHIRequest',)),
        (task, ('TaskNotifyMsg',)),
    )
    types = []
    for path, names in layouts:
        text = path.read_text(encoding='latin-1')
        for name in names:
            layout = r'\bstruct\s+' + name + r'\s*\{[^}]*\}(?: __attribute__\(\(packed\)\))?;'
            types.append(re.search(layout, text)[0])
    (output / 'audio_io_types.inc').write_text('\n'.join(types) + '\n', encoding='latin-1')
    (output / 'audio_worker_types.inc').write_text(
        header[header.index('// Internal flags'):header.index('#endif /* LIBDATA_H */')])
    (output / 'audio_worker.inc').write_text(source[source.index('BYTE writechn[]'):])
    vectors = (device / 'libfunctions.c').read_text(encoding='latin-1')
    entry = vectors.index('AROS_LH1(void, beginio,')
    start = vectors.index('AROS_LIBFUNC_INIT', entry) + len('AROS_LIBFUNC_INIT')
    end = vectors.index('AROS_LIBFUNC_EXIT', start)
    (output / 'audio_begin.inc').write_text(vectors[start:end])
    if fixture == 'open-nowait':
        start = vectors.index('static void SetAudioAdmission')
        end = vectors.index('ADD2INITLIB', start)
        (output / 'audio_open_vectors.inc').write_text(vectors[start:end])
        lifecycle = (device / 'audio_esys.c').read_text(encoding='latin-1')
        start = lifecycle.index('STRPTR PROCESS_NAME')
        end = lifecycle.index('WORD GetMultiple', start)
        (output / 'audio_lifecycle.inc').write_text(lifecycle[start:end])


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
