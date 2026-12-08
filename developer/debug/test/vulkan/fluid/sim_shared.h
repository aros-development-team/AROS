#pragma once

#include <cstdint>

// =============================================================================
// Shared CPU/GPU ABI v3 (Hardware-Roofline 100+ FPS Pure-Vulkan Edition)
// 8,000,000-Particle Coupled Fluid + Air Pressure Simulation
// Must stay 100% layout-identical to shaders/common/sim_shared.glsl
// =============================================================================

namespace sim_abi {

// 3D Eulerian Grid & World Domain (exact cubic voxels: dx = dy = dz = 0.03125)
constexpr uint32_t GRID_X = 192;
constexpr uint32_t GRID_Y = 128;
constexpr uint32_t GRID_Z = 128;
constexpr uint32_t GRID_CELLS = GRID_X * GRID_Y * GRID_Z; // 3,145,728

// Downsampled 3D render volume dimensions (8x smaller, SLC-resident)
constexpr uint32_t VOL_X = 96;
constexpr uint32_t VOL_Y = 64;
constexpr uint32_t VOL_Z = 64;

// 4-Level Geometric Multigrid coarse levels (packed in mg_p_coarse / mg_rhs_coarse)
constexpr uint32_t MG_L1_X = 96,  MG_L1_Y = 64, MG_L1_Z = 64; // 393,216
constexpr uint32_t MG_L2_X = 48,  MG_L2_Y = 32, MG_L2_Z = 32; //  49,152
constexpr uint32_t MG_L3_X = 24,  MG_L3_Y = 16, MG_L3_Z = 16; //   6,144

constexpr uint32_t MG_L1_CELLS = MG_L1_X * MG_L1_Y * MG_L1_Z;
constexpr uint32_t MG_L2_CELLS = MG_L2_X * MG_L2_Y * MG_L2_Z;
constexpr uint32_t MG_L3_CELLS = MG_L3_X * MG_L3_Y * MG_L3_Z;

constexpr uint32_t MG_OFF_L1 = 0;
constexpr uint32_t MG_OFF_L2 = MG_OFF_L1 + MG_L1_CELLS;          // 393,216
constexpr uint32_t MG_OFF_L3 = MG_OFF_L2 + MG_L2_CELLS;          // 442,368
constexpr uint32_t MG_COARSE_CELLS = MG_OFF_L3 + MG_L3_CELLS;    // 448,512

constexpr float DOMAIN_MIN_X = 0.0f;
constexpr float DOMAIN_MIN_Y = 0.0f;
constexpr float DOMAIN_MIN_Z = 0.0f;
constexpr float DOMAIN_MAX_X = 6.0f;
constexpr float DOMAIN_MAX_Y = 4.0f;
constexpr float DOMAIN_MAX_Z = 4.0f;
constexpr float CELL_SIZE = 0.03125f;     // 1.0 / 32.0
constexpr float INV_CELL_SIZE = 32.0f;

constexpr uint32_t DEFAULT_PARTICLES = 8000000;
constexpr uint32_t REFERENCE_PARTICLES = 8000000;
constexpr uint32_t PARTICLES_MIN = 500000;            // 0.5M slider floor
constexpr uint32_t PARTICLES_MAX_HARD_CAP = 500000000; // 500M hard ceiling (4.0 GB/SSBO, 16 GB A+B on 48 GB M5 Pro)
constexpr uint32_t DEFAULT_MG_CYCLES = 2;

// v5/v7 Multigrid schedule & sweep modes
constexpr uint32_t MG_MODE_V1 = 0; // 1 strong V-cycle: S(0,3) R(1) K P(0) S(0,3) (14 dispatches)
constexpr uint32_t MG_MODE_W1 = 1; // 1 L0 visit + 2x coarse L1-L3 W-cycle: S(0,pre) R(1) K K P(0) S(0,post) (24 dispatches)
constexpr uint32_t MG_MODE_V2 = 2; // Legacy 2x full V-cycles (28 dispatches)

constexpr uint32_t MG_SWEEPS_33    = 0; // L0 pre=3, post=3, L1 pre=3
constexpr uint32_t MG_SWEEPS_23    = 1; // L0 pre=2, post=3, L1 pre=3
constexpr uint32_t MG_SWEEPS_22    = 2; // L0 pre=2, post=2, L1 pre=3
constexpr uint32_t MG_SWEEPS_22C   = 3; // L0 pre=2, post=2, L1 pre=2
constexpr uint32_t MG_SWEEPS_22CC  = 4; // L0 2/2, L1 2/2, L2 3/3, L3 4+4 (24 dispatches)
constexpr uint32_t MG_SWEEPS_22CC6 = 5; // L0 2/2, L1 2/2, L2 3/3, L3 6   (22 dispatches)

// v8 Periodic GPU Spatial Binning (2-pass hierarchical scan; S=1 -> 2^3 393,216 bins, S=2 -> 4^3 49,152 bins)
constexpr uint32_t SORT_BLOCK_SIZE    = 1024;
constexpr uint32_t SORT_MAX_BINS      = (GRID_X >> 1) * (GRID_Y >> 1) * (GRID_Z >> 1); // 393,216
constexpr uint32_t SORT_MAX_BLOCKS    = SORT_MAX_BINS / SORT_BLOCK_SIZE;               // 384
constexpr uint32_t DEFAULT_SORT_SHIFT = 2;  // 2 = 4^3 (49,152 bins, default), 1 = 2^3 (393,216 bins)
constexpr uint32_t DEFAULT_SORT_EVERY = 64;

inline uint32_t sort_num_bins(uint32_t shift) {
    return (GRID_X >> shift) * (GRID_Y >> shift) * (GRID_Z >> shift);
}
inline uint32_t sort_num_blocks(uint32_t shift) {
    return sort_num_bins(shift) / SORT_BLOCK_SIZE;
}

// Compute workgroup dimensions
constexpr uint32_t WG_PARTICLE_X = 256;
constexpr uint32_t WG_GRID_X = 8;
constexpr uint32_t WG_GRID_Y = 8;
constexpr uint32_t WG_GRID_Z = 4;
constexpr uint32_t WG_IMAGE_X = 16;
constexpr uint32_t WG_IMAGE_Y = 16;
constexpr uint32_t WG_AIR_RAY_X = 16;
constexpr uint32_t WG_AIR_RAY_Y = 16;

// Scenario IDs
constexpr uint32_t SCENARIO_DAM_CHAMBER   = 0;
constexpr uint32_t SCENARIO_AIR_CANNON    = 1;
constexpr uint32_t SCENARIO_PRESSURE_DROP = 2;

// Visualization Modes
constexpr uint32_t VIZ_COMBINED           = 0;
constexpr uint32_t VIZ_FLUID_ONLY         = 1;
constexpr uint32_t VIZ_AIR_VOLUME         = 2;
constexpr uint32_t VIZ_PRESSURE_PARTICLES = 3;

// v3.2/v11.4 Interactive 3D Tool Modes & Parameter Ranges
constexpr uint32_t TOOL_STIR    = 0; // Spherical velocity-coupling wave paddle
constexpr uint32_t TOOL_AIRJET  = 1; // Aperture Air Blower (pressurized volumetric air inflow + jet)
constexpr uint32_t TOOL_VORTEX  = 2; // Swirling whirlpool + low-pressure core
constexpr uint32_t TOOL_BLAST   = 3; // Radial pressure shockwave (or suction when invert=1)
constexpr uint32_t TOOL_HOSE    = 4; // Aperture Water Hose (water inflow dispenser nozzle)
constexpr uint32_t TOOL_PUMP    = 5; // Aperture Water Pump (water drain vacuum siphon)
constexpr uint32_t TOOL_AIR_VAC = 6; // Aperture Air Vacuum (volumetric barometric air extractor)
constexpr uint32_t TOOL_COUNT   = 7;

// Sentinel value stamped into pos_aux.x/y by g2p_advect when consumed by Pump
constexpr uint32_t PARTICLE_DEAD_SENTINEL = 0xFFFFFFFFu;
constexpr uint32_t PUMP_MIN_PARTICLES     = 50000u; // Safety floor so tank never empties to 0

// v11.3/v11.4 Shared Aperture Hardware Geometry Factors (1:1 across C++, sim SDF, and render SDF)
constexpr float APERTURE_HOSE_BODY_R_FACTOR = 0.42f;
constexpr float APERTURE_PUMP_BODY_R_FACTOR = 0.46f;
constexpr float APERTURE_BODY_LEN_FACTOR    = 0.90f;
constexpr float APERTURE_HOSE_TUBE_R_FACTOR = 0.135f;

inline uint32_t effective_tool_mode(uint32_t mode, uint32_t invert) {
    if (invert != 0u) {
        if (mode == TOOL_HOSE)    return TOOL_PUMP;
        if (mode == TOOL_PUMP)    return TOOL_HOSE;
        if (mode == TOOL_AIRJET)  return TOOL_AIR_VAC;
        if (mode == TOOL_AIR_VAC) return TOOL_AIRJET;
    }
    return mode;
}

inline bool is_aperture_hardware_tool(uint32_t eff_tool) {
    return eff_tool == TOOL_AIRJET || eff_tool == TOOL_HOSE ||
           eff_tool == TOOL_PUMP   || eff_tool == TOOL_AIR_VAC;
}

constexpr float TOOL_STRENGTH_MIN = 0.20f;
constexpr float TOOL_STRENGTH_MAX = 3.00f;
constexpr float TOOL_RADIUS_MIN   = 0.25f;
constexpr float TOOL_RADIUS_MAX   = 1.25f;

// v11.6 Unified 4-Row UI Tool Dropdown (maps cleanly onto internal TOOL_* modes via Medium + Invert toggles)
constexpr uint32_t UI_TOOL_STIR   = 0u;
constexpr uint32_t UI_TOOL_VORTEX = 1u;
constexpr uint32_t UI_TOOL_BLAST  = 2u;
constexpr uint32_t UI_TOOL_HOSE   = 3u;
constexpr uint32_t UI_TOOL_COUNT  = 4u;

inline uint32_t ui_tool_from_internal(uint32_t tool_mode) {
    switch (tool_mode) {
        case TOOL_STIR:   return UI_TOOL_STIR;
        case TOOL_VORTEX: return UI_TOOL_VORTEX;
        case TOOL_BLAST:  return UI_TOOL_BLAST;
        default:          return UI_TOOL_HOSE; // HOSE / PUMP / AIRJET / AIR_VAC
    }
}

inline uint32_t internal_tool_from_ui(uint32_t ui_tool, bool hose_air) {
    switch (ui_tool) {
        case UI_TOOL_STIR:   return TOOL_STIR;
        case UI_TOOL_VORTEX: return TOOL_VORTEX;
        case UI_TOOL_BLAST:  return TOOL_BLAST;
        case UI_TOOL_HOSE:   return hose_air ? TOOL_AIRJET : TOOL_HOSE;
        default:             return TOOL_HOSE;
    }
}

// v3.3/v10/v11.6 Pure-Shader HUD Flags & Hover IDs (shared 1:1 between C++ hit-test and GLSL render)
constexpr uint32_t HUD_FLAG_SHOW           = 1u << 0;
constexpr uint32_t HUD_FLAG_DROPDOWN       = 1u << 1;
constexpr uint32_t HUD_FLAG_INVERT         = 1u << 2;
constexpr uint32_t HUD_FLAG_DRAG_STRENGTH  = 1u << 3;
constexpr uint32_t HUD_FLAG_DRAG_RADIUS    = 1u << 4;
constexpr uint32_t HUD_FLAG_DRAG_PARTICLES = 1u << 5;
constexpr uint32_t HUD_FLAG_HOSE_AIR       = 1u << 6; // 0 = WATER (Pour/Pump), 1 = AIR (Blow/Suck)

constexpr uint32_t HUD_HOVER_NONE      = 0u;
constexpr uint32_t HUD_HOVER_DROPDOWN  = 1u;
constexpr uint32_t HUD_HOVER_ITEM_0    = 2u;
constexpr uint32_t HUD_HOVER_ITEM_1    = 3u;
constexpr uint32_t HUD_HOVER_ITEM_2    = 4u;
constexpr uint32_t HUD_HOVER_ITEM_3    = 5u;
constexpr uint32_t HUD_HOVER_STRENGTH  = 6u;
constexpr uint32_t HUD_HOVER_RADIUS    = 7u;
constexpr uint32_t HUD_HOVER_INVERT    = 8u;
constexpr uint32_t HUD_HOVER_MEDIUM    = 9u;
constexpr uint32_t HUD_HOVER_PARTICLES = 10u;

// v3.3/v10/v11.6 Shared HUD Layout in Logical Pixels (origin = top-left; divide gl_FragCoord by dpi_scale)
constexpr float HUD_PANEL_X       = 18.0f;
constexpr float HUD_PANEL_Y       = 18.0f;
constexpr float HUD_PANEL_W       = 244.0f;
constexpr float HUD_PANEL_H       = 278.0f; // y = 18..296
constexpr float HUD_INNER_X0      = 30.0f;
constexpr float HUD_INNER_X1      = 250.0f; // width = 220
constexpr float HUD_TRACK_X0      = 36.0f;
constexpr float HUD_TRACK_X1      = 244.0f; // slider track width = 208
constexpr float HUD_DROPDOWN_Y0   = 40.0f;
constexpr float HUD_DROPDOWN_Y1   = 68.0f;
constexpr float HUD_MENU_Y0       = 70.0f;
constexpr float HUD_MENU_ROW_H    = 30.0f;  // 4 rows: y = 70..190
constexpr float HUD_STRENGTH_Y0   = 92.0f;
constexpr float HUD_STRENGTH_Y1   = 114.0f; // track center y = 103
constexpr float HUD_RADIUS_Y0     = 138.0f;
constexpr float HUD_RADIUS_Y1     = 160.0f; // track center y = 149
constexpr float HUD_INVERT_Y0     = 172.0f;
constexpr float HUD_INVERT_Y1     = 198.0f;
constexpr float HUD_MEDIUM_Y0     = 206.0f;
constexpr float HUD_MEDIUM_Y1     = 232.0f;
constexpr float HUD_PARTICLES_Y0  = 256.0f;
constexpr float HUD_PARTICLES_Y1  = 278.0f; // track center y = 267

// SimUBO.flags bitmask
constexpr uint32_t SIM_FLAG_STATS        = 1u << 0; // Reset stats & accumulate pass-0 particle stats in g2p_advect
constexpr uint32_t SIM_FLAG_FUSED_RASTER = 1u << 1; // Fuse particle rasterization directly inside g2p_advect
constexpr uint32_t SIM_FLAG_FLIP_Z_ORDER = 1u << 2; // Traverse particles front-to-back for early-Z rejection

// Fixed-point scaling constants for GPU stats reduction (must match GLSL)
constexpr float STATS_SPEED_SCALE    = 10000.0f;
constexpr float STATS_SUM_SCALE      = 1000.0f;
constexpr float STATS_KE_SCALE       = 100.0f;
constexpr float STATS_PRESSURE_SCALE = 1000.0f;

// Scenario 0: dam_chamber geometry (water flush with floor & walls)
constexpr float DAM_BAFFLE_MIN[3] = {3.65f, 1.15f, 0.0f};
constexpr float DAM_BAFFLE_MAX[3] = {3.85f, 4.00f, 4.0f};
constexpr float DAM_WATER_MIN[3]  = {0.036f, 0.036f, 0.036f};
constexpr float DAM_WATER_MAX[3]  = {2.25f,  3.45f,  3.964f};

// Scenario 1: air_cannon geometry
constexpr float CANNON_POOL_MIN[3]   = {0.036f, 0.036f, 0.036f};
constexpr float CANNON_POOL_MAX[3]   = {5.964f, 1.55f,  3.964f};
constexpr float CANNON_NOZZLE_POS[3] = {2.35f,  3.55f,  2.00f};
constexpr float CANNON_NOZZLE_DIR[3] = {0.3192252f, -0.9476789f, 0.0f};
constexpr float CANNON_NOZZLE_RADIUS = 0.38f;

// Scenario 2: pressure_drop geometry
constexpr float DROP_POOL_MIN[3]      = {0.036f, 0.036f, 0.036f};
constexpr float DROP_POOL_MAX[3]      = {5.964f, 2.15f,  3.964f};
constexpr float DROP_CAVITY_CENTER[3] = {3.00f,  0.95f,  2.00f};
constexpr float DROP_CAVITY_RADIUS    = 0.62f;

// Descriptor Set 0 bindings (14 bindings: Simulation buffers, shared with render shaders)
constexpr uint32_t BIND_SIM_UBO          = 0;
constexpr uint32_t BIND_POS_AUX          = 1;  // uvec2[N] (20+19+19 pos + 6 foam, 64 MB - 16B/particle!)
constexpr uint32_t BIND_VEL_AUX          = 2;  // f16vec4[N] (FP16, 64 MB)
constexpr uint32_t BIND_P2G_ACCUM        = 3;  // int[4*GRID_CELLS]
constexpr uint32_t BIND_GRID_FLUID_VEL   = 4;  // f16vec4[GRID_CELLS]
constexpr uint32_t BIND_GRID_AIR_PREV    = 5;  // f16vec4[GRID_CELLS]
constexpr uint32_t BIND_GRID_AIR_CURR    = 6;  // f16vec4[GRID_CELLS]
constexpr uint32_t BIND_GRID_MAC_OLD     = 7;  // f16vec4[GRID_CELLS]
constexpr uint32_t BIND_GRID_MAC_NEW     = 8;  // f16vec4[GRID_CELLS]
constexpr uint32_t BIND_GRID_PRESSURE    = 9;  // float[GRID_CELLS] (FP32)
constexpr uint32_t BIND_GRID_PRESSURE_RHS= 10; // f16vec2[GRID_CELLS]
constexpr uint32_t BIND_SIM_STATS        = 11; // SimStats (128B)
constexpr uint32_t BIND_MG_P_COARSE      = 12; // float[MG_COARSE_CELLS] (FP32)
constexpr uint32_t BIND_MG_RHS_COARSE    = 13; // f16vec2[MG_COARSE_CELLS]

// Set 0, Binding 0: Simulation uniform buffer (std140, 192 bytes)
struct alignas(16) SimUBO {
    uint32_t num_particles;
    uint32_t frame_idx;
    uint32_t scenario_id;
    uint32_t flags; // SIM_FLAG_STATS | SIM_FLAG_FUSED_RASTER | SIM_FLAG_FLIP_Z_ORDER

