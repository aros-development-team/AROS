#include "renderer.hpp"
#include "sim_pipeline.hpp"
#include "sim_shared.h"
#include "vk_context.hpp"

#ifdef __AROS__
#include "aros_sdl.h"
#else
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>
#ifdef __APPLE__
#include <unistd.h>
#endif

namespace {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }

float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec3 cross3(Vec3 a, Vec3 b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

Vec3 normalize3(Vec3 v) {
    float len = std::sqrt(dot3(v, v));
    if (len < 1e-8f) return {0.0f, 0.0f, -1.0f};
    return v * (1.0f / len);
}

struct ToolState {
    float pos[3] = {3.0f, 1.45f, 2.0f};
    float radius = 0.55f;
    float vel[3] = {0.0f, 0.0f, 0.0f};
    float strength = 0.0f;
    uint32_t mode = sim_abi::TOOL_STIR;
    uint32_t active = 0;
    uint32_t invert = 0;
    uint32_t preview = 0;

    // v11.2/v11.6 Fixed central ceiling anchor + 2-node elastic springy corrugated hose state
    float hose_anchor[4]   = {3.0f, sim_abi::DOMAIN_MAX_Y + 2.2f, 2.0f, 1.0f};
    float hose_ctrl[4]     = {3.0f, 3.6f, 2.0f, 0.0f};
    float hose_ctrl_vel[4] = {0.0f, 0.0f, 0.0f, 0.25f};
    float hose_ctrl2[4]    = {3.0f, 4.9f, 2.0f, 0.0f};
};

Vec3 aperture_up_axis(uint32_t eff_tool, const float vel[3]) {
    if (eff_tool == sim_abi::TOOL_HOSE || eff_tool == sim_abi::TOOL_AIRJET) {
        const Vec3 v{vel[0], vel[1], vel[2]};
        const float vl = std::sqrt(dot3(v, v));
        Vec3 pour = (vl > 1.0e-4f) ? (v * (1.0f / vl)) : Vec3{0.0f, -1.0f, 0.0f};
        if (pour.y > -0.25f) {
            pour = normalize3({pour.x, -0.25f, pour.z});
        }
        return {-pour.x, -pour.y, -pour.z};
    }
    return normalize3({
        std::clamp(-vel[0] * 0.16f, -0.28f, 0.28f),
        1.0f,
        std::clamp(-vel[2] * 0.16f, -0.28f, 0.28f)
    });
}

void resolve_solid_aabb(Vec3& pos, Vec3* vel,
                        const float bmin[3], const float bmax[3],
                        float pad, float restitution, bool allow_top_push) {
    const float x0 = bmin[0] - pad, x1 = bmax[0] + pad;
    const float y0 = bmin[1] - pad, y1 = bmax[1] + pad;
    const float z0 = bmin[2] - pad, z1 = bmax[2] + pad;
    if (pos.x <= x0 || pos.x >= x1 || pos.y <= y0 || pos.y >= y1 || pos.z <= z0 || pos.z >= z1) {
        return;
    }
    const float dx_lo = pos.x - x0;
    const float dx_hi = x1 - pos.x;
    const float dy_lo = pos.y - y0;
    const float dy_hi = allow_top_push ? (y1 - pos.y) : 1.0e9f;
    const float dz_lo = pos.z - z0;
    const float dz_hi = z1 - pos.z;

    float best = dx_lo;
    int face = 0; // 0:-x, 1:+x, 2:-y, 3:+y, 4:-z, 5:+z
    if (dx_hi < best) { best = dx_hi; face = 1; }
    if (dy_lo < best) { best = dy_lo; face = 2; }
    if (dy_hi < best) { best = dy_hi; face = 3; }
    if (dz_lo < best) { best = dz_lo; face = 4; }
    if (dz_hi < best) { best = dz_hi; face = 5; }

    switch (face) {
        case 0: pos.x = x0; if (vel && vel->x > 0.0f) vel->x = -vel->x * restitution; break;
        case 1: pos.x = x1; if (vel && vel->x < 0.0f) vel->x = -vel->x * restitution; break;
        case 2: pos.y = y0; if (vel && vel->y > 0.0f) vel->y = -vel->y * restitution; break;
        case 3: pos.y = y1; if (vel && vel->y < 0.0f) vel->y = -vel->y * restitution; break;
        case 4: pos.z = z0; if (vel && vel->z > 0.0f) vel->z = -vel->z * restitution; break;
        case 5: pos.z = z1; if (vel && vel->z < 0.0f) vel->z = -vel->z * restitution; break;
    }
}

void resolve_aperture_wall_baffle(Vec3& pos, Vec3* vel, float body_pad, float floor_pad, float y_ceiling_cap,
                                  uint32_t scenario_id, float restitution, bool enforce_outer_bounds) {
    // 1. Solid floor + open airspace ceiling below central anchor (6.2m)
    if (pos.y < floor_pad) {
        pos.y = floor_pad;
        if (vel && vel->y < 0.0f) vel->y = -vel->y * restitution;
    }
    if (y_ceiling_cap > floor_pad && pos.y > y_ceiling_cap) {
        pos.y = y_ceiling_cap;
        if (vel && vel->y > 0.0f) vel->y = -vel->y * restitution;
    }
    if (enforce_outer_bounds) {
        const float ox0 = sim_abi::DOMAIN_MIN_X - 0.60f;
        const float ox1 = sim_abi::DOMAIN_MAX_X + 0.60f;
        const float oz0 = sim_abi::DOMAIN_MIN_Z - 0.40f;
        const float oz1 = sim_abi::DOMAIN_MAX_Z + 0.40f;
        if (pos.x < ox0) { pos.x = ox0; if (vel && vel->x < 0.0f) vel->x = -vel->x * restitution; }
        if (pos.x > ox1) { pos.x = ox1; if (vel && vel->x > 0.0f) vel->x = -vel->x * restitution; }
        if (pos.z < oz0) { pos.z = oz0; if (vel && vel->z < 0.0f) vel->z = -vel->z * restitution; }
        if (pos.z > oz1) { pos.z = oz1; if (vel && vel->z > 0.0f) vel->z = -vel->z * restitution; }
    }

    // 2. True 3D solid glass wall shells (height [0, DOMAIN_MAX_Y] - lift above y=4.0+pad to sail over!)
    // Asymmetric outer bias (-0.04/+0.03) ensures exact x=0 or x=6 resolves cleanly inward into tank
    const float w_left_min[3]  = {-0.04f, 0.0f, -0.04f};
    const float w_left_max[3]  = { 0.03f, sim_abi::DOMAIN_MAX_Y, sim_abi::DOMAIN_MAX_Z + 0.04f};
    const float w_right_min[3] = {sim_abi::DOMAIN_MAX_X - 0.03f, 0.0f, -0.04f};
    const float w_right_max[3] = {sim_abi::DOMAIN_MAX_X + 0.04f, sim_abi::DOMAIN_MAX_Y, sim_abi::DOMAIN_MAX_Z + 0.04f};
    const float w_back_min[3]  = {-0.04f, 0.0f, -0.04f};
    const float w_back_max[3]  = {sim_abi::DOMAIN_MAX_X + 0.04f, sim_abi::DOMAIN_MAX_Y, 0.03f};
    const float w_front_min[3] = {-0.04f, 0.0f, sim_abi::DOMAIN_MAX_Z - 0.03f};
    const float w_front_max[3] = {sim_abi::DOMAIN_MAX_X + 0.04f, sim_abi::DOMAIN_MAX_Y, sim_abi::DOMAIN_MAX_Z + 0.04f};

    resolve_solid_aabb(pos, vel, w_left_min,  w_left_max,  body_pad, restitution, true);
    resolve_solid_aabb(pos, vel, w_right_min, w_right_max, body_pad, restitution, true);
    resolve_solid_aabb(pos, vel, w_back_min,  w_back_max,  body_pad, restitution, true);
    resolve_solid_aabb(pos, vel, w_front_min, w_front_max, body_pad, restitution, true);

    // 3. Solid dam_chamber baffle (can lift cleanly over y=4.0+pad OR dip under y=1.15-pad!)
    if (scenario_id == sim_abi::SCENARIO_DAM_CHAMBER) {
        resolve_solid_aabb(pos, vel, sim_abi::DAM_BAFFLE_MIN, sim_abi::DAM_BAFFLE_MAX,
                           body_pad, restitution, true);
    }
}

struct ElasticHoseSpring {
    Vec3 head_pos{3.0f, 2.2f, 2.0f};
    Vec3 head_vel{0.0f, 0.0f, 0.0f};
    Vec3 ctrl1_pos{3.0f, 3.6f, 2.0f};
    Vec3 ctrl1_vel{0.0f, 0.0f, 0.0f};
    Vec3 ctrl2_pos{3.0f, 4.9f, 2.0f};
    Vec3 ctrl2_vel{0.0f, 0.0f, 0.0f};
    bool initialized = false;

    static Vec3 fixed_anchor() {
        return {
            0.5f * (sim_abi::DOMAIN_MIN_X + sim_abi::DOMAIN_MAX_X),
            sim_abi::DOMAIN_MAX_Y + 2.2f,
            0.5f * (sim_abi::DOMAIN_MIN_Z + sim_abi::DOMAIN_MAX_Z)
        };
    }

    static float body_radius_for(uint32_t eff_tool, float r) {
        const float rr = std::max(r, 0.20f);
        return ((eff_tool == sim_abi::TOOL_PUMP || eff_tool == sim_abi::TOOL_AIR_VAC)
                    ? sim_abi::APERTURE_PUMP_BODY_R_FACTOR
                    : sim_abi::APERTURE_HOSE_BODY_R_FACTOR) * rr;
    }

    static void compute_rest_nodes(Vec3 anchor, Vec3 neck, Vec3 ax_u,
                                   Vec3& out_r1, Vec3& out_r2, float& out_stretch) {
        const Vec3 diff = anchor - neck;
        const float chord_len = std::sqrt(dot3(diff, diff));
        constexpr float kRestLen = 3.2f;
        out_stretch = std::clamp(chord_len / kRestLen, 0.55f, 1.90f);
        // Lush natural gravity sag under hose weight when slack; pulls tauter near corners
        const float sag = std::clamp(0.85f + 0.55f * std::max(0.0f, 3.6f - chord_len), 0.25f, 1.55f);
        const float lead = std::min(0.32f * chord_len, 0.65f);
        // Lower node b1 leaves smoothly along nozzle collar axis ax_u with lush gravity sag
        const Vec3 t1{
            neck.x * 0.64f + anchor.x * 0.36f,
            neck.y * 0.64f + anchor.y * 0.36f - sag * 0.92f,
            neck.z * 0.64f + anchor.z * 0.36f
        };
        out_r1 = {
            (neck.x + ax_u.x * lead) * 0.36f + t1.x * 0.64f,
            (neck.y + ax_u.y * lead) * 0.36f + t1.y * 0.64f,
            (neck.z + ax_u.z * lead) * 0.36f + t1.z * 0.64f
        };
        // Upper node b2 enters smoothly vertically into central ceiling anchor with moderate gravity sag
        const float drop = std::min(0.36f * chord_len, 0.95f);
        const Vec3 t2{
            neck.x * 0.30f + anchor.x * 0.70f,
            neck.y * 0.30f + anchor.y * 0.70f - sag * 0.55f,
            neck.z * 0.30f + anchor.z * 0.70f
        };
        out_r2 = {
            t2.x * 0.55f + anchor.x * 0.45f,
            t2.y * 0.55f + (anchor.y - drop) * 0.45f,
            t2.z * 0.55f + anchor.z * 0.45f
        };
    }

    static void resolve_nozzle_capsule(Vec3& mouth, Vec3* vel, Vec3 ax_u, float r,
                                       float body_pad, float floor_pad, float y_cap,
                                       uint32_t scenario_id, float restitution) {
        // Resolve mouth endpoint
        resolve_aperture_wall_baffle(mouth, vel, body_pad, floor_pad, y_cap, scenario_id, restitution, true);
        // Resolve neck endpoint so the full oriented ceramic housing capsule never clips glass/baffle
        const float body_len = sim_abi::APERTURE_BODY_LEN_FACTOR * r;
        const Vec3 neck_orig{mouth.x + ax_u.x * body_len, mouth.y + ax_u.y * body_len, mouth.z + ax_u.z * body_len};
        Vec3 neck = neck_orig;
        resolve_aperture_wall_baffle(neck, vel, body_pad, floor_pad, 0.0f, scenario_id, restitution, true);
        const Vec3 push = neck - neck_orig;
        if (dot3(push, push) > 1.0e-8f) {
            mouth = {mouth.x + push.x, mouth.y + push.y, mouth.z + push.z};
            resolve_aperture_wall_baffle(mouth, vel, body_pad, floor_pad, y_cap, scenario_id, restitution, true);
        }
    }

    static void drape_hose_nodes(Vec3 neck, Vec3& c1, Vec3* v1, Vec3& c2, Vec3* v2, Vec3 anchor,
                                 float hose_pad, uint32_t scenario_id, float restitution) {
        resolve_aperture_wall_baffle(c1, v1, hose_pad, 0.20f, 0.0f, scenario_id, restitution, false);
        resolve_aperture_wall_baffle(c2, v2, hose_pad, 0.20f, 0.0f, scenario_id, restitution, false);
        // Check intermediate curve midpoints so hose physically drapes OVER glass rims & baffle instead of slicing through!
        auto drape_mid = [&](Vec3 a, Vec3 b, Vec3& node_a, Vec3* vel_a, Vec3* node_b, Vec3* vel_b) {
            Vec3 mid{0.5f * (a.x + b.x), 0.5f * (a.y + b.y), 0.5f * (a.z + b.z)};
            const Vec3 mid_orig = mid;
            resolve_aperture_wall_baffle(mid, nullptr, hose_pad, 0.20f, 0.0f, scenario_id, 0.0f, false);
            const Vec3 push = mid - mid_orig;
            if (dot3(push, push) > 1.0e-8f) {
                if (node_b) {
                    node_a = {node_a.x + push.x * 0.75f, node_a.y + push.y * 0.75f, node_a.z + push.z * 0.75f};
                    *node_b = {node_b->x + push.x * 0.75f, node_b->y + push.y * 0.75f, node_b->z + push.z * 0.75f};
                    if (vel_a) *vel_a = *vel_a * 0.85f;
                    if (vel_b) *vel_b = *vel_b * 0.85f;
                } else {
                    node_a = {node_a.x + push.x * 1.15f, node_a.y + push.y * 1.15f, node_a.z + push.z * 1.15f};
                    if (vel_a) *vel_a = *vel_a * 0.85f;
                }
            }
        };
        drape_mid(neck, c1, c1, v1, nullptr, nullptr);
        drape_mid(c1, c2, c1, v1, &c2, v2);
        drape_mid(c2, anchor, c2, v2, nullptr, nullptr);
        resolve_aperture_wall_baffle(c1, v1, hose_pad, 0.20f, 0.0f, scenario_id, restitution, false);
        resolve_aperture_wall_baffle(c2, v2, hose_pad, 0.20f, 0.0f, scenario_id, restitution, false);
    }

    void reset_for_drop(Vec3 target_pos, float r) {
        const Vec3 anchor = fixed_anchor();
        const float y_ceiling = sim_abi::DOMAIN_MAX_Y + 3.2f;
        head_pos = {target_pos.x, y_ceiling, target_pos.z};
        head_vel = {0.0f, -14.0f, 0.0f};
        const Vec3 target_neck{target_pos.x, target_pos.y + sim_abi::APERTURE_BODY_LEN_FACTOR * std::max(r, 0.20f), target_pos.z};
        ctrl1_pos = {
            anchor.x * 0.55f + target_neck.x * 0.45f,
            anchor.y - 0.85f,
            anchor.z * 0.55f + target_neck.z * 0.45f
        };
        ctrl1_vel = {0.0f, -8.0f, 0.0f};
        ctrl2_pos = {
            anchor.x * 0.80f + target_neck.x * 0.20f,
            anchor.y - 0.35f,
            anchor.z * 0.80f + target_neck.z * 0.20f
        };
        ctrl2_vel = {0.0f, -4.5f, 0.0f};
        initialized = true;
    }

    void update_interactive(ToolState& render_tool, ToolState& sim_tool, Vec3 target_hit,
                            uint32_t eff_tool, uint32_t scenario_id, float dt_wall) {
        const Vec3 anchor = fixed_anchor();
        const float r = std::max(render_tool.radius, 0.20f);
        const float body_r = body_radius_for(eff_tool, r);
        const float hose_r = sim_abi::APERTURE_HOSE_TUBE_R_FACTOR * r;
        const float wall_pad = body_r + 0.03f;
        const float hose_pad = hose_r + 0.03f;
        const float floor_pad = 0.04f + 0.14f * r;
        const float y_max_lift = sim_abi::DOMAIN_MAX_Y + 1.55f; // 5.55m - lifts cleanly over 4.0m rim!
        const Vec3 ax_u = aperture_up_axis(eff_tool, render_tool.vel);

        Vec3 clamped_target = target_hit;
        clamped_target.x = std::clamp(clamped_target.x, sim_abi::DOMAIN_MIN_X - 0.80f, sim_abi::DOMAIN_MAX_X + 0.80f);
        clamped_target.y = std::clamp(clamped_target.y, floor_pad, y_max_lift);
        clamped_target.z = std::clamp(clamped_target.z, sim_abi::DOMAIN_MIN_Z - 0.60f, sim_abi::DOMAIN_MAX_Z + 0.60f);

        float stretch = 1.0f;
        if (!initialized) {
            head_pos = clamped_target;
            resolve_nozzle_capsule(head_pos, nullptr, ax_u, r, wall_pad, floor_pad, y_max_lift, scenario_id, 0.0f);
            head_vel = {0.0f, 0.0f, 0.0f};
            const Vec3 neck{
                head_pos.x + ax_u.x * sim_abi::APERTURE_BODY_LEN_FACTOR * r,
                head_pos.y + ax_u.y * sim_abi::APERTURE_BODY_LEN_FACTOR * r,
                head_pos.z + ax_u.z * sim_abi::APERTURE_BODY_LEN_FACTOR * r
            };
            compute_rest_nodes(anchor, neck, ax_u, ctrl1_pos, ctrl2_pos, stretch);
            ctrl1_vel = {0.0f, 0.0f, 0.0f};
            ctrl2_vel = {0.0f, 0.0f, 0.0f};
            drape_hose_nodes(neck, ctrl1_pos, nullptr, ctrl2_pos, nullptr, anchor, hose_pad, scenario_id, 0.0f);
            initialized = true;
        }

        const float dt_s = std::clamp(dt_wall, 1.0f / 240.0f, 0.025f);

        // 8-substep swept continuous 3D wall/baffle collision for BOTH full nozzle capsule AND 2-node elastic hose!
        constexpr int kSubsteps = 8;
        const float dt_sub = dt_s / static_cast<float>(kSubsteps);
        constexpr float kHeadStiff = 240.0f;
        constexpr float kHoseStiff = 70.0f;
        constexpr float kHoseDamp  = 4.8f;
        constexpr float kLinkStiff = 42.0f;

        Vec3 r1{ctrl1_pos}, r2{ctrl2_pos};
        for (int s = 0; s < kSubsteps; ++s) {
            const float head_damp = (head_pos.y < 1.65f && head_pos.x > 0.0f && head_pos.x < sim_abi::DOMAIN_MAX_X) ? 21.0f : 15.0f;
            const Vec3 h_disp = clamped_target - head_pos;
            head_vel = {
                head_vel.x + (h_disp.x * kHeadStiff - head_vel.x * head_damp) * dt_sub,
                head_vel.y + (h_disp.y * kHeadStiff - head_vel.y * head_damp) * dt_sub,
                head_vel.z + (h_disp.z * kHeadStiff - head_vel.z * head_damp) * dt_sub
            };
            head_pos = {
                head_pos.x + head_vel.x * dt_sub,
                head_pos.y + head_vel.y * dt_sub,
                head_pos.z + head_vel.z * dt_sub
            };
            const float y_cap = (head_pos.y <= y_max_lift + 0.05f) ? y_max_lift : 0.0f;
            resolve_nozzle_capsule(head_pos, &head_vel, ax_u, r, wall_pad, floor_pad, y_cap, scenario_id, 0.35f);

            const Vec3 neck{
                head_pos.x + ax_u.x * sim_abi::APERTURE_BODY_LEN_FACTOR * r,
                head_pos.y + ax_u.y * sim_abi::APERTURE_BODY_LEN_FACTOR * r,
                head_pos.z + ax_u.z * sim_abi::APERTURE_BODY_LEN_FACTOR * r
            };
            compute_rest_nodes(anchor, neck, ax_u, r1, r2, stretch);

            const Vec3 d1 = r1 - ctrl1_pos;
            const Vec3 d2 = r2 - ctrl2_pos;
            const Vec3 link = (ctrl2_pos - ctrl1_pos) - (r2 - r1);
            ctrl1_vel = {
                ctrl1_vel.x + (d1.x * kHoseStiff + link.x * kLinkStiff - ctrl1_vel.x * kHoseDamp) * dt_sub,
                ctrl1_vel.y + (d1.y * kHoseStiff + link.y * kLinkStiff - ctrl1_vel.y * kHoseDamp) * dt_sub,
                ctrl1_vel.z + (d1.z * kHoseStiff + link.z * kLinkStiff - ctrl1_vel.z * kHoseDamp) * dt_sub
            };
            ctrl2_vel = {
                ctrl2_vel.x + (d2.x * kHoseStiff - link.x * kLinkStiff - ctrl2_vel.x * kHoseDamp) * dt_sub,
                ctrl2_vel.y + (d2.y * kHoseStiff - link.y * kLinkStiff - ctrl2_vel.y * kHoseDamp) * dt_sub,
                ctrl2_vel.z + (d2.z * kHoseStiff - link.z * kLinkStiff - ctrl2_vel.z * kHoseDamp) * dt_sub
            };
            ctrl1_pos = {ctrl1_pos.x + ctrl1_vel.x * dt_sub, ctrl1_pos.y + ctrl1_vel.y * dt_sub, ctrl1_pos.z + ctrl1_vel.z * dt_sub};
            ctrl2_pos = {ctrl2_pos.x + ctrl2_vel.x * dt_sub, ctrl2_pos.y + ctrl2_vel.y * dt_sub, ctrl2_pos.z + ctrl2_vel.z * dt_sub};

            drape_hose_nodes(neck, ctrl1_pos, &ctrl1_vel, ctrl2_pos, &ctrl2_vel, anchor, hose_pad, scenario_id, 0.25f);
        }

        render_tool.pos[0] = head_pos.x;
        render_tool.pos[1] = head_pos.y;
        render_tool.pos[2] = head_pos.z;
        sim_tool.pos[0] = head_pos.x;
        sim_tool.pos[1] = head_pos.y;
        sim_tool.pos[2] = head_pos.z;
        const bool over_tank_footprint =
            head_pos.x >= sim_abi::DOMAIN_MIN_X + 0.04f && head_pos.x <= sim_abi::DOMAIN_MAX_X - 0.04f &&
            head_pos.z >= sim_abi::DOMAIN_MIN_Z + 0.04f && head_pos.z <= sim_abi::DOMAIN_MAX_Z - 0.04f;
        if (head_pos.y > sim_abi::DOMAIN_MAX_Y + 1.45f || !over_tank_footprint) {
            sim_tool.active = 0u;
            sim_tool.strength = 0.0f;
        }

        const float vel_mag = std::sqrt(dot3(ctrl1_vel, ctrl1_vel));
        const float disp_mag = std::sqrt(dot3(r1 - ctrl1_pos, r1 - ctrl1_pos));
        const float sway_amp = std::clamp(vel_mag * 0.22f + disp_mag * 0.90f, 0.0f, 1.6f);

        auto write_hose = [&](ToolState& dst) {
            dst.hose_anchor[0] = anchor.x;
            dst.hose_anchor[1] = anchor.y;
            dst.hose_anchor[2] = anchor.z;
            dst.hose_anchor[3] = stretch;
            dst.hose_ctrl[0] = ctrl1_pos.x;
            dst.hose_ctrl[1] = ctrl1_pos.y;
            dst.hose_ctrl[2] = ctrl1_pos.z;
            dst.hose_ctrl[3] = sway_amp;
            dst.hose_ctrl_vel[0] = ctrl1_vel.x;
            dst.hose_ctrl_vel[1] = ctrl1_vel.y;
            dst.hose_ctrl_vel[2] = ctrl1_vel.z;
            dst.hose_ctrl_vel[3] = body_r;
            dst.hose_ctrl2[0] = ctrl2_pos.x;
            dst.hose_ctrl2[1] = ctrl2_pos.y;
            dst.hose_ctrl2[2] = ctrl2_pos.z;
            dst.hose_ctrl2[3] = 0.0f;
        };
        write_hose(render_tool);
        write_hose(sim_tool);
    }

    static void fill_headless(ToolState& tool, uint32_t eff_tool, uint32_t scenario_id, float sim_time) {
        const Vec3 anchor = fixed_anchor();
        const float r = std::max(tool.radius, 0.20f);
        const float body_r = body_radius_for(eff_tool, r);
        const float hose_r = sim_abi::APERTURE_HOSE_TUBE_R_FACTOR * r;
        const float wall_pad = body_r + 0.03f;
        const float hose_pad = hose_r + 0.03f;
        const float floor_pad = 0.04f + 0.14f * r;
        const float y_max_lift = sim_abi::DOMAIN_MAX_Y + 1.55f;
        const Vec3 ax_u = aperture_up_axis(eff_tool, tool.vel);

        Vec3 pos{tool.pos[0], tool.pos[1], tool.pos[2]};
        resolve_nozzle_capsule(pos, nullptr, ax_u, r, wall_pad, floor_pad, y_max_lift, scenario_id, 0.0f);
        tool.pos[0] = pos.x;
        tool.pos[1] = pos.y;
        tool.pos[2] = pos.z;

        const Vec3 neck{
            pos.x + ax_u.x * sim_abi::APERTURE_BODY_LEN_FACTOR * r,
            pos.y + ax_u.y * sim_abi::APERTURE_BODY_LEN_FACTOR * r,
            pos.z + ax_u.z * sim_abi::APERTURE_BODY_LEN_FACTOR * r
        };
        Vec3 r1{}, r2{};
        float stretch = 1.0f;
        compute_rest_nodes(anchor, neck, ax_u, r1, r2, stretch);

        const float vx = tool.vel[0];
        const float vz = tool.vel[2];
        const float v_lat = std::hypot(vx, vz);
        const float osc_x = 0.09f * std::sin(sim_time * 9.5f);
        const float osc_y = 0.06f * std::cos(sim_time * 8.2f);
        Vec3 c1{
            r1.x - std::clamp(vx * 0.20f, -0.55f, 0.55f) + osc_x,
            r1.y + osc_y,
            r1.z - std::clamp(vz * 0.20f, -0.55f, 0.55f)
        };
        Vec3 c2{
            r2.x - std::clamp(vx * 0.10f, -0.30f, 0.30f) + 0.5f * osc_x,
            r2.y + 0.5f * osc_y,
            r2.z - std::clamp(vz * 0.10f, -0.30f, 0.30f)
        };
        for (int it = 0; it < 4; ++it) {
            drape_hose_nodes(neck, c1, nullptr, c2, nullptr, anchor, hose_pad, scenario_id, 0.0f);
        }

        const float sway_amp = std::clamp(0.24f + 0.28f * v_lat, 0.15f, 1.35f);
        tool.hose_anchor[0] = anchor.x;
        tool.hose_anchor[1] = anchor.y;
        tool.hose_anchor[2] = anchor.z;
        tool.hose_anchor[3] = stretch;
        tool.hose_ctrl[0] = c1.x;
        tool.hose_ctrl[1] = c1.y;
        tool.hose_ctrl[2] = c1.z;
        tool.hose_ctrl[3] = sway_amp;
        tool.hose_ctrl_vel[0] = 0.65f * vx + 0.09f * 9.5f * std::cos(sim_time * 9.5f);
        tool.hose_ctrl_vel[1] = -0.06f * 8.2f * std::sin(sim_time * 8.2f);
        tool.hose_ctrl_vel[2] = 0.65f * vz;
        tool.hose_ctrl_vel[3] = body_r;
        tool.hose_ctrl2[0] = c2.x;
        tool.hose_ctrl2[1] = c2.y;
        tool.hose_ctrl2[2] = c2.z;
        tool.hose_ctrl2[3] = 0.0f;
    }
};

struct HudUiState {
    bool show_hud = false;
    bool dropdown_open = false;
    bool invert_latched = false;
    bool hose_air = false; // false = WATER (Pour/Pump), true = AIR (Blow/Suck)
    bool dragging_strength = false;
    bool dragging_radius = false;
    bool dragging_particles = false;
    uint32_t hover_id = sim_abi::HUD_HOVER_NONE;
    uint32_t ui_tool = sim_abi::UI_TOOL_STIR; // 0..3: Stir, Vortex, Blast, Hose
    float strength = 1.0f;
    float radius = 0.55f;
    uint32_t dpi_scale_x100 = 100u;
    uint32_t particles = sim_abi::DEFAULT_PARTICLES;
    uint32_t max_particles = sim_abi::PARTICLES_MAX_HARD_CAP;
};

void sync_hud_from_tool_mode(uint32_t tool_mode, uint32_t tool_invert, HudUiState& hud) {
    const uint32_t eff = sim_abi::effective_tool_mode(tool_mode, tool_invert);
    hud.ui_tool = sim_abi::ui_tool_from_internal(eff);
    if (eff == sim_abi::TOOL_AIRJET) {
        hud.hose_air = true;
        hud.invert_latched = false;
    } else if (eff == sim_abi::TOOL_AIR_VAC) {
        hud.hose_air = true;
        hud.invert_latched = true;
    } else if (eff == sim_abi::TOOL_HOSE) {
        hud.hose_air = false;
        hud.invert_latched = false;
    } else if (eff == sim_abi::TOOL_PUMP) {
        hud.hose_air = false;
        hud.invert_latched = true;
    } else {
        hud.invert_latched = (tool_invert != 0u);
    }
}

float hud_particle_norm_from_count(uint32_t n, uint32_t n_max) {
    const double lo = static_cast<double>(sim_abi::PARTICLES_MIN);
    const double hi = std::max(lo * 2.0, static_cast<double>(n_max));
    const double cur = std::clamp(static_cast<double>(n), lo, hi);
    return static_cast<float>(std::clamp(std::log(cur / lo) / std::log(hi / lo), 0.0, 1.0));
}

uint32_t hud_particle_count_from_norm(float t, uint32_t n_max) {
    const double lo = static_cast<double>(sim_abi::PARTICLES_MIN);
    const double hi = std::max(lo * 2.0, static_cast<double>(n_max));
    const double raw = lo * std::pow(hi / lo, static_cast<double>(std::clamp(t, 0.0f, 1.0f)));
    double step = 100000.0;
    if (raw >= 200000000.0)     step = 5000000.0;
    else if (raw >= 50000000.0) step = 2000000.0;
    else if (raw >= 10000000.0) step = 1000000.0;
    else if (raw >= 2000000.0)  step = 250000.0;
    const double snapped = std::round(raw / step) * step;
    return static_cast<uint32_t>(std::clamp(snapped, lo, hi));
}

std::string format_particle_count(uint32_t n) {
    std::ostringstream oss;
    const double m = static_cast<double>(n) * 1.0e-6;
    if (m >= 100.0)      oss << std::fixed << std::setprecision(0) << m << "M";
    else if (m >= 10.0)  oss << std::fixed << std::setprecision(1) << m << "M";
    else                 oss << std::fixed << std::setprecision(2) << m << "M";
    return oss.str();
}

uint32_t hud_hit_test(float mx, float my, const HudUiState& hud) {
    if (!hud.show_hud) return sim_abi::HUD_HOVER_NONE;
    if (hud.dropdown_open &&
        mx >= sim_abi::HUD_INNER_X0 && mx <= sim_abi::HUD_INNER_X1 &&
        my >= sim_abi::HUD_MENU_Y0 && my < sim_abi::HUD_MENU_Y0 + static_cast<float>(sim_abi::UI_TOOL_COUNT) * sim_abi::HUD_MENU_ROW_H) {
        int row = static_cast<int>((my - sim_abi::HUD_MENU_Y0) / sim_abi::HUD_MENU_ROW_H);
        row = std::clamp(row, 0, static_cast<int>(sim_abi::UI_TOOL_COUNT) - 1);
        return sim_abi::HUD_HOVER_ITEM_0 + static_cast<uint32_t>(row);
    }
    if (mx >= sim_abi::HUD_INNER_X0 && mx <= sim_abi::HUD_INNER_X1 &&
        my >= sim_abi::HUD_DROPDOWN_Y0 && my <= sim_abi::HUD_DROPDOWN_Y1) {
        return sim_abi::HUD_HOVER_DROPDOWN;
    }
    if (!hud.dropdown_open) {
        if (mx >= sim_abi::HUD_INNER_X0 && mx <= sim_abi::HUD_INNER_X1 &&
            my >= sim_abi::HUD_STRENGTH_Y0 && my <= sim_abi::HUD_STRENGTH_Y1) {
            return sim_abi::HUD_HOVER_STRENGTH;
        }
        if (mx >= sim_abi::HUD_INNER_X0 && mx <= sim_abi::HUD_INNER_X1 &&
            my >= sim_abi::HUD_RADIUS_Y0 && my <= sim_abi::HUD_RADIUS_Y1) {
            return sim_abi::HUD_HOVER_RADIUS;
        }
        if (mx >= sim_abi::HUD_INNER_X0 && mx <= sim_abi::HUD_INNER_X1 &&
            my >= sim_abi::HUD_INVERT_Y0 && my <= sim_abi::HUD_INVERT_Y1) {
            return sim_abi::HUD_HOVER_INVERT;
        }
        if (mx >= sim_abi::HUD_INNER_X0 && mx <= sim_abi::HUD_INNER_X1 &&
            my >= sim_abi::HUD_MEDIUM_Y0 && my <= sim_abi::HUD_MEDIUM_Y1) {
            return sim_abi::HUD_HOVER_MEDIUM;
        }
        if (mx >= sim_abi::HUD_INNER_X0 && mx <= sim_abi::HUD_INNER_X1 &&
            my >= sim_abi::HUD_PARTICLES_Y0 && my <= sim_abi::HUD_PARTICLES_Y1) {
            return sim_abi::HUD_HOVER_PARTICLES;
        }
    }
    return sim_abi::HUD_HOVER_NONE;
}

bool hud_in_panel(float mx, float my, const HudUiState& hud) {
    if (!hud.show_hud) return false;
    return mx >= sim_abi::HUD_PANEL_X && mx <= sim_abi::HUD_PANEL_X + sim_abi::HUD_PANEL_W &&
           my >= sim_abi::HUD_PANEL_Y && my <= sim_abi::HUD_PANEL_Y + sim_abi::HUD_PANEL_H;
}

float hud_slider_norm_from_x(float mx) {
    return std::clamp((mx - sim_abi::HUD_TRACK_X0) / (sim_abi::HUD_TRACK_X1 - sim_abi::HUD_TRACK_X0), 0.0f, 1.0f);
}

struct OrbitCamera {
    Vec3 target{3.0f, 1.80f, 2.0f};
    float yaw_deg = -22.0f;
    float pitch_deg = 16.0f;
    float distance = 9.2f;
    float fov_deg = 42.0f;
    float near_plane = 0.1f;
    float far_plane = 80.0f;

    Vec3 position() const {
        constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
        float yaw = yaw_deg * kDeg2Rad;
        float pitch = std::clamp(pitch_deg, -82.0f, 82.0f) * kDeg2Rad;
        float cp = std::cos(pitch);
        return {
            target.x + distance * cp * std::sin(yaw),
            target.y + distance * std::sin(pitch),
            target.z + distance * cp * std::cos(yaw)
        };
    }

    // Raycast logical window mouse coords onto camera-facing plane through fluid tank center
    bool raycast_tank_plane(float mx, float my, float win_w, float win_h,
                            Vec3& out_hit, Vec3& out_ray_dir, bool allow_above_rim = false) const {
        constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
        const Vec3 eye = position();
        const Vec3 f = normalize3(target - eye);
        const Vec3 s = normalize3(cross3(f, {0.0f, 1.0f, 0.0f}));
        const Vec3 u = cross3(s, f);

        const float aspect = std::max(win_w, 1.0f) / std::max(win_h, 1.0f);
        const float fy = 1.0f / std::tan(fov_deg * 0.5f * kDeg2Rad);
        const float fx = fy / aspect;

        const float ndc_x = (mx / std::max(win_w, 1.0f)) * 2.0f - 1.0f;
        const float ndc_y = (my / std::max(win_h, 1.0f)) * 2.0f - 1.0f;

        const float vx = ndc_x / fx;
        const float vy = -ndc_y / fy; // Vulkan/SDL Y-down -> +Y_view up
        out_ray_dir = normalize3({
            s.x * vx + u.x * vy + f.x,
            s.y * vx + u.y * vy + f.y,
            s.z * vx + u.z * vy + f.z
        });

        const Vec3 plane_center{3.0f, 1.45f, 2.0f};
        const float denom = std::max(dot3(out_ray_dir, f), 1.0e-4f);
        const float t = dot3(plane_center - eye, f) / denom;
        const Vec3 raw_hit{
            eye.x + out_ray_dir.x * t,
            eye.y + out_ray_dir.y * t,
            eye.z + out_ray_dir.z * t
        };

        if (allow_above_rim) {
            const bool near_tank =
                raw_hit.x >= sim_abi::DOMAIN_MIN_X - 0.85f && raw_hit.x <= sim_abi::DOMAIN_MAX_X + 0.85f &&
                raw_hit.y >= sim_abi::DOMAIN_MIN_Y - 0.40f && raw_hit.y <= sim_abi::DOMAIN_MAX_Y + 1.85f &&
                raw_hit.z >= sim_abi::DOMAIN_MIN_Z - 0.65f && raw_hit.z <= sim_abi::DOMAIN_MAX_Z + 0.65f;
            out_hit.x = std::clamp(raw_hit.x, sim_abi::DOMAIN_MIN_X - 0.60f, sim_abi::DOMAIN_MAX_X + 0.60f);
            out_hit.y = std::clamp(raw_hit.y, sim_abi::DOMAIN_MIN_Y + 0.10f, sim_abi::DOMAIN_MAX_Y + 1.55f);
            out_hit.z = std::clamp(raw_hit.z, sim_abi::DOMAIN_MIN_Z - 0.40f, sim_abi::DOMAIN_MAX_Z + 0.40f);
            return near_tank;
        }

        const bool near_tank =
            raw_hit.x >= sim_abi::DOMAIN_MIN_X - 0.6f && raw_hit.x <= sim_abi::DOMAIN_MAX_X + 0.6f &&
            raw_hit.y >= sim_abi::DOMAIN_MIN_Y - 0.6f && raw_hit.y <= sim_abi::DOMAIN_MAX_Y + 0.6f &&
            raw_hit.z >= sim_abi::DOMAIN_MIN_Z - 0.6f && raw_hit.z <= sim_abi::DOMAIN_MAX_Z + 0.6f;

        out_hit.x = std::clamp(raw_hit.x, sim_abi::DOMAIN_MIN_X + 0.22f, sim_abi::DOMAIN_MAX_X - 0.22f);
        out_hit.y = std::clamp(raw_hit.y, sim_abi::DOMAIN_MIN_Y + 0.22f, sim_abi::DOMAIN_MAX_Y - 0.22f);
        out_hit.z = std::clamp(raw_hit.z, sim_abi::DOMAIN_MIN_Z + 0.22f, sim_abi::DOMAIN_MAX_Z - 0.22f);
        return near_tank;
    }

    void fill_render_ubo(sim_abi::RenderUBO& ubo, uint32_t width, uint32_t height,
                         uint32_t viz_mode, uint32_t scenario_id, uint32_t num_particles,
                         float mass_scale, float sim_time, float pressure_scale, float air_opacity,
                         bool output_is_srgb, float slice_z_norm,
                         const float blast_pos_strength[4],
                         const ToolState& tool,
                         const HudUiState& hud) const {
        constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
        const Vec3 eye = position();
        const Vec3 f = normalize3(target - eye);
        const Vec3 s = normalize3(cross3(f, {0.0f, 1.0f, 0.0f}));
        const Vec3 u = cross3(s, f);

        // Column-major view matrix
        float v[16] = {
            s.x,  u.x, -f.x, 0.0f,
            s.y,  u.y, -f.y, 0.0f,
            s.z,  u.z, -f.z, 0.0f,
            -dot3(s, eye), -dot3(u, eye), dot3(f, eye), 1.0f
        };
        float iv[16] = {
             s.x,  s.y,  s.z, 0.0f,
             u.x,  u.y,  u.z, 0.0f,
            -f.x, -f.y, -f.z, 0.0f,
            eye.x, eye.y, eye.z, 1.0f
        };

        const float aspect = static_cast<float>(width) / static_cast<float>(std::max(height, 1u));
        const float fy = 1.0f / std::tan(fov_deg * 0.5f * kDeg2Rad);
        const float fx = fy / aspect;
        const float a = far_plane / (near_plane - far_plane);
        const float b = (near_plane * far_plane) / (near_plane - far_plane);

        // Vulkan perspective (Y-flipped, Z in [0, 1])
        float p[16] = {
            fx,   0.0f, 0.0f,  0.0f,
            0.0f, -fy,  0.0f,  0.0f,
            0.0f, 0.0f, a,    -1.0f,
            0.0f, 0.0f, b,     0.0f
        };
        float ip[16] = {
            1.0f / fx, 0.0f,       0.0f,  0.0f,
            0.0f,     -1.0f / fy,  0.0f,  0.0f,
            0.0f,      0.0f,       0.0f,  1.0f / b,
            0.0f,      0.0f,      -1.0f,  a / b
        };

        std::memcpy(ubo.view, v, sizeof(v));
        std::memcpy(ubo.proj, p, sizeof(p));
        std::memcpy(ubo.inv_view, iv, sizeof(iv));
        std::memcpy(ubo.inv_proj, ip, sizeof(ip));

        const float focal_y_px = 0.5f * static_cast<float>(height) * fy;
        const float p_scale = std::cbrt(std::max(1.0e-5f, mass_scale));
        const float particle_radius = 0.0165f * std::clamp(p_scale, 0.38f, 2.60f);

        ubo.cam_pos[0] = eye.x;
        ubo.cam_pos[1] = eye.y;
        ubo.cam_pos[2] = eye.z;
        ubo.cam_pos[3] = focal_y_px;

        ubo.domain_min[0] = sim_abi::DOMAIN_MIN_X;
        ubo.domain_min[1] = sim_abi::DOMAIN_MIN_Y;
        ubo.domain_min[2] = sim_abi::DOMAIN_MIN_Z;
        ubo.domain_min[3] = particle_radius;

        ubo.domain_max[0] = sim_abi::DOMAIN_MAX_X;
        ubo.domain_max[1] = sim_abi::DOMAIN_MAX_Y;
        ubo.domain_max[2] = sim_abi::DOMAIN_MAX_Z;
        ubo.domain_max[3] = sim_time;

        ubo.viewport_viz[0] = static_cast<float>(width);
        ubo.viewport_viz[1] = static_cast<float>(height);
        ubo.viewport_viz[2] = static_cast<float>(viz_mode);
        ubo.viewport_viz[3] = static_cast<float>(scenario_id);

        ubo.render_params[0] = pressure_scale;
        ubo.render_params[1] = air_opacity;
        ubo.render_params[2] = output_is_srgb ? 1.0f : 0.0f;
        ubo.render_params[3] = slice_z_norm;

        for (int i = 0; i < 4; ++i) {
            ubo.blast_info[i] = blast_pos_strength[i];
        }

        // Exact tight view-space linear depth bounds of the 6x4x4 tank for 16-bit raster packing
        float z_min = 1.0e9f;
        float z_max = 0.0f;
        const float xs[2] = {sim_abi::DOMAIN_MIN_X, sim_abi::DOMAIN_MAX_X};
        const float ys[2] = {sim_abi::DOMAIN_MIN_Y, sim_abi::DOMAIN_MAX_Y};
        const float zs[2] = {sim_abi::DOMAIN_MIN_Z, sim_abi::DOMAIN_MAX_Z};
        for (int ix = 0; ix < 2; ++ix) {
            for (int iy = 0; iy < 2; ++iy) {
                for (int iz = 0; iz < 2; ++iz) {
                    Vec3 c{xs[ix], ys[iy], zs[iz]};
                    float d = dot3(f, c - eye);
                    z_min = std::min(z_min, d);
                    z_max = std::max(z_max, d);
                }
            }
        }
        z_min = std::max(near_plane, z_min - 0.30f);
        z_max = std::max(z_min + 0.50f, z_max + 0.30f);
        const Vec3 tank_center{
            0.5f * (sim_abi::DOMAIN_MIN_X + sim_abi::DOMAIN_MAX_X),
            0.5f * (sim_abi::DOMAIN_MIN_Y + sim_abi::DOMAIN_MAX_Y),
            0.5f * (sim_abi::DOMAIN_MIN_Z + sim_abi::DOMAIN_MAX_Z)
        };
        ubo.depth_bounds[0] = z_min;
        ubo.depth_bounds[1] = z_max;
        ubo.depth_bounds[2] = 1.0f / (z_max - z_min);
        ubo.depth_bounds[3] = std::max(near_plane, dot3(f, tank_center - eye));

        ubo.tool_pos_radius[0] = tool.pos[0];
        ubo.tool_pos_radius[1] = tool.pos[1];
        ubo.tool_pos_radius[2] = tool.pos[2];
        ubo.tool_pos_radius[3] = tool.radius;
        ubo.tool_vel_strength[0] = tool.vel[0];
        ubo.tool_vel_strength[1] = tool.vel[1];
        ubo.tool_vel_strength[2] = tool.vel[2];
        ubo.tool_vel_strength[3] = tool.strength;
        ubo.tool_params[0] = tool.mode;
        ubo.tool_params[1] = tool.active;
        ubo.tool_params[2] = tool.invert;
        ubo.tool_params[3] = tool.preview;

        const float s_raw = std::clamp(hud.strength, sim_abi::TOOL_STRENGTH_MIN, sim_abi::TOOL_STRENGTH_MAX);
        const float r_raw = std::clamp(hud.radius, sim_abi::TOOL_RADIUS_MIN, sim_abi::TOOL_RADIUS_MAX);
        ubo.hud_values[0] = (s_raw - sim_abi::TOOL_STRENGTH_MIN) / (sim_abi::TOOL_STRENGTH_MAX - sim_abi::TOOL_STRENGTH_MIN);
        ubo.hud_values[1] = s_raw;
        ubo.hud_values[2] = (r_raw - sim_abi::TOOL_RADIUS_MIN) / (sim_abi::TOOL_RADIUS_MAX - sim_abi::TOOL_RADIUS_MIN);
        ubo.hud_values[3] = r_raw;

        uint32_t hflags = 0u;
        if (hud.show_hud)           hflags |= sim_abi::HUD_FLAG_SHOW;
        if (hud.dropdown_open)      hflags |= sim_abi::HUD_FLAG_DROPDOWN;
        if (hud.invert_latched)     hflags |= sim_abi::HUD_FLAG_INVERT;
        if (hud.dragging_strength)  hflags |= sim_abi::HUD_FLAG_DRAG_STRENGTH;
        if (hud.dragging_radius)    hflags |= sim_abi::HUD_FLAG_DRAG_RADIUS;
        if (hud.dragging_particles) hflags |= sim_abi::HUD_FLAG_DRAG_PARTICLES;
        if (hud.hose_air)           hflags |= sim_abi::HUD_FLAG_HOSE_AIR;
        ubo.hud_state[0] = hflags;
        ubo.hud_state[1] = hud.hover_id;
        ubo.hud_state[2] = hud.ui_tool;
        ubo.hud_state[3] = hud.dpi_scale_x100;

        const uint32_t safe_n = std::max(num_particles, 1u);
        const uint32_t safe_max = std::max(hud.max_particles, safe_n);
        const uint32_t t_stride = sim_abi::compute_thick_stride(safe_n);
        const float t_weight = static_cast<float>(t_stride) * mass_scale;
        const uint32_t disp_n = (hud.particles > 0u) ? hud.particles : safe_n;
        ubo.hud_particles[0] = hud_particle_norm_from_count(disp_n, safe_max);
        ubo.hud_particles[1] = static_cast<float>(disp_n);
        ubo.hud_particles[2] = static_cast<float>(safe_max);
        ubo.hud_particles[3] = t_weight;
        ubo.hud_particles_u[0] = safe_n;
        ubo.hud_particles_u[1] = safe_max;
        ubo.hud_particles_u[2] = t_stride - 1u;
        ubo.hud_particles_u[3] = 0u;

        for (int i = 0; i < 4; ++i) {
            ubo.hose_anchor[i]   = tool.hose_anchor[i];
            ubo.hose_ctrl[i]     = tool.hose_ctrl[i];
            ubo.hose_ctrl_vel[i] = tool.hose_ctrl_vel[i];
            ubo.hose_ctrl2[i]    = tool.hose_ctrl2[i];
        }
    }
};

struct AppConfig {
    bool headless = false;
    uint32_t scenario_id = sim_abi::SCENARIO_DAM_CHAMBER;
    uint32_t particles = sim_abi::DEFAULT_PARTICLES;
    uint32_t frames = 120;
    uint32_t width = 1280;
    uint32_t height = 720;
    uint32_t viz_mode = sim_abi::VIZ_COMBINED;
    uint32_t pressure_iters = sim_abi::DEFAULT_MG_CYCLES;
    uint32_t mg_mode = sim_abi::MG_MODE_W1; // v5/v8 default: Variant C (1 L0 + 2x coarse W-cycle)
    uint32_t mg_sweeps = sim_abi::MG_SWEEPS_22CC; // v9 default: L0 2/2, L1 2/2, L2 3/3, L3 4+4
    uint32_t sort_every = sim_abi::DEFAULT_SORT_EVERY; // v9 default: GPU spatial binning every 64 steps (0=off)
    uint32_t sort_shift = sim_abi::DEFAULT_SORT_SHIFT; // v9 default: 2 (4^3 = 49,152 bins); 1 (2^3 = 393,216 bins)
    bool sort_init = false;                            // optional: 1-shot sort right after init_particles
    uint32_t g2p_wg = sim_abi::WG_PARTICLE_X;          // v9 default: 256 (supports 128 or 256)
    bool mg_mode_cli_set = false;
    uint32_t screenshot_every = 0;
    uint32_t stats_every = 1;
    float air_coupling = 1.0f;
    float dt = 1.0f / 120.0f;
    float sor_omega = 1.55f;
    float pressure_scale = 2.0f;
    float air_opacity = 1.55f;
    float slice_z = 0.5f;
    float camera_yaw = -22.0f;
    float camera_pitch = 16.0f;
    float camera_dist = 9.2f;

    // v3.2 Interactive / Headless 3D tool CLI parameters
    uint32_t tool_mode = sim_abi::TOOL_STIR;
    float tool_pos[3] = {3.0f, 1.45f, 2.0f};
    float tool_vel[3] = {0.0f, 0.0f, 0.0f};
    float tool_radius = 0.55f;
    float tool_strength = 0.0f;
    uint32_t tool_invert = 0;
    uint32_t tool_end_frame = 0; // 0 = active all frames; >0 = release tool at frame N
    bool tool_cli_set = false;
    bool tool_pos_set = false;
    bool tool_vel_set = false;
    bool tool_strength_set = false;

    // v3.3 Pure-Shader HUD CLI flags
    bool show_hud = false;
    bool hud_dropdown_open = false;

    // v10 Scheduled headless live particle resampling events (--resample-at frame:count)
    std::unordered_map<uint32_t, uint32_t> resample_schedule;

    std::string out_dir;
    std::string stats_json;
};

const char* scenario_name(uint32_t id) {
    switch (id) {
        case sim_abi::SCENARIO_DAM_CHAMBER:   return "dam_chamber";
        case sim_abi::SCENARIO_AIR_CANNON:    return "air_cannon";
        case sim_abi::SCENARIO_PRESSURE_DROP: return "pressure_drop";
        default:                              return "unknown";
    }
}

const char* viz_name(uint32_t id) {
    switch (id) {
        case sim_abi::VIZ_COMBINED:           return "Combined";
        case sim_abi::VIZ_FLUID_ONLY:         return "Fluid";
        case sim_abi::VIZ_AIR_VOLUME:         return "AirVolume";
        case sim_abi::VIZ_PRESSURE_PARTICLES: return "PressureParticles";
        default:                              return "Unknown";
    }
}

const char* tool_name(uint32_t id, uint32_t invert = 0) {
    switch (id) {
        case sim_abi::TOOL_STIR:    return "Stir";
        case sim_abi::TOOL_AIRJET:  return invert ? "AirVacuum" : "AirBlower";
        case sim_abi::TOOL_VORTEX:  return invert ? "Vortex(CCW)" : "Vortex";
        case sim_abi::TOOL_BLAST:   return invert ? "Suction" : "Blast";
        case sim_abi::TOOL_HOSE:    return invert ? "Pump" : "Hose";
        case sim_abi::TOOL_PUMP:    return invert ? "Hose" : "Pump";
        case sim_abi::TOOL_AIR_VAC: return invert ? "AirBlower" : "AirVacuum";
        default:                    return "Unknown";
    }
}

uint32_t parse_tool(const std::string& s) {
    if (s == "0" || s == "stir" || s == "paddle")                                    return sim_abi::TOOL_STIR;
    if (s == "1" || s == "airjet" || s == "jet" || s == "airblower" || s == "blower") return sim_abi::TOOL_AIRJET;
    if (s == "2" || s == "vortex" || s == "spin")                                    return sim_abi::TOOL_VORTEX;
    if (s == "3" || s == "blast" || s == "suction")                                  return sim_abi::TOOL_BLAST;
    if (s == "4" || s == "hose" || s == "inflow" || s == "add")                      return sim_abi::TOOL_HOSE;
    if (s == "5" || s == "pump" || s == "drain" || s == "remove")                    return sim_abi::TOOL_PUMP;
    if (s == "6" || s == "airvac" || s == "airvacuum" || s == "vacuum" || s == "vac") return sim_abi::TOOL_AIR_VAC;
    throw std::runtime_error("Unknown tool mode: " + s);
}

uint32_t parse_mg_mode(const std::string& s) {
    if (s == "v1" || s == "0") return sim_abi::MG_MODE_V1;
    if (s == "w1" || s == "1") return sim_abi::MG_MODE_W1;
    if (s == "v2" || s == "2") return sim_abi::MG_MODE_V2;
    throw std::runtime_error("Unknown --mg-mode (expected v1|w1|v2): " + s);
}

const char* mg_mode_name(uint32_t m) {
    switch (m) {
        case sim_abi::MG_MODE_V1: return "v1";
        case sim_abi::MG_MODE_W1: return "w1";
        default:                  return "v2";
    }
}

uint32_t parse_mg_sweeps(const std::string& s) {
    if (s == "33")    return sim_abi::MG_SWEEPS_33;
    if (s == "23")    return sim_abi::MG_SWEEPS_23;
    if (s == "22")    return sim_abi::MG_SWEEPS_22;
    if (s == "22c")   return sim_abi::MG_SWEEPS_22C;
    if (s == "22cc")  return sim_abi::MG_SWEEPS_22CC;
    if (s == "22cc6") return sim_abi::MG_SWEEPS_22CC6;
    throw std::runtime_error("Unknown --mg-sweeps (expected 33|23|22|22c|22cc|22cc6): " + s);
}

const char* mg_sweeps_name(uint32_t m) {
    switch (m) {
        case sim_abi::MG_SWEEPS_33:    return "33";
        case sim_abi::MG_SWEEPS_23:    return "23";
        case sim_abi::MG_SWEEPS_22:    return "22";
        case sim_abi::MG_SWEEPS_22C:   return "22c";
        case sim_abi::MG_SWEEPS_22CC:  return "22cc";
        case sim_abi::MG_SWEEPS_22CC6: return "22cc6";
        default:                       return "22cc";
    }
}

void parse_vec3_csv(const std::string& s, float out[3]) {
    std::stringstream ss(s);
    std::string tok;
    for (int i = 0; i < 3; ++i) {
        if (!std::getline(ss, tok, ',')) {
            throw std::runtime_error("Expected x,y,z vector, got: " + s);
        }
        out[i] = std::stof(tok);
    }
}

uint32_t parse_scenario(const std::string& s) {
    if (s == "0" || s == "dam_chamber")   return sim_abi::SCENARIO_DAM_CHAMBER;
    if (s == "1" || s == "air_cannon")    return sim_abi::SCENARIO_AIR_CANNON;
    if (s == "2" || s == "pressure_drop") return sim_abi::SCENARIO_PRESSURE_DROP;
    throw std::runtime_error("Unknown scenario: " + s);
}

void print_usage(const char* prog) {
    std::cout
        << "Usage: " << prog << " [options]\n"
        << "  --headless                       Run offscreen without window\n"
        << "  --scenario <name|0|1|2>          dam_chamber | air_cannon | pressure_drop\n"
        << "  --particles <N>                  Particle count (default 8000000)\n"
        << "  --frames <N>                     Number of frames in headless mode (default 120)\n"
        << "  --width <W> --height <H>         Resolution (default 1280x720)\n"
        << "  --viz <0|1|2|3>                  0:Combined 1:Fluid 2:AirVolume 3:PressureParticles\n"
        << "  --air-coupling <float>           Fluid-air coupling strength (default 1.0)\n"
        << "  --mg-mode <v1|w1|v2>             Multigrid schedule: v1(14d) | w1(24d,default) | v2(28d)\n"
        << "  --mg-sweeps <33|23|22|22c|22cc|22cc6>  MG sweep schedule (default 22cc)\n"
        << "  --sort-every <K>                 Periodic GPU spatial binning every K steps (0=off, default 64)\n"
        << "  --sort-shift <1|2>               Bin brick size: 2=4^3 (49k bins, default), 1=2^3 (393k bins)\n"
        << "  --sort-init                      Run 1-shot GPU spatial sort immediately after init_particles\n"
        << "  --g2p-wg <128|256>               g2p_advect workgroup size (default 256)\n"
        << "  --pressure-iters <int>           Legacy V-cycle count when --mg-mode v2 (default 2)\n"
        << "  --stats-every <K>                Run GPU stats_reduce every K frames (0=off, default 1)\n"
        << "  --dt <float>                     Simulation timestep in seconds (default 0.008333)\n"
        << "  --screenshot-every <K>           Save PNG every K frames (headless)\n"
        << "  --out-dir <dir>                  Output directory for PNG screenshots\n"
        << "  --stats-json <path>              Write per-frame telemetry & GPU timings JSON\n"
        << "  --camera-yaw <deg>               Initial camera yaw degrees\n"
        << "  --camera-pitch <deg>             Initial camera pitch degrees\n"
        << "  --camera-dist <float>            Initial camera orbit distance\n"
        << "  --slice-z <0..1>                 Midplane cross-section Z for viz 2 (default 0.5)\n"
        << "  --pressure-scale <float>         Air pressure visualization scale kPa (default 2.0)\n"
        << "  --air-opacity <float>            Air volume visualization opacity (default 1.55)\n"
        << "  --tool <0..6|stir|airblower|vortex|blast|hose|pump|airvac>  Interactive 3D tool mode\n"
        << "  --tool-pos <x,y,z>               3D tool world position inside tank\n"
        << "  --tool-vel <vx,vy,vz>            3D tool velocity (stir) or ray dir (airjet)\n"
        << "  --tool-radius <float>            3D tool brush radius in meters (default 0.55)\n"
        << "  --tool-strength <float>          3D tool strength (0=inactive, default 1.0 if --tool set)\n"
        << "  --tool-invert <0|1>              Invert tool (Suction for Blast / reverse Vortex)\n"
        << "  --tool-end-frame <N>             Release headless tool at frame N (0=all frames)\n"
        << "  --show-hud                       Show top-left tool HUD panel in headless mode\n"
        << "  --hud-dropdown-open              Render top-left tool dropdown expanded (implies --show-hud)\n"
        << "  --resample-at <frame:count>      Live GPU particle resample at headless frame (repeatable)\n";
}

AppConfig parse_args(int argc, char** argv) {
    AppConfig cfg;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](const char* flag) -> std::string {
            if (i + 1 >= argc) throw std::runtime_error(std::string("Missing value for ") + flag);
            return argv[++i];
        };
        if (a == "--help" || a == "-h") {
            print_usage(argv[0]);
            std::exit(0);
        } else if (a == "--headless") {
            cfg.headless = true;
        } else if (a == "--scenario") {
            cfg.scenario_id = parse_scenario(need("--scenario"));
        } else if (a == "--particles") {
            cfg.particles = static_cast<uint32_t>(std::stoul(need("--particles")));
        } else if (a == "--frames") {
            cfg.frames = static_cast<uint32_t>(std::stoul(need("--frames")));
        } else if (a == "--width") {
            cfg.width = static_cast<uint32_t>(std::stoul(need("--width")));
        } else if (a == "--height") {
            cfg.height = static_cast<uint32_t>(std::stoul(need("--height")));
        } else if (a == "--viz") {
            cfg.viz_mode = static_cast<uint32_t>(std::stoul(need("--viz"))) % 4u;
        } else if (a == "--air-coupling") {
            cfg.air_coupling = std::stof(need("--air-coupling"));
        } else if (a == "--mg-mode") {
            cfg.mg_mode = parse_mg_mode(need("--mg-mode"));
            cfg.mg_mode_cli_set = true;
        } else if (a == "--mg-sweeps") {
            cfg.mg_sweeps = parse_mg_sweeps(need("--mg-sweeps"));
        } else if (a == "--sort-every") {
            cfg.sort_every = static_cast<uint32_t>(std::stoul(need("--sort-every")));
        } else if (a == "--sort-shift") {
            uint32_t s = static_cast<uint32_t>(std::stoul(need("--sort-shift")));
            if (s != 1u && s != 2u) throw std::runtime_error("Unknown --sort-shift (expected 1 or 2)");
            cfg.sort_shift = s;
        } else if (a == "--sort-init") {
            cfg.sort_init = true;
        } else if (a == "--g2p-wg") {
            uint32_t w = static_cast<uint32_t>(std::stoul(need("--g2p-wg")));
            if (w != 128u && w != 256u) throw std::runtime_error("Unknown --g2p-wg (expected 128 or 256)");
            cfg.g2p_wg = w;
        } else if (a == "--pressure-iters") {
            cfg.pressure_iters = static_cast<uint32_t>(std::stoul(need("--pressure-iters")));
            if (!cfg.mg_mode_cli_set && cfg.pressure_iters == 1u) {
                cfg.mg_mode = sim_abi::MG_MODE_V1;
            } else if (!cfg.mg_mode_cli_set && cfg.pressure_iters > 2u) {
                cfg.mg_mode = sim_abi::MG_MODE_V2;
            }
        } else if (a == "--stats-every") {
            cfg.stats_every = static_cast<uint32_t>(std::stoul(need("--stats-every")));
        } else if (a == "--dt") {
            cfg.dt = std::stof(need("--dt"));
        } else if (a == "--sor-omega") {
            cfg.sor_omega = std::stof(need("--sor-omega"));
        } else if (a == "--screenshot-every") {
            cfg.screenshot_every = static_cast<uint32_t>(std::stoul(need("--screenshot-every")));
        } else if (a == "--out-dir") {
            cfg.out_dir = need("--out-dir");
        } else if (a == "--stats-json") {
            cfg.stats_json = need("--stats-json");
        } else if (a == "--camera-yaw") {
            cfg.camera_yaw = std::stof(need("--camera-yaw"));
        } else if (a == "--camera-pitch") {
            cfg.camera_pitch = std::stof(need("--camera-pitch"));
        } else if (a == "--camera-dist") {
            cfg.camera_dist = std::stof(need("--camera-dist"));
        } else if (a == "--slice-z") {
            cfg.slice_z = std::clamp(std::stof(need("--slice-z")), 0.02f, 0.98f);
        } else if (a == "--pressure-scale") {
            cfg.pressure_scale = std::stof(need("--pressure-scale"));
        } else if (a == "--air-opacity") {
            cfg.air_opacity = std::stof(need("--air-opacity"));
        } else if (a == "--tool") {
            cfg.tool_mode = parse_tool(need("--tool"));
            cfg.tool_cli_set = true;
        } else if (a == "--tool-pos") {
            parse_vec3_csv(need("--tool-pos"), cfg.tool_pos);
            cfg.tool_pos_set = true;
        } else if (a == "--tool-vel") {
            parse_vec3_csv(need("--tool-vel"), cfg.tool_vel);
            cfg.tool_vel_set = true;
        } else if (a == "--tool-radius") {
            cfg.tool_radius = std::clamp(std::stof(need("--tool-radius")), 0.15f, 2.0f);
        } else if (a == "--tool-strength") {
            cfg.tool_strength = std::max(0.0f, std::stof(need("--tool-strength")));
            cfg.tool_strength_set = true;
        } else if (a == "--tool-invert") {
            cfg.tool_invert = static_cast<uint32_t>(std::stoul(need("--tool-invert"))) != 0u ? 1u : 0u;
        } else if (a == "--tool-end-frame") {
            cfg.tool_end_frame = static_cast<uint32_t>(std::stoul(need("--tool-end-frame")));
        } else if (a == "--show-hud") {
            cfg.show_hud = true;
        } else if (a == "--hud-dropdown-open") {
            cfg.show_hud = true;
            cfg.hud_dropdown_open = true;
        } else if (a == "--resample-at") {
            const std::string spec = need("--resample-at");
            const auto colon = spec.find(':');
            if (colon == std::string::npos) {
                throw std::runtime_error("Expected --resample-at <frame:count>, got: " + spec);
            }
            const uint32_t ev_frame = static_cast<uint32_t>(std::stoul(spec.substr(0, colon)));
            const uint32_t ev_count = static_cast<uint32_t>(std::stoul(spec.substr(colon + 1)));
            cfg.resample_schedule[ev_frame] = ev_count;
        } else if (a.rfind("-psn_", 0) == 0) {
            // macOS LaunchServices process serial number argument when launched from Finder
            continue;
        } else {
            throw std::runtime_error("Unknown CLI argument: " + a);
        }
    }
    if (cfg.tool_cli_set && !cfg.tool_strength_set) {
        cfg.tool_strength = 1.0f;
    }
    if (cfg.tool_cli_set && !cfg.tool_pos_set) {
        const uint32_t eff = sim_abi::effective_tool_mode(cfg.tool_mode, cfg.tool_invert);
        if (eff == sim_abi::TOOL_HOSE || eff == sim_abi::TOOL_AIRJET) {
            cfg.tool_pos[0] = 3.0f; cfg.tool_pos[1] = 2.45f; cfg.tool_pos[2] = 2.0f;
        } else if (eff == sim_abi::TOOL_AIR_VAC) {
            cfg.tool_pos[0] = (cfg.scenario_id == sim_abi::SCENARIO_DAM_CHAMBER) ? 4.85f : 3.0f;
            cfg.tool_pos[1] = 2.55f;
            cfg.tool_pos[2] = 2.0f;
        } else if (eff == sim_abi::TOOL_PUMP) {
            cfg.tool_pos[0] = 3.0f; cfg.tool_pos[1] = 1.05f; cfg.tool_pos[2] = 2.0f;
        }
    }
    if (cfg.tool_cli_set && !cfg.tool_vel_set) {
        const uint32_t eff = sim_abi::effective_tool_mode(cfg.tool_mode, cfg.tool_invert);
        if (eff == sim_abi::TOOL_STIR) {
            cfg.tool_vel[0] = 6.0f; cfg.tool_vel[1] = 0.0f; cfg.tool_vel[2] = 0.0f;
        } else if (eff == sim_abi::TOOL_AIRJET) {
            cfg.tool_vel[0] = 0.3192252f; cfg.tool_vel[1] = -0.9476789f; cfg.tool_vel[2] = 0.0f;
        } else if (eff == sim_abi::TOOL_HOSE) {
            cfg.tool_vel[0] = 0.24f; cfg.tool_vel[1] = -0.9707729f; cfg.tool_vel[2] = 0.0f;
        } else if (eff == sim_abi::TOOL_PUMP || eff == sim_abi::TOOL_AIR_VAC) {
            cfg.tool_vel[0] = 0.0f; cfg.tool_vel[1] = -0.95f; cfg.tool_vel[2] = 0.0f;
        }
    }
    return cfg;
}

