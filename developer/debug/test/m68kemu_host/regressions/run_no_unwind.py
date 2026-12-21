#!/usr/bin/env python3
"""Check that the CPU driver of m68kemu.library never unwinds C++ frames."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)
#
# On AROS the library is a relocatable ELF with no start files, and nothing
# registers its unwind tables: the first throw ends in std::terminate().
# The driver therefore must not throw, and has nothing to catch. Comments
# and literals are masked before the source is searched.

import argparse
from pathlib import Path
import re


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--source', type=Path, help='check an alternate m68kemu_moira.cpp')
    args = parser.parse_args()
    path = args.source or args.source_root / 'rom/m68kemu/m68kemu_moira.cpp'
    text = path.read_text(encoding='utf-8')
    masked = re.sub(
        r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        lambda match: ''.join('\n' if c == '\n' else ' ' for c in match[0]),
        text,
    )
    found = [(masked.count('\n', 0, m.start()) + 1, m.group(0))
             for m in re.finditer(r'\b(?:throw|try|catch)\b', masked)]
    for line, word in found:
        print(f'{path.name}:{line}: {word}')
    print(f'm68kemu CPU driver without unwinding: {len(found)} failed')
    return 1 if found else 0


if __name__ == '__main__':
    raise SystemExit(main())
