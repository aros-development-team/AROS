#!/bin/sh
# Makes bindings.rs from wrapper.h, in <outdir>. The build runs it (see
# ../mmakefile.src) with its own bindgen and the target's clang arguments:
#
#   gen-bindings.sh <outdir> <bindgen> [clang arguments...]
set -e
OUT=${1:?usage: $0 <outdir> <bindgen> [clang arguments...]}
BINDGEN=${2:?usage: $0 <outdir> <bindgen> [clang arguments...]}
shift 2
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$OUT"

# The MPEN_ pens come from the MPen type: the header also #defines MPEN_COUNT.
$BINDGEN "$HERE/wrapper.h" -o "$OUT/bindings.rs.raw" --depfile "$OUT/bindings.d.raw" --use-core --no-layout-tests --clang-macro-fallback --no-prepend-enum-name \
    --allowlist-function 'MUI_.*|DoMethodA|DoSuperMethodA|CoerceMethodA|DoSuperNewTagList|CallHookA|SetAttrsA|GetAttr|NewObjectA|DisposeObject|HookEntry|Wait|InitRastPort|SetAPen|SetDrMd|SetFont|SetSoftStyle|Move|RectFill|Text|TextLength' \
    --allowlist-var 'MUI[A-Z]*_.*|MADF_.*|MRI_.*|OM_.*|OPU_.*|TAG_.*|IDCMP_.*|IECODE_.*|IEQUALIFIER_.*|(SELECT|MENU|MIDDLE)(DOWN|UP)|JAM1|JAM2|COMPLEMENT|INVERSVID|FS_NORMAL|FSF_.*' \
    --allowlist-type 'MUIP_.*|MUI_.*|MUIS_.*|TagItem|Hook|IClass|op(Set|Get|Member|AddTail|Update)|MPen|IntuiMessage|InputEvent|RastPort|TextFont|TextAttr|__dummyAreaData__' \
    -- "$@" -DNO_INLINE_STDARG

{
    # NListview_mcc.h #defines again what mui.h has as an enum; keep the enum's.
    sed '/^pub const MUIV_Listview_ScrollerPos_[A-Za-z]*: u32 = /d' "$OUT/bindings.rs.raw"
    echo
    echo "/// Every MUIC_<name> as <name>, for obj!()."
    echo "pub mod class {"
    echo "    use super::*;"
    sed -n 's/^pub const MUIC_\([A-Za-z0-9_]*\): &\[u8; [0-9]*\] = .*/    pub const \1: \&[u8] = MUIC_\1;/p' "$OUT/bindings.rs.raw"
    echo "}"
} > "$OUT/bindings.rs.tmp"
# Every header bindgen read, as prerequisites of bindings.rs for make. The empty
# rules keep make going when one of them is removed.
{
    sed "s|^$OUT/bindings.rs.raw:|$OUT/bindings.rs:|" "$OUT/bindings.d.raw"
    echo
    sed 's/^[^:]*: *//' "$OUT/bindings.d.raw" | tr ' ' '\n' | sed '/./s/$/:/'
} > "$OUT/bindings.d"
rm "$OUT/bindings.rs.raw" "$OUT/bindings.d.raw"
mv "$OUT/bindings.rs.tmp" "$OUT/bindings.rs"
