#!/usr/bin/env python3
"""Check growth of the 68k library table using the production loader and lookup."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)
from functools import partial

from run_manual_library_slots import main, prepare as prepare_loader, run
from run_openlibrary_versions import extract_function


def prepare(args, output):
    here = prepare_loader(args, output)
    bridge = args.source_root / 'rom/m68kemu'
    thunks = (bridge / 'm68kemu_thunks.c').read_text(encoding='latin1')
    (output / 'library_lookup.inc').write_text(''.join(
        extract_function(thunks, name)
        for name in ('open_library', 'thunk_exec_OpenLibrary', 'thunk_exec_OldOpenLibrary')))
    memory = (bridge / 'm68kemu_memory.c').read_text()
    (output / 'library_cleanup.inc').write_text(
        extract_function(memory, 'm68k_library_table_done', 'm68kemu_memory.c')
        if 'm68k_library_table_done(' in memory else '')
    return here


if __name__ == '__main__':
    main(partial(run, fixture='test_m68klib_table', prepare_fixture=prepare),
         prefix='m68kemu-library-table-')
