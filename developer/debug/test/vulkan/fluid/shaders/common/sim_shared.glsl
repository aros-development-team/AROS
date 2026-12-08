// =============================================================================
// Shared GPU/CPU ABI v3 (Hardware-Roofline 100+ FPS Pure-Vulkan Edition)
// 8,000,000-Particle Coupled Fluid + Air Pressure Simulation
// Must stay 100% layout-identical to include/sim_shared.h
// Include via: #include "sim_shared.glsl"
// =============================================================================

#ifndef SIM_SHARED_GLSL
#define SIM_SHARED_GLSL

#extension GL_EXT_shader_16bit_storage : require
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require

// 3D Eulerian Grid & World Domain (exact cubic voxels: dx = dy = dz = 0.03125)
const uint GRID_X = 192u;
const uint GRID_Y = 128u;
const uint GRID_Z = 128u;
const uint GRID_CELLS = 3145728u; // 192 * 128 * 128

// Downsampled 3D render volume dimensions (8x smaller, SLC-resident)
const uint  VOL_X = 96u;
const uint  VOL_Y = 64u;
const uint  VOL_Z = 64u;
const ivec3 VOL_DIM = ivec3(96, 64, 64);

// 4-Level Geometric Multigrid dimensions & packed coarse offsets
const ivec3 MG_DIM_L0 = ivec3(192, 128, 128);
const ivec3 MG_DIM_L1 = ivec3(96,  64,  64);
const ivec3 MG_DIM_L2 = ivec3(48,  32,  32);
const ivec3 MG_DIM_L3 = ivec3(24,  16,  16);

const uint MG_OFF_L1 = 0u;
const uint MG_OFF_L2 = 393216u;
const uint MG_OFF_L3 = 442368u;
const uint MG_COARSE_CELLS = 448512u;

const ivec3 GRID_DIM = ivec3(192, 128, 128);
const vec3  DOMAIN_MIN = vec3(0.0, 0.0, 0.0);
const vec3  DOMAIN_MAX = vec3(6.0, 4.0, 4.0);
const float CELL_SIZE = 0.03125;
const float INV_CELL_SIZE = 32.0;

// Workgroup sizes
const uint WG_PARTICLE_X = 256u;
const uint WG_GRID_X = 8u;
const uint WG_GRID_Y = 8u;
const uint WG_GRID_Z = 4u;
const uint WG_IMAGE_X = 16u;
const uint WG_IMAGE_Y = 16u;
const uint WG_AIR_RAY_X = 16u;
const uint WG_AIR_RAY_Y = 16u;

// v8 Periodic GPU Spatial Binning (2-pass hierarchical scan; S=1 -> 2^3 393,216 bins, S=2 -> 4^3 49,152 bins)
const uint SORT_BLOCK_SIZE = 1024u;
const uint SORT_MAX_BINS   = 393216u;
const uint SORT_MAX_BLOCKS = 384u;

// Scenario IDs
const uint SCENARIO_DAM_CHAMBER   = 0u;
const uint SCENARIO_AIR_CANNON    = 1u;
const uint SCENARIO_PRESSURE_DROP = 2u;

// Visualization modes
const uint VIZ_COMBINED           = 0u;
const uint VIZ_FLUID_ONLY         = 1u;
const uint VIZ_AIR_VOLUME         = 2u;
const uint VIZ_PRESSURE_PARTICLES = 3u;

// v3.2/v11.4 Interactive 3D Tool Modes & Parameter Ranges
const uint TOOL_STIR    = 0u; // Spherical velocity-coupling wave paddle
const uint TOOL_AIRJET  = 1u; // Aperture Air Blower (pressurized volumetric air inflow + jet)
const uint TOOL_VORTEX  = 2u; // Swirling whirlpool + low-pressure core
const uint TOOL_BLAST   = 3u; // Radial pressure shockwave (or suction when invert=1)
const uint TOOL_HOSE    = 4u; // Aperture Water Hose (water inflow dispenser nozzle)
const uint TOOL_PUMP    = 5u; // Aperture Water Pump (water drain vacuum siphon)
const uint TOOL_AIR_VAC = 6u; // Aperture Air Vacuum (volumetric barometric air extractor)
const uint TOOL_COUNT   = 7u;