struct FrameTelemetry {
    uint32_t frame = 0;
    double sim_time = 0.0;
    uint32_t active_particles = 0;
    uint32_t nan_count = 0;
    uint32_t inf_count = 0;
    uint32_t oob_count = 0;
    double min_speed = 0.0;
    double max_speed = 0.0;
    double avg_speed = 0.0;
    double total_ke = 0.0;
    double mean_ke = 0.0;
    double com[3] = {0.0, 0.0, 0.0};

    uint32_t air_cell_count = 0;
    uint32_t fluid_cell_count = 0;
    double min_air_pressure = 0.0;
    double max_air_pressure = 0.0;
    double mean_air_pressure = 0.0;
    double mean_abs_air_pressure = 0.0;
    double max_air_compression = 0.0;
    double max_air_speed = 0.0;
    double air_ke = 0.0;

    GpuPassTimingsMs gpu_ms{};
};

FrameTelemetry decode_telemetry(uint32_t frame, double sim_time,
                                const sim_abi::SimStats& s, const GpuPassTimingsMs& t) {
    FrameTelemetry ft{};
    ft.frame = frame;
    ft.sim_time = sim_time;
    ft.active_particles = s.active_particles;
    ft.nan_count = s.nan_count;
    ft.inf_count = s.inf_count;
    ft.oob_count = s.oob_count;

    const double n_p = std::max(1.0, static_cast<double>(s.active_particles));
    ft.min_speed = (s.active_particles > 0 && s.min_speed_fp != 0x7FFFFFFF)
                       ? static_cast<double>(s.min_speed_fp) / sim_abi::STATS_SPEED_SCALE
                       : 0.0;
    ft.max_speed = static_cast<double>(s.max_speed_fp) / sim_abi::STATS_SPEED_SCALE;
    ft.avg_speed = sim_abi::decode_u64(s.speed_sum_lo, s.speed_sum_hi) / (sim_abi::STATS_SUM_SCALE * n_p);
    ft.total_ke  = sim_abi::decode_u64(s.ke_sum_lo, s.ke_sum_hi) / sim_abi::STATS_KE_SCALE;
    ft.mean_ke   = ft.total_ke / n_p;
    ft.com[0]    = sim_abi::decode_u64(s.com_x_lo, s.com_x_hi) / (sim_abi::STATS_SUM_SCALE * n_p);
    ft.com[1]    = sim_abi::decode_u64(s.com_y_lo, s.com_y_hi) / (sim_abi::STATS_SUM_SCALE * n_p);
    ft.com[2]    = sim_abi::decode_u64(s.com_z_lo, s.com_z_hi) / (sim_abi::STATS_SUM_SCALE * n_p);

    ft.air_cell_count = s.air_cell_count;
    ft.fluid_cell_count = s.fluid_cell_count;
    const double n_air = std::max(1.0, static_cast<double>(s.air_cell_count));
    ft.min_air_pressure = (s.air_cell_count > 0 && s.min_air_pressure_fp != 0x7FFFFFFF)
                              ? static_cast<double>(s.min_air_pressure_fp) / sim_abi::STATS_PRESSURE_SCALE
                              : 0.0;
    ft.max_air_pressure = (s.air_cell_count > 0 && s.max_air_pressure_fp != -0x7FFFFFFF)
                              ? static_cast<double>(s.max_air_pressure_fp) / sim_abi::STATS_PRESSURE_SCALE
                              : 0.0;
    const double p_pos = sim_abi::decode_u64(s.air_p_pos_lo, s.air_p_pos_hi);
    const double p_neg = sim_abi::decode_u64(s.air_p_neg_lo, s.air_p_neg_hi);
    const double p_abs = sim_abi::decode_u64(s.air_p_abs_lo, s.air_p_abs_hi);
    ft.mean_air_pressure     = (p_pos - p_neg) / (sim_abi::STATS_PRESSURE_SCALE * n_air);
    ft.mean_abs_air_pressure = p_abs / (sim_abi::STATS_PRESSURE_SCALE * n_air);
    ft.max_air_compression   = (s.max_air_compression_fp != -0x7FFFFFFF)
                                   ? static_cast<double>(s.max_air_compression_fp) / sim_abi::STATS_PRESSURE_SCALE
                                   : 0.0;
    ft.max_air_speed = static_cast<double>(s.max_air_speed_fp) / sim_abi::STATS_SUM_SCALE;
    ft.air_ke        = sim_abi::decode_u64(s.air_ke_lo, s.air_ke_hi) / sim_abi::STATS_KE_SCALE;
    ft.gpu_ms = t;
    return ft;
}