    float dt;
    float sim_time;
    float air_coupling_strength;
    float gravity;

    float blast_pos_strength[4]; // xyz = world pos, w = blast strength (>0 active)
    float blast_dir_radius[4];   // xyz = unit dir, w = blast radius

    // v3.2 Interactive 3D fluid & air tool
    float    tool_pos_radius[4];   // xyz = 3D world pos inside tank, w = brush radius (default 0.55m)
    float    tool_vel_strength[4]; // xyz = 3D drag vel (Stir) or ray/pour dir, w = strength (>0 active)
    uint32_t tool_params[4];       // x = tool_mode (0..6), y = active (0/1), z = invert (0/1), w = preview (0/1)

    // v10 Dynamic Resolution Scaling (resolution-invariant mass & thickness optics)
    float    mass_scale;           // reference volume weight (1.0 at 8M)
    float    thick_weight_scale;   // float(thick_stride) * mass_scale (4.0 at 8M -> bit-identical)
    uint32_t thick_mask;           // thick_stride - 1 (power of 2 minus 1; 3 at 8M)
    float    particle_spacing;     // inter-particle spacing (m)

    // v11.3/v11.6 Fixed Central Ceiling Anchor + 2-Node Elastic Springy Corrugated Hose (mirrored 1:1 with RenderUBO)
    float    hose_anchor[4];       // xyz = fixed ceiling anchor (3.0, 6.2, 2.0), w = stretch_ratio
    float    hose_ctrl[4];         // xyz = lower elastic spring node (b1), w = hose_sway_amp
    float    hose_ctrl_vel[4];     // xyz = lower spring node velocity (m/s), w = nozzle_body_radius
    float    hose_ctrl2[4];        // xyz = upper elastic spring node (b2), w = 0
};
static_assert(sizeof(SimUBO) == 192, "SimUBO size mismatch");

// Compute push constants for simulation passes (16 bytes)
struct SimPushConstants {
    int32_t pass_param; // mg: level; stats: 0/1; sort_scan_top: num_blocks; resample: N_old; emit: start_idx; compact: N_in
    int32_t iter_idx;   // mg_smooth: num_sweeps; resample: N_new; emit: emit_count
    float   sor_omega;  // mg_smooth: RB-SOR omega; g2p_advect: vel_damp; resample: jitter_radius; emit: jet_speed
    float   param_f;    // g2p_advect: foam_damp
};
static_assert(sizeof(SimPushConstants) == 16, "SimPushConstants size mismatch");

// Set 0, Binding 11: GPU-reduced physics telemetry (std430, 128 bytes)
struct alignas(16) SimStats {
    uint32_t active_particles;
    uint32_t nan_count;
    uint32_t inf_count;
    uint32_t oob_count;