// Sentinel value stamped into pos_aux.x/y by g2p_advect when consumed by Pump
const uint PARTICLE_DEAD_SENTINEL = 0xFFFFFFFFu;
const uint PUMP_MIN_PARTICLES     = 50000u;

// v11.3/v11.4 Shared Aperture Hardware Geometry Factors & Cubic Bezier (1:1 sim SDF <-> render SDF!)
const float APERTURE_HOSE_BODY_R_FACTOR = 0.42;
const float APERTURE_PUMP_BODY_R_FACTOR = 0.46;
const float APERTURE_BODY_LEN_FACTOR    = 0.90;
const float APERTURE_HOSE_TUBE_R_FACTOR = 0.135;

uint effectiveToolMode(uint mode, uint invert) {
    if (invert != 0u) {
        if (mode == TOOL_HOSE)    return TOOL_PUMP;
        if (mode == TOOL_PUMP)    return TOOL_HOSE;
        if (mode == TOOL_AIRJET)  return TOOL_AIR_VAC;
        if (mode == TOOL_AIR_VAC) return TOOL_AIRJET;
    }
    return mode;
}

bool isApertureHardwareTool(uint eff_tool) {
    return eff_tool == TOOL_AIRJET || eff_tool == TOOL_HOSE ||
           eff_tool == TOOL_PUMP   || eff_tool == TOOL_AIR_VAC;
}

vec3 apertureUpAxis(uint eff_tool, vec3 tool_vel) {
    if (eff_tool == TOOL_HOSE || eff_tool == TOOL_AIRJET) {
        float vl = length(tool_vel);
        vec3 pour = (vl > 1.0e-4) ? (tool_vel / vl) : vec3(0.0, -1.0, 0.0);
        if (pour.y > -0.25) pour = normalize(vec3(pour.x, -0.25, pour.z));
        return -pour;
    }
    vec3 tilt = vec3(clamp(-tool_vel.x * 0.16, -0.28, 0.28), 1.0, clamp(-tool_vel.z * 0.16, -0.28, 0.28));
    return normalize(tilt);
}

void apertureHoseBezierControls(vec3 neck, vec3 ax_u, vec3 ctrl1, vec3 ctrl2, vec3 anchor,
                                out vec3 b0, out vec3 b1, out vec3 b2, out vec3 b3) {
    b0 = neck;
    b1 = ctrl1;
    b2 = ctrl2;
    b3 = anchor;
}

vec3 evalApertureHosePoint(float t, vec3 b0, vec3 b1, vec3 b2, vec3 b3) {
    float u = 1.0 - t;
    return (u * u * u) * b0 + (3.0 * u * u * t) * b1 + (3.0 * u * t * t) * b2 + (t * t * t) * b3;
}

const float TOOL_STRENGTH_MIN = 0.20;
const float TOOL_STRENGTH_MAX = 3.00;
const float TOOL_RADIUS_MIN   = 0.25;
const float TOOL_RADIUS_MAX   = 1.25;

// v11.6 Unified 4-Row UI Tool Dropdown
const uint UI_TOOL_STIR   = 0u;
const uint UI_TOOL_VORTEX = 1u;
const uint UI_TOOL_BLAST  = 2u;
const uint UI_TOOL_HOSE   = 3u;
const uint UI_TOOL_COUNT  = 4u;

// v3.3/v10/v11.6 Pure-Shader HUD Flags & Hover IDs (shared 1:1 between C++ hit-test and GLSL render)
const uint HUD_FLAG_SHOW           = 1u << 0u;
const uint HUD_FLAG_DROPDOWN       = 1u << 1u;
const uint HUD_FLAG_INVERT         = 1u << 2u;
const uint HUD_FLAG_DRAG_STRENGTH  = 1u << 3u;
const uint HUD_FLAG_DRAG_RADIUS    = 1u << 4u;
const uint HUD_FLAG_DRAG_PARTICLES = 1u << 5u;
const uint HUD_FLAG_HOSE_AIR       = 1u << 6u; // 0 = WATER (Pour/Pump), 1 = AIR (Blow/Suck)

