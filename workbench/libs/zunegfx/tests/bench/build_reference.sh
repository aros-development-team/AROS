#!/bin/sh
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
#
# Builds zunegfx as it was at an earlier commit, as zunegfxbefore.library
# beside zunegfx_bench, so the bench can load it next to the current build
# and compare the two sample by sample.
#
#   build_reference.sh <build-dir> <commit>
#
# The old sources go to a scratch directory in the source tree, where mmake
# finds them, and are removed afterwards; nothing tracked is touched. Both
# libraries come out of the same build tree, so they share compiler and flags.
# The build tree keeps the reference library and its generated zunegfxbefore
# headers.

set -eu

if [ $# -ne 2 ]; then
    echo "usage: $0 <build-dir> <commit>" >&2
    exit 2
fi
BUILD=$1
COMMIT=$2
SRC=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
SCRATCH=$SRC/workbench/libs/zunegfxbefore

trap 'rm -rf "$SCRATCH"' EXIT
rm -rf "$SCRATCH"
mkdir -p "$SCRATCH"

# The library only; examples and tests would define their targets twice
git -C "$SRC" archive "$COMMIT" \
    workbench/libs/zunegfx/mmakefile.src workbench/libs/zunegfx/zunegfx.conf \
    workbench/libs/zunegfx/zunegfx_init.c workbench/libs/zunegfx/include \
    workbench/libs/zunegfx/src |
    tar -x -C "$SCRATCH" --strip-components=3
# tar keeps the commit's mtimes, so mmake would trust its cached directory list
find "$SCRATCH" -type d -exec touch {} +

# libraries/zunegfx.h must be the old header too, but the SDK's current one
# comes first in the include path; name the old one directly
grep -rlE '#include ["<]libraries/zunegfx\.h[">]' "$SCRATCH" |
    xargs sed -i.orig -E "s|#include [\"<]libraries/zunegfx\.h[\">]|#include \"$SCRATCH/include/zunegfx.h\"|"

python3 - "$SCRATCH/mmakefile.src" <<'EOF'
import re, sys

path = sys.argv[1]
s = open(path, encoding="latin-1").read()

# Metatargets and the SDK header copy belong to the real zunegfx
s = re.sub(r"^#MM-.*?(?<!\\)\n", "", s, flags=re.M | re.S)
s = re.sub(r"^%copy_includes.*\n", "", s, flags=re.M)

old = "%build_module mmake=workbench-libs-zunegfx \\\n  modname=zunegfx modtype=library \\\n"
assert s.count(old) == 1, "unexpected %build_module in " + path
s = s.replace(old,
              "%build_module mmake=workbench-libs-zunegfxbefore \\\n"
              "  modname=zunegfxbefore modtype=library conffile=zunegfx.conf \\\n"
              "  moduledir=Developer/Debug/Tests/Graphics/zunegfx \\\n")
open(path, "w", encoding="latin-1").write(s)
EOF

make -C "$BUILD" workbench-libs-zunegfxbefore
echo "built zunegfxbefore.library from $(git -C "$SRC" rev-parse --short "$COMMIT")"