void write_stats_json(const std::string& path, const VkContext& ctx,
                      const AppConfig& cfg, const std::vector<FrameTelemetry>& history,
                      double wall_total_ms) {
    std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path());
    }
    std::ofstream f(path);
    if (!f) {
        throw std::runtime_error("Failed to open stats JSON path: " + path);
    }

    double sum_sim = 0.0, sum_ren = 0.0, sum_tot = 0.0;
    for (const auto& ft : history) {
        sum_sim += ft.gpu_ms.sim_total;
        sum_ren += ft.gpu_ms.render_total;
        sum_tot += ft.gpu_ms.frame_total;
    }
    const double cnt = std::max(1.0, static_cast<double>(history.size()));
    const double avg_sim = sum_sim / cnt;
    const double avg_ren = sum_ren / cnt;
    const double avg_tot = sum_tot / cnt;
    const double fps = (avg_tot > 1e-6) ? (1000.0 / avg_tot) : 0.0;
    const double wall_avg_ms = wall_total_ms / cnt;
    const double wall_fps = (wall_avg_ms > 1e-6) ? (1000.0 / wall_avg_ms) : 0.0;

    f << std::fixed << std::setprecision(6);
    f << "{\n";
    f << "  \"device\": \"" << ctx.device_name() << "\",\n";
    f << "  \"driver\": \"" << ctx.driver_info() << "\",\n";
    f << "  \"scenario\": \"" << scenario_name(cfg.scenario_id) << "\",\n";
    f << "  \"scenario_id\": " << cfg.scenario_id << ",\n";
    f << "  \"particles\": " << cfg.particles << ",\n";
    f << "  \"grid\": [" << sim_abi::GRID_X << ", " << sim_abi::GRID_Y << ", " << sim_abi::GRID_Z << "],\n";
    f << "  \"width\": " << cfg.width << ",\n";
    f << "  \"height\": " << cfg.height << ",\n";
    f << "  \"viz_mode\": " << cfg.viz_mode << ",\n";
    f << "  \"air_coupling\": " << cfg.air_coupling << ",\n";
    f << "  \"dt\": " << cfg.dt << ",\n";
    f << "  \"pressure_iters\": " << cfg.pressure_iters << ",\n";
    f << "  \"mg_mode\": \"" << mg_mode_name(cfg.mg_mode) << "\",\n";
    f << "  \"mg_sweeps\": \"" << mg_sweeps_name(cfg.mg_sweeps) << "\",\n";
    f << "  \"sort_every\": " << cfg.sort_every << ",\n";
    f << "  \"sort_shift\": " << cfg.sort_shift << ",\n";
    f << "  \"sort_init\": " << (cfg.sort_init ? "true" : "false") << ",\n";
    f << "  \"g2p_wg\": " << cfg.g2p_wg << ",\n";
    f << "  \"frames\": [\n";
    for (size_t i = 0; i < history.size(); ++i) {
        const auto& ft = history[i];
        f << "    {\n";
        f << "      \"frame\": " << ft.frame << ",\n";
        f << "      \"sim_time\": " << ft.sim_time << ",\n";
        f << "      \"active_particles\": " << ft.active_particles << ",\n";
        f << "      \"nan_count\": " << ft.nan_count << ",\n";
        f << "      \"inf_count\": " << ft.inf_count << ",\n";
        f << "      \"oob_count\": " << ft.oob_count << ",\n";
        f << "      \"min_speed\": " << ft.min_speed << ",\n";
        f << "      \"max_speed\": " << ft.max_speed << ",\n";
        f << "      \"avg_speed\": " << ft.avg_speed << ",\n";
        f << "      \"total_kinetic_energy\": " << ft.total_ke << ",\n";
        f << "      \"mean_kinetic_energy\": " << ft.mean_ke << ",\n";
        f << "      \"com\": [" << ft.com[0] << ", " << ft.com[1] << ", " << ft.com[2] << "],\n";
        f << "      \"air_cell_count\": " << ft.air_cell_count << ",\n";
        f << "      \"fluid_cell_count\": " << ft.fluid_cell_count << ",\n";
        f << "      \"min_air_pressure\": " << ft.min_air_pressure << ",\n";
        f << "      \"max_air_pressure\": " << ft.max_air_pressure << ",\n";
        f << "      \"mean_air_pressure\": " << ft.mean_air_pressure << ",\n";
        f << "      \"mean_abs_air_pressure\": " << ft.mean_abs_air_pressure << ",\n";
        f << "      \"max_air_compression\": " << ft.max_air_compression << ",\n";
        f << "      \"max_air_speed\": " << ft.max_air_speed << ",\n";
        f << "      \"air_kinetic_energy\": " << ft.air_ke << ",\n";
        f << "      \"gpu_ms\": {\n";
        f << "        \"grid_clear\": " << ft.gpu_ms.grid_clear << ",\n";
        f << "        \"p2g\": " << ft.gpu_ms.p2g << ",\n";
        f << "        \"grid_normalize_air\": " << ft.gpu_ms.grid_normalize_air << ",\n";
        f << "        \"pressure_divergence\": " << ft.gpu_ms.pressure_divergence << ",\n";
        f << "        \"pressure_solve\": " << ft.gpu_ms.pressure_solve << ",\n";
        f << "        \"grid_project_couple\": " << ft.gpu_ms.grid_project_couple << ",\n";
        f << "        \"g2p_advect\": " << ft.gpu_ms.g2p_advect << ",\n";
        f << "        \"stats_reduce\": " << ft.gpu_ms.stats_reduce << ",\n";
        f << "        \"sim_total\": " << ft.gpu_ms.sim_total << ",\n";
        f << "        \"pack_volume\": " << ft.gpu_ms.pack_volume << ",\n";
        f << "        \"particle_splat\": " << ft.gpu_ms.particle_splat << ",\n";
        f << "        \"particle_thickness\": " << ft.gpu_ms.particle_thickness << ",\n";
        f << "        \"depth_smooth\": " << ft.gpu_ms.depth_smooth << ",\n";
        f << "        \"air_raymarch\": " << ft.gpu_ms.air_raymarch << ",\n";
        f << "        \"fluid_composite\": " << ft.gpu_ms.fluid_composite << ",\n";
        f << "        \"render_total\": " << ft.gpu_ms.render_total << ",\n";
        f << "        \"frame_total\": " << ft.gpu_ms.frame_total << "\n";
        f << "      }\n";
        f << "    }" << (i + 1 < history.size() ? "," : "") << "\n";
    }
    f << "  ],\n";
    f << "  \"summary\": {\n";
    f << "    \"total_frames\": " << history.size() << ",\n";
    f << "    \"avg_sim_ms\": " << avg_sim << ",\n";
    f << "    \"avg_render_ms\": " << avg_ren << ",\n";
    f << "    \"avg_frame_ms\": " << avg_tot << ",\n";
    f << "    \"sustained_fps\": " << fps << ",\n";
    f << "    \"wall_avg_frame_ms\": " << wall_avg_ms << ",\n";
    f << "    \"wall_fps\": " << wall_fps << "\n";
    f << "  }\n";
    f << "}\n";
}

