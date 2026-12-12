// =============================================================================
// Shared Physics Constants & Utilities for v2 Ultra-Efficiency Sim Shaders
// =============================================================================

#ifndef SIM_PHYSICS_GLSL
#define SIM_PHYSICS_GLSL

#include "../common/sim_shared.glsl"

// Fixed-point P2G accumulation scales (overflow-safe for 8M particles in 32-bit int)
const float P2G_MASS_SCALE     = 4096.0;
const float P2G_MOM_SCALE      = 1024.0;
const float MAX_PARTICLE_SPEED = 32.0;
const float MAX_AIR_SPEED      = 36.0;

// Two-phase physical parameters (density in Mg/m^3 -> pressure in kPa)
const float RHO_WATER    = 1.0;                      // 1000 kg/m^3
const float RHO_AIR      = 0.020;                    // 20 kg/m^3 effective air (50:1 ratio)
const float INV_RHO_AIR  = 50.0;                     // 1.0 / RHO_AIR
const float C_AIR        = 22.0;                     // 22 m/s acoustic wave speed
const float K_AIR        = RHO_AIR * C_AIR * C_AIR;  // 9.68 kPa bulk modulus
const float MAX_PRESSURE = 55.0;                     // kPa clamp

// Safe vector magnitude clamp (prevents diagonal 77.9 m/s overshoot from per-axis clamp)
vec3 clampSpeed(vec3 v, float max_spd) {
    float s2 = dot(v, v);
    if (s2 > max_spd * max_spd) {
        return v * (max_spd * inversesqrt(s2));
    }
    return v;
}

// Wall safety margin (keeps all particles strictly inside interior cells [1..GRID-2])
const float WALL_PAD = CELL_SIZE + 0.002;            // 0.03325 m