const uint HUD_HOVER_NONE      = 0u;
const uint HUD_HOVER_DROPDOWN  = 1u;
const uint HUD_HOVER_ITEM_0    = 2u;
const uint HUD_HOVER_ITEM_1    = 3u;
const uint HUD_HOVER_ITEM_2    = 4u;
const uint HUD_HOVER_ITEM_3    = 5u;
const uint HUD_HOVER_STRENGTH  = 6u;
const uint HUD_HOVER_RADIUS    = 7u;
const uint HUD_HOVER_INVERT    = 8u;
const uint HUD_HOVER_MEDIUM    = 9u;
const uint HUD_HOVER_PARTICLES = 10u;

// v3.3/v10/v11.6 Shared HUD Layout in Logical Pixels (origin = top-left; divide gl_FragCoord by dpi_scale)
const float HUD_PANEL_X      = 18.0;
const float HUD_PANEL_Y      = 18.0;
const float HUD_PANEL_W      = 244.0;
const float HUD_PANEL_H      = 278.0; // y = 18..296
const float HUD_INNER_X0     = 30.0;
const float HUD_INNER_X1     = 250.0; // width = 220
const float HUD_TRACK_X0     = 36.0;
const float HUD_TRACK_X1     = 244.0; // slider track width = 208
const float HUD_DROPDOWN_Y0  = 40.0;
const float HUD_DROPDOWN_Y1  = 68.0;
const float HUD_MENU_Y0      = 70.0;
const float HUD_MENU_ROW_H   = 30.0;  // 4 rows: y = 70..190
const float HUD_STRENGTH_Y0  = 92.0;
const float HUD_STRENGTH_Y1  = 114.0; // track center y = 103
const float HUD_RADIUS_Y0    = 138.0;
const float HUD_RADIUS_Y1    = 160.0; // track center y = 149
const float HUD_INVERT_Y0    = 172.0;
const float HUD_INVERT_Y1    = 198.0;
const float HUD_MEDIUM_Y0    = 206.0;
const float HUD_MEDIUM_Y1    = 232.0;
const float HUD_PARTICLES_Y0 = 256.0;
const float HUD_PARTICLES_Y1 = 278.0; // track center y = 267

// SimUBO.flags bitmask
const uint SIM_FLAG_STATS        = 1u << 0u; // Reset stats & run fused pass-0 particle stats in g2p_advect
const uint SIM_FLAG_FUSED_RASTER = 1u << 1u; // Fuse particle rasterization inside g2p_advect
const uint SIM_FLAG_FLIP_Z_ORDER = 1u << 2u; // Traverse particles front-to-back for early-Z rejection

// Cell types stored in grid_mac_old.w
const float CELL_AIR   = 0.0;
const float CELL_FLUID = 1.0;
const float CELL_SOLID = 2.0;

// Stats fixed-point scales (match include/sim_shared.h)
const float STATS_SPEED_SCALE    = 10000.0;
const float STATS_SUM_SCALE      = 1000.0;
const float STATS_KE_SCALE       = 100.0;
const float STATS_PRESSURE_SCALE = 1000.0;

// Scenario 0: dam_chamber geometry (water flush with floor & walls)
const vec3 DAM_BAFFLE_MIN = vec3(3.65,  1.15,  0.0);
const vec3 DAM_BAFFLE_MAX = vec3(3.85,  4.00,  4.0);
const vec3 DAM_WATER_MIN  = vec3(0.036, 0.036, 0.036);
const vec3 DAM_WATER_MAX  = vec3(2.25,  3.45,  3.964);

// Scenario 1: air_cannon geometry
const vec3  CANNON_POOL_MIN      = vec3(0.036, 0.036, 0.036);
const vec3  CANNON_POOL_MAX      = vec3(5.964, 1.55,  3.964);
const vec3  CANNON_NOZZLE_POS    = vec3(2.35,  3.55,  2.00);
const vec3  CANNON_NOZZLE_DIR    = vec3(0.3192252, -0.9476789, 0.0);
const float CANNON_NOZZLE_RADIUS = 0.38;

// Scenario 2: pressure_drop geometry
const vec3  DROP_POOL_MIN      = vec3(0.036, 0.036, 0.036);
const vec3  DROP_POOL_MAX      = vec3(5.964, 2.15,  3.964);
const vec3  DROP_CAVITY_CENTER = vec3(3.00,  0.95,  2.00);
const float DROP_CAVITY_RADIUS = 0.62;

// Grid indexing helpers
uint gridIdx(ivec3 c) {
    return uint(c.x) + GRID_X * (uint(c.y) + GRID_Y * uint(c.z));
}

