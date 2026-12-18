#!/usr/bin/env python3
"""Check the per-program chipset register histogram through the CPU callbacks."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import shlex
import subprocess  # nosec B404 - the developer selects a test compiler
import sys
import tempfile

sys.dont_write_bytecode = True
from run_chipset_bus import device_methods, input_guards, sections

HERE = Path(__file__).resolve().parent


def run(args, output):
    root = args.source_root.resolve()
    bridge = root / 'rom/m68kemu'
    moira = bridge / 'm68kemu_moira.cpp'
    output.mkdir(parents=True, exist_ok=True)
    definitions = [line for line in moira.read_text().splitlines()
                   if line.startswith(('#define SENTINEL_ADDR ', '#define NEST_SENTINEL '))]
    if len(definitions) != 2:
        raise ValueError('Could not extract both CPU return sentinel definitions')
    (output / 'regtrace_methods.inc').write_text('\n'.join(definitions) + '\n' + device_methods(
        moira, 'taskRemoved customRead16 customWrite16 read8 read16 write8 write16'
        + input_guards(moira.read_text())))
    (output / 'regtrace_engine.inc').write_text(sections(
        moira, 'M68KEmu_EngineRead M68KEmu_EngineWrite'))
    (output / 'regtrace_launch.inc').write_text(
        sections(bridge / 'm68kemu_tasks.c', 'm68k_wbstartup_queue')
        + sections(bridge / 'm68kemu_run.c', 'emu_proc_entry setup_and_execute'))
    if args.prepare_only:
        print(f'Prepared chipset register trace fixture in {output}')
        return 0

    binary = output / 'test_chipset_regtrace'
    command = shlex.split(args.cxx) + [
        '-std=c++20', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-g',
        '-I' + str(output), '-I' + str(HERE.parent / 'stubs'), '-I' + str(bridge),
        '-idirafter', str(root / 'compiler/include'),
        str(HERE / 'test_chipset_regtrace.cpp'), '-o', str(binary),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603
    return subprocess.run([binary], timeout=15).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=HERE.parents[4])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.prepare_only and args.build_dir is None:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-chipset-regtrace-') as scratch:
        return run(args, Path(scratch))


if __name__ == '__main__':
    raise SystemExit(main())
