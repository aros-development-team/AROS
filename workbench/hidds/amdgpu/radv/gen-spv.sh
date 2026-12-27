#!/bin/sh
# Compile the GLSL compute shaders RADV and the Vulkan runtime carry as
# SPIR-V headers, following src/amd/vulkan/bvh/meson.build,
# src/vulkan/runtime/bvh/meson.build, src/vulkan/runtime/radix_sort/
# shaders/meson.build and src/vulkan/runtime/meson.build (astc_spv.h).
#
# usage: gen-spv.sh <mesa src dir> <output dir> <glslang>
#
# The output dir gets bvh/<name>.spv.h (RADV's and the runtime's BVH
# shaders, disjoint names), radix_sort/shaders/<name>.spv.h and
# astc_spv.h, so one -I covers every include of them.
set -e
SRC=$1; OUT=$2; GLSLANG=$3
[ -n "$GLSLANG" ] || GLSLANG=glslangValidator

# meson's _glslang_preamble_version: -P needs glslang 12.2 or later
ver=$("$GLSLANG" --version 2>/dev/null | sed -n 's/^Glslang Version: [0-9]*:\([0-9][0-9]*\.[0-9][0-9]*\).*/\1/p')
if [ -z "$ver" ]; then
    echo "radv.amdd: $GLSLANG not found - glslang 12.2 or later is needed on the build machine" >&2
    exit 1
fi
major=${ver%%.*}; minor=${ver#*.}
if [ "$major" -lt 12 ] || { [ "$major" -eq 12 ] && [ "$minor" -lt 2 ]; }; then
    echo "radv.amdd: glslang $ver is too old - 12.2 or later is needed" >&2
    exit 1
fi

RADV_BVH=$SRC/amd/vulkan/bvh
VK_BVH=$SRC/vulkan/runtime/bvh
SPIRV=$SRC/compiler/spirv

mkdir -p "$OUT/bvh"

bvh() {
    # bvh <source .comp> <output name> <include dirs...>; the preamble is
    # vk_glsl_shader_extensions of src/vulkan/runtime/bvh/meson.build
    src=$1; name=$2; shift 2
    "$GLSLANG" -V "$@" -I"$SPIRV" --target-env spirv1.5 -x \
        -o "$OUT/bvh/$name.spv.h" "$src" --quiet \
        "-P#extension GL_GOOGLE_include_directive : require" \
        "-P#extension GL_EXT_control_flow_attributes : require" \
        "-P#extension GL_EXT_shader_explicit_arithmetic_types_int8 : require" \
        "-P#extension GL_EXT_shader_explicit_arithmetic_types_int16 : require" \
        "-P#extension GL_EXT_shader_explicit_arithmetic_types_int32 : require" \
        "-P#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require" \
        "-P#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require" \
        "-P#extension GL_EXT_scalar_block_layout : require" \
        "-P#extension GL_EXT_buffer_reference : require" \
        "-P#extension GL_EXT_buffer_reference2 : require" \
        "-P#extension GL_KHR_memory_scope_semantics : require" \
        "-P#extension GL_KHR_shader_subgroup_arithmetic : require" \
        "-P#extension GL_KHR_shader_subgroup_basic : require" \
        "-P#extension GL_KHR_shader_subgroup_shuffle : require" \
        "-P#extension GL_KHR_shader_subgroup_ballot : require" \
        "-P#extension GL_KHR_shader_subgroup_clustered : require" \
        "-P#extension GL_KHR_shader_subgroup_vote : require" \
        "-P#extension GL_EXT_shader_atomic_int64 : require" \
        "-P#extension GL_EXT_spirv_intrinsics : require" \
        "-P#extension GL_EXT_shared_memory_block : require"
}

# the runtime's BVH shaders
for s in id_prefix_sum lbvh_generate_ir lbvh_main leaf pair_triangles ploc_internal hploc_internal; do
    bvh "$VK_BVH/$s.comp" "$s" -I"$VK_BVH"
done
bvh "$VK_BVH/morton_sort.comp" morton_sort_64 -I"$VK_BVH" -DMORTON_SORT_KEY64=1
bvh "$VK_BVH/morton_sort.comp" morton_sort_32 -I"$VK_BVH"

# RADV's BVH shaders (leaf.comp becomes radv_leaf)
for s in copy_addrs copy encode_gfx12 encode_triangles_gfx12 encode header update update_gfx12; do
    bvh "$RADV_BVH/$s.comp" "$s" -I"$RADV_BVH" -I"$VK_BVH"
done
bvh "$RADV_BVH/leaf.comp" radv_leaf -I"$RADV_BVH" -I"$VK_BVH"

# the ASTC decoder of src/compiler/glsl
"$GLSLANG" -V -S comp -x -o "$OUT/astc_spv.h" "$SRC/compiler/glsl/astc_decoder.glsl" --quiet