ivec3 mgDim(int level) {
    if (level == 0) return MG_DIM_L0;
    if (level == 1) return MG_DIM_L1;
    if (level == 2) return MG_DIM_L2;
    return MG_DIM_L3;
}

uint mgOffset(int level) {
    if (level == 1) return MG_OFF_L1;
    if (level == 2) return MG_OFF_L2;
    return MG_OFF_L3;
}

uint mgIdx(int level, ivec3 c) {
    ivec3 d = mgDim(level);
    return mgOffset(level) + uint(c.x) + uint(d.x) * (uint(c.y) + uint(d.y) * uint(c.z));
}

bool inGrid(ivec3 c) {
    return all(greaterThanEqual(c, ivec3(0))) && all(lessThan(c, GRID_DIM));
}

vec3 cellCenter(ivec3 c) {
    return DOMAIN_MIN + (vec3(c) + 0.5) * CELL_SIZE;
}

bool isScenarioSolid(vec3 p, uint scenario_id) {
    if (scenario_id == SCENARIO_DAM_CHAMBER) {
        return all(greaterThanEqual(p, DAM_BAFFLE_MIN)) &&
               all(lessThanEqual(p, DAM_BAFFLE_MAX));
    }
    return false;
}

bool isBoundaryCell(ivec3 c) {
    return c.x <= 0 || c.x >= int(GRID_X) - 1 ||
           c.y <= 0 || c.y >= int(GRID_Y) - 1 ||
           c.z <= 0 || c.z >= int(GRID_Z) - 1;
}

// =============================================================================
// v5 16-Byte Particle Position + Foam Packing (uvec2: 20+19+19 XYZ + 6-bit foam)
// Precision over 6x4x4 m: 5.72 / 7.63 / 7.63 um; temporal stochastic foam round
// =============================================================================
const uvec3 POS_MASK    = uvec3(0xFFFFFu, 0x7FFFFu, 0x7FFFFu);
const vec3  POS_MAXF    = vec3(1048575.0, 524287.0, 524287.0);
const vec3  POS_INV_EXT = 1.0 / (DOMAIN_MAX - DOMAIN_MIN);
const vec3  POS_STEP    = (DOMAIN_MAX - DOMAIN_MIN) / POS_MAXF;

uint mix32(uint x) {
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    return x ^ (x >> 16u);
}

uvec2 packPosFoam(vec3 p, float foam, uint pid, uint step_idx) {
    vec3 t = clamp((p - DOMAIN_MIN) * POS_INV_EXT, 0.0, 1.0);
    uvec3 q = uvec3(roundEven(t * POS_MAXF));
    float fs = clamp(foam, 0.0, 1.0) * 63.0;
    float rnd = float(mix32(pid ^ mix32(step_idx)) >> 8u) * (1.0 / 16777216.0);
    uint fq = min(63u, uint(floor(fs)) + uint(rnd < fract(fs)));
    return uvec2(q.x | ((q.y & 0xFFFu) << 20u),
                 (q.y >> 12u) | (q.z << 7u) | ((fq & 63u) << 26u));
}

// Packs position + foam and returns exact committed decoded pos/foam without shift/mask round-trip
uvec2 packPosFoamQ(vec3 p, float foam, uint pid, uint step_idx, out vec3 out_pos, out float out_foam) {
    vec3 t = clamp((p - DOMAIN_MIN) * POS_INV_EXT, 0.0, 1.0);
    uvec3 q = uvec3(roundEven(t * POS_MAXF));
    float fs = clamp(foam, 0.0, 1.0) * 63.0;
    float rnd = float(mix32(pid ^ mix32(step_idx)) >> 8u) * (1.0 / 16777216.0);
    uint fq = min(63u, uint(floor(fs)) + uint(rnd < fract(fs)));
    out_pos = DOMAIN_MIN + vec3(q) * POS_STEP;
    out_foam = float(fq) * (1.0 / 63.0);
    return uvec2(q.x | ((q.y & 0xFFFu) << 20u),
                 (q.y >> 12u) | (q.z << 7u) | ((fq & 63u) << 26u));
}

vec3 unpackPos(uvec2 a) {
    uvec3 q = uvec3(a.x & POS_MASK.x,
                    (a.x >> 20u) | ((a.y & 127u) << 12u),
                    (a.y >> 7u) & POS_MASK.z);
    return DOMAIN_MIN + vec3(q) * POS_STEP;
}