    int32_t  min_speed_fp; // scale STATS_SPEED_SCALE
    int32_t  max_speed_fp; // scale STATS_SPEED_SCALE
    uint32_t speed_sum_lo; // uint64 sum(speed * STATS_SUM_SCALE)
    uint32_t speed_sum_hi;

    uint32_t ke_sum_lo;    // uint64 sum(0.5 * v^2 * STATS_KE_SCALE)
    uint32_t ke_sum_hi;
    uint32_t com_x_lo;     // uint64 sum(pos.x * STATS_SUM_SCALE)
    uint32_t com_x_hi;

    uint32_t com_y_lo;     // uint64 sum(pos.y * STATS_SUM_SCALE)
    uint32_t com_y_hi;
    uint32_t com_z_lo;     // uint64 sum(pos.z * STATS_SUM_SCALE)
    uint32_t com_z_hi;

    uint32_t air_cell_count;
    uint32_t fluid_cell_count;
    int32_t  min_air_pressure_fp; // scale STATS_PRESSURE_SCALE
    int32_t  max_air_pressure_fp; // scale STATS_PRESSURE_SCALE

    uint32_t air_p_pos_lo; // uint64 sum(max(dp, 0) * STATS_PRESSURE_SCALE)
    uint32_t air_p_pos_hi;
    uint32_t air_p_neg_lo; // uint64 sum(max(-dp, 0) * STATS_PRESSURE_SCALE)
    uint32_t air_p_neg_hi;

