#!/usr/bin/env python3
"""Check the chipset bus trace and custom control register behavior."""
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
from run_memory_bounds import extract_function

HERE = Path(__file__).resolve().parent
BRIDGE = Path('rom/m68kemu')


def sections(path, names):
    return ''.join(extract_function(path, name) for name in names.split())


def device_methods(path, names):
    # These fixtures call the bus methods directly and never stack CPU frames.
    return sections(path, names).replace(
        '        if (trap_frame_blocked)\n            return;\n', '\n\n')


def input_guards(source):
    """Name the input handler guards that the bus callbacks call, if any."""
    return ''.join(f' {name}' for name in ('inputBlocksChipset', 'inputBlocksPlaneWrite')
                   if re.search(rf'^\s*bool {name}\s*\(', source, re.M))


def between(path, start, end):
    source = path.read_text()
    start_at = source.index(start)
    return source[start_at:source.index(end, start_at)]


def prepare(root, output, test_cia=False, paula_only=False):
    output.mkdir(parents=True, exist_ok=True)
    bridge = root / BRIDGE
    baseline = not (bridge / 'm68kemu_chipset.c').is_file()
    chipset_source = '' if baseline else (bridge / 'm68kemu_chipset.c').read_text()
    moira = bridge / 'm68kemu_moira.cpp'
    moira_source = moira.read_text()
    thunks = bridge / 'm68kemu_thunks.c'
    constants = [line for line in moira_source.splitlines()
                 if re.match(r'^#define (NEST_SENTINEL|SENTINEL_ADDR)\s', line)]
    assert len(constants) == 2
    c2 = not baseline and 'm68k_chipset_poll_irq(' in moira_source
    thunk_source = thunks.read_text()
    c3 = 'static IPTR ciaa_SetICR(' in thunk_source
    exec_irq = 'void stepChipsetIRQ()' in moira_source
    shared_poll = 'bool pollChipsetIRQ(' in moira_source
    if exec_irq:
        constants.append('#define CHIPSET_EXEC_IRQ 1')
        # Both revisions run the same assertions through their wait entry points.
        if 'm68k_chipset_wait_irq(' in chipset_source:
            ipl = ', 0' if shared_poll else ''
            constants.extend((
                f'#define m68k_cia_next_us(ctx, vbr) m68k_chipset_wait_us(ctx, vbr{ipl})',
                f'#define m68k_cia_irq_start(ctx, vbr) m68k_chipset_wait_irq(ctx, vbr{ipl})',
            ))
    if c2:
        constants.append('#define CHIPSET_CONTROL_REGS 1')
    if paula_only or (c2 and 'static void paula_reclaim(' in chipset_source and
                      'SIGB_M68KEMU' in (bridge / 'm68kemu_intern.h').read_text()):
        constants.append('#define TEST_PAULA_WAITIO 1')
    if c3 or test_cia:
        constants.append('#define TEST_CIA_ICR 1')
    if not c3:
        constants.extend(('#define M68KEMU_CIAA_STUB 0x110',
                          '#define M68KEMU_CIAA_DATA 0x134',
                          '#define M68KEMU_CIAA_CODE 0x138',
                          '#define M68KEMU_CIA_RTE 32'))
    (output / 'constants.inc').write_text('\n'.join(constants) + '\n')
    methods = ('beamAdvance ciaTrace ciaDecode ciaRead ciaWrite ' if baseline else '')
    methods += 'taskRemoved customRead16 customWrite16 read8 read16 write8 write16'
    methods += input_guards(moira_source)
    if c2:
        methods += ' didJumpToVector'
    if exec_irq:
        methods += ' stepChipsetIRQ'
    if shared_poll:
        methods += ' pollChipsetIRQ'
    (output / 'methods.inc').write_text(device_methods(moira, methods))
    (output / 'irq_stub.inc').write_text(sections(moira, 'install_chipset_irq') if exec_irq else '')
    (output / 'engine.inc').write_text(sections(moira, 'M68KEmu_EngineRead M68KEmu_EngineWrite'))
    if shared_poll:
        irq = '    cpu.pollChipsetIRQ((icount & 0x3FF) == 0 || eng_poll, ctx->irq_stack_top);\n'
    else:
        irq = between(moira, '            ctx->pc_ring[ctx->pc_ring_pos++ & 511] = pc;\n',
                      '            if (m68k_read32(ctx, 4) != ctx->m68k_sysbase').split('\n', 1)[1]
    (output / 'irq.inc').write_text(irq)
    thunk_names = ('cia_vector cia_able ' if baseline else 'cia_vector ') + (
        'thunk_exec_AddIntServer thunk_exec_RemIntServer thunk_exec_Cause ciaa_AddICRVector '
        'ciaa_RemICRVector ciaa_AbleICR ciab_AddICRVector ciab_AbleICR'
    )
    thunk_names += ' ciaa_SetICR ciab_SetICR' if c3 else ' cia_SetICR'
    thunk_code = sections(thunks, thunk_names)
    if not c3:
        thunk_code += '#define ciaa_SetICR cia_SetICR\n#define ciab_SetICR cia_SetICR\n'
    # Take the actual Exec table slots. A missing slot stays absent, so the
    # same regression cases exercise a missing thunk on the earlier revision.
    exec_table = between(thunks, 'const struct M68KThunkEntry m68kemu_thunks_exec[]', 'const ULONG m68kemu_thunks_exec_count')
    entries = re.findall(r'^[ \t]*(\{ (?:162|168|174), (\w+) \},)$', exec_table, re.M)
    for _, name in entries:
        if name not in thunk_names.split():
            thunk_code += sections(thunks, name)
    thunk_code += '\nstatic const struct M68KThunkEntry irq_thunks[] = {\n'
    thunk_code += '\n'.join('    ' + entry for entry, _ in entries)
    thunk_code += '\n    { 0, nullptr }\n};\n'
    (output / 'thunks.inc').write_text(thunk_code)
    chipset = '#include "m68kemu_chipset.c"\n'
    if baseline:
        chipset = between(bridge / 'm68kemu_runtime.c', '/* ── Vertical blank clock', '/* the last library calls')
        chipset += between(bridge / 'm68kemu_devices.c', '/* ── The audio registers', '/* exec -450: CloseDevice')
        # In C++ the baseline tag declared inside the context is nested.
        chipset = '#define M68KCiaTimer M68KEmuContext::M68KCiaTimer\n' + chipset + '#undef M68KCiaTimer\n'
        path = output / 'thunks.inc'
        path.write_text('#define M68KCiaTimer M68KEmuContext::M68KCiaTimer\n' +
                        path.read_text() + '#undef M68KCiaTimer\n')
    (output / 'chipset.inc').write_text(chipset)


