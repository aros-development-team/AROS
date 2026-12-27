// =============================================================================
// Shared Spatial Binning Helpers for Wave v8 Periodic GPU Counting Sort
// Parameterized by SORT_SHIFT (S=1 -> 2^3 393,216 bins; S=2 -> 4^3 49,152 bins)
// Z-slab major: bx + BX * (by + BY * bz), preserving front-to-back early-Z order.
// =============================================================================

#ifndef SORT_COMMON_GLSL
#define SORT_COMMON_GLSL

#include "../common/sim_shared.glsl"

// Direct bit-exact bin index from packed uvec2 position (20+19+19 bits over 6x4x4 m):
//   BX = 192 >> S (96 for S=1, 48 for S=2, 24 for S=3)
//   BY = 128 >> S (64 for S=1, 32 for S=2, 16 for S=3)
//   BZ = 128 >> S (64 for S=1, 32 for S=2, 16 for S=3)
//   bx = ((q.x) * BX) >> 20                in [0, BX - 1]
//   by = (packedPos.y >> S) & (BY - 1)     in [0, BY - 1]  (exact q.y >> (12 + S))
//   bz = (packedPos.y >> (19 + S)) & (BZ - 1) in [0, BZ - 1] (exact q.z >> (12 + S))
// Always strictly in [0, BX*BY*BZ - 1] with zero float/clamp overhead.
uint particleBin(uvec2 packedPos, uint shift) {
    uint bx_dim = GRID_X >> shift;
    uint by_dim = GRID_Y >> shift;
    uint bz_dim = GRID_Z >> shift;

    uint qx = packedPos.x & POS_MASK.x;
    uint bx = (qx * bx_dim) >> 20u;
    uint by = (packedPos.y >> shift) & (by_dim - 1u);
    uint bz = (packedPos.y >> (19u + shift)) & (bz_dim - 1u);
    return bx + bx_dim * (by + by_dim * bz);
}

#endif // SORT_COMMON_GLSL