    uint32_t air_p_abs_lo; // uint64 sum(abs(dp) * STATS_PRESSURE_SCALE)
    uint32_t air_p_abs_hi;
    int32_t  max_air_speed_fp;       // scale STATS_SUM_SCALE
    int32_t  max_air_compression_fp; // scale STATS_PRESSURE_SCALE (peak positive delta_p)

    uint32_t air_ke_lo;    // uint64 sum(0.5 * |u_air|^2 * STATS_KE_SCALE)
    uint32_t air_ke_hi;
    uint32_t pad0;
    uint32_t pad1;
};
static_assert(sizeof(SimStats) == 128, "SimStats size mismatch");

// Set 1, Binding 0: Render uniform buffer (std140, 544 bytes)
struct alignas(16) RenderUBO {
    float view[16];
    float proj[16];
    float inv_view[16];
    float inv_proj[16];

    float cam_pos[4];       // xyz = camera world pos, w = focal_y_px
    float domain_min[4];    // xyz = (0,0,0), w = particle_radius
    float domain_max[4];    // xyz = (6,4,4), w = sim_time
    float viewport_viz[4];  // x = width, y = height, z = viz_mode, w = scenario_id
    float render_params[4]; // x = pressure_scale, y = air_opacity, z = output_is_srgb, w = slice_z_norm
    float blast_info[4];    // xyz = blast_pos, w = blast_strength
    float depth_bounds[4];  // x = z_min, y = z_max, z = inv_z_span, w = tank_center_depth