sim_abi::SimUBO make_sim_ubo(const AppConfig& cfg, uint32_t frame_idx, float sim_time,
                             float mass_scale, bool interactive_blast, float blast_strength,
                             const OrbitCamera& cam, const ToolState& tool) {
    sim_abi::SimUBO ubo{};
    ubo.num_particles = cfg.particles;
    ubo.frame_idx = frame_idx;
    ubo.scenario_id = cfg.scenario_id;
    ubo.flags = 1u;
    ubo.dt = cfg.dt;
    ubo.sim_time = sim_time;
    ubo.air_coupling_strength = cfg.air_coupling;
    ubo.gravity = -9.81f;

    if (interactive_blast) {
        // Aim interactive pneumatic blast from above/front toward tank center
        const Vec3 eye = cam.position();
        const Vec3 aim_dir = normalize3(cam.target - eye);
        ubo.blast_pos_strength[0] = std::clamp(cam.target.x - aim_dir.x * 1.4f, 0.4f, 5.6f);
        ubo.blast_pos_strength[1] = 3.55f;
        ubo.blast_pos_strength[2] = std::clamp(cam.target.z - aim_dir.z * 0.8f, 0.4f, 3.6f);
        ubo.blast_pos_strength[3] = std::clamp(blast_strength, 0.2f, 3.0f);

        Vec3 dir = normalize3({aim_dir.x * 0.35f, -0.92f, aim_dir.z * 0.35f});
        ubo.blast_dir_radius[0] = dir.x;
        ubo.blast_dir_radius[1] = dir.y;
        ubo.blast_dir_radius[2] = dir.z;
        ubo.blast_dir_radius[3] = 0.48f;
    } else {
        ubo.blast_pos_strength[0] = sim_abi::CANNON_NOZZLE_POS[0];
        ubo.blast_pos_strength[1] = sim_abi::CANNON_NOZZLE_POS[1];
        ubo.blast_pos_strength[2] = sim_abi::CANNON_NOZZLE_POS[2];
        ubo.blast_pos_strength[3] = 0.0f;
        ubo.blast_dir_radius[0] = sim_abi::CANNON_NOZZLE_DIR[0];
        ubo.blast_dir_radius[1] = sim_abi::CANNON_NOZZLE_DIR[1];
        ubo.blast_dir_radius[2] = sim_abi::CANNON_NOZZLE_DIR[2];
        ubo.blast_dir_radius[3] = sim_abi::CANNON_NOZZLE_RADIUS;
    }

    ubo.tool_pos_radius[0] = tool.pos[0];
    ubo.tool_pos_radius[1] = tool.pos[1];
    ubo.tool_pos_radius[2] = tool.pos[2];
    ubo.tool_pos_radius[3] = tool.radius;
    ubo.tool_vel_strength[0] = tool.vel[0];
    ubo.tool_vel_strength[1] = tool.vel[1];
    ubo.tool_vel_strength[2] = tool.vel[2];
    ubo.tool_vel_strength[3] = tool.strength;
    ubo.tool_params[0] = tool.mode;
    ubo.tool_params[1] = tool.active;
    ubo.tool_params[2] = tool.invert;
    ubo.tool_params[3] = tool.preview;

    const uint32_t safe_n = std::max(cfg.particles, 1u);
    const uint32_t t_stride = sim_abi::compute_thick_stride(safe_n);
    ubo.mass_scale = mass_scale;
    ubo.thick_weight_scale = static_cast<float>(t_stride) * mass_scale;
    ubo.thick_mask = t_stride - 1u;
    ubo.particle_spacing = 0.0175f * std::cbrt(std::max(1.0e-5f, mass_scale));
    for (int i = 0; i < 4; ++i) {
        ubo.hose_anchor[i]   = tool.hose_anchor[i];
        ubo.hose_ctrl[i]     = tool.hose_ctrl[i];
        ubo.hose_ctrl_vel[i] = tool.hose_ctrl_vel[i];
        ubo.hose_ctrl2[i]    = tool.hose_ctrl2[i];
    }
    return ubo;
}