def run(args, output, dma_enable=False):
    root = args.source_root.resolve()
    prepare(root, output, not dma_enable and args.cia, not dma_enable and args.paula_only)
    if args.prepare_only:
        print(f'Prepared chipset bus fixture in {output}')
        return 0

    executable = output / 'test_chipset_bus'
    command = shlex.split(args.cxx) + [
        '-std=c++20', '-Wall', '-Wextra', '-Werror',
        '-Wno-unused-parameter', '-Wno-unused-function', '-g', '-pthread',
        '-I' + str(output), '-I' + str(HERE.parent / 'stubs'),
        '-I' + str(root / BRIDGE), '-idirafter', str(root / 'compiler/include'),
        str(HERE / 'test_chipset_bus.cpp'), '-o', str(executable),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603
    test = [str(executable)]
    if dma_enable:
        test.append('dma-enable')
    elif args.paula_only:
        test.append('paula')
    return subprocess.run(test, timeout=15).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=HERE.parents[4])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--paula-only', action='store_true',
                        help='run the Paula I/O cases only')
    parser.add_argument('--cia', action='store_true',
                        help='run the new CIA checks against the C2 baseline as well')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.prepare_only and args.build_dir is None:
        parser.error('--prepare-only requires --build-dir')
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    with tempfile.TemporaryDirectory(prefix='m68kemu-chipset-') as scratch:
        return run(args, Path(scratch))


if __name__ == '__main__':
    raise SystemExit(main())