    // v3.2 Interactive 3D tool cursor state (mirrors SimUBO)
    float    tool_pos_radius[4];   // xyz = 3D world pos inside tank, w = brush radius
    float    tool_vel_strength[4]; // xyz = 3D drag vel or aim ray dir, w = strength
    uint32_t tool_params[4];       // x = tool_mode (0..6), y = active (0/1), z = invert (0/1), w = preview (0/1)

    // v3.3/v10/v11.6 Pure-Shader Interactive HUD state (top-left panel)
    float    hud_values[4];      // x = strength_norm [0..1], y = strength_raw, z = radius_norm [0..1], w = radius_raw
    uint32_t hud_state[4];       // x = hud_flags, y = hover_id (0..10), z = ui_tool (0..3), w = dpi_scale_x100
    float    hud_particles[4];   // x = particle_norm [0..1], y = float(N), z = float(N_max), w = thick_weight_scale
    uint32_t hud_particles_u[4]; // x = N_active, y = N_max, z = thick_mask, w = 0

    // v11.2/v11.6 Fixed Central Ceiling Anchor + 2-Node Elastic Springy Corrugated Hose
    float    hose_anchor[4];     // xyz = fixed ceiling anchor (3.0, 6.2, 2.0), w = stretch_ratio (~0.55..1.9)
    float    hose_ctrl[4];       // xyz = lower elastic spring node (b1), w = hose_sway_amp
    float    hose_ctrl_vel[4];   // xyz = lower spring node velocity (m/s), w = nozzle_body_radius
    float    hose_ctrl2[4];      // xyz = upper elastic spring node (b2), w = 0
};
static_assert(sizeof(RenderUBO) == 544, "RenderUBO size mismatch");

// Helper: power-of-2 thickness stride targeting ~2M thickness atomics/frame (exact 4 at 8M)
inline uint32_t compute_thick_stride(uint32_t num_particles) {
    uint32_t target = (num_particles + 1000000u) / 2000000u;
    if (target < 1u) target = 1u;
    uint32_t p2 = 1u;
    while (p2 < target && p2 < 1024u) p2 <<= 1u;
    return p2;
}

// Push constants for depth_smooth.comp (16 bytes)
struct SmoothPushConstants {
    int32_t dir_x;
    int32_t dir_y;
    int32_t filter_radius;
    int32_t pass_idx; // 0 = H pass reading raster_vis SSBO, 1 = V pass reading tex_smooth_in
};
static_assert(sizeof(SmoothPushConstants) == 16, "SmoothPushConstants size mismatch");

// Helper to decode split uint64 from SimStats
inline double decode_u64(uint32_t lo, uint32_t hi) {
    return static_cast<double>(lo) + static_cast<double>(hi) * 4294967296.0;
}

} // namespace sim_abi