int run_headless(AppConfig cfg) {
    VkContext ctx;
    ctx.init(true, {});

    const uint32_t max_n = ctx.max_supported_particles();
    cfg.particles = std::clamp(cfg.particles, sim_abi::PARTICLES_MIN, max_n);

    std::cout << "[Vulkan] Device: " << ctx.device_name()
              << " (" << ctx.driver_info() << ")"
              << " | N=" << cfg.particles
              << " (max=" << max_n << ")"
              << " | Grid=" << sim_abi::GRID_X << "x" << sim_abi::GRID_Y << "x" << sim_abi::GRID_Z
              << " | Scenario=" << scenario_name(cfg.scenario_id)
              << " | Viz=" << cfg.viz_mode
              << " | AirCoupling=" << cfg.air_coupling << "\n";

    SimPipeline sim;
    cfg.particles = std::clamp(cfg.particles, sim_abi::PARTICLES_MIN, ctx.max_supported_particles());
    sim.init(ctx, cfg.particles);

    Renderer renderer;
    renderer.init_headless(ctx, sim.sim_set_layout(), cfg.width, cfg.height);
    sim.init_g2p_pipeline(renderer.raster_set_layout());

    OrbitCamera cam;
    cam.yaw_deg = cfg.camera_yaw;
    cam.pitch_deg = cfg.camera_pitch;
    cam.distance = cfg.camera_dist;

    if (!cfg.out_dir.empty()) {
        std::filesystem::create_directories(cfg.out_dir);
    }

    ToolState idle_tool{};
    sim_abi::SimUBO init_ubo = make_sim_ubo(cfg, 0, 0.0f, sim.mass_scale(), false, 1.0f, cam, idle_tool);
    sim.reset(init_ubo, cfg.sort_init, cfg.sort_shift);

    // 2-frame-in-flight double-buffered command buffers & fences (zero CPU-GPU submission bubble)
    VkCommandBufferAllocateInfo cb_ai{};
    cb_ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cb_ai.commandPool = ctx.command_pool();
    cb_ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cb_ai.commandBufferCount = 2;
    VkCommandBuffer cmds[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    vk_check(vkAllocateCommandBuffers(ctx.device(), &cb_ai, cmds), "alloc cmds");

    VkFenceCreateInfo fence_ci{};
    fence_ci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fences[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    for (uint32_t i = 0; i < 2; ++i) {
        vk_check(vkCreateFence(ctx.device(), &fence_ci, nullptr, &fences[i]), "create fence");
    }

    struct PendingSlot {
        bool in_flight = false;
        uint32_t frame = 0;
        float sim_time = 0.0f;
        bool want_png = false;
        bool detailed_ts = true;
        std::string png_path;
    };
    PendingSlot pending[2]{};

    std::vector<FrameTelemetry> history(cfg.frames);
    double png_write_ms = 0.0;

    auto retire_slot = [&](uint32_t slot) {
        if (!pending[slot].in_flight) return;
        vk_check(vkWaitForFences(ctx.device(), 1, &fences[slot], VK_TRUE, UINT64_MAX), "wait fence");
        pending[slot].in_flight = false;

        const uint32_t f_idx = pending[slot].frame;
        const sim_abi::SimStats stats = sim.read_stats(slot);
        const GpuPassTimingsMs timings = ctx.read_timings_ms(slot, pending[slot].detailed_ts);
        const FrameTelemetry ft = decode_telemetry(f_idx, pending[slot].sim_time, stats, timings);
        history[f_idx] = ft;

        if (pending[slot].want_png) {
            const auto t0 = std::chrono::steady_clock::now();
            if (!renderer.save_captured_png(pending[slot].png_path)) {
                std::cerr << "Warning: failed to write PNG " << pending[slot].png_path << "\n";
            }
            const auto t1 = std::chrono::steady_clock::now();
            png_write_ms += std::chrono::duration<double, std::milli>(t1 - t0).count();
        }

        if (f_idx == 0 || (f_idx + 1) % 20 == 0 || f_idx + 1 == cfg.frames) {
            std::cout << "[Frame " << std::setw(4) << f_idx << "] "
                      << "active=" << ft.active_particles
                      << " nan=" << ft.nan_count
                      << " inf=" << ft.inf_count
                      << " oob=" << ft.oob_count
                      << " avgV=" << std::fixed << std::setprecision(2) << ft.avg_speed
                      << " maxV=" << ft.max_speed
                      << " airP=[" << ft.min_air_pressure << "," << ft.max_air_pressure << "]"
                      << " gpu=" << ft.gpu_ms.frame_total << "ms"
                      << " (sim=" << ft.gpu_ms.sim_total << "ms ren=" << ft.gpu_ms.render_total << "ms)\n";
        }
    };

    const Vec3 cam_eye = cam.position();
    const bool flip_z = (cam_eye.z >= 0.5f * (sim_abi::DOMAIN_MIN_Z + sim_abi::DOMAIN_MAX_Z));

    const auto wall_start = std::chrono::steady_clock::now();
    float sim_time = 0.0f;
    for (uint32_t frame = 0; frame < cfg.frames; ++frame) {
        const uint32_t slot = sim.current_set_idx();
        retire_slot(slot);

        // Check for scheduled live GPU particle resampling at this frame
        bool do_resample_in_cmd = false;
        uint32_t resample_target = sim.num_particles();
        if (auto it = cfg.resample_schedule.find(frame); it != cfg.resample_schedule.end()) {
            resample_target = std::clamp(it->second, sim_abi::PARTICLES_MIN, sim.max_particles());
        }
        if (resample_target != sim.num_particles()) {
            cfg.particles = resample_target;
            if (resample_target > sim.capacity()) {
                retire_slot(0);
                retire_slot(1);
                const float next_ms = sim.mass_scale() *
                    (static_cast<float>(sim.num_particles()) / static_cast<float>(resample_target));
                const sim_abi::SimUBO grow_ubo = make_sim_ubo(cfg, frame, sim_time, next_ms, false, 1.0f, cam, idle_tool);
                sim.grow_and_resample(grow_ubo, resample_target, cfg.sort_shift);
                std::cout << "[Resample] Frame " << frame << " -> N=" << sim.num_particles()
                          << " (grew capacity=" << sim.capacity() << ")\n";
            } else {
                do_resample_in_cmd = true;
                std::cout << "[Resample] Frame " << frame << " -> N=" << resample_target
                          << " (in-place, capacity=" << sim.capacity() << ")\n";
            }
        }

        sim_time += cfg.dt;

        ToolState tool{};
        const bool tool_on = (cfg.tool_strength > 0.0f) &&
                             (cfg.tool_end_frame == 0u || frame < cfg.tool_end_frame);
        if (tool_on) {
            tool.pos[0] = cfg.tool_pos[0];
            tool.pos[1] = cfg.tool_pos[1];
            tool.pos[2] = cfg.tool_pos[2];
            tool.radius = cfg.tool_radius;
            tool.vel[0] = cfg.tool_vel[0];
            tool.vel[1] = cfg.tool_vel[1];
            tool.vel[2] = cfg.tool_vel[2];
            tool.strength = cfg.tool_strength;
            tool.mode = cfg.tool_mode;
            tool.active = 1u;
            tool.invert = cfg.tool_invert;
            tool.preview = 0u;
            const uint32_t eff = sim_abi::effective_tool_mode(tool.mode, tool.invert);
            if (sim_abi::is_aperture_hardware_tool(eff)) {
                ElasticHoseSpring::fill_headless(tool, eff, cfg.scenario_id, sim_time);
            }
        }

        // Portal HOSE inflow / PUMP drain setup (true volume addition/removal at constant mass_scale)
        const uint32_t eff_tool = sim_abi::effective_tool_mode(tool.mode, tool.invert);
        uint32_t hose_emit_count = 0u;
        if (!do_resample_in_cmd && tool.active && eff_tool == sim_abi::TOOL_HOSE) {
            hose_emit_count = sim.compute_hose_emit_count(tool.strength, tool.radius);
            if (hose_emit_count > 0u) {
                const uint32_t needed = sim.num_particles() + hose_emit_count;
                if (needed > sim.capacity()) {
                    retire_slot(0);
                    retire_slot(1);
                    const sim_abi::SimUBO grow_ubo = make_sim_ubo(cfg, frame, sim_time, sim.mass_scale(), false, 1.0f, cam, tool);
                    sim.ensure_capacity_preserve(needed, grow_ubo);
                }
                cfg.particles = needed;
            }
        }
        const bool pump_active = !do_resample_in_cmd && (tool.active != 0u) &&
                                 (eff_tool == sim_abi::TOOL_PUMP) &&
                                 (sim.num_particles() > sim_abi::PUMP_MIN_PARTICLES);

        const float effective_ms = do_resample_in_cmd
            ? sim.mass_scale() * (static_cast<float>(sim.num_particles()) / static_cast<float>(resample_target))
            : sim.mass_scale();

        HudUiState hud{};
        hud.show_hud = cfg.show_hud;
        hud.dropdown_open = cfg.hud_dropdown_open;
        sync_hud_from_tool_mode(cfg.tool_mode, cfg.tool_invert, hud);
        hud.strength = cfg.tool_strength_set ? cfg.tool_strength : 1.0f;
        hud.radius = cfg.tool_radius;
        hud.dpi_scale_x100 = 100u;
        hud.particles = cfg.particles;
        hud.max_particles = sim.max_particles();

        const sim_abi::SimUBO sim_ubo = make_sim_ubo(cfg, frame, sim_time, effective_ms, false, 1.0f, cam, tool);
        sim_abi::RenderUBO ren_ubo{};
        cam.fill_render_ubo(ren_ubo, renderer.width(), renderer.height(),
                            cfg.viz_mode, cfg.scenario_id, cfg.particles, effective_ms, sim_time,
                            cfg.pressure_scale, cfg.air_opacity, renderer.output_is_srgb(),
                            cfg.slice_z, sim_ubo.blast_pos_strength, tool, hud);

        const bool want_png = !cfg.out_dir.empty() && cfg.screenshot_every > 0 &&
                              (frame % cfg.screenshot_every == 0 || frame + 1 == cfg.frames);
        const bool run_stats = (cfg.stats_every > 0) &&
                               (frame % cfg.stats_every == 0 || frame + 1 == cfg.frames);
        const bool detailed_ts = (cfg.stats_every > 0);

        renderer.upload_ubo(slot, ren_ubo);

        VkCommandBuffer cmd = cmds[slot];
        vk_check(vkResetCommandBuffer(cmd, 0), "reset cmd");
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk_check(vkBeginCommandBuffer(cmd, &bi), "begin cmd");

        const bool do_sort = !do_resample_in_cmd && !pump_active && (cfg.sort_every > 0u) &&
                             (cfg.sort_init
                                  ? (frame > 0u && (frame % cfg.sort_every) == 0u)
                                  : (frame >= 16u && (((frame - 16u) % cfg.sort_every) == 0u)));

        ctx.reset_query_pool(cmd, slot, detailed_ts);
        renderer.record_prepare_raster(cmd);
        ctx.write_timestamp(cmd, slot, TS_SIM_START);
        if (do_resample_in_cmd) {
            sim.record_resample(cmd, sim_ubo, resample_target, cfg.sort_shift);
        } else if (do_sort) {
            sim.record_sort(cmd, sim_ubo, cfg.sort_shift);
        }
        if (hose_emit_count > 0u) {
            sim.record_portal_emit(cmd, sim_ubo, hose_emit_count, 5.5f + 2.8f * tool.strength);
        }
        renderer.record_clear_raster_buffers(cmd);
        sim.record_step(cmd, slot, sim_ubo, cfg.pressure_iters, cfg.mg_mode, cfg.mg_sweeps, cfg.g2p_wg, cfg.sor_omega, run_stats, detailed_ts,
                        renderer.raster_set(slot), true, flip_z);
        if (pump_active) {
            sim.record_portal_compact(cmd, slot);
        }
        renderer.record_render(cmd, slot, sim.current_sim_set(), sim.num_particles(), 0, true, want_png, detailed_ts);

        vk_check(vkEndCommandBuffer(cmd), "end cmd");

        vk_check(vkResetFences(ctx.device(), 1, &fences[slot]), "reset fence");
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        vk_check(vkQueueSubmit(ctx.queue(), 1, &si, fences[slot]), "queue submit");

        pending[slot].in_flight = true;
        pending[slot].frame = frame;
        pending[slot].sim_time = sim_time;
        pending[slot].want_png = want_png;
        pending[slot].detailed_ts = detailed_ts;
        if (want_png) {
            std::ostringstream oss;
            oss << cfg.out_dir << "/" << scenario_name(cfg.scenario_id)
                << "_viz" << cfg.viz_mode
                << "_frame" << std::setw(4) << std::setfill('0') << frame << ".png";
            pending[slot].png_path = oss.str();
            // Retire immediately on PNG frames so readback staging buffer isn't overwritten
            retire_slot(slot);
        }
        if (pump_active) {
            // Retire immediately on active PUMP frames so next frame binds exact compacted N_survived
            retire_slot(slot);
            const uint32_t survived = sim.read_pump_survived_count(slot);
            sim.set_active_particles_after_pump(survived);
            cfg.particles = survived;
        }

        sim.advance_ping_pong();
    }

    // Drain remaining in-flight frames in chronological order
    const uint32_t oldest_slot = sim.current_set_idx();
    retire_slot(oldest_slot);
    retire_slot(oldest_slot ^ 1u);

    const auto wall_end = std::chrono::steady_clock::now();
    const double wall_total_ms = std::max(0.001,
        std::chrono::duration<double, std::milli>(wall_end - wall_start).count() - png_write_ms);
    const double wall_avg_ms = wall_total_ms / std::max(1u, cfg.frames);
    std::cout << "[Wall] " << cfg.frames << " frames in " << std::fixed << std::setprecision(2)
              << wall_total_ms << " ms (" << wall_avg_ms << " ms/frame, "
              << (1000.0 / wall_avg_ms) << " wall FPS)\n";

    if (!cfg.stats_json.empty()) {
        write_stats_json(cfg.stats_json, ctx, cfg, history, wall_total_ms);
        std::cout << "[Stats] Wrote telemetry JSON -> " << cfg.stats_json << "\n";
    }

    for (uint32_t i = 0; i < 2; ++i) {
        vkDestroyFence(ctx.device(), fences[i], nullptr);
    }
    vkFreeCommandBuffers(ctx.device(), ctx.command_pool(), 2, cmds);
    renderer.destroy();
    sim.destroy();
    ctx.destroy();
    return 0;
}

int run_interactive(AppConfig cfg) {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        throw std::runtime_error(std::string("SDL_Init failed: ") + SDL_GetError());
    }

    SDL_Window* window = SDL_CreateWindow(
        "Vulkan 8M Coupled Fluid + Air Pressure",
        static_cast<int>(cfg.width), static_cast<int>(cfg.height),
        SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        SDL_Quit();
        throw std::runtime_error(std::string("SDL_CreateWindow failed: ") + SDL_GetError());
    }

    uint32_t sdl_ext_count = 0;
    const char* const* sdl_exts = SDL_Vulkan_GetInstanceExtensions(&sdl_ext_count);
    std::vector<const char*> exts(sdl_exts, sdl_exts + sdl_ext_count);

    // The surface is made as soon as there is an instance, before the
    // device is chosen: the window decides which device draws to it.
    VkContext ctx;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    ctx.init(false, exts, [&](VkInstance instance) {
        if (!SDL_Vulkan_CreateSurface(window, instance, nullptr, &surface)) {
            SDL_DestroyWindow(window);
            SDL_Quit();
            throw std::runtime_error(std::string("SDL_Vulkan_CreateSurface failed: ") + SDL_GetError());
        }
        return surface;
    });

    int pix_w = static_cast<int>(cfg.width);
    int pix_h = static_cast<int>(cfg.height);
    SDL_GetWindowSizeInPixels(window, &pix_w, &pix_h);

    SimPipeline sim;
    cfg.particles = std::clamp(cfg.particles, sim_abi::PARTICLES_MIN, ctx.max_supported_particles());
    sim.init(ctx, cfg.particles);

    Renderer renderer;
    renderer.init_interactive(ctx, sim.sim_set_layout(), surface,
                              static_cast<uint32_t>(pix_w), static_cast<uint32_t>(pix_h));
    sim.init_g2p_pipeline(renderer.raster_set_layout());

    OrbitCamera cam;
    cam.yaw_deg = cfg.camera_yaw;
    cam.pitch_deg = cfg.camera_pitch;
    cam.distance = cfg.camera_dist;

    uint32_t frame_idx = 0;
    float sim_time = 0.0f;
    ToolState idle_tool{};
    sim.reset(make_sim_ubo(cfg, 0, 0.0f, sim.mass_scale(), false, 1.0f, cam, idle_tool), cfg.sort_init, cfg.sort_shift);

    VkCommandBufferAllocateInfo cb_ai{};
    cb_ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cb_ai.commandPool = ctx.command_pool();
    cb_ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cb_ai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vk_check(vkAllocateCommandBuffers(ctx.device(), &cb_ai, &cmd), "alloc cmd");

    VkSemaphoreCreateInfo sem_ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, nullptr, 0};
    VkSemaphore sem_avail = VK_NULL_HANDLE;
    VkSemaphore sem_done = VK_NULL_HANDLE;
    vk_check(vkCreateSemaphore(ctx.device(), &sem_ci, nullptr, &sem_avail), "sem_avail");
    vk_check(vkCreateSemaphore(ctx.device(), &sem_ci, nullptr, &sem_done), "sem_done");

    VkFenceCreateInfo fence_ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
    VkFence fence = VK_NULL_HANDLE;
    vk_check(vkCreateFence(ctx.device(), &fence_ci, nullptr, &fence), "fence");

    bool running = true;
    bool paused = false;
    bool step_once = false;
    bool orbit_drag = false;
    bool tool_drag = false;
    bool tool_just_started = false;
    bool space_blast = false;
    bool x_invert = false;
    bool take_screenshot = false;
    uint32_t screenshot_counter = 0;

    HudUiState hud{};
    hud.show_hud = true; // Shown by default in interactive mode (toggle with H)
    hud.dropdown_open = false;
    sync_hud_from_tool_mode(cfg.tool_mode, cfg.tool_invert, hud);
    cfg.tool_mode = sim_abi::internal_tool_from_ui(hud.ui_tool, hud.hose_air);
    hud.strength = cfg.tool_strength_set
                       ? std::clamp(cfg.tool_strength, sim_abi::TOOL_STRENGTH_MIN, sim_abi::TOOL_STRENGTH_MAX)
                       : 1.0f;
    hud.radius = std::clamp(cfg.tool_radius, sim_abi::TOOL_RADIUS_MIN, sim_abi::TOOL_RADIUS_MAX);
    hud.particles = cfg.particles;
    hud.max_particles = sim.max_particles();
    auto last_particle_drag_time = std::chrono::steady_clock::now();

    float mouse_x = static_cast<float>(cfg.width) * 0.5f;
    float mouse_y = static_cast<float>(cfg.height) * 0.5f;
    Vec3 prev_tool_hit{3.0f, 1.45f, 2.0f};
    Vec3 smooth_tool_vel{0.0f, 0.0f, 0.0f};
    bool aperture_was_visible = false;
    ElasticHoseSpring hose_spring{};
    auto last_frame_time = std::chrono::steady_clock::now();

    auto last_title_time = std::chrono::steady_clock::now();
    uint32_t frames_since_title = 0;
    double accum_sim_ms = 0.0;
    double accum_ren_ms = 0.0;

    std::cout << "Interactive Controls:\n"
              << "  Top-Left HUD Panel       : Tool dropdown, Strength/Radius sliders, Invert, live PARTICLES slider (0.5M.."
              << format_particle_count(hud.max_particles) << ")\n"
              << "  H                        : Show / Hide top-left Tool HUD panel\n"
              << "  Left-Drag / Wheel        : Orbit / Zoom camera\n"
              << "  Right-Drag / Shift+Drag  : Direct 3D Fluid & Air Tool (Stir / Vortex / Blast / Hose)\n"
              << "  T                        : Cycle 3D Tool (Stir -> Vortex -> Blast -> Hose)\n"
              << "  M                        : Toggle Hose Medium (WATER <-> AIR)\n"
              << "  Alt / X (hold)           : Momentarily invert Tool (Pour <-> Pump / Blow <-> Suck / Blast <-> Suction)\n"
              << "  Up / Down                : Adjust 3D Tool brush radius\n"
              << "  = / -                    : Adjust Air Pressure visibility (opacity)\n"
              << "  Space (hold)             : Fire pneumatic overhead air-cannon pulse\n"
              << "  1 / 2 / 3                : Switch scenario (dam_chamber / air_cannon / pressure_drop)\n"
              << "  V                        : Cycle visualization (Combined / Fluid / AirVolume / PressureParticles)\n"
              << "  C                        : Toggle fluid-air coupling (1.0 / 0.0)\n"
              << "  Enter / .                : Pause/Resume / Single-step when paused\n"
              << "  [ / ]                    : Move air pressure cross-section slice Z (Viz 2)\n"
              << "  R                        : Reset simulation\n"
              << "  P                        : Save PNG screenshot\n"
              << "  Esc / Q                  : Quit\n";

    while (running) {
        SDL_Event ev{};
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_QUIT) {
                running = false;
            } else if (ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                int nw = 0, nh = 0;
                SDL_GetWindowSizeInPixels(window, &nw, &nh);
                if (nw > 1 && nh > 1) {
                    renderer.resize(static_cast<uint32_t>(nw), static_cast<uint32_t>(nh));
                }
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                mouse_x = ev.button.x;
                mouse_y = ev.button.y;
                const SDL_Keymod mods = SDL_GetModState();
                const bool shift_down = (mods & SDL_KMOD_SHIFT) != 0;

                if (ev.button.button == SDL_BUTTON_LEFT && !shift_down) {
                    const uint32_t hit = hud_hit_test(mouse_x, mouse_y, hud);
                    if (hit == sim_abi::HUD_HOVER_DROPDOWN) {
                        hud.dropdown_open = !hud.dropdown_open;
                    } else if (hit >= sim_abi::HUD_HOVER_ITEM_0 && hit <= sim_abi::HUD_HOVER_ITEM_3) {
                        hud.ui_tool = hit - sim_abi::HUD_HOVER_ITEM_0;
                        cfg.tool_mode = sim_abi::internal_tool_from_ui(hud.ui_tool, hud.hose_air);
                        hud.dropdown_open = false;
                    } else if (hit == sim_abi::HUD_HOVER_STRENGTH) {
                        hud.dragging_strength = true;
                        const float t = hud_slider_norm_from_x(mouse_x);
                        hud.strength = sim_abi::TOOL_STRENGTH_MIN +
                                       t * (sim_abi::TOOL_STRENGTH_MAX - sim_abi::TOOL_STRENGTH_MIN);
                    } else if (hit == sim_abi::HUD_HOVER_RADIUS) {
                        hud.dragging_radius = true;
                        const float t = hud_slider_norm_from_x(mouse_x);
                        hud.radius = sim_abi::TOOL_RADIUS_MIN +
                                     t * (sim_abi::TOOL_RADIUS_MAX - sim_abi::TOOL_RADIUS_MIN);
                        cfg.tool_radius = hud.radius;
                    } else if (hit == sim_abi::HUD_HOVER_INVERT) {
                        hud.invert_latched = !hud.invert_latched;
                    } else if (hit == sim_abi::HUD_HOVER_MEDIUM) {
                        hud.hose_air = !hud.hose_air;
                        if (hud.ui_tool == sim_abi::UI_TOOL_HOSE) {
                            cfg.tool_mode = sim_abi::internal_tool_from_ui(hud.ui_tool, hud.hose_air);
                        }
                    } else if (hit == sim_abi::HUD_HOVER_PARTICLES) {
                        hud.dragging_particles = true;
                        const float t = hud_slider_norm_from_x(mouse_x);
                        hud.particles = hud_particle_count_from_norm(t, hud.max_particles);
                        last_particle_drag_time = std::chrono::steady_clock::now();
                    } else if (hud.dropdown_open) {
                        hud.dropdown_open = false;
                    } else if (!hud_in_panel(mouse_x, mouse_y, hud)) {
                        orbit_drag = true;
                    }
                } else if (ev.button.button == SDL_BUTTON_RIGHT ||
                           (ev.button.button == SDL_BUTTON_LEFT && shift_down)) {
                    hud.dropdown_open = false;
                    tool_drag = true;
                    tool_just_started = true;
                }
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                mouse_x = ev.button.x;
                mouse_y = ev.button.y;
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    orbit_drag = false;
                    tool_drag = false;
                    hud.dragging_strength = false;
                    hud.dragging_radius = false;
                    hud.dragging_particles = false;
                }
                if (ev.button.button == SDL_BUTTON_RIGHT) {
                    tool_drag = false;
                }
            } else if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                mouse_x = ev.motion.x;
                mouse_y = ev.motion.y;
                if (hud.dragging_strength) {
                    const float t = hud_slider_norm_from_x(mouse_x);
                    hud.strength = sim_abi::TOOL_STRENGTH_MIN +
                                   t * (sim_abi::TOOL_STRENGTH_MAX - sim_abi::TOOL_STRENGTH_MIN);
                } else if (hud.dragging_radius) {
                    const float t = hud_slider_norm_from_x(mouse_x);
                    hud.radius = sim_abi::TOOL_RADIUS_MIN +
                                 t * (sim_abi::TOOL_RADIUS_MAX - sim_abi::TOOL_RADIUS_MIN);
                    cfg.tool_radius = hud.radius;
                } else if (hud.dragging_particles) {
                    const float t = hud_slider_norm_from_x(mouse_x);
                    hud.particles = hud_particle_count_from_norm(t, hud.max_particles);
                    last_particle_drag_time = std::chrono::steady_clock::now();
                } else if (orbit_drag) {
                    cam.yaw_deg -= ev.motion.xrel * 0.35f;
                    cam.pitch_deg = std::clamp(cam.pitch_deg + ev.motion.yrel * 0.35f, -80.0f, 80.0f);
                }
                hud.hover_id = hud_hit_test(mouse_x, mouse_y, hud);
            } else if (ev.type == SDL_EVENT_MOUSE_WHEEL) {
                cam.distance = std::clamp(cam.distance - ev.wheel.y * 0.55f, 3.0f, 24.0f);
            } else if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
                switch (ev.key.key) {
                    case SDLK_ESCAPE:
                        if (hud.dropdown_open) {
                            hud.dropdown_open = false;
                        } else {
                            running = false;
                        }
                        break;
                    case SDLK_Q:
                        running = false;
                        break;
                    case SDLK_H:
                        hud.show_hud = !hud.show_hud;
                        if (!hud.show_hud) hud.dropdown_open = false;
                        break;
                    case SDLK_SPACE:
                        space_blast = true;
                        break;
                    case SDLK_X:
                        x_invert = true;
                        break;
                    case SDLK_T:
                        hud.ui_tool = (hud.ui_tool + 1u) % sim_abi::UI_TOOL_COUNT;
                        cfg.tool_mode = sim_abi::internal_tool_from_ui(hud.ui_tool, hud.hose_air);
                        break;
                    case SDLK_M:
                        hud.hose_air = !hud.hose_air;
                        if (hud.ui_tool == sim_abi::UI_TOOL_HOSE) {
                            cfg.tool_mode = sim_abi::internal_tool_from_ui(hud.ui_tool, hud.hose_air);
                        }
                        break;
                    case SDLK_EQUALS:
                    case SDLK_PLUS:
                    case SDLK_KP_PLUS:
                        cfg.air_opacity = std::clamp(cfg.air_opacity + 0.20f, 0.20f, 3.50f);
                        break;
                    case SDLK_MINUS:
                    case SDLK_KP_MINUS:
                        cfg.air_opacity = std::clamp(cfg.air_opacity - 0.20f, 0.20f, 3.50f);
                        break;
                    case SDLK_UP:
                        cfg.tool_radius = std::clamp(cfg.tool_radius + 0.08f, sim_abi::TOOL_RADIUS_MIN, sim_abi::TOOL_RADIUS_MAX);
                        hud.radius = cfg.tool_radius;
                        break;
                    case SDLK_DOWN:
                        cfg.tool_radius = std::clamp(cfg.tool_radius - 0.08f, sim_abi::TOOL_RADIUS_MIN, sim_abi::TOOL_RADIUS_MAX);
                        hud.radius = cfg.tool_radius;
                        break;
                    case SDLK_1:
                        cfg.scenario_id = sim_abi::SCENARIO_DAM_CHAMBER;
                        frame_idx = 0; sim_time = 0.0f;
                        sim.reset(make_sim_ubo(cfg, 0, 0.0f, 8000000.0f / static_cast<float>(std::max(cfg.particles, 1u)), false, 1.0f, cam, idle_tool), cfg.sort_init, cfg.sort_shift);
                        cfg.particles = sim.num_particles();
                        hud.particles = cfg.particles;
                        break;
                    case SDLK_2:
                        cfg.scenario_id = sim_abi::SCENARIO_AIR_CANNON;
                        frame_idx = 0; sim_time = 0.0f;
                        sim.reset(make_sim_ubo(cfg, 0, 0.0f, 8000000.0f / static_cast<float>(std::max(cfg.particles, 1u)), false, 1.0f, cam, idle_tool), cfg.sort_init, cfg.sort_shift);
                        cfg.particles = sim.num_particles();
                        hud.particles = cfg.particles;
                        break;
                    case SDLK_3:
                        cfg.scenario_id = sim_abi::SCENARIO_PRESSURE_DROP;
                        frame_idx = 0; sim_time = 0.0f;
                        sim.reset(make_sim_ubo(cfg, 0, 0.0f, 8000000.0f / static_cast<float>(std::max(cfg.particles, 1u)), false, 1.0f, cam, idle_tool), cfg.sort_init, cfg.sort_shift);
                        cfg.particles = sim.num_particles();
                        hud.particles = cfg.particles;
                        break;
                    case SDLK_V:
                        cfg.viz_mode = (cfg.viz_mode + 1u) % 4u;
                        break;
                    case SDLK_C:
                        cfg.air_coupling = (cfg.air_coupling > 0.5f) ? 0.0f : 1.0f;
                        break;
                    case SDLK_R:
                        frame_idx = 0; sim_time = 0.0f;
                        sim.reset(make_sim_ubo(cfg, 0, 0.0f, 8000000.0f / static_cast<float>(std::max(cfg.particles, 1u)), false, 1.0f, cam, idle_tool), cfg.sort_init, cfg.sort_shift);
                        cfg.particles = sim.num_particles();
                        hud.particles = cfg.particles;
                        break;
                    case SDLK_RETURN:
                    case SDLK_PAUSE:
                        paused = !paused;
                        break;
                    case SDLK_PERIOD:
                        if (paused) step_once = true;
                        break;
                    case SDLK_P:
                        take_screenshot = true;
                        break;
                    case SDLK_LEFTBRACKET:
                        cfg.slice_z = std::clamp(cfg.slice_z - 0.05f, 0.05f, 0.95f);
                        break;
                    case SDLK_RIGHTBRACKET:
                        cfg.slice_z = std::clamp(cfg.slice_z + 0.05f, 0.05f, 0.95f);
                        break;
                    default:
                        break;
                }
            } else if (ev.type == SDL_EVENT_KEY_UP) {
                if (ev.key.key == SDLK_SPACE) space_blast = false;
                if (ev.key.key == SDLK_X) x_invert = false;
            }
        }

        vk_check(vkWaitForFences(ctx.device(), 1, &fence, VK_TRUE, UINT64_MAX), "wait fence");

        uint32_t img_idx = 0;
        if (!renderer.acquire_next_image(sem_avail, img_idx)) {
            int nw = 0, nh = 0;
            SDL_GetWindowSizeInPixels(window, &nw, &nh);
            if (nw > 1 && nh > 1) renderer.resize(static_cast<uint32_t>(nw), static_cast<uint32_t>(nh));
            continue;
        }

        const auto frame_now = std::chrono::steady_clock::now();
        const float dt_wall = std::clamp(
            std::chrono::duration<float>(frame_now - last_frame_time).count(), 1.0f / 240.0f, 0.05f);
        last_frame_time = frame_now;

        int win_w = static_cast<int>(cfg.width), win_h = static_cast<int>(cfg.height);
        SDL_GetWindowSize(window, &win_w, &win_h);
        const float dpi_scale = static_cast<float>(renderer.width()) / static_cast<float>(std::max(win_w, 1));
        hud.dpi_scale_x100 = static_cast<uint32_t>(std::clamp(std::lround(dpi_scale * 100.0f), 50L, 400L));
        cfg.tool_mode = sim_abi::internal_tool_from_ui(hud.ui_tool, hud.hose_air);
        hud.radius = cfg.tool_radius;
        hud.hover_id = hud_hit_test(mouse_x, mouse_y, hud);

        const SDL_Keymod mods = SDL_GetModState();
        const bool shift_held = (mods & SDL_KMOD_SHIFT) != 0;
        const bool alt_held = (mods & SDL_KMOD_ALT) != 0;
        const bool momentary_invert = alt_held || x_invert;
        const uint32_t invert_flag = (hud.invert_latched != momentary_invert) ? 1u : 0u;

        // Pass effective invert state to HUD pill display too
        HudUiState hud_render = hud;
        hud_render.invert_latched = (invert_flag != 0u);

        Vec3 hit{3.0f, 1.45f, 2.0f};
        Vec3 ray_dir{0.0f, 0.0f, -1.0f};
        const uint32_t eff_tool_pre = sim_abi::effective_tool_mode(cfg.tool_mode, invert_flag);
        const bool allow_lift = sim_abi::is_aperture_hardware_tool(eff_tool_pre);
        const bool over_tank = cam.raycast_tank_plane(
            mouse_x, mouse_y, static_cast<float>(win_w), static_cast<float>(win_h), hit, ray_dir, allow_lift);

        ToolState tool{};
        tool.mode = cfg.tool_mode;
        tool.radius = hud.radius;
        tool.invert = invert_flag;
        tool.pos[0] = hit.x;
        tool.pos[1] = hit.y;
        tool.pos[2] = hit.z;

        const uint32_t eff_tool = sim_abi::effective_tool_mode(tool.mode, tool.invert);
        const Vec3 hose_dir = normalize3({ray_dir.x * 0.25f, -0.95f, ray_dir.z * 0.25f});
        const Vec3 blower_dir = normalize3({ray_dir.x * 0.45f, std::min(ray_dir.y, -0.55f), ray_dir.z * 0.45f});
        const bool is_aperture_tool = sim_abi::is_aperture_hardware_tool(eff_tool);

        if (tool_drag) {
            if (tool_just_started) {
                prev_tool_hit = hit;
                smooth_tool_vel = {0.0f, 0.0f, 0.0f};
                tool_just_started = false;
            } else {
                Vec3 raw_v = (hit - prev_tool_hit) * (1.0f / dt_wall);
                smooth_tool_vel = {
                    smooth_tool_vel.x * 0.62f + raw_v.x * 0.38f,
                    smooth_tool_vel.y * 0.62f + raw_v.y * 0.38f,
                    smooth_tool_vel.z * 0.62f + raw_v.z * 0.38f
                };
                const float spd = std::sqrt(dot3(smooth_tool_vel, smooth_tool_vel));
                if (spd > 14.0f) {
                    smooth_tool_vel = smooth_tool_vel * (14.0f / spd);
                }
                prev_tool_hit = hit;
            }
            tool.active = 1u;
            tool.preview = 1u;
            tool.strength = hud.strength;
            if (is_aperture_tool) {
                const float sway_x = std::clamp(smooth_tool_vel.x * 0.14f, -0.75f, 0.75f);
                const float sway_z = std::clamp(smooth_tool_vel.z * 0.14f, -0.75f, 0.75f);
                if (eff_tool == sim_abi::TOOL_AIRJET) {
                    tool.vel[0] = blower_dir.x + sway_x;
                    tool.vel[1] = blower_dir.y;
                    tool.vel[2] = blower_dir.z + sway_z;
                } else {
                    tool.vel[0] = (eff_tool == sim_abi::TOOL_HOSE ? hose_dir.x : 0.0f) + sway_x;
                    tool.vel[1] = -0.95f;
                    tool.vel[2] = (eff_tool == sim_abi::TOOL_HOSE ? hose_dir.z : 0.0f) + sway_z;
                }
            } else {
                tool.vel[0] = smooth_tool_vel.x;
                tool.vel[1] = smooth_tool_vel.y;
                tool.vel[2] = smooth_tool_vel.z;
            }
        } else {
            const float decay = std::exp(-9.0f * dt_wall);
            smooth_tool_vel = smooth_tool_vel * decay;
            tool.active = 0u;
            tool.strength = 0.0f;
            tool.preview = (shift_held && over_tank) ? 1u : 0u;
            if (is_aperture_tool) {
                const float sway_x = std::clamp(smooth_tool_vel.x * 0.14f, -0.75f, 0.75f);
                const float sway_z = std::clamp(smooth_tool_vel.z * 0.14f, -0.75f, 0.75f);
                if (eff_tool == sim_abi::TOOL_AIRJET) {
                    tool.vel[0] = blower_dir.x + sway_x;
                    tool.vel[1] = blower_dir.y;
                    tool.vel[2] = blower_dir.z + sway_z;
                } else {
                    tool.vel[0] = (eff_tool == sim_abi::TOOL_HOSE ? hose_dir.x : 0.0f) + sway_x;
                    tool.vel[1] = -0.95f;
                    tool.vel[2] = (eff_tool == sim_abi::TOOL_HOSE ? hose_dir.z : 0.0f) + sway_z;
                }
            }
        }

        // Tactile Aperture spring-mass ceiling drop-down + bouncy gravity-sagged elastic hose + wall/baffle collision
        ToolState render_tool = tool;
        const bool aperture_visible = is_aperture_tool && (tool.active != 0u || tool.preview != 0u);
        if (aperture_visible) {
            if (!aperture_was_visible) {
                hose_spring.reset_for_drop(hit, render_tool.radius);
            }
            hose_spring.update_interactive(render_tool, tool, hit, eff_tool, cfg.scenario_id, dt_wall);
        } else {
            hose_spring.initialized = false;
        }
        aperture_was_visible = aperture_visible;

        const bool do_step = (!paused) || step_once;
        step_once = false;
        const bool blast_active = space_blast;
        if (do_step) {
            sim_time += cfg.dt;
        }

        // Smooth live GPU particle count scaling (zero reset; instant in-place within capacity, tiered growth above)
        bool do_resample_in_cmd = false;
        uint32_t resample_target = sim.num_particles();
        if (hud.particles != sim.num_particles()) {
            const uint32_t desired = std::clamp(hud.particles, sim_abi::PARTICLES_MIN, sim.max_particles());
            if (desired <= sim.capacity()) {
                cfg.particles = desired;
                resample_target = desired;
                do_resample_in_cmd = true;
            } else {
                const double drag_idle_s = std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - last_particle_drag_time).count();
                if (!hud.dragging_particles || drag_idle_s >= 0.12) {
                    cfg.particles = desired;
                    const float next_ms = sim.mass_scale() *
                        (static_cast<float>(sim.num_particles()) / static_cast<float>(desired));
                    const sim_abi::SimUBO grow_ubo = make_sim_ubo(cfg, frame_idx, sim_time, next_ms, blast_active, hud.strength, cam, tool);
                    sim.grow_and_resample(grow_ubo, desired, cfg.sort_shift);
                }
            }
        }

        // Portal HOSE inflow / PUMP drain setup (true volume addition/removal at constant mass_scale)
        uint32_t hose_emit_count = 0u;
        if (do_step && !do_resample_in_cmd && tool.active && eff_tool == sim_abi::TOOL_HOSE) {
            hose_emit_count = sim.compute_hose_emit_count(tool.strength, tool.radius);
            if (hose_emit_count > 0u) {
                const uint32_t needed = sim.num_particles() + hose_emit_count;
                if (needed > sim.capacity()) {
                    const sim_abi::SimUBO grow_ubo = make_sim_ubo(cfg, frame_idx, sim_time, sim.mass_scale(), blast_active, hud.strength, cam, tool);
                    sim.ensure_capacity_preserve(needed, grow_ubo);
                }
                cfg.particles = needed;
                hud.particles = needed;
            }
        }
        const bool pump_active = do_step && !do_resample_in_cmd && (tool.active != 0u) &&
                                 (eff_tool == sim_abi::TOOL_PUMP) &&
                                 (sim.num_particles() > sim_abi::PUMP_MIN_PARTICLES);

        const float effective_ms = do_resample_in_cmd
            ? sim.mass_scale() * (static_cast<float>(sim.num_particles()) / static_cast<float>(resample_target))
            : sim.mass_scale();
        hud_render.particles = hud.particles;

        const sim_abi::SimUBO sim_ubo = make_sim_ubo(cfg, frame_idx, sim_time, effective_ms, blast_active, hud.strength, cam, tool);
        sim_abi::RenderUBO ren_ubo{};
        cam.fill_render_ubo(ren_ubo, renderer.width(), renderer.height(),
                            cfg.viz_mode, cfg.scenario_id, cfg.particles, effective_ms, sim_time,
                            cfg.pressure_scale, cfg.air_opacity, renderer.output_is_srgb(),
                            cfg.slice_z, sim_ubo.blast_pos_strength, render_tool, hud_render);

        const uint32_t slot = sim.current_set_idx();
        renderer.upload_ubo(slot, ren_ubo);

        vk_check(vkResetFences(ctx.device(), 1, &fence), "reset fence");
        vk_check(vkResetCommandBuffer(cmd, 0), "reset cmd");

        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                    VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        vk_check(vkBeginCommandBuffer(cmd, &bi), "begin cmd");
        const bool run_stats = do_step && (frame_idx % 16u == 0u);
        const bool detailed_ts = run_stats;
        ctx.reset_query_pool(cmd, slot, detailed_ts);

        const bool flip_z = (cam.position().z >= 0.5f * (sim_abi::DOMAIN_MIN_Z + sim_abi::DOMAIN_MAX_Z));
        if (do_step) {
            const bool do_sort = !do_resample_in_cmd && !pump_active && (cfg.sort_every > 0u) &&
                                 (cfg.sort_init
                                      ? (frame_idx > 0u && (frame_idx % cfg.sort_every) == 0u)
                                      : (frame_idx >= 16u && (((frame_idx - 16u) % cfg.sort_every) == 0u)));
            renderer.record_prepare_raster(cmd);
            ctx.write_timestamp(cmd, slot, TS_SIM_START);
            if (do_resample_in_cmd) {
                sim.record_resample(cmd, sim_ubo, resample_target, cfg.sort_shift);
            } else if (do_sort) {
                sim.record_sort(cmd, sim_ubo, cfg.sort_shift);
            }
            if (hose_emit_count > 0u) {
                sim.record_portal_emit(cmd, sim_ubo, hose_emit_count, 5.5f + 2.8f * tool.strength);
            }
            renderer.record_clear_raster_buffers(cmd);
            sim.record_step(cmd, slot, sim_ubo, cfg.pressure_iters, cfg.mg_mode, cfg.mg_sweeps, cfg.g2p_wg, cfg.sor_omega, run_stats, detailed_ts,
                            renderer.raster_set(slot), true, flip_z);
            if (pump_active) {
                sim.record_portal_compact(cmd, slot);
            }
        } else {
            ctx.write_timestamp(cmd, slot, TS_SIM_START);
            if (do_resample_in_cmd) {
                sim.record_resample(cmd, sim_ubo, resample_target, cfg.sort_shift);
            }
            if (detailed_ts) ctx.write_timestamp(cmd, slot, TS_STATS_REDUCE_END);
        }

        renderer.record_render(cmd, slot, sim.current_sim_set(), sim.num_particles(), img_idx, do_step, take_screenshot, detailed_ts);
        vk_check(vkEndCommandBuffer(cmd), "end cmd");

        VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &sem_avail;
        si.pWaitDstStageMask = &wait_stage;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &sem_done;
        vk_check(vkQueueSubmit(ctx.queue(), 1, &si, fence), "queue submit");

        if (!renderer.present(sem_done, img_idx)) {
            int nw = 0, nh = 0;
            SDL_GetWindowSizeInPixels(window, &nw, &nh);
            if (nw > 1 && nh > 1) renderer.resize(static_cast<uint32_t>(nw), static_cast<uint32_t>(nh));
        }

        vk_check(vkWaitForFences(ctx.device(), 1, &fence, VK_TRUE, UINT64_MAX), "wait fence post");
        if (pump_active) {
            const uint32_t survived = sim.read_pump_survived_count(slot);
            sim.set_active_particles_after_pump(survived);
            cfg.particles = survived;
            if (!hud.dragging_particles) {
                hud.particles = survived;
            }
        }
        if (do_step) {
            sim.advance_ping_pong();
            ++frame_idx;
        }

        if (take_screenshot) {
            take_screenshot = false;
            std::filesystem::path dir;
            if (!cfg.out_dir.empty()) {
                dir = cfg.out_dir;
            } else {
                std::error_code ec;
                const auto cwd = std::filesystem::current_path(ec);
                bool cwd_ok = !ec && cwd != "/";
#ifdef __APPLE__
                if (cwd_ok && ::access(cwd.c_str(), W_OK) != 0) cwd_ok = false;
#endif
                if (cwd_ok) {
                    dir = cwd;
                } else if (const char* home = std::getenv("HOME")) {
                    dir = std::filesystem::path(home) / "Desktop";
                } else {
                    dir = "/tmp";
                }
            }
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);

            const std::time_t now_t = std::time(nullptr);
            std::tm tm_buf{};
            localtime_r(&now_t, &tm_buf);
            char ts[32] = {};
            std::strftime(ts, sizeof(ts), "%Y%m%d_%H%M%S", &tm_buf);

            std::ostringstream oss;
            oss << (dir / ("fluid_8m_" + std::string(ts) + "_" +
                           scenario_name(cfg.scenario_id) + "_viz" +
                           std::to_string(cfg.viz_mode) + "_" +
                           std::to_string(++screenshot_counter) + ".png")).string();
            if (renderer.save_captured_png(oss.str())) {
                std::cout << "[Screenshot] Saved " << oss.str() << "\n";
            }
        }

        const GpuPassTimingsMs timings = ctx.read_timings_ms(slot, detailed_ts);
        if (detailed_ts) {
            accum_sim_ms += timings.sim_total;
            accum_ren_ms += timings.render_total;
        }
        ++frames_since_title;

        const auto now = std::chrono::steady_clock::now();
        const double elapsed = std::chrono::duration<double>(now - last_title_time).count();
        if (elapsed >= 0.30) {
            const double fps = static_cast<double>(frames_since_title) / elapsed;
            const double sampled = std::max(1.0, std::floor(frames_since_title / 16.0));
            const double avg_sim = accum_sim_ms / sampled;
            const double avg_ren = accum_ren_ms / sampled;
            const sim_abi::SimStats st = sim.read_stats(slot);
            const FrameTelemetry ft = decode_telemetry(frame_idx, sim_time, st, timings);

            std::ostringstream title;
            title << "Vulkan Fluid+Air (" << format_particle_count(sim.num_particles()) << ")"
                  << " | " << scenario_name(cfg.scenario_id)
                  << " | Tool:" << tool_name(cfg.tool_mode, invert_flag)
                  << " (" << std::fixed << std::setprecision(1) << hud.strength << "x)"
                  << " | Viz:" << viz_name(cfg.viz_mode)
                  << " | Air:" << std::setprecision(2) << cfg.air_opacity << "x"
                  << " | " << std::setprecision(1) << fps << " FPS"
                  << " | Sim:" << avg_sim << "ms Ren:" << avg_ren << "ms"
                  << " | MaxAirP:" << std::setprecision(2) << ft.max_air_pressure
                  << (paused ? " [PAUSED]" : "");
            SDL_SetWindowTitle(window, title.str().c_str());

            last_title_time = now;
            frames_since_title = 0;
            accum_sim_ms = 0.0;
            accum_ren_ms = 0.0;
        }
    }

    vkDeviceWaitIdle(ctx.device());
    vkDestroyFence(ctx.device(), fence, nullptr);
    vkDestroySemaphore(ctx.device(), sem_done, nullptr);
    vkDestroySemaphore(ctx.device(), sem_avail, nullptr);
    vkFreeCommandBuffers(ctx.device(), ctx.command_pool(), 1, &cmd);
    renderer.destroy();
    sim.destroy();
    vkDestroySurfaceKHR(ctx.instance(), surface, nullptr);
    ctx.destroy();
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    try {
        AppConfig cfg = parse_args(argc, argv);
        if (cfg.headless) {
            return run_headless(cfg);
        }
        return run_interactive(cfg);
    } catch (const std::exception& ex) {
        std::cerr << "Fatal error: " << ex.what() << "\n";
        return 1;
    }
}