float unpackFoam(uvec2 a) {
    return float(a.y >> 26u) * (1.0 / 63.0);
}

// =============================================================================
// 32-bit Compute Rasterizer Visibility Packing (100% shared across sim & render)
// Layout: [31:16] depth_u16 (0..65534, 65535=empty)
//         [15:10] speed_u6  (0..63  -> [0, 12] m/s)
//         [9:5]   foam_u5   (0..31  -> [0, 1])
//         [4:0]   press_u5  (0..31  -> [-8, +23] kPa)
// =============================================================================
const uint  RASTER_EMPTY_U32   = 0xFFFFFFFFu;
const float RASTER_SPEED_MAX   = 12.0;
const float RASTER_PRESS_MIN   = -8.0;
const float RASTER_PRESS_SPAN  = 31.0;
const float RASTER_THICK_SCALE = 1024.0;

uint packRasterAttr16(float speed, float foam, float local_p) {
    uint s6 = uint(round(clamp(speed * (1.0 / RASTER_SPEED_MAX), 0.0, 1.0) * 63.0));
    uint f5 = uint(round(clamp(foam, 0.0, 1.0) * 31.0));
    uint p5 = uint(round(clamp((local_p - RASTER_PRESS_MIN) * (1.0 / RASTER_PRESS_SPAN), 0.0, 1.0) * 31.0));
    return (s6 << 10u) | (f5 << 5u) | p5;
}

uint packRasterVis(float linear_depth, float speed, float foam, float local_p, vec4 depth_bounds) {
    float dn = clamp((linear_depth - depth_bounds.x) * depth_bounds.z, 0.0, 1.0);
    uint d16 = uint(round(dn * 65534.0));
    return (d16 << 16u) | packRasterAttr16(speed, foam, local_p);
}

vec4 unpackRasterVis(uint packed, vec4 depth_bounds) {
    if (packed == RASTER_EMPTY_U32) {
        return vec4(1.0e4, 0.0, 0.0, 0.0);
    }
    uint d16 = packed >> 16u;
    uint s6  = (packed >> 10u) & 63u;
    uint f5  = (packed >> 5u) & 31u;
    uint p5  = packed & 31u;
    float linear_depth = depth_bounds.x + (float(d16) / 65534.0) * (depth_bounds.y - depth_bounds.x);
    float rel_depth    = linear_depth - depth_bounds.w;
    float speed        = (float(s6) / 63.0) * RASTER_SPEED_MAX;
    float foam         = float(f5) / 31.0;
    float local_p      = RASTER_PRESS_MIN + (float(p5) / 31.0) * RASTER_PRESS_SPAN;
    return vec4(rel_depth, speed, foam, local_p);
}

// =============================================================================
// Descriptor Set 0: Simulation Buffers (std140/std430, FP16 vel + FP16 grid)
// Define USE_SIM_SET0 before including this file to declare Set 0 bindings.
// =============================================================================

struct SimStatsData {
    uint active_particles;
    uint nan_count;
    uint inf_count;
    uint oob_count;

    int  min_speed_fp;
    int  max_speed_fp;
    uint speed_sum_lo;
    uint speed_sum_hi;

    uint ke_sum_lo;
    uint ke_sum_hi;
    uint com_x_lo;
    uint com_x_hi;

    uint com_y_lo;
    uint com_y_hi;
    uint com_z_lo;
    uint com_z_hi;

    uint air_cell_count;
    uint fluid_cell_count;
    int  min_air_pressure_fp;
    int  max_air_pressure_fp;

    uint air_p_pos_lo;
    uint air_p_pos_hi;
    uint air_p_neg_lo;
    uint air_p_neg_hi;

    uint air_p_abs_lo;
    uint air_p_abs_hi;
    int  max_air_speed_fp;
    int  max_air_compression_fp;

    uint air_ke_lo;
    uint air_ke_hi;
    uint pad0;
    uint pad1;
};

