#!/usr/bin/env python3
"""Run the same blitter register and graphics thunk checks on either revision."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - the developer selects a test compiler
import sys
import tempfile

sys.dont_write_bytecode = True
from run_chipset_bus import input_guards
from run_memory_bounds import extract_function
from run_thunk_tables import masked, tables

HERE = Path(__file__).resolve().parent
BRIDGE = Path('rom/m68kemu')
LVOS = (228, 276, 294, 456, 462)


def prepare(root, output):
    output.mkdir(parents=True, exist_ok=True)
    bridge = root / BRIDGE
    cpu = bridge / 'm68kemu_moira.cpp'
    constants = [line for line in cpu.read_text().splitlines()
                 if re.match(r'^#define (NEST_SENTINEL|SENTINEL_ADDR)\s', line)]
    assert len(constants) == 2
    (output / 'constants.inc').write_text('\n'.join(constants) + '\n')
    methods = 'customRead16 customWrite16 read8 read16 write8 write16'
    methods += input_guards(cpu.read_text())
    (output / 'methods.inc').write_text(''.join(extract_function(cpu, name) for name in methods.split()))
    (output / 'engine.inc').write_text(''.join(extract_function(cpu, name) for name in (
        'M68KEmu_EngineRead', 'M68KEmu_EngineWrite')))
    (output / 'chipset.inc').write_text('#include "m68kemu_chipset.c"\n')
    # Share the custom bus fixture's host devices and CPU state. Its existing
    # IRQ/audio tests are separate from the assertions in test_chipset_blitter.
    bus = (HERE / 'test_chipset_bus.cpp').read_text()
    (output / 'blitter_bus.inc').write_text(bus[:bus.index('#include "irq_stub.inc"')])

    thunk_file = bridge / 'm68kemu_thunks.c'
    generated_file = bridge / 'm68kemu_thunks_gen.c'
    source = thunk_file.read_text()
    dispatch = tables({path: masked(path.read_text()) for path in (thunk_file, generated_file)})
    manual_path, manual = dispatch['m68kemu_thunks_graphics_manual']
    generated_path, generated = dispatch['m68kemu_thunks_graphics_gen']
    # Each LVO comes from the same table the guest dispatcher would use.
    slots = {lvo: (generated_path, name) for lvo, name, _ in generated}
    slots.update({lvo: (manual_path, name) for lvo, name, _ in manual})
    selected = [slots[lvo] for lvo in LVOS]
    code = ''
    if any(path == manual_path for path, _ in selected):
        code += extract_function(cpu, 'M68KEmu_CallBlitNode')
        code += source[source.index('enum { BLIT_NEXT ='):source.index('const struct M68KThunkEntry m68kemu_thunks_graphics_manual[] = {')]
    code += ''.join(extract_function(path, name) for path, name in selected if path == generated_path)
    entries = '\n'.join(f'    {{ {lvo}, {name} }},' for lvo, (_, name) in zip(LVOS, selected))
    code += f'\nstatic const M68KThunkEntry blitter_slots[] = {{\n{entries}\n}};\n'
    (output / 'blitter_slots.inc').write_text(code)
    print('Graphics LVOs: ' + ', '.join(name for _, name in selected))


def run(args, output):
    root = args.source_root.resolve()
    prepare(root, output)
    if args.prepare_only:
        print(f'Prepared blitter fixture in {output}')
        return 0
    executable = output / 'test_chipset_blitter'
    command = shlex.split(args.cxx) + [
        '-std=c++20', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-g', '-I' + str(output), '-I' + str(HERE.parent / 'stubs'),
        '-I' + str(root / BRIDGE), '-idirafter', str(root / 'compiler/include'),
        str(HERE / 'test_chipset_blitter.cpp'), '-o', str(executable),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603
    return subprocess.run([executable], timeout=30).returncode  # nosec B603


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
    with tempfile.TemporaryDirectory(prefix='m68kemu-blitter-') as scratch:
        return run(args, Path(scratch))


if __name__ == '__main__':
    raise SystemExit(main())