// Fast deterministic PCG hash
uint pcgHash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float hash01(uint seed) {
    return float(pcgHash(seed) & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

vec3 hash3(uint idx, uint salt) {
    uint h0 = pcgHash(idx ^ (salt * 0x9E3779B9u));
    uint h1 = pcgHash(h0 ^ 0x85EBCA6Bu);
    uint h2 = pcgHash(h1 ^ 0xC2B2AE35u);
    return vec3(
        float(h0 & 0x00FFFFFFu),
        float(h1 & 0x00FFFFFFu),
        float(h2 & 0x00FFFFFFu)
    ) * (1.0 / 16777216.0);
}

// Rest particle count per fluid cell (scale-invariant across particle counts)
float scenarioRestMass(uint scenario_id, uint num_particles) {
    float vol = 27.53;
    if (scenario_id == SCENARIO_DAM_CHAMBER) {
        vec3 e = DAM_WATER_MAX - DAM_WATER_MIN;
        vol = e.x * e.y * e.z;
    } else if (scenario_id == SCENARIO_AIR_CANNON) {
        vec3 e = CANNON_POOL_MAX - CANNON_POOL_MIN;
        vol = e.x * e.y * e.z;
    } else {
        vec3 e = DROP_POOL_MAX - DROP_POOL_MIN;
        float cav = (4.0 / 3.0) * 3.14159265 * DROP_CAVITY_RADIUS * DROP_CAVITY_RADIUS * DROP_CAVITY_RADIUS;
        vol = max(e.x * e.y * e.z - cav, 1.0);
    }
    float fluid_cells = vol * (INV_CELL_SIZE * INV_CELL_SIZE * INV_CELL_SIZE);
    return max(float(num_particles) / max(fluid_cells, 1.0), 0.25);
}

bool isSolidCell(ivec3 c, uint scenario_id) {
    if (isBoundaryCell(c)) return true;
    return isScenarioSolid(cellCenter(c), scenario_id);
}

// Open atmospheric venting boundary (left half of dam_chamber; outer ring of air_cannon)
// Right chamber of dam_chamber (x > DAM_BAFFLE_MAX.x) stays strictly SEALED!
bool isVentedAirCell(ivec3 c, uint scenario_id) {
    if (c.y != int(GRID_Y) - 2) return false;
    vec3 p = cellCenter(c);
    if (scenario_id == SCENARIO_DAM_CHAMBER) {
        return p.x < (DAM_BAFFLE_MIN.x - 0.08);
    }
    if (scenario_id == SCENARIO_AIR_CANNON) {
        return length(p.xz - CANNON_NOZZLE_POS.xz) > 1.75;
    }
    return false;
}

// Compressibility Helmholtz diagonal at multigrid level L (dx_L = CELL_SIZE * 2^L)
float airBetaAtLevel(int level, float dt) {
    float dt_safe = max(dt, 1e-4);
    float dx_l = CELL_SIZE * float(1 << level);
    return (dx_l * dx_l) / (K_AIR * dt_safe * dt_safe);
}

// Exact solid wall & scenario baffle collisions on particle (pos, vel)
// Returns true if any wall/baffle collision modified vel; computes PCG jitter lazily ONLY on hit!
bool collideParticleBounds(inout vec3 pos, inout vec3 vel, uint scenario_id, uint pid) {
    bool hit = false;

    if (scenario_id == SCENARIO_DAM_CHAMBER) {
        const float pad = 0.008;
        vec3 bmin = DAM_BAFFLE_MIN - vec3(pad, pad, 0.0);
        vec3 bmax = DAM_BAFFLE_MAX + vec3(pad, 0.0, 0.0);
        if (pos.x > bmin.x && pos.x < bmax.x && pos.y > bmin.y) {
            hit = true;
            float d_left  = pos.x - bmin.x;
            float d_right = bmax.x - pos.x;
            float d_bot   = pos.y - bmin.y;
            float jit = (hash01(pid ^ 0xA511E9B3u) - 0.5) * 0.0015;
            if (d_bot <= d_left && d_bot <= d_right) {
                pos.y = bmin.y - abs(jit);
                if (vel.y > 0.0) vel.y = -0.1 * vel.y;
                vel.xz *= 0.96;
            } else if (d_left <= d_right) {
                pos.x = bmin.x - abs(jit);
                if (vel.x > 0.0) vel.x = -0.1 * vel.x;
                vel.yz *= 0.96;
            } else {
                pos.x = bmax.x + abs(jit);
                if (vel.x < 0.0) vel.x = -0.1 * vel.x;
                vel.yz *= 0.96;
            }
        }
    }

    vec3 lo = DOMAIN_MIN + vec3(WALL_PAD);
    vec3 hi = DOMAIN_MAX - vec3(WALL_PAD);

    if (any(lessThan(pos, lo)) || any(greaterThan(pos, hi))) {
        hit = true;
        float eps = hash01(pid ^ 0x6C8E9CF5u) * 0.0012;
        if (pos.x < lo.x) { pos.x = lo.x + eps; if (vel.x < 0.0) vel.x = -0.08 * vel.x; }
        if (pos.x > hi.x) { pos.x = hi.x - eps; if (vel.x > 0.0) vel.x = -0.08 * vel.x; }
        if (pos.y < lo.y) { pos.y = lo.y + eps; if (vel.y < 0.0) vel.y = -0.08 * vel.y; vel.xz *= 0.985; }
        if (pos.y > hi.y) { pos.y = hi.y - eps; if (vel.y > 0.0) vel.y = -0.08 * vel.y; }
        if (pos.z < lo.z) { pos.z = lo.z + eps; if (vel.z < 0.0) vel.z = -0.08 * vel.z; }
        if (pos.z > hi.z) { pos.z = hi.z - eps; if (vel.z > 0.0) vel.z = -0.08 * vel.z; }
    }

    return hit;
}

#ifdef USE_SIM_SET0
void resetSimStats() {
    stats.active_particles       = 0u;
    stats.nan_count              = 0u;
    stats.inf_count              = 0u;
    stats.oob_count              = 0u;

    stats.min_speed_fp           = 2147483647;
    stats.max_speed_fp           = -2147483647;
    stats.speed_sum_lo           = 0u;
    stats.speed_sum_hi           = 0u;

    stats.ke_sum_lo              = 0u;
    stats.ke_sum_hi              = 0u;
    stats.com_x_lo               = 0u;
    stats.com_x_hi               = 0u;

    stats.com_y_lo               = 0u;
    stats.com_y_hi               = 0u;
    stats.com_z_lo               = 0u;
    stats.com_z_hi               = 0u;

    stats.air_cell_count         = 0u;
    stats.fluid_cell_count       = 0u;
    stats.min_air_pressure_fp    = 2147483647;
    stats.max_air_pressure_fp    = -2147483647;

    stats.air_p_pos_lo           = 0u;
    stats.air_p_pos_hi           = 0u;
    stats.air_p_neg_lo           = 0u;
    stats.air_p_neg_hi           = 0u;

    stats.air_p_abs_lo           = 0u;
    stats.air_p_abs_hi           = 0u;
    stats.max_air_speed_fp       = 0;
    stats.max_air_compression_fp = 0;

    stats.air_ke_lo              = 0u;
    stats.air_ke_hi              = 0u;
    stats.pad0                   = 0u;
    stats.pad1                   = 0u;
}

// Trilinear sample of FP16 grid_air_prev at world position
vec4 sampleAirPrev(vec3 world_pos) {
    vec3 g = (world_pos - DOMAIN_MIN) * INV_CELL_SIZE - 0.5;
    ivec3 b = clamp(ivec3(floor(g)), ivec3(0), GRID_DIM - ivec3(2));
    vec3 f = clamp(g - vec3(b), vec3(0.0), vec3(1.0));

    const uint sy = GRID_X;
    const uint sz = GRID_X * GRID_Y;
    uint i000 = gridIdx(b);

    vec4 c000 = vec4(grid_air_prev[i000]);
    vec4 c100 = vec4(grid_air_prev[i000 + 1u]);
    vec4 c010 = vec4(grid_air_prev[i000 + sy]);
    vec4 c110 = vec4(grid_air_prev[i000 + sy + 1u]);

    uint i001 = i000 + sz;
    vec4 c001 = vec4(grid_air_prev[i001]);
    vec4 c101 = vec4(grid_air_prev[i001 + 1u]);
    vec4 c011 = vec4(grid_air_prev[i001 + sy]);
    vec4 c111 = vec4(grid_air_prev[i001 + sy + 1u]);

    vec4 c00 = mix(c000, c100, f.x);
    vec4 c10 = mix(c010, c110, f.x);
    vec4 c01 = mix(c001, c101, f.x);
    vec4 c11 = mix(c011, c111, f.x);
    return mix(mix(c00, c10, f.y), mix(c01, c11, f.y), f.z);
}

// Level-generic MG buffer accessors (L0 -> grid_pressure/_rhs, L1..3 -> mg_p/_rhs_coarse)
float mgLoadP(int level, ivec3 dim, ivec3 c) {
    uint local = uint(c.x) + uint(dim.x) * (uint(c.y) + uint(dim.y) * uint(c.z));
    if (level == 0) return grid_pressure[local];
    return mg_p_coarse[mgOffset(level) + local];
}

void mgStoreP(int level, ivec3 dim, ivec3 c, float val) {
    uint local = uint(c.x) + uint(dim.x) * (uint(c.y) + uint(dim.y) * uint(c.z));
    if (level == 0) grid_pressure[local] = val;
    else mg_p_coarse[mgOffset(level) + local] = val;
}

f16vec2 mgLoadRhsIR(int level, ivec3 dim, ivec3 c) {
    uint local = uint(c.x) + uint(dim.x) * (uint(c.y) + uint(dim.y) * uint(c.z));
    if (level == 0) return grid_pressure_rhs[local];
    return mg_rhs_coarse[mgOffset(level) + local];
}

// =============================================================================
// v3.3 Parameterized Interactive 3D Fluid & Air Tool Kernels (0.2x - 3.0x)
// Zero cost when inactive (single uniform branch on sim.tool_params.y).
// =============================================================================

// Fluid-phase velocity impulse (applied consistently to grid_fluid_vel and FLIP particles)
// Note: TOOL_AIRJET returns vec3(0) so it drives water purely via two-phase air pressure & drag!
vec3 computeInteractiveFluidImpulse(vec3 pos, vec3 cur_vel, float dt) {
    if (sim.tool_params.y == 0u || sim.tool_vel_strength.w <= 1e-4) return vec3(0.0);

    uint  mode   = effectiveToolMode(sim.tool_params.x, sim.tool_params.z);
    if (mode == TOOL_AIR_VAC || mode == TOOL_HOSE) return vec3(0.0);

    bool  invert = (sim.tool_params.z != 0u);
    vec3  tpos   = sim.tool_pos_radius.xyz;
    float R      = max(sim.tool_pos_radius.w, 0.20);
    vec3  tvel   = sim.tool_vel_strength.xyz;
    float str    = clamp(sim.tool_vel_strength.w, 0.0, 3.0);
    float str_t  = clamp(str / 3.0, 0.0, 1.0);

    vec3  rel    = pos - tpos;
    float r2     = dot(rel, rel);

    if (mode == TOOL_STIR) {
        float r_max = R * 1.40;
        if (r2 >= r_max * r_max) return vec3(0.0);
        float r = sqrt(r2);
        float w = exp(-r2 / (0.48 * R * R)) * smoothstep(r_max, 0.0, r);
        float vlen = length(tvel);
        if (vlen > 0.12) {
            // Smooth monotonic scaling from 0.2x gentle ripple -> 3.0x powerhouse wave-maker
            vec3 v_tgt = clampSpeed(tvel * str, 24.0);
            float k_blend = clamp(w * mix(0.28, 0.62, str_t), 0.0, 0.68);
            return k_blend * (v_tgt - cur_vel);
        } else {
            // Stationary click/hold: smooth radial wave displacement
            vec3 rad = (r > 1e-4) ? (rel / r) : vec3(0.0, 1.0, 0.0);
            float sgn = invert ? -1.0 : 1.0;
            return clampSpeed(rad * (sgn * 7.0 * str * w * dt), 2.0);
        }
    } else if (mode == TOOL_AIRJET) {
        // v11.5 Submerged AIR BLOWER: zero impulse when hovering in open air above pool;
        // when dunked underwater, blasts water out of diffuser mouth to carve a real multi-cell
        // underwater CELL_AIR bubble cavity and drives a buoyant rising jacuzzi plume!
        float dlen = length(tvel);
        vec3  jdir = (dlen > 1e-4) ? (tvel / dlen) : vec3(0.0, -1.0, 0.0);
        if (jdir.y > -0.25) jdir = normalize(vec3(jdir.x, -0.25, jdir.z));
        vec3  mouth = tpos + jdir * (0.25 * R);
        vec3  mrel  = pos - mouth;
        float mr2   = dot(mrel, mrel);

        vec3  imp   = vec3(0.0);
        float r_cav = R * 1.15;
        if (mr2 < r_cav * r_cav) {
            float mr  = sqrt(mr2);
            float w   = smoothstep(r_cav, 0.0, mr) * (0.45 + 0.55 * exp(-mr2 / (0.38 * R * R)));
            vec3  rad = (mr > 1e-4) ? (mrel / mr) : jdir;
            vec3  push_dir = normalize(rad * 0.72 + jdir * 0.42 + vec3(0.0, 0.58, 0.0));
            vec3  v_tgt    = clampSpeed(push_dir * (11.5 * sqrt(max(str, 0.1))), 22.0);
            float k_blend  = clamp(w * mix(0.24, 0.52, str_t), 0.0, 0.56);
            imp += k_blend * (v_tgt - cur_vel);
        }

        // Rising buoyant bubble-plume lift straight above submerged blower mouth
        if (mrel.y > -0.15 * R && mrel.y < 3.0 * R) {
            float r_xz    = length(mrel.xz);
            float r_plume = R * (0.68 + 0.28 * max(mrel.y / R, 0.0));
            if (r_xz < r_plume) {
                float wp = smoothstep(r_plume, 0.0, r_xz)
                         * smoothstep(-0.15 * R, 0.25 * R, mrel.y)
                         * smoothstep(3.0 * R, 0.75 * R, mrel.y);
                vec3  spread = (r_xz > 1e-4) ? (vec3(mrel.x, 0.0, mrel.z) / r_xz) : vec3(0.0);
                vec3  buoy   = (vec3(0.0, 10.5, 0.0) + spread * (2.2 * smoothstep(0.6 * R, 2.2 * R, mrel.y))) * (str * wp * dt);
                imp += clampSpeed(buoy, 2.2);
            }
        }
        return clampSpeed(imp, 6.0);
    } else if (mode == TOOL_VORTEX) {
        float r_xz2 = rel.x * rel.x + rel.z * rel.z;
        float h_max = R * 1.85;
        float r_max = R * 1.65;
        if (abs(rel.y) >= h_max || r_xz2 >= r_max * r_max) return vec3(0.0);
        float r_xz = sqrt(r_xz2);
        float w_r  = smoothstep(r_max, 0.0, r_xz);
        float w_y  = smoothstep(h_max, 0.0, abs(rel.y));
        float w    = w_r * w_y;
        float sgn  = invert ? -1.0 : 1.0;
        vec3  tang = (r_xz > 1e-4) ? (vec3(-rel.z, 0.0, rel.x) * (sgn / r_xz)) : vec3(0.0);
        vec3  radx = (r_xz > 1e-4) ? (vec3(rel.x, 0.0, rel.z) / r_xz) : vec3(0.0);
        float rankine = r_xz / (r_xz + 0.32 * R);
        vec3  v_tgt = clampSpeed(
            tang * (10.5 * str * rankine) - radx * (1.8 * str * rankine) + vec3(0.0, 0.9 * str, 0.0),
            24.0
        );
        float k_blend = clamp(w * mix(0.20, 0.42, str_t), 0.0, 0.45);
        return k_blend * (v_tgt - cur_vel);
    } else if (mode == TOOL_BLAST) {
        float r_max = R * 1.75;
        if (r2 >= r_max * r_max) return vec3(0.0);
        float r   = sqrt(r2);
        float w   = smoothstep(r_max, 0.0, r) * (0.45 + 0.55 * exp(-r2 / (0.6 * R * R)));
        vec3  rad = (r > 1e-4) ? (rel / r) : vec3(0.0, 1.0, 0.0);
        if (!invert) {
            // Radial pressure shockwave burst (linearly responsive across 0.2x..3.0x)
            return clampSpeed(rad * (20.0 * str * w * dt), 2.8);
        } else {
            // Vacuum suction: pulls water inward and lifts a plume upward
            vec3 pull = (-rad * 11.0 + vec3(0.0, 16.5, 0.0)) * (str * w * dt);
            return clampSpeed(pull, 2.8);
        }
    } else if (mode == TOOL_PUMP) {
        // Portal-Blue drain suction: smooth radial funnel + gentle vortex swirl toward portal mouth
        float r_max = R * 2.15;
        if (r2 >= r_max * r_max) return vec3(0.0);
        float r      = sqrt(r2);
        float w      = smoothstep(r_max, 0.0, r) * (0.45 + 0.55 * exp(-r2 / (0.65 * R * R)));
        vec3  inward = (r > 1e-4) ? (-rel / r) : vec3(0.0);
        float r_xz   = length(rel.xz);
        vec3  swirl  = (r_xz > 1e-4) ? (vec3(-rel.z, 0.0, rel.x) / r_xz) : vec3(0.0);
        float pull_spd = (11.5 * str) * (0.55 + 0.45 * smoothstep(r_max, 0.30 * R, r));
        vec3  v_tgt  = clampSpeed(inward * pull_spd + swirl * (3.6 * str), 22.0);
        float k_blend = clamp(w * mix(0.18, 0.44, str_t), 0.0, 0.48);
        return k_blend * (v_tgt - cur_vel);
    }
    return vec3(0.0);
}

// Air-phase velocity & pressure injection (executed in grid_normalize_air.comp)
void applyInteractiveToolAir(vec3 pos, inout vec3 u_air, inout float dp, float dt) {
    if (sim.tool_params.y == 0u || sim.tool_vel_strength.w <= 1e-4) return;

    uint  mode   = effectiveToolMode(sim.tool_params.x, sim.tool_params.z);
    bool  invert = (sim.tool_params.z != 0u);
    vec3  tpos   = sim.tool_pos_radius.xyz;
    float R      = max(sim.tool_pos_radius.w, 0.20);
    vec3  tvel   = sim.tool_vel_strength.xyz;
    float str    = clamp(sim.tool_vel_strength.w, 0.0, 3.0);

    vec3  rel    = pos - tpos;
    float r2     = dot(rel, rel);

    if (mode == TOOL_STIR) {
        float r_max = R * 1.55;
        if (r2 >= r_max * r_max) return;
        float r = sqrt(r2);
        float w = exp(-r2 / (0.55 * R * R)) * smoothstep(r_max, 0.0, r);
        float vlen = length(tvel);
        vec3  rad = (r > 1e-4) ? (rel / r) : vec3(0.0, 1.0, 0.0);
        if (vlen > 0.12) {
            vec3 v_tgt = clampSpeed(tvel * str, 28.0);
            u_air = mix(u_air, v_tgt, clamp(w * 0.65, 0.0, 0.78));
            // Physical bow-wave (+dP ahead) & suction wake (-dP behind)
            float dipole = clamp(dot(rad, v_tgt) * 0.55, -10.0, 10.0);
            dp = mix(dp, dipole, clamp(w * 0.62, 0.0, 0.74));
        } else {
            float sgn = invert ? -1.0 : 1.0;
            u_air = mix(u_air, clampSpeed(rad * (sgn * 8.0 * str), 24.0), clamp(w * 0.45, 0.0, 0.58));
            dp = mix(dp, clamp(sgn * 3.5 * str, -12.0, 12.0), clamp(w * 0.52, 0.0, 0.64));
        }
    } else if (mode == TOOL_AIRJET) {
        // Aperture Air Blower: pressurized directional air jet + positive pressure plume (+dP)
        // (invert already flipped TOOL_AIRJET <-> TOOL_AIR_VAC via effectiveToolMode!)
        float dlen = length(tvel);
        vec3  jdir = (dlen > 1e-4) ? (tvel / dlen) : vec3(0.0, -1.0, 0.0);
        float along = dot(rel, jdir);
        float len_back = -0.35 * R;
        float len_fwd  =  2.40 * R;
        if (along <= len_back || along >= len_fwd) return;
        vec3  perp   = rel - along * jdir;
        float r_perp = length(perp);
        float r_cone = R * (0.72 + 0.32 * max(along / R, 0.0));
        if (r_perp >= r_cone) return;

        float w_rad = smoothstep(r_cone, 0.0, r_perp);
        float w_len = smoothstep(len_back, 0.15 * R, along) * smoothstep(len_fwd, 0.65 * R, along);
        float w     = w_rad * w_len;
        // Monotonic air jet speed across 0.2x..3.0x without early saturation at MAX_AIR_SPEED
        float v_jet_mag = min(21.0 * pow(max(str, 0.05), 0.50), MAX_AIR_SPEED);
        vec3  swirl = cross(jdir, perp) * (3.8 * sqrt(max(str, 0.05)));
        vec3  v_tgt = clampSpeed(jdir * v_jet_mag + swirl, MAX_AIR_SPEED);
        float p_tgt = clamp(7.2 * str, 0.0, 26.0);

        u_air = mix(u_air, v_tgt, clamp(w * 0.85, 0.0, 0.92));
        dp    = mix(dp,    p_tgt, clamp(w * 0.78, 0.0, 0.88));
    } else if (mode == TOOL_AIR_VAC) {
        // Aperture Air Vacuum: strong inward air extraction draft + negative barometric well (-dP)
        float r_max = R * 2.40;
        if (r2 >= r_max * r_max) return;
        float r      = sqrt(r2);
        float w      = smoothstep(r_max, 0.0, r) * (0.45 + 0.55 * exp(-r2 / (0.65 * R * R)));
        vec3  inward = (r > 1e-4) ? (-rel / r) : vec3(0.0, 1.0, 0.0);
        float r_xz   = length(rel.xz);
        vec3  swirl  = (r_xz > 1e-4) ? (vec3(-rel.z, 0.0, rel.x) / r_xz) : vec3(0.0);
        float v_vac  = min(18.5 * pow(max(str, 0.05), 0.50), MAX_AIR_SPEED);
        vec3  v_tgt  = clampSpeed(inward * v_vac + swirl * (4.2 * sqrt(max(str, 0.05))), MAX_AIR_SPEED);
        float p_tgt  = clamp(-7.8 * str, -24.0, 0.0);

        u_air = mix(u_air, v_tgt, clamp(w * 0.80, 0.0, 0.88));
        dp    = mix(dp,    p_tgt, clamp(w * 0.80, 0.0, 0.88));
    } else if (mode == TOOL_VORTEX) {
        float r_xz2 = rel.x * rel.x + rel.z * rel.z;
        float h_max = R * 2.10;
        float r_max = R * 1.85;
        if (abs(rel.y) >= h_max || r_xz2 >= r_max * r_max) return;
        float r_xz = sqrt(r_xz2);
        float w_r  = smoothstep(r_max, 0.0, r_xz);
        float w_y  = smoothstep(h_max, 0.0, abs(rel.y));
        float w    = w_r * w_y;
        float sgn  = invert ? -1.0 : 1.0;
        vec3  tang = (r_xz > 1e-4) ? (vec3(-rel.z, 0.0, rel.x) * (sgn / r_xz)) : vec3(0.0);
        float rankine = r_xz / (r_xz + 0.30 * R);
        vec3  v_tgt = clampSpeed(tang * (17.0 * str * rankine) + vec3(0.0, 2.2 * str, 0.0), MAX_AIR_SPEED);
        u_air = mix(u_air, v_tgt, clamp(w * 0.68, 0.0, 0.78));
        // Vivid low-pressure (-dP) cyclone vortex core scaling smoothly across 0.2x..3.0x
        float w_core = exp(-r_xz2 / (0.36 * R * R)) * w_y;
        dp = mix(dp, clamp(-6.2 * str, -24.0, 0.0), clamp(w_core * 0.78, 0.0, 0.86));
    } else if (mode == TOOL_BLAST) {
        float r_max = R * 1.85;
        if (r2 >= r_max * r_max) return;
        float r   = sqrt(r2);
        float w   = smoothstep(r_max, 0.0, r) * (0.40 + 0.60 * exp(-r2 / (0.65 * R * R)));
        vec3  rad = (r > 1e-4) ? (rel / r) : vec3(0.0, 1.0, 0.0);
        float v_scale = pow(max(str, 0.05), 0.58);
        if (!invert) {
            u_air = mix(u_air, clampSpeed(rad * (20.0 * v_scale), MAX_AIR_SPEED), clamp(w * 0.80, 0.0, 0.88));
            dp    = mix(dp,    clamp(10.5 * str, 0.0, 34.0),                      clamp(w * 0.82, 0.0, 0.90));
        } else {
            vec3 v_in = clampSpeed(-rad * (14.5 * v_scale) + vec3(0.0, 7.5 * v_scale, 0.0), MAX_AIR_SPEED);
            u_air = mix(u_air, v_in,                          clamp(w * 0.78, 0.0, 0.86));
            dp    = mix(dp,    clamp(-8.5 * str, -28.0, 0.0), clamp(w * 0.82, 0.0, 0.90));
        }
    } else if (mode == TOOL_HOSE) {
        // Portal-Orange inflow: air entrainment wake + warm positive displacement pressure (+dP)
        float r_max = R * 1.90;
        if (r2 >= r_max * r_max) return;
        float r        = sqrt(r2);
        float w        = smoothstep(r_max, 0.0, r) * (0.45 + 0.55 * exp(-r2 / (0.60 * R * R)));
        float dlen     = length(tvel);
        vec3  pour_dir = (dlen > 0.10) ? (tvel / dlen) : vec3(0.0, -1.0, 0.0);
        if (pour_dir.y > -0.25) {
            pour_dir = normalize(vec3(pour_dir.x, -0.45, pour_dir.z));
        }
        vec3  rad   = (r > 1e-4) ? (rel / r) : pour_dir;
        vec3  v_tgt = clampSpeed(pour_dir * (10.5 * sqrt(max(str, 0.1))) + rad * (3.0 * str), MAX_AIR_SPEED);
        u_air = mix(u_air, v_tgt,                   clamp(w * 0.58, 0.0, 0.72));
        dp    = mix(dp,    clamp(5.2 * str, 0.0, 18.0), clamp(w * 0.68, 0.0, 0.80));
    } else if (mode == TOOL_PUMP) {
        // Portal-Blue drain: inward suction draft + vivid cyan negative pressure well (-dP)
        float r_max = R * 2.25;
        if (r2 >= r_max * r_max) return;
        float r      = sqrt(r2);
        float w      = smoothstep(r_max, 0.0, r) * (0.45 + 0.55 * exp(-r2 / (0.65 * R * R)));
        vec3  inward = (r > 1e-4) ? (-rel / r) : vec3(0.0);
        float r_xz   = length(rel.xz);
        vec3  swirl  = (r_xz > 1e-4) ? (vec3(-rel.z, 0.0, rel.x) / r_xz) : vec3(0.0);
        vec3  v_tgt  = clampSpeed(inward * (13.5 * sqrt(max(str, 0.1))) + swirl * (4.5 * str), MAX_AIR_SPEED);
        u_air = mix(u_air, v_tgt,                      clamp(w * 0.65, 0.0, 0.78));
        dp    = mix(dp,    clamp(-6.8 * str, -24.0, 0.0), clamp(w * 0.76, 0.0, 0.86));
    }
}

// =============================================================================
// v11.3 Moving-Body Solid SDF for Physical Aperture HOSE & PUMP + Elastic Hose
// Matches fluid_composite.frag millimeter-for-millimeter via shared sim_shared.glsl helpers.
// Zero cost when HOSE/PUMP inactive (single uniform check + tight world AABB early-out).
// =============================================================================

struct ApertureBodyRig {
    uint  eff_tool;
    float R;
    float body_r;
    float hose_r;
    vec3  tpos;
    vec3  ax_u;
    vec3  body_a;
    vec3  neck;
    vec3  v_head;
    vec3  v_belly;
    vec3  pts[5]; // 4 cubic-Bezier segments from neck -> ceiling anchor
    vec3  bmin;
    vec3  bmax;
};

float sdApertureCapsuleClosest(vec3 p, vec3 a, vec3 b, float r, out vec3 closest, out float h) {
    vec3  pa    = p - a;
    vec3  ba    = b - a;
    float denom = max(dot(ba, ba), 1.0e-8);
    h           = clamp(dot(pa, ba) / denom, 0.0, 1.0);
    closest     = a + ba * h;
    return length(p - closest) - r;
}

bool buildApertureBodyRig(out ApertureBodyRig rig) {
    if (sim.tool_params.y == 0u) return false;
    uint eff = effectiveToolMode(sim.tool_params.x, sim.tool_params.z);
    if (!isApertureHardwareTool(eff)) return false;

    rig.eff_tool = eff;
    rig.tpos     = sim.tool_pos_radius.xyz;
    rig.R        = max(sim.tool_pos_radius.w, 0.20);
    rig.ax_u     = apertureUpAxis(eff, sim.tool_vel_strength.xyz);
    bool is_emitter = (eff == TOOL_HOSE || eff == TOOL_AIRJET);
    rig.body_r   = (is_emitter ? APERTURE_HOSE_BODY_R_FACTOR : APERTURE_PUMP_BODY_R_FACTOR) * rig.R;
    rig.hose_r   = max(APERTURE_HOSE_TUBE_R_FACTOR * rig.R, 0.055);

    // Preserve open bottom mouth: emitter spout/grille below 0.18*R, intake bell/hood below 0.28*R
    float a_off  = (is_emitter ? 0.18 : 0.28) * rig.R;
    rig.body_a   = rig.tpos + rig.ax_u * a_off;
    rig.neck     = rig.tpos + rig.ax_u * (APERTURE_BODY_LEN_FACTOR * rig.R);

    rig.v_belly  = clampSpeed(sim.hose_ctrl_vel.xyz, 18.0);
    rig.v_head   = clampSpeed(sim.hose_ctrl_vel.xyz * 0.90, 16.0);

    vec3 b0, b1, b2, b3;
    apertureHoseBezierControls(rig.neck, rig.ax_u, sim.hose_ctrl.xyz, sim.hose_ctrl2.xyz, sim.hose_anchor.xyz, b0, b1, b2, b3);
    rig.pts[0] = b0;
    rig.pts[1] = evalApertureHosePoint(0.25, b0, b1, b2, b3);
    rig.pts[2] = evalApertureHosePoint(0.50, b0, b1, b2, b3);
    rig.pts[3] = evalApertureHosePoint(0.75, b0, b1, b2, b3);
    rig.pts[4] = b3;

    // Tight bounding AABB over nozzle housing + elastic hose (96%+ cells/particles reject in 1 check!)
    float pad = max(rig.body_r, rig.hose_r);
    vec3  mn  = min(rig.body_a, rig.neck) - vec3(pad);
    vec3  mx  = max(rig.body_a, rig.neck) + vec3(pad);
    for (int i = 1; i < 5; ++i) {
        mn = min(mn, rig.pts[i] - vec3(rig.hose_r));
        mx = max(mx, rig.pts[i] + vec3(rig.hose_r));
    }
    rig.bmin = mn;
    rig.bmax = mx;
    return true;
}

bool aperturePointInBounds(ApertureBodyRig rig, vec3 p, float margin) {
    return all(greaterThanEqual(p, rig.bmin - vec3(margin))) &&
           all(lessThanEqual(p, rig.bmax + vec3(margin)));
}

// Evaluates exact signed distance, outward unit normal, and local surface velocity of the
// solid Aperture housing + curved elastic corrugated hose (preserving open Hose/Pump mouths).
float evalApertureBodySDF(ApertureBodyRig rig, vec3 p, out vec3 out_n, out vec3 out_v) {
    float best_d = 1.0e5;
    vec3  best_c = rig.neck;
    vec3  best_v = rig.v_head;

    // Open mouth / intake throat exclusion check
    vec3  rel    = p - rig.tpos;
    float h_ax   = dot(rel, rig.ax_u);
    vec3  perp   = rel - h_ax * rig.ax_u;
    bool  in_mouth = false;
    if (rig.eff_tool == TOOL_HOSE || rig.eff_tool == TOOL_AIRJET) {
        in_mouth = (h_ax < 0.22 * rig.R) && (dot(perp, perp) < (0.44 * rig.R) * (0.44 * rig.R));
    } else {
        in_mouth = (h_ax < 0.30 * rig.R) && (dot(rel, rel) < (0.72 * rig.R) * (0.72 * rig.R));
    }

    if (!in_mouth) {
        vec3  c_body;
        float h_body;
        float d_body = sdApertureCapsuleClosest(p, rig.body_a, rig.neck, rig.body_r, c_body, h_body);
        best_d = d_body;
        best_c = c_body;
        best_v = rig.v_head;
    }

    // 4-segment cubic-Bezier elastic hose inside & above the tank
    for (int i = 0; i < 4; ++i) {
        vec3  c_seg;
        float h_seg;
        float d_seg = sdApertureCapsuleClosest(p, rig.pts[i], rig.pts[i + 1], rig.hose_r, c_seg, h_seg);
        if (d_seg < best_d) {
            best_d = d_seg;
            best_c = c_seg;
            float t_curve = 0.25 * (float(i) + h_seg);
            // Smooth belly velocity profile: ~0.9*v_belly at neck, peaks at mid-belly, 0 at fixed anchor
            float w_vel   = (1.0 - t_curve) * (0.90 + 0.60 * sin(3.14159265 * t_curve));
            best_v        = rig.v_belly * w_vel;
        }
    }

    vec3  diff = p - best_c;
    float dlen = length(diff);
    if (dlen > 1.0e-5) {
        out_n = diff / dlen;
    } else {
        vec3 ref = (abs(rig.ax_u.x) < 0.9) ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 0.0, 1.0);
        out_n = normalize(cross(rig.ax_u, ref));
    }
    out_v = best_v;
    return best_d;
}
#endif

#endif // SIM_PHYSICS_GLSL