#ifdef USE_SIM_SET0
layout(std140, set = 0, binding = 0) uniform SimUBO {
    uint  num_particles;
    uint  frame_idx;
    uint  scenario_id;
    uint  flags; // SIM_FLAG_STATS | SIM_FLAG_FUSED_RASTER | SIM_FLAG_FLIP_Z_ORDER

    float dt;
    float sim_time;
    float air_coupling_strength;
    float gravity;

    vec4  blast_pos_strength; // xyz = world pos, w = blast strength (>0 active)
    vec4  blast_dir_radius;   // xyz = unit dir, w = blast radius

    // v3.2 Interactive 3D fluid & air tool
    vec4  tool_pos_radius;    // xyz = 3D world pos inside tank, w = brush radius (default 0.55m)
    vec4  tool_vel_strength;  // xyz = 3D drag vel (Stir) or ray dir (AirJet), w = strength (>0 active)
    uvec4 tool_params;        // x = tool_mode (0..3), y = active (0/1), z = invert (0/1), w = preview (0/1)

    // v10 Dynamic Resolution Scaling (resolution-invariant mass & thickness optics)
    float mass_scale;         // reference volume weight (1.0 at 8M)
    float thick_weight_scale; // float(thick_stride) * mass_scale (4.0 at 8M -> bit-identical)
    uint  thick_mask;         // thick_stride - 1 (power of 2 minus 1; 3u at 8M)
    float particle_spacing;   // inter-particle spacing (m)

    // v11.3/v11.6 Fixed Central Ceiling Anchor + 2-Node Elastic Springy Corrugated Hose (mirrored 1:1 with RenderUBO)
    vec4  hose_anchor;        // xyz = fixed ceiling anchor (3.0, 6.2, 2.0), w = stretch_ratio
    vec4  hose_ctrl;          // xyz = lower elastic spring node (b1), w = hose_sway_amp
    vec4  hose_ctrl_vel;      // xyz = lower spring node velocity (m/s), w = nozzle_body_radius
    vec4  hose_ctrl2;         // xyz = upper elastic spring node (b2), w = 0
} sim;

// Particle SoA buffers (v5: 16 bytes/particle total = 128 MB for 8M particles!):
// pos_aux (uvec2,   64 MB): packed 20+19+19 world pos + 6-bit foam via packPosFoam/unpackPos/unpackFoam
// vel_aux (f16vec4, 64 MB): xyz = velocity, w = local pressure (delta_p kPa)
layout(std430, set = 0, binding = 1)  buffer PosAuxBuf          { uvec2   pos_aux[]; };
layout(std430, set = 0, binding = 2)  buffer VelAuxBuf          { f16vec4 vel_aux[]; };
// P2G fixed-point accumulator: 4 ints per cell [mass, px, py, pz]
layout(std430, set = 0, binding = 3)  buffer P2GAccumBuf        { int     p2g_accum[]; };
// Fluid grid velocity/dv + volume fraction (FP16): (vel_or_dv.xyz, phi)
layout(std430, set = 0, binding = 4)  buffer GridFluidVelBuf    { f16vec4 grid_fluid_vel[]; };
// Air grid ping-pong (FP16): (air_vx, air_vy, air_vz, delta_p)
layout(std430, set = 0, binding = 5)  buffer GridAirPrevBuf     { f16vec4 grid_air_prev[]; };
layout(std430, set = 0, binding = 6)  buffer GridAirCurrBuf     { f16vec4 grid_air_curr[]; };
// MAC / coupled velocity & classification (FP16)
layout(std430, set = 0, binding = 7)  buffer GridMacOldBuf      { f16vec4 grid_mac_old[]; };
layout(std430, set = 0, binding = 8)  buffer GridMacNewBuf      { f16vec4 grid_mac_new[]; };
// Pressure field L0 (FP32)
layout(std430, set = 0, binding = 9)  buffer GridPressureBuf    { float   grid_pressure[]; };
// Pressure RHS & inv_rho L0 (FP16): (rhs, inv_rho)
layout(std430, set = 0, binding = 10) buffer GridPressureRhsBuf { f16vec2 grid_pressure_rhs[]; };
// GPU-reduced telemetry buffer
layout(std430, set = 0, binding = 11) buffer SimStatsBuf        { SimStatsData stats; };
// 4-Level Geometric Multigrid coarse levels L1/L2/L3
layout(std430, set = 0, binding = 12) buffer MgPCoarseBuf       { float   mg_p_coarse[]; };
layout(std430, set = 0, binding = 13) buffer MgRhsCoarseBuf     { f16vec2 mg_rhs_coarse[]; };
#endif

// v8 Periodic GPU Spatial Binning Set 1 bindings (2-pass hierarchical scan, no sort_cursors)
#ifdef USE_SORT_SET1
layout(std430, set = 1, binding = 0) buffer SortCountsBuf           { uint  sort_counts[];     };
layout(std430, set = 1, binding = 1) buffer SortBlockBaseBuf        { uint  sort_block_base[]; };
layout(std430, set = 1, binding = 3) readonly  buffer SortVelInBuf  { uvec2 sort_vel_in[];     };
layout(std430, set = 1, binding = 4) writeonly buffer SortPosOutBuf { uvec2 sort_pos_out[];    };
layout(std430, set = 1, binding = 5) writeonly buffer SortVelOutBuf { uvec2 sort_vel_out[];    };
#endif

#ifdef USE_SIM_PUSH
layout(push_constant) uniform SimPush {
    int   pass_param; // mg: level; stats: 0/1; sort_scan_top: num_blocks; resample: N_old; emit: start_idx; compact: N_in
    int   iter_idx;   // mg_smooth: num_sweeps in LDS; resample: N_new; emit: emit_count
    float sor_omega;  // mg_smooth: RB-SOR omega; g2p_advect: vel_damp; resample: jitter_radius; emit: jet_speed
    float param_f;    // g2p_advect: foam_damp
} pc;
#endif

// =============================================================================
// Descriptor Set 1: Render UBO & Shared Compute Rasterizer Set 1
// =============================================================================

#if defined(USE_RENDER_UBO) || defined(USE_RASTER_SET1)
layout(std140, set = 1, binding = 0) uniform RenderUBO {
    mat4 view;
    mat4 proj;
    mat4 inv_view;
    mat4 inv_proj;

    vec4 cam_pos;       // xyz = camera world pos, w = focal_y_px
    vec4 domain_min;    // xyz = (0,0,0), w = particle_radius
    vec4 domain_max;    // xyz = (6,4,4), w = sim_time
    vec4 viewport_viz;  // x = width, y = height, z = viz_mode, w = scenario_id
    vec4 render_params; // x = pressure_scale, y = air_opacity, z = output_is_srgb, w = slice_z_norm
    vec4 blast_info;    // xyz = blast_pos, w = blast_strength
    vec4 depth_bounds;  // x = z_min, y = z_max, z = inv_z_span, w = tank_center_depth

    // v3.2 Interactive 3D tool cursor state (mirrors SimUBO)
    vec4  tool_pos_radius;   // xyz = 3D world pos inside tank, w = brush radius
    vec4  tool_vel_strength; // xyz = 3D drag vel or aim ray dir, w = strength
    uvec4 tool_params;       // x = tool_mode (0..3), y = active (0/1), z = invert (0/1), w = preview (0/1)

    // v3.3/v10/v11.6 Pure-Shader Interactive HUD state (top-left panel)
    vec4  hud_values;      // x = strength_norm [0..1], y = strength_raw, z = radius_norm [0..1], w = radius_raw
    uvec4 hud_state;       // x = hud_flags, y = hover_id (0..10), z = ui_tool (0..3), w = dpi_scale_x100
    vec4  hud_particles;   // x = particle_norm [0..1], y = float(N), z = float(N_max), w = thick_weight_scale
    uvec4 hud_particles_u; // x = N_active, y = N_max, z = thick_mask, w = 0

    // v11.2/v11.6 Fixed Central Ceiling Anchor + 2-Node Elastic Springy Corrugated Hose
    vec4  hose_anchor;     // xyz = fixed ceiling anchor (3.0, 6.2, 2.0), w = stretch_ratio (~0.55..1.9)
    vec4  hose_ctrl;       // xyz = lower elastic spring node (b1), w = hose_sway_amp
    vec4  hose_ctrl_vel;   // xyz = lower spring node velocity (m/s), w = nozzle_body_radius
    vec4  hose_ctrl2;      // xyz = upper elastic spring node (b2), w = 0
} ren;
#endif

// Shared Set 1 bindings for both fused g2p_advect.comp and standalone particle_raster.comp
#ifdef USE_RASTER_SET1
layout(std430, set = 1, binding = 1) buffer RasterVisBuf   { uint raster_vis[]; };
layout(std430, set = 1, binding = 2) buffer RasterThickBuf { uint raster_thick[]; };
#endif

#endif // SIM_SHARED_GLSL
