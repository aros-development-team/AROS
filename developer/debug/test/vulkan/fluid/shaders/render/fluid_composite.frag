#version 450
#extension GL_GOOGLE_include_directive : require

#define USE_SIM_SET0
#define USE_RENDER_UBO
#include "sim_shared.glsl"

// Wave v6: compile-time visualization mode specialization (0..3) strips dead mode branches & registers!
layout(constant_id = 0) const uint VIZ_MODE_SPEC = 0u;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

// Set 1 resources (v3 roofline ABI: half-res air_raymarch + full-res Set 0 slice)
layout(set = 1, binding = 1) uniform sampler2D tex_fluid_smooth;
layout(set = 1, binding = 2) uniform sampler2D tex_fluid_thick;
layout(set = 1, binding = 3) uniform sampler3D tex_air_vol;  // 96x64x64: r = delta_p, gba = air_vel
layout(set = 1, binding = 4) uniform sampler3D tex_aux_vol;  // 96x64x64: r = phi, g = air_vorticity
layout(std430, set = 1, binding = 5) readonly buffer RasterVisBuf { uint raster_vis[]; };
layout(set = 1, binding = 6) uniform sampler2D tex_air_ray;  // W/2 x H/2 volumetric air pre-march

// =============================================================================
// Lighting & Utility Constants
// =============================================================================
const vec3 SUN_DIR = normalize(vec3(0.54, 0.80, 0.40));
const vec3 RIM_DIR = normalize(vec3(-0.68, 0.42, -0.58));
const vec3 SUN_COL = vec3(1.22, 1.15, 1.05);
const vec3 RIM_COL = vec3(0.30, 0.62, 1.00);

bool isFluidDepth(float rel_d) {
    return (abs(rel_d) < 50.0) && !isnan(rel_d) && !isinf(rel_d);
}

float ign(vec2 p) {
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

float hash31(vec3 p) {
    p = fract(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return fract((p.x + p.y) * p.z);
}

float noise3(vec3 p) {
    vec3 i = floor(p);
    vec3 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float n000 = hash31(i + vec3(0, 0, 0));
    float n100 = hash31(i + vec3(1, 0, 0));
    float n010 = hash31(i + vec3(0, 1, 0));
    float n110 = hash31(i + vec3(1, 1, 0));
    float n001 = hash31(i + vec3(0, 0, 1));
    float n101 = hash31(i + vec3(1, 0, 1));
    float n011 = hash31(i + vec3(0, 1, 1));
    float n111 = hash31(i + vec3(1, 1, 1));
    return mix(
        mix(mix(n000, n100, f.x), mix(n010, n110, f.x), f.y),
        mix(mix(n001, n101, f.x), mix(n011, n111, f.x), f.y),
        f.z
    );
}

// =============================================================================
// Ray-Geometry Intersections
// =============================================================================
vec2 intersectBox(vec3 ro, vec3 rd, vec3 bmin, vec3 bmax) {
    vec3 inv_d = 1.0 / (rd + vec3(1e-8) * (1.0 - step(1e-7, abs(rd))));
    vec3 t0 = (bmin - ro) * inv_d;
    vec3 t1 = (bmax - ro) * inv_d;
    vec3 tmin = min(t0, t1);
    vec3 tmax = max(t0, t1);
    return vec2(max(max(tmin.x, tmin.y), tmin.z), min(min(tmax.x, tmax.y), tmax.z));
}

vec3 boxNormal(vec3 p, vec3 bmin, vec3 bmax) {
    vec3 c = 0.5 * (bmin + bmax);
    vec3 h = 0.5 * (bmax - bmin);
    vec3 d = (p - c) / max(h, vec3(1e-5));
    vec3 ad = abs(d);
    if (ad.x >= ad.y && ad.x >= ad.z) return vec3(sign(d.x), 0.0, 0.0);
    if (ad.y >= ad.x && ad.y >= ad.z) return vec3(0.0, sign(d.y), 0.0);
    return vec3(0.0, 0.0, sign(d.z));
}

float boxEdgeMask(vec3 p, vec3 bmin, vec3 bmax, float width) {
    vec3 d = min(abs(p - bmin), abs(p - bmax));
    float e = min(min(max(d.x, d.y), max(d.y, d.z)), max(d.x, d.z));
    return 1.0 - smoothstep(width * 0.45, width, e);
}

bool intersectNozzle(vec3 ro, vec3 rd, out float t_hit, out vec3 n_hit, out bool is_inner_ring) {
    t_hit = 1e9;
    n_hit = vec3(0.0, 1.0, 0.0);
    is_inner_ring = false;

    vec3 axis = normalize(CANNON_NOZZLE_DIR);
    vec3 p0 = CANNON_NOZZLE_POS - axis * 0.42;
    vec3 p1 = CANNON_NOZZLE_POS + axis * 0.04;
    float len = length(p1 - p0);
    float r_out = CANNON_NOZZLE_RADIUS * 1.04;
    float r_in  = CANNON_NOZZLE_RADIUS * 0.80;

    vec3 oc = ro - p0;
    float rd_a = dot(rd, axis);
    float oc_a = dot(oc, axis);
    vec3 rd_perp = rd - axis * rd_a;
    vec3 oc_perp = oc - axis * oc_a;

    float A = dot(rd_perp, rd_perp);
    float B = dot(oc_perp, rd_perp);
    float C = dot(oc_perp, oc_perp) - r_out * r_out;
    float disc = B * B - A * C;

    bool hit = false;
    if (disc >= 0.0 && A > 1e-6) {
        float sq = sqrt(disc);
        float t0 = (-B - sq) / A;
        float t1 = (-B + sq) / A;
        for (int k = 0; k < 2; ++k) {
            float tc = (k == 0) ? t0 : t1;
            if (tc > 0.01 && tc < t_hit) {
                float s = oc_a + rd_a * tc;
                if (s >= 0.0 && s <= len) {
                    t_hit = tc;
                    vec3 hp = ro + rd * tc;
                    n_hit = normalize((hp - p0) - axis * s);
                    if (k == 1) n_hit = -n_hit;
                    is_inner_ring = (s > len - 0.07);
                    hit = true;
                }
            }
        }
    }

    if (abs(rd_a) > 1e-5) {
        float tc = dot(p1 - ro, axis) / rd_a;
        if (tc > 0.01 && tc < t_hit) {
            vec3 hp = ro + rd * tc;
            float rr = length(hp - p1);
            if (rr <= r_out && rr >= r_in * 0.85) {
                t_hit = tc;
                n_hit = (rd_a < 0.0) ? axis : -axis;
                is_inner_ring = true;
                hit = true;
            }
        }
    }
    return hit;
}

// =============================================================================
// Scientific Color Maps
// =============================================================================
vec3 airPressureColor(float p_norm) {
    float a = clamp(abs(p_norm), 0.0, 1.0);
    if (p_norm >= 0.0) {
        vec3 c0 = vec3(1.00, 0.68, 0.08);
        vec3 c1 = vec3(1.00, 0.30, 0.04);
        vec3 c2 = vec3(0.96, 0.10, 0.14);
        vec3 c3 = vec3(1.00, 0.28, 0.12);
        if (a < 0.38) return mix(c0, c1, a / 0.38);
        if (a < 0.78) return mix(c1, c2, (a - 0.38) / 0.40);
        return mix(c2, c3, (a - 0.78) / 0.22);
    } else {
        vec3 c0 = vec3(0.04, 0.84, 1.00);
        vec3 c1 = vec3(0.10, 0.42, 1.00);
        vec3 c2 = vec3(0.48, 0.16, 1.00);
        vec3 c3 = vec3(0.68, 0.28, 1.00);
        if (a < 0.38) return mix(c0, c1, a / 0.38);
        if (a < 0.78) return mix(c1, c2, (a - 0.38) / 0.40);
        return mix(c2, c3, (a - 0.78) / 0.22);
    }
}

vec3 particleEnergyColor(float speed_norm, float p_norm) {
    float t = clamp(speed_norm, 0.0, 1.0);
    vec3 c0 = vec3(0.03, 0.12, 0.42);
    vec3 c1 = vec3(0.02, 0.68, 0.88);
    vec3 c2 = vec3(0.98, 0.76, 0.10);
    vec3 c3 = vec3(1.00, 0.18, 0.24);
    vec3 base;
    if (t < 0.35)      base = mix(c0, c1, t / 0.35);
    else if (t < 0.72) base = mix(c1, c2, (t - 0.35) / 0.37);
    else               base = mix(c2, c3, (t - 0.72) / 0.28);

    vec3 p_tint = airPressureColor(p_norm);
    return mix(base, p_tint, clamp(abs(p_norm) * 0.38, 0.0, 0.42));
}

// =============================================================================
// High-Contrast Obsidian-Navy Studio Environment, Floor & Caustics
// =============================================================================
vec3 sampleStudioSky(vec3 rd) {
    float h = clamp(rd.y * 0.5 + 0.5, 0.0, 1.0);
    vec3 zenith  = vec3(0.005, 0.009, 0.020);
    vec3 horizon = vec3(0.014, 0.025, 0.046);
    vec3 nadir   = vec3(0.004, 0.007, 0.013);
    vec3 col = mix(horizon, zenith, smoothstep(0.45, 0.95, h));
    col = mix(nadir, col, smoothstep(0.15, 0.52, h));

    if (rd.y > 0.16) {
        vec2 box_p = rd.xz / max(rd.y, 0.16);
        vec2 d = abs(box_p - vec2(0.18, 0.10)) - vec2(0.82, 0.44);
        float softbox = 1.0 - smoothstep(0.0, 0.42, length(max(d, 0.0)));
        col += vec3(0.38, 0.48, 0.66) * softbox * 0.62;
    }

    float sun_amt = max(dot(rd, SUN_DIR), 0.0);
    col += SUN_COL * (pow(sun_amt, 18.0) * 0.14 + pow(sun_amt, 220.0) * 2.5);
    float rim_amt = max(dot(rd, RIM_DIR), 0.0);
    col += RIM_COL * pow(rim_amt, 10.0) * 0.20;
    return col;
}

vec3 shadeFloor(vec3 p, vec3 rd, uint viz_mode) {
    float dist = length(p.xz - vec2(3.0, 2.0));
    vec3 base = mix(vec3(0.011, 0.016, 0.026), vec3(0.005, 0.008, 0.014), smoothstep(2.5, 16.0, dist));

    float ray_len = length(p - ren.cam_pos.xyz);
    float fw = clamp(ray_len * 0.0030 + 0.008, 0.008, 0.16);
    vec2 g_maj = abs(fract(p.xz - 0.5) - 0.5);
    float maj_line = 1.0 - smoothstep(fw * 0.4, fw * 1.4, min(g_maj.x, g_maj.y));
    vec2 g_min = abs(fract(p.xz * 4.0 - 0.5) - 0.5);
    float fw_min = clamp(fw * 4.0, 0.025, 0.35);
    float min_line = (1.0 - smoothstep(fw_min * 0.35, fw_min * 1.2, min(g_min.x, g_min.y))) *
                     (1.0 - smoothstep(0.18, 0.34, fw_min));
    float grid_fade = exp(-dist * 0.105);
    base += vec3(0.016, 0.032, 0.056) * min_line * 0.30 * grid_fade;
    base += vec3(0.034, 0.068, 0.112) * maj_line * 0.58 * grid_fade;

    if (p.x >= -1.2 && p.x <= 7.2 && p.z >= -1.2 && p.z <= 5.2) {
        // v11.7 Strict interior tank footprint mask: zero cyan caustic or air-glow bleed outside glass walls!
        vec2  edge_d      = min(p.xz - DOMAIN_MIN.xz, DOMAIN_MAX.xz - p.xz);
        float inside_tank = smoothstep(0.005, 0.045, min(edge_d.x, edge_d.y));
        float fluid_occ   = 0.0;
        float caust_acc   = 0.0;
        for (int i = 1; i <= 4; ++i) {
            vec3 sp = p + SUN_DIR * (float(i) * 0.52);
            if (all(greaterThanEqual(sp, DOMAIN_MIN)) && all(lessThanEqual(sp, DOMAIN_MAX))) {
                vec3 uvw = (sp - DOMAIN_MIN) / (DOMAIN_MAX - DOMAIN_MIN);
                float phi = texture(tex_aux_vol, uvw).r;
                fluid_occ += phi * 0.36;
                if (inside_tank > 0.0) {
                    float iface = phi * (1.0 - phi) * 4.0;
                    float wave = sin(sp.x * 11.0 + ren.domain_max.w * 4.0) *
                                 cos(sp.z * 11.0 - ren.domain_max.w * 3.2);
                    caust_acc += iface * (0.5 + 0.5 * wave);
                }
            }
        }
        base *= mix(0.38, 1.0, exp(-fluid_occ * 1.1));

        if (inside_tank > 0.0 && viz_mode != VIZ_AIR_VOLUME && caust_acc > 0.01) {
            float n_c = noise3(vec3(p.xz * 4.5, ren.domain_max.w * 1.4));
            float caust = clamp(caust_acc * 0.65, 0.0, 1.0) * pow(n_c, 1.5);
            base += vec3(0.05, 0.38, 0.56) * caust * 0.90 * inside_tank;
        }

        if (inside_tank > 0.0 && viz_mode != VIZ_FLUID_ONLY) {
            vec3 uvw_low = clamp((vec3(p.x, 0.35, p.z) - DOMAIN_MIN) / (DOMAIN_MAX - DOMAIN_MIN), 0.0, 1.0);
            float dp_low = texture(tex_air_vol, uvw_low).r / max(ren.render_params.x, 0.25);
            base += airPressureColor(dp_low) * smoothstep(0.10, 0.85, abs(dp_low)) * 0.075 * inside_tank;
        }
    }

    vec3 R = reflect(rd, vec3(0.0, 1.0, 0.0));
    float fres = 0.025 + 0.18 * pow(1.0 - clamp(-rd.y, 0.0, 1.0), 4.0);
    base += sampleStudioSky(R) * fres * 0.32;

    float fog = 1.0 - exp(-dist * 0.048);
    return mix(base, sampleStudioSky(vec3(rd.x, max(rd.y, 0.0), rd.z)), clamp(fog * 0.85, 0.0, 0.92));
}

vec3 traceBackground(vec3 ro, vec3 rd, uint viz_mode, out float t_bg) {
    vec3 col = sampleStudioSky(rd);
    t_bg = 1e5;

    if (rd.y < -1e-4) {
        float tf = (-0.005 - ro.y) / rd.y;
        if (tf > 0.001 && tf < 120.0) {
            t_bg = tf;
            col = shadeFloor(ro + rd * tf, rd, viz_mode);
        }
    }

    vec2 box_t = intersectBox(ro, rd, DOMAIN_MIN, DOMAIN_MAX);
    if (box_t.y > max(box_t.x, 0.0) && box_t.y < t_bg) {
        vec3 p_back = ro + rd * box_t.y;
        vec3 n_back = boxNormal(p_back, DOMAIN_MIN, DOMAIN_MAX);
        vec2 wall_uv = (abs(n_back.x) > 0.5) ? p_back.zy :
                       (abs(n_back.y) > 0.5) ? p_back.xz : p_back.xy;
        vec2 g = abs(fract(wall_uv * 2.0 - 0.5) - 0.5);
        float line = 1.0 - smoothstep(0.010, 0.028, min(g.x, g.y));
        float edge = boxEdgeMask(p_back, DOMAIN_MIN, DOMAIN_MAX, 0.026);

        col = mix(col, vec3(0.012, 0.024, 0.044), 0.24);
        col += vec3(0.045, 0.115, 0.185) * line * 0.20;
        col += vec3(0.24, 0.48, 0.68) * edge * 0.34;
    }

    return col;
}

// =============================================================================
// Screen-Space Fluid Normal Reconstruction & Physical Water Shading
// =============================================================================
// Fast exact linear perspective unprojection (2 muls vs mat4*vec4 + normalize + div!)
vec3 reconstructViewPos(vec2 uv, float lin_depth) {
    vec2 ndc = uv * 2.0 - 1.0;
    return vec3(ndc.x * ren.inv_proj[0][0] * lin_depth,
                ndc.y * ren.inv_proj[1][1] * lin_depth,
                -lin_depth);
}

vec3 computeFluidNormalView(ivec2 pix, ivec2 max_pix, vec2 uv, vec2 texel, float center_rel_d, float ref_depth, vec3 center_vpos, vec3 view_ray) {
    float d_l = texelFetch(tex_fluid_smooth, clamp(pix - ivec2(1, 0), ivec2(0), max_pix), 0).r;
    float d_r = texelFetch(tex_fluid_smooth, clamp(pix + ivec2(1, 0), ivec2(0), max_pix), 0).r;
    float d_u = texelFetch(tex_fluid_smooth, clamp(pix - ivec2(0, 1), ivec2(0), max_pix), 0).r;
    float d_d = texelFetch(tex_fluid_smooth, clamp(pix + ivec2(0, 1), ivec2(0), max_pix), 0).r;

    float max_jump = 0.20;
    bool use_r = isFluidDepth(d_r) && abs(d_r - center_rel_d) < max_jump;
    bool use_l = isFluidDepth(d_l) && abs(d_l - center_rel_d) < max_jump;
    bool use_d = isFluidDepth(d_d) && abs(d_d - center_rel_d) < max_jump;
    bool use_u = isFluidDepth(d_u) && abs(d_u - center_rel_d) < max_jump;

    vec3 dpx;
    if (use_r && use_l) {
        vec3 dx_r = reconstructViewPos(uv + vec2(texel.x, 0.0), d_r + ref_depth) - center_vpos;
        vec3 dx_l = center_vpos - reconstructViewPos(uv - vec2(texel.x, 0.0), d_l + ref_depth);
        float wr = 1.0 / (1e-4 + abs(d_r - center_rel_d));
        float wl = 1.0 / (1e-4 + abs(d_l - center_rel_d));
        dpx = (dx_r * wr + dx_l * wl) / (wr + wl);
    } else if (use_r) {
        dpx = reconstructViewPos(uv + vec2(texel.x, 0.0), d_r + ref_depth) - center_vpos;
    } else if (use_l) {
        dpx = center_vpos - reconstructViewPos(uv - vec2(texel.x, 0.0), d_l + ref_depth);
    } else {
        return normalize(-view_ray + vec3(0.0, 0.24, 0.0));
    }

    vec3 dpy;
    if (use_d && use_u) {
        vec3 dy_d = reconstructViewPos(uv + vec2(0.0, texel.y), d_d + ref_depth) - center_vpos;
        vec3 dy_u = center_vpos - reconstructViewPos(uv - vec2(0.0, texel.y), d_u + ref_depth);
        float wd = 1.0 / (1e-4 + abs(d_d - center_rel_d));
        float wu = 1.0 / (1e-4 + abs(d_u - center_rel_d));
        dpy = (dy_d * wd + dy_u * wu) / (wd + wu);
    } else if (use_d) {
        dpy = reconstructViewPos(uv + vec2(0.0, texel.y), d_d + ref_depth) - center_vpos;
    } else if (use_u) {
        dpy = center_vpos - reconstructViewPos(uv - vec2(0.0, texel.y), d_u + ref_depth);
    } else {
        return normalize(-view_ray + vec3(0.0, 0.24, 0.0));
    }

    vec3 n = cross(dpy, dpx);
    float nlen = length(n);
    if (nlen < 1e-7) return normalize(-view_ray);
    n /= nlen;
    if (n.z < 0.0) n = -n;
    return n;
}

vec3 shadeRealisticWater(
    vec3 world_pos, vec3 N_world, vec3 ray_dir,
    vec4 fluid_smooth, vec2 thick_sample, vec3 bg_direct,
    uint viz_mode
) {
    float speed     = fluid_smooth.g;
    float foam_sim  = clamp(fluid_smooth.b, 0.0, 1.0);
    float raw_thick = max(thick_sample.r, 0.0);
    float thickness = max(raw_thick * 1.10, 0.03);
    float spray     = thick_sample.g;

    vec3 sigma_a = vec3(0.62, 0.165, 0.052);
    vec3 transmittance = exp(-sigma_a * thickness);

    vec3 refr_dir = refract(ray_dir, N_world, 1.0 / 1.333);
    if (length(refr_dir) < 0.01) refr_dir = ray_dir;
    float t_unused;
    vec3 bg_refr = traceBackground(world_pos + refr_dir * 0.04, normalize(refr_dir), viz_mode, t_unused);

    vec3 deep_scatter = vec3(0.008, 0.062, 0.155);
    vec3 thin_scatter = vec3(0.045, 0.440, 0.620);
    float thin_factor = exp(-thickness * 0.54);
    vec3 scatter_col = mix(deep_scatter, thin_scatter, thin_factor);

    float ndl = max(dot(N_world, SUN_DIR), 0.0);
    float sss_back  = pow(clamp(dot(ray_dir, SUN_DIR), 0.0, 1.0), 3.0) * exp(-thickness * 0.65);
    float sss_crest = (0.32 + 0.68 * ndl) * thin_factor;
    vec3 sss = vec3(0.06, 0.54, 0.70) * (sss_back * 0.55 + sss_crest * 0.28);

    vec3 body = bg_refr * transmittance * 0.88 + scatter_col * (1.0 - transmittance * 0.82) + sss;

    float cos_theta = clamp(dot(N_world, -ray_dir), 0.0, 1.0);
    float fresnel = 0.022 + 0.978 * pow(1.0 - cos_theta, 5.0);
    vec3 R = reflect(ray_dir, N_world);
    vec3 env_refl = sampleStudioSky(R);

    vec3 H_sun = normalize(SUN_DIR - ray_dir);
    float spec_sun = pow(max(dot(N_world, H_sun), 0.0), 240.0) * 3.6 +
                     pow(max(dot(N_world, H_sun), 0.0), 30.0)  * 0.18;
    vec3 H_rim = normalize(RIM_DIR - ray_dir);
    float spec_rim = pow(max(dot(N_world, H_rim), 0.0), 48.0) * 0.58;

    vec3 air_sheen = vec3(0.0);
    if (viz_mode == VIZ_COMBINED) {
        vec3 sp = clamp((world_pos + N_world * 0.075 - DOMAIN_MIN) / (DOMAIN_MAX - DOMAIN_MIN), 0.0, 1.0);
        float dp = texture(tex_air_vol, sp).r / max(ren.render_params.x, 0.20);
        float dp_log = asinh(abs(dp) * 2.6) / 2.6;
        float p_vis = sign(dp) * clamp(dp_log / 1.45, 0.0, 1.0);
        float p_mag = smoothstep(0.05, 0.65, dp_log) * clamp(ren.render_params.y * 0.72, 0.0, 1.8);
        air_sheen = airPressureColor(p_vis) * p_mag * (0.14 + 0.38 * fresnel);
    }

    vec3 water_col = mix(body, env_refl, clamp(fresnel * 0.92, 0.0, 0.92))
                   + SUN_COL * spec_sun
                   + RIM_COL * spec_rim
                   + air_sheen;

    float is_bulk = smoothstep(0.04, 0.22, raw_thick);
    float foam_amt = clamp(
        foam_sim * mix(0.45, 0.85, is_bulk) +
        smoothstep(3.8, 9.8, speed) * 0.42 * is_bulk +
        smoothstep(0.16, 0.90, spray) * 0.24,
        0.0, 0.86
    );

    float wrap_sun = clamp((dot(N_world, SUN_DIR) + 0.45) / 1.45, 0.0, 1.0);
    float wrap_rim = clamp((dot(N_world, RIM_DIR) + 0.35) / 1.35, 0.0, 1.0);
    vec3 foam_col = vec3(0.86, 0.95, 1.00) * (0.30 + 0.72 * wrap_sun) + RIM_COL * wrap_rim * 0.24;

    vec3 shaded = mix(water_col, foam_col, foam_amt);
    float droplet_alpha = clamp(0.42 + 0.58 * smoothstep(0.015, 0.14, raw_thick) + fresnel * 0.35, 0.0, 1.0);
    return mix(bg_direct, shaded, droplet_alpha);
}

// =============================================================================
// Full-Resolution 192x128x128 Midplane Scientific Slice (Viz Mode 2)
// Reads Set 0 FP16 grid directly with XY bilinear interpolation -> razor-sharp!
// =============================================================================
void sampleFineSliceXY(vec3 p_w, out vec4 air_xy, out float phi_xy) {
    vec3 gc = (p_w - DOMAIN_MIN) * INV_CELL_SIZE - 0.5;
    int z_i = clamp(int(round(gc.z)), 1, int(GRID_Z) - 2);
    vec2 gxy = clamp(gc.xy, vec2(1.0), vec2(float(GRID_X) - 2.001, float(GRID_Y) - 2.001));
    ivec2 c0 = ivec2(floor(gxy));
    vec2 f = fract(gxy);

    uint i00 = gridIdx(ivec3(c0.x,     c0.y,     z_i));
    uint i10 = gridIdx(ivec3(c0.x + 1, c0.y,     z_i));
    uint i01 = gridIdx(ivec3(c0.x,     c0.y + 1, z_i));
    uint i11 = gridIdx(ivec3(c0.x + 1, c0.y + 1, z_i));

    vec4 a00 = vec4(grid_air_curr[i00]);
    vec4 a10 = vec4(grid_air_curr[i10]);
    vec4 a01 = vec4(grid_air_curr[i01]);
    vec4 a11 = vec4(grid_air_curr[i11]);
    air_xy = mix(mix(a00, a10, f.x), mix(a01, a11, f.x), f.y);

    float p00 = float(grid_fluid_vel[i00].w);
    float p10 = float(grid_fluid_vel[i10].w);
    float p01 = float(grid_fluid_vel[i01].w);
    float p11 = float(grid_fluid_vel[i11].w);
    phi_xy = clamp(mix(mix(p00, p10, f.x), mix(p01, p11, f.x), f.y), 0.0, 1.0);
}

vec4 evaluatePressureSlice(vec3 p_w, uint scenario_id) {
    if (isScenarioSolid(p_w, scenario_id)) {
        return vec4(0.14, 0.22, 0.30, 0.72);
    }

    vec4 air_fine;
    float phi;
    sampleFineSliceXY(p_w, air_fine, phi);
    float dp_raw = air_fine.w;
    vec2  vel_xy = air_fine.xy;

    float p_scale = max(ren.render_params.x, 0.20);
    float p_raw   = dp_raw / p_scale;
    float abs_p   = abs(p_raw);
    float abs_log = asinh(abs_p * 2.6) / 2.6;
    float p_vis   = sign(p_raw) * clamp(abs_log / 1.45, 0.0, 1.0);

    vec3 col = mix(vec3(0.020, 0.036, 0.068), airPressureColor(p_vis) * 1.12, smoothstep(0.025, 0.45, abs_log));

    float iso_d = abs(fract(abs_log * 3.8 + 0.5) - 0.5);
    float iso_line = (1.0 - smoothstep(0.025, 0.065, iso_d)) * smoothstep(0.065, 0.16, abs_log);
    col = mix(col, vec3(1.0, 0.96, 0.90) * 1.28, iso_line * 0.60);

    float spd_xy = length(vel_xy);
    if (spd_xy > 0.35 && phi < 0.45) {
        vec2 cell_uv = fract(p_w.xy / 0.32) - 0.5;
        vec2 dir = vel_xy / spd_xy;
        vec2 perp = vec2(-dir.y, dir.x);
        float along = dot(cell_uv, dir);
        float across = abs(dot(cell_uv, perp));
        float shaft = (1.0 - smoothstep(0.025, 0.055, across)) * step(-0.24, along) * step(along, 0.20);
        float head  = (1.0 - smoothstep(0.02, 0.05, abs(across - max(0.0, 0.24 - along) * 0.72))) *
                      step(0.06, along) * step(along, 0.24);
        float arrow = max(shaft, head) * smoothstep(0.35, 2.4, spd_xy);
        col = mix(col, vec3(0.94, 0.99, 1.0), arrow * 0.65);
    }

    if (phi > 0.42) {
        vec3 fluid_slice = mix(vec3(0.025, 0.18, 0.36), col, 0.25);
        col = mix(col, fluid_slice, smoothstep(0.42, 0.65, phi) * 0.80);
    }
    float iface_line = 1.0 - smoothstep(0.03, 0.11, abs(phi - 0.5));
    col = mix(col, vec3(0.40, 0.96, 1.00) * 1.35, iface_line * 0.88);

    vec2 bd = min(p_w.xy - DOMAIN_MIN.xy, DOMAIN_MAX.xy - p_w.xy);
    float border = 1.0 - smoothstep(0.015, 0.04, min(bd.x, bd.y));
    col = mix(col, vec3(0.60, 0.86, 1.0), border * 0.82);

    float alpha = clamp(0.44 + 0.36 * smoothstep(0.05, 0.65, abs_p) + 0.22 * smoothstep(0.42, 0.65, phi) + border * 0.4, 0.0, 0.84);
    return vec4(col, alpha);
}

// =============================================================================
// Frosted Glass Baffle Wall (Scenario 0) & Industrial Nozzle (Scenario 1)
// =============================================================================
vec4 shadeBaffleWall(vec3 ro, vec3 rd, float t_hit, vec3 bmin, vec3 bmax) {
    vec3 p = ro + rd * t_hit;
    vec3 n = boxNormal(p, bmin, bmax);
    if (dot(n, rd) > 0.0) n = -n;

    float fres = pow(1.0 - clamp(dot(n, -rd), 0.0, 1.0), 3.0);
    float edge = boxEdgeMask(p, bmin, bmax, 0.035);
    float bottom_lip = 1.0 - smoothstep(0.01, 0.045, abs(p.y - bmin.y));

    vec3 refl = sampleStudioSky(reflect(rd, n));
    vec3 col = mix(vec3(0.10, 0.18, 0.28), refl * 1.15, 0.42 + 0.48 * fres);
    col += vec3(0.42, 0.80, 0.98) * edge * 0.72;
    col += vec3(0.98, 0.74, 0.28) * bottom_lip * 0.52;

    float alpha = clamp(0.14 + 0.32 * fres + 0.52 * edge + 0.22 * bottom_lip, 0.0, 0.84);
    return vec4(col, alpha);
}

vec3 shadeNozzle(vec3 p, vec3 n, vec3 rd, bool is_inner_ring) {
    float ndl = max(dot(n, SUN_DIR), 0.0);
    vec3 H = normalize(SUN_DIR - rd);
    float spec = pow(max(dot(n, H), 0.0), 64.0);
    vec3 metal = vec3(0.12, 0.15, 0.20) * (0.45 + 0.95 * ndl) + vec3(0.55, 0.64, 0.76) * spec * 0.85;
    if (is_inner_ring) {
        metal = mix(metal, vec3(1.0, 0.44, 0.10) * 1.45, 0.78);
    }
    return metal;
}

vec3 toolAccentColor(uint mode, bool invert) {
    uint eff = effectiveToolMode(mode, invert ? 1u : 0u);
    if (eff == TOOL_STIR)    return vec3(0.30, 0.96, 1.00); // crisp cyan-white paddle
    if (eff == TOOL_AIRJET)  return vec3(1.00, 0.67, 0.13); // Aperture Air Blower golden-amber (#FFAA22)
    if (eff == TOOL_VORTEX)  return invert ? vec3(0.76, 0.34, 1.00) : vec3(0.14, 0.88, 1.00);
    if (eff == TOOL_HOSE)    return vec3(1.00, 0.48, 0.08); // Aperture Water Hose orange (#FF7A1A)
    if (eff == TOOL_PUMP)    return vec3(0.10, 0.66, 1.00); // Aperture Water Pump blue   (#19A8FF)
    if (eff == TOOL_AIR_VAC) return vec3(0.55, 0.40, 1.00); // Aperture Air Vacuum violet (#8B66FF)
    return invert ? vec3(0.22, 0.76, 1.00) : vec3(1.00, 0.32, 0.10); // suction cyan vs blast coral-amber
}

// =============================================================================
// v11.4 Physical Aperture-Science Hardware SDF
// Supports all 4 elastic-hose Aperture devices:
//   - TOOL_HOSE    : Orange-LED Water Dispenser Nozzle
//   - TOOL_PUMP    : Blue-LED Water Vacuum Siphon + spinning impeller
//   - TOOL_AIRJET  : Golden-Amber LED Turbine Air Blower + intake louvers & diffuser grille
//   - TOOL_AIR_VAC : Violet-Cyan LED Vacuum Air Extractor + clamping rings & 6-blade turbine
// Raymarched strictly inside a tight bounding AABB (~0 cost outside bbox!), synced 1:1
// with sim_shared.glsl (apertureUpAxis, apertureHoseBezierControls, evalApertureHosePoint,
// APERTURE_*_FACTOR) so PBR matches water/air/wall collision SDF millimeter-for-millimeter!
// =============================================================================
float sminCubic(float a, float b, float k) {
    float h = max(k - abs(a - b), 0.0) / max(k, 1e-5);
    return min(a, b) - h * h * h * k * (1.0 / 6.0);
}

float sdCappedConeY(vec3 p, float y0, float y1, float r0, float r1) {
    float h = 0.5 * (y1 - y0);
    float py = p.y - 0.5 * (y0 + y1);
    vec2 q = vec2(length(p.xz), py);
    vec2 k1 = vec2(r1, h);
    vec2 k2 = vec2(r1 - r0, 2.0 * h);
    vec2 ca = vec2(q.x - min(q.x, (q.y < 0.0) ? r0 : r1), abs(q.y) - h);
    vec2 cb = q - k1 + k2 * clamp(dot(k1 - q, k2) / max(dot(k2, k2), 1e-6), 0.0, 1.0);
    float s = (cb.x < 0.0 && ca.y < 0.0) ? -1.0 : 1.0;
    return s * sqrt(min(dot(ca, ca), dot(cb, cb)));
}

float sdTorusY(vec3 p, float cy, float R, float r) {
    vec2 q = vec2(length(p.xz) - R, p.y - cy);
    return length(q) - r;
}

float sdSegmentDist(vec3 p, vec3 a, vec3 b, out float h) {
    vec3 pa = p - a, ba = b - a;
    h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
    return length(pa - ba * h);
}

// Material IDs for Aperture PBR shading
const float MAT_CERAMIC  = 1.0;
const float MAT_GUNMETAL = 2.0;
const float MAT_THROAT   = 3.0;
const float MAT_LED      = 4.0;
const float MAT_HOSE     = 5.0;
const float MAT_IMPELLER = 6.0;

vec2 opUnionMat(vec2 a, vec2 b) {
    return (a.x < b.x) ? a : b;
}

struct ApertureRig {
    vec3  c_pos;
    vec3  ax_r;
    vec3  ax_u;
    vec3  ax_f;
    float sc;
    vec3  anchor;
    float rib_freq;
    float total_len;
    uint  eff_tool;
    bool  is_active;
    float sim_t;
    vec3  pts[9]; // Precomputed 1:1 shared cubic Bezier centerline (neck -> anchor)
    float arc[9]; // Cumulative arc length along pts[0..8]
};

vec2 evalApertureSDF(vec3 p, ApertureRig rig) {
    // Transform into normalized local device space (q.y = 0 at exact mouth, +Y up into body)
    vec3 d = p - rig.c_pos;
    vec3 q = vec3(dot(d, rig.ax_r), dot(d, rig.ax_u), dot(d, rig.ax_f)) / rig.sc;
    float r_xz = length(q.xz);
    vec2 res = vec2(1e5, 0.0);

    // 1. Physical Aperture Device Head (1:1 with APERTURE_*_BODY_R_FACTOR & APERTURE_BODY_LEN_FACTOR)
    const float body_len = APERTURE_BODY_LEN_FACTOR; // 0.90
    if (length(q - vec3(0.0, 0.5 * body_len, 0.0)) < 1.25) {
        if (rig.eff_tool == TOOL_HOSE) {
            // --- APERTURE HOSE: Gel-Dropper / Water Dispenser Nozzle (Orange LED, body_r = 0.42) ---
            const float body_r = APERTURE_HOSE_BODY_R_FACTOR; // 0.42
            float d_spout = sdCappedConeY(q, 0.015, 0.23, body_r - 0.018, 0.34) - 0.018;
            float d_bore  = max(r_xz - 0.36, q.y - 0.14);
            d_spout = max(d_spout, -d_bore);
            res = opUnionMat(res, vec2(d_spout, MAT_GUNMETAL));

            float d_throat = sdCappedConeY(q, 0.07, 0.16, 0.36, 0.31);
            res = opUnionMat(res, vec2(d_throat, MAT_THROAT));

            float d_led_ring = sdTorusY(q, 0.245, body_r - 0.055, 0.034);
            res = opUnionMat(res, vec2(d_led_ring, MAT_LED));

            float d_bell  = sdCappedConeY(q, 0.28, 0.64, body_r - 0.050, body_r - 0.035) - 0.045;
            float d_dome  = length(q - vec3(0.0, 0.63, 0.0)) - (body_r - 0.010);
            float d_shell = max(sminCubic(d_bell, d_dome, 0.11), q.y - (body_len - 0.02));

            float seam_h = abs(q.y - 0.53) - 0.012;
            float seam_v = max(abs(q.x) - 0.011, 0.53 - q.y);
            float seam   = min(seam_h, seam_v);
            float shell_mat = (seam < 0.008 && d_shell > -0.025) ? MAT_THROAT : MAT_CERAMIC;
            if (seam < 0.0) d_shell += min(-seam, 0.009);
            res = opUnionMat(res, vec2(d_shell, shell_mat));

            vec3 eye_p = q - vec3(0.0, 0.45, body_r - 0.010);
            float d_bezel = max(length(eye_p.xy) - 0.105, abs(eye_p.z) - 0.050) - 0.012;
            res = opUnionMat(res, vec2(d_bezel, MAT_GUNMETAL));
            float d_eye = length(q - vec3(0.0, 0.45, body_r + 0.032)) - 0.062;
            res = opUnionMat(res, vec2(d_eye, MAT_LED));

            float d_top = sdCappedConeY(q, body_len - 0.07, body_len + 0.04, 0.24, 0.18) - 0.015;
            res = opUnionMat(res, vec2(d_top, MAT_GUNMETAL));
        } else if (rig.eff_tool == TOOL_AIRJET) {
            // --- APERTURE AIR BLOWER: Turbine Blower (Golden-Amber #FFAA22 LED, body_r = 0.42) ---
            const float body_r = APERTURE_HOSE_BODY_R_FACTOR; // 0.42
            // Wider gunmetal pneumatic diffuser mouth + recessed concentric diffuser grille
            float d_diff = sdCappedConeY(q, 0.015, 0.24, body_r + 0.012, 0.355) - 0.018;
            float d_bore = max(r_xz - 0.37, q.y - 0.16);
            d_diff = max(d_diff, -d_bore);
            res = opUnionMat(res, vec2(d_diff, MAT_GUNMETAL));

            float d_throat = sdCappedConeY(q, 0.13, 0.22, 0.35, 0.30);
            res = opUnionMat(res, vec2(d_throat, MAT_THROAT));
            if (q.y > 0.02 && q.y < 0.15 && r_xz < 0.38) {
                // Pneumatic diffuser grille: outer ring + crosshair vanes + center nosecone
                float g_ring = sdTorusY(q, 0.075, 0.22, 0.016);
                float g_vane = max(min(abs(q.x), abs(q.z)) - 0.014, max(abs(q.y - 0.08) - 0.024, r_xz - 0.36));
                float g_hub  = length(q - vec3(0.0, 0.085, 0.0)) - 0.068;
                res = opUnionMat(res, vec2(min(min(g_ring, g_vane), g_hub), MAT_IMPELLER));
            }

            // Warm golden-amber LED pressure ring
            float d_led_ring = sdTorusY(q, 0.255, body_r - 0.045, 0.036);
            res = opUnionMat(res, vec2(d_led_ring, MAT_LED));

            // Glossy ceramic-white Turbine Blower housing with dark slotted side intake louvers
            float d_shell = sdCappedConeY(q, 0.29, body_len - 0.04, body_r - 0.045, body_r - 0.058) - 0.045;
            bool on_side  = (abs(q.x) > (body_r - 0.115) && abs(q.z) < 0.22);
            bool in_louver = on_side && (abs(q.y - 0.43) < 0.016 || abs(q.y - 0.51) < 0.016 || abs(q.y - 0.59) < 0.016);
            float seam_v  = max(abs(q.x) - 0.011, 0.65 - q.y);
            bool in_seam  = in_louver || (seam_v < 0.008 && d_shell > -0.025);
            if (in_louver) d_shell += 0.010;
            res = opUnionMat(res, vec2(d_shell, in_seam ? MAT_THROAT : MAT_CERAMIC));

            // Gunmetal upper turbine clamping collar
            float d_band = sdCappedConeY(q, 0.69, 0.76, body_r - 0.008, body_r - 0.012) - 0.012;
            res = opUnionMat(res, vec2(d_band, MAT_GUNMETAL));

            // Glowing golden-amber front camera-facing eye
            vec3 eye_p = q - vec3(0.0, 0.48, body_r - 0.012);
            float d_bezel = max(length(eye_p.xy) - 0.108, abs(eye_p.z) - 0.050) - 0.012;
            res = opUnionMat(res, vec2(d_bezel, MAT_GUNMETAL));
            float d_eye = length(q - vec3(0.0, 0.48, body_r + 0.030)) - 0.064;
            res = opUnionMat(res, vec2(d_eye, MAT_LED));

            float d_top = sdCappedConeY(q, body_len - 0.06, body_len + 0.04, 0.25, 0.18) - 0.015;
            res = opUnionMat(res, vec2(d_top, MAT_GUNMETAL));
        } else if (rig.eff_tool == TOOL_PUMP) {
            // --- APERTURE PUMP: Pneumatic Diversity Vent / Water Siphon (Blue LED, body_r = 0.46) ---
            const float body_r = APERTURE_PUMP_BODY_R_FACTOR; // 0.46
            float d_bell = sdCappedConeY(q, 0.02, 0.28, body_r + 0.03, 0.36) - 0.020;
            float d_rim  = sdTorusY(q, 0.025, body_r + 0.035, 0.028);
            d_bell = min(d_bell, d_rim);
            float d_cav  = max(sdCappedConeY(q, -0.05, 0.20, 0.44, 0.30), -q.y - 0.04);
            d_bell = max(d_bell, -d_cav);
            res = opUnionMat(res, vec2(d_bell, MAT_GUNMETAL));

            float d_throat = sdCappedConeY(q, 0.12, 0.24, 0.38, 0.32);
            res = opUnionMat(res, vec2(d_throat, MAT_THROAT));
            if (q.y > 0.03 && q.y < 0.18 && r_xz < 0.42) {
                float a_fan = atan(q.z, q.x) + rig.sim_t * (rig.is_active ? 15.0 : 3.5);
                float blade = abs(sin(a_fan * 2.0)) * r_xz - 0.045;
                float d_hub = length(q - vec3(0.0, 0.11, 0.0)) - 0.095;
                float d_imp = min(d_hub, max(max(blade, abs(q.y - 0.105) - 0.022), r_xz - 0.37));
                res = opUnionMat(res, vec2(d_imp, MAT_IMPELLER));
            }

            float d_led_ring = sdTorusY(q, 0.30, body_r - 0.075, 0.036);
            res = opUnionMat(res, vec2(d_led_ring, MAT_LED));

            float d_body = sdCappedConeY(q, 0.34, body_len - 0.05, body_r - 0.048, body_r - 0.060) - 0.048;
            bool on_side = (abs(q.x) > (body_r - 0.11) && abs(q.z) < 0.19);
            bool in_slot = on_side && (abs(q.y - 0.44) < 0.016 || abs(q.y - 0.50) < 0.016 ||
                                       abs(q.y - 0.70) < 0.016 || abs(q.y - 0.76) < 0.016);
            res = opUnionMat(res, vec2(d_body, in_slot ? MAT_THROAT : MAT_CERAMIC));

            float d_band = sdCappedConeY(q, 0.56, 0.64, body_r - 0.004, body_r - 0.004) - 0.012;
            res = opUnionMat(res, vec2(d_band, MAT_GUNMETAL));

            vec3 eye_p = q - vec3(0.0, 0.74, body_r - 0.035);
            float d_bezel = max(length(eye_p.xy) - 0.100, abs(eye_p.z) - 0.048) - 0.012;
            res = opUnionMat(res, vec2(d_bezel, MAT_GUNMETAL));
            float d_eye = length(q - vec3(0.0, 0.74, body_r + 0.008)) - 0.058;
            res = opUnionMat(res, vec2(d_eye, MAT_LED));

            float d_top = sdCappedConeY(q, body_len - 0.05, body_len + 0.05, 0.25, 0.18) - 0.015;
            res = opUnionMat(res, vec2(d_top, MAT_GUNMETAL));
        } else {
            // --- APERTURE AIR VACUUM: Barometric Vacuum Extractor (Violet-Cyan LED, body_r = 0.46) ---
            const float body_r = APERTURE_PUMP_BODY_R_FACTOR; // 0.46
            // Wide recessed slatted gunmetal vacuum hood
            float d_hood = sdCappedConeY(q, 0.015, 0.29, body_r + 0.04, 0.37) - 0.020;
            float d_rim  = sdTorusY(q, 0.022, body_r + 0.042, 0.030);
            d_hood = min(d_hood, d_rim);
            float d_cav  = max(sdCappedConeY(q, -0.05, 0.21, 0.45, 0.31), -q.y - 0.04);
            d_hood = max(d_hood, -d_cav);
            // Slatted outer vacuum intake ribs along hood perimeter
            float hood_ang = atan(q.z, q.x);
            bool in_slat = (q.y > 0.07 && q.y < 0.23 && r_xz > 0.36 && abs(sin(hood_ang * 6.0)) < 0.22);
            res = opUnionMat(res, vec2(d_hood, in_slat ? MAT_THROAT : MAT_GUNMETAL));

            // Dark vacuum chamber throat + fast counter-rotating 6-blade turbine blades inside!
            float d_throat = sdCappedConeY(q, 0.14, 0.25, 0.39, 0.32);
            res = opUnionMat(res, vec2(d_throat, MAT_THROAT));
            if (q.y > 0.04 && q.y < 0.19 && r_xz < 0.43) {
                float a_turb = atan(q.z, q.x) - rig.sim_t * (rig.is_active ? 20.0 : 4.5);
                float blade  = abs(sin(a_turb * 3.0)) * r_xz - 0.036;
                float d_hub  = length(q - vec3(0.0, 0.115, 0.0)) - 0.088;
                float d_turb = min(d_hub, max(max(blade, abs(q.y - 0.11) - 0.020), r_xz - 0.39));
                res = opUnionMat(res, vec2(d_turb, MAT_IMPELLER));
            }

            // Electric violet-cyan main LED ring + upper vacuum pressure accent ring
            float d_led_main = sdTorusY(q, 0.305, body_r - 0.070, 0.038);
            float d_led_top  = sdTorusY(q, 0.815, body_r - 0.115, 0.020);
            res = opUnionMat(res, vec2(min(d_led_main, d_led_top), MAT_LED));

            // Glossy ceramic-white Vacuum Extractor housing
            float d_body = sdCappedConeY(q, 0.34, body_len - 0.05, body_r - 0.048, body_r - 0.062) - 0.048;
            bool in_vseam = (abs(q.x) > (body_r - 0.105) && abs(q.z) < 0.14 && q.y > 0.53 && q.y < 0.67 && abs(q.z) < 0.022);
            res = opUnionMat(res, vec2(d_body, in_vseam ? MAT_THROAT : MAT_CERAMIC));

            // Twin gunmetal clamping rings framing the ceramic housing
            float d_clamp1 = sdCappedConeY(q, 0.46, 0.51, body_r - 0.004, body_r - 0.004) - 0.012;
            float d_clamp2 = sdCappedConeY(q, 0.69, 0.74, body_r - 0.006, body_r - 0.006) - 0.012;
            res = opUnionMat(res, vec2(min(d_clamp1, d_clamp2), MAT_GUNMETAL));

            // Pulsing violet-cyan front eye centered between the twin clamping rings
            vec3 eye_p = q - vec3(0.0, 0.60, body_r - 0.025);
            float d_bezel = max(length(eye_p.xy) - 0.102, abs(eye_p.z) - 0.048) - 0.012;
            res = opUnionMat(res, vec2(d_bezel, MAT_GUNMETAL));
            float d_eye = length(q - vec3(0.0, 0.60, body_r + 0.016)) - 0.060;
            res = opUnionMat(res, vec2(d_eye, MAT_LED));

            float d_top = sdCappedConeY(q, body_len - 0.05, body_len + 0.05, 0.25, 0.18) - 0.015;
            res = opUnionMat(res, vec2(d_top, MAT_GUNMETAL));
        }

        res.x *= rig.sc;
    }

    // 2. Elastic Mobile Corrugated Hose (1:1 shared 8-segment cubic Bezier: neck -> hose_ctrl -> anchor)
    float min_seg  = 1e5;
    float best_arc = 0.0;
    float best_u   = 0.0;
    for (int i = 0; i < 8; ++i) {
        float h;
        float ds = sdSegmentDist(p, rig.pts[i], rig.pts[i + 1], h);
        if (ds < min_seg) {
            min_seg  = ds;
            best_arc = mix(rig.arc[i], rig.arc[i + 1], h);
            best_u   = (float(i) + h) * 0.125;
        }
    }
    // Elastic corrugated rubber ribs centered on APERTURE_HOSE_TUBE_R_FACTOR (0.135 * R) + subtle flow pulse
    float wave_env   = smoothstep(0.0, 0.22, best_u) * (1.0 - smoothstep(0.65, 1.0, best_u));
    float pulse_dir  = (rig.eff_tool == TOOL_HOSE || rig.eff_tool == TOOL_AIRJET) ? 1.0 : -1.0;
    float flow_bulge = rig.is_active
        ? (0.007 * rig.sc * sin(best_arc * 5.2 + pulse_dir * rig.sim_t * 14.0) * wave_env)
        : 0.0;
    float hose_r = (APERTURE_HOSE_TUBE_R_FACTOR * rig.sc)
                 + (0.013 * rig.sc) * sin(best_arc * rig.rib_freq)
                 + flow_bulge;
    float d_hose = (min_seg - hose_r) * 0.78;
    res = opUnionMat(res, vec2(d_hose, MAT_HOSE));

    // 3. Fixed Central Aperture Ceiling Anchor Coupler + Rigid Straight Vertical Riser up to +inf
    vec3 ap = p - rig.anchor;
    if (length(ap) < 0.70 * rig.sc + 0.35) {
        float d_hub   = sdCappedConeY(ap, -0.10 * rig.sc, 0.16 * rig.sc, 0.26 * rig.sc, 0.32 * rig.sc) - 0.016;
        float d_ring  = sdTorusY(ap, -0.02 * rig.sc, 0.27 * rig.sc, 0.022 * rig.sc);
        res = opUnionMat(res, vec2(d_hub, MAT_GUNMETAL));
        res = opUnionMat(res, vec2(d_ring, MAT_CERAMIC));
    }
    float dy_riser  = max(rig.anchor.y - p.y, 0.0);
    float riser_r   = (APERTURE_HOSE_TUBE_R_FACTOR + 0.020) * rig.sc;
    float rad_riser = length(ap.xz) - riser_r;
    float d_riser   = (dy_riser > 0.0) ? length(vec2(max(rad_riser, 0.0), dy_riser)) : rad_riser;
    res = opUnionMat(res, vec2(d_riser, MAT_GUNMETAL));

    return res;
}

vec3 calcApertureNormal(vec3 p, ApertureRig rig) {
    const float e = 0.0035;
    vec2 k = vec2(1.0, -1.0);
    return normalize(
        k.xyy * evalApertureSDF(p + k.xyy * e, rig).x +
        k.yyx * evalApertureSDF(p + k.yyx * e, rig).x +
        k.yxy * evalApertureSDF(p + k.yxy * e, rig).x +
        k.xxx * evalApertureSDF(p + k.xxx * e, rig).x
    );
}

vec3 shadeApertureDevice(vec3 base_col, vec3 ro, vec3 rd, float t_fluid, uint eff_tool, bool is_active) {
    ApertureRig rig;
    rig.c_pos     = ren.tool_pos_radius.xyz;
    rig.sc        = clamp(ren.tool_pos_radius.w, TOOL_RADIUS_MIN, TOOL_RADIUS_MAX);
    rig.eff_tool  = eff_tool;
    rig.is_active = is_active;
    rig.sim_t     = ren.domain_max.w;

    // 1:1 shared up axis with sim_physics.glsl & portal_emit.comp
    rig.ax_u = apertureUpAxis(eff_tool, ren.tool_vel_strength.xyz);

    // Orient cute front LED eye toward camera
    vec3 to_cam = ro - rig.c_pos;
    vec3 fwd = to_cam - rig.ax_u * dot(to_cam, rig.ax_u);
    float flen = length(fwd);
    rig.ax_f = (flen > 1e-4) ? (fwd / flen) : ((abs(rig.ax_u.z) < 0.9) ? normalize(vec3(0.0, 0.0, 1.0) - rig.ax_u * rig.ax_u.z) : vec3(1.0, 0.0, 0.0));
    rig.ax_r = normalize(cross(rig.ax_u, rig.ax_f));
    rig.ax_f = cross(rig.ax_r, rig.ax_u);

    // Fixed central ceiling anchor + live 2-node spring-simulated elastic hose (v11.6)
    vec3 neck  = rig.c_pos + rig.ax_u * (APERTURE_BODY_LEN_FACTOR * rig.sc);
    rig.anchor = (ren.hose_anchor.y > 1.0) ? ren.hose_anchor.xyz : vec3(3.0, DOMAIN_MAX.y + 2.2, 2.0);
    float stretch  = clamp((ren.hose_anchor.w > 0.05) ? ren.hose_anchor.w : 1.0, 0.55, 1.90);
    rig.rib_freq   = 40.0 / mix(1.0, stretch, 0.72);

    vec3 ctrl1 = (ren.hose_anchor.y > 1.0)
        ? ren.hose_ctrl.xyz
        : (mix(neck, rig.anchor, 0.33) - vec3(0.0, 0.55, 0.0));
    vec3 ctrl2 = (ren.hose_anchor.y > 1.0)
        ? ren.hose_ctrl2.xyz
        : (mix(neck, rig.anchor, 0.67) - vec3(0.0, 0.45, 0.0));

    // Exact shared 4-point cubic Bezier (millimeter-for-millimeter match with physics & wall-draping SDF!)
    vec3 B0, B1, B2, B3;
    apertureHoseBezierControls(neck, rig.ax_u, ctrl1, ctrl2, rig.anchor, B0, B1, B2, B3);

    // Subtle orthogonal micro-vibration when actively flowing (kept < 0.008*R so silhouette stays 1:1 with sim SDF)
    vec3 chord = B3 - B0;
    float clen = max(length(chord), 0.25);
    vec3 cdir  = chord / clen;
    vec3 w_u   = normalize(cross(cdir, (abs(cdir.z) < 0.9) ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0)));
    vec3 w_v   = cross(cdir, w_u);

    // Precompute 9 centerline points + cumulative arc lengths + tight AABB ONCE per pixel!
    vec3 head_mid = rig.c_pos + rig.ax_u * (0.48 * rig.sc);
    vec3 bmin = head_mid - vec3(0.78 * rig.sc);
    vec3 bmax = head_mid + vec3(0.78 * rig.sc);
    float pad_r = (APERTURE_HOSE_TUBE_R_FACTOR + 0.09) * rig.sc;

    rig.pts[0] = B0;
    rig.arc[0] = 0.0;
    bmin = min(bmin, B0 - vec3(pad_r));
    bmax = max(bmax, B0 + vec3(pad_r));

    for (int i = 1; i <= 8; ++i) {
        float u = float(i) * 0.125;
        vec3 bp = evalApertureHosePoint(u, B0, B1, B2, B3);

        // Micro flow tremor damped cleanly to 0 at collar & anchor (never departs from physical hose SDF!)
        if (is_active) {
            float env = smoothstep(0.0, 0.25, u) * (1.0 - smoothstep(0.65, 1.0, u));
            float amp = 0.006 * rig.sc * env;
            float ph1 = u * clen * 4.6 - rig.sim_t * 11.5;
            float ph2 = u * clen * 3.4 - rig.sim_t * 8.8 + 1.4;
            bp += (w_u * sin(ph1) + w_v * cos(ph2)) * amp;
        }

        rig.pts[i] = bp;
        rig.arc[i] = rig.arc[i - 1] + length(bp - rig.pts[i - 1]);
        bmin = min(bmin, bp - vec3(pad_r));
        bmax = max(bmax, bp + vec3(pad_r));
    }
    rig.total_len = max(rig.arc[8], 0.2);

    // Guarantee deep downward gravity sag & wall-draping arch at both hose_ctrl & hose_ctrl2 never clip AABB
    bmin = min(bmin, vec3(ctrl1.x - (pad_r + 0.15), ctrl1.y - 0.35, ctrl1.z - (pad_r + 0.15)));
    bmax = max(bmax, ctrl1 + vec3(pad_r + 0.15));
    bmin = min(bmin, vec3(ctrl2.x - (pad_r + 0.15), ctrl2.y - 0.35, ctrl2.z - (pad_r + 0.15)));
    bmax = max(bmax, ctrl2 + vec3(pad_r + 0.15));

    // Extend tight AABB vertically for the fixed central ceiling anchor coupler & straight riser
    float y_top = max(rig.anchor.y + 8.0, ren.cam_pos.y + 8.0);
    float hub_pad = 0.42 * rig.sc;
    bmin = min(bmin, vec3(rig.anchor.x - hub_pad, rig.anchor.y - 0.15 * rig.sc, rig.anchor.z - hub_pad));
    bmax = max(bmax, vec3(rig.anchor.x + hub_pad, y_top,                        rig.anchor.z + hub_pad));

    vec2 bt = intersectBox(ro, rd, bmin, bmax);
    if (bt.y <= max(bt.x, 0.0)) return base_col;

    float t = max(bt.x, 0.02);
    float t_max = bt.y;
    bool hit = false;
    float mat_id = 0.0;

    int max_steps = min(64, int(ren.viewport_viz.x));
    for (int i = 0; i < max_steps; ++i) {
        if (t > t_max) break;
        vec2 h = evalApertureSDF(ro + rd * t, rig);
        if (h.x < 0.0022) {
            hit = true;
            mat_id = h.y;
            break;
        }
        t += max(h.x, 0.003);
    }

    if (!hit) return base_col;

    vec3 hp = ro + rd * t;
    vec3 N  = calcApertureNormal(hp, rig);
    vec3 V  = -rd;
    vec3 R  = reflect(rd, N);

    // 2-tap local SDF ambient occlusion for crisp Aperture crevice shadows
    float ao = clamp(0.50 + 0.50 * (evalApertureSDF(hp + N * (0.045 * rig.sc), rig).x / (0.045 * rig.sc)), 0.35, 1.0);
    ao *= clamp(0.60 + 0.40 * (evalApertureSDF(hp + N * (0.12 * rig.sc), rig).x / (0.12 * rig.sc)), 0.55, 1.0);

    float ndl  = max(dot(N, SUN_DIR), 0.0);
    float ndr  = max(dot(N, RIM_DIR), 0.0);
    float hemi = 0.5 + 0.5 * N.y;
    float fres = pow(1.0 - clamp(dot(N, V), 0.0, 1.0), 4.0);
    vec3 H_sun = normalize(SUN_DIR + V);
    vec3 env_r = sampleStudioSky(R);
    vec3 led_c = (eff_tool == TOOL_HOSE)   ? vec3(1.00, 0.46, 0.05) :
                 (eff_tool == TOOL_AIRJET) ? vec3(1.00, 0.67, 0.12) :
                 (eff_tool == TOOL_PUMP)   ? vec3(0.08, 0.68, 1.00) :
                 mix(vec3(0.55, 0.40, 1.00), vec3(0.22, 0.91, 1.00),
                     0.38 + 0.32 * sin(rig.sim_t * 5.0 + hp.y * 4.0));

    vec3 surf = vec3(0.0);
    if (mat_id < 1.5) {
        vec3 albedo = vec3(0.84, 0.88, 0.93);
        float spec = pow(max(dot(N, H_sun), 0.0), 96.0) * 1.45 + pow(max(dot(N, H_sun), 0.0), 18.0) * 0.22;
        surf = albedo * (0.28 + 0.32 * hemi + 0.82 * ndl) * ao
             + RIM_COL * ndr * 0.32 * ao
             + env_r * (0.08 + 0.42 * fres) * ao
             + SUN_COL * spec;
    } else if (mat_id < 2.5) {
        vec3 albedo = vec3(0.11, 0.135, 0.175);
        float spec = pow(max(dot(N, H_sun), 0.0), 48.0) * 1.15;
        surf = albedo * (0.30 + 0.25 * hemi + 0.85 * ndl) * ao
             + env_r * (0.14 + 0.38 * fres) * ao
             + vec3(0.70, 0.78, 0.88) * spec;
    } else if (mat_id < 3.5) {
        surf = vec3(0.015, 0.020, 0.028) * (0.5 + 0.5 * ndl) + led_c * 0.06;
    } else if (mat_id < 4.5) {
        float pulse = is_active ? (1.30 + 0.22 * sin(rig.sim_t * 9.0)) : 0.85;
        surf = mix(led_c, vec3(1.0, 0.96, 0.90), 0.22 + 0.28 * (1.0 - fres)) * (1.45 * pulse);
    } else if (mat_id < 5.5) {
        vec3 albedo = vec3(0.052, 0.062, 0.078);
        float spec = pow(max(dot(N, H_sun), 0.0), 18.0) * 0.28;
        surf = albedo * (0.32 + 0.30 * hemi + 0.88 * ndl) * ao
             + RIM_COL * ndr * 0.26 * ao
             + env_r * (0.04 + 0.16 * fres)
             + vec3(0.45, 0.52, 0.62) * spec;
    } else {
        float spec = pow(max(dot(N, H_sun), 0.0), 64.0) * 1.4;
        surf = vec3(0.28, 0.34, 0.42) * (0.35 + 0.85 * ndl) + led_c * 0.25 + vec3(0.85, 0.92, 1.0) * spec;
    }

    // Subtle colored LED bounce light cast onto adjacent ceramic & gunmetal surfaces
    if (mat_id < 3.5) {
        float led_y = (eff_tool == TOOL_HOSE) ? 0.245 :
                      (eff_tool == TOOL_AIRJET) ? 0.255 :
                      (eff_tool == TOOL_PUMP) ? 0.300 : 0.305;
        vec3 d_led = hp - (rig.c_pos + rig.ax_u * (rig.sc * led_y));
        float dist_led = length(d_led) / rig.sc;
        float bounce = exp(-dist_led * dist_led * 7.5) * (is_active ? 0.26 : 0.12);
        surf += led_c * bounce * ao;
    }

    // Gentle atmospheric fade as the rigid vertical ceiling riser climbs high above the anchor
    if (hp.y > rig.anchor.y + 0.6) {
        float ceil_fade = exp(-(hp.y - (rig.anchor.y + 0.6)) * 0.42);
        surf = mix(sampleStudioSky(rd), surf, ceil_fade);
    }

    float preview_a = is_active ? 1.0 : 0.58;

    // True depth comparison against water surface: physically tint & blend when submerged!
    if (t <= t_fluid + 0.015) {
        return mix(base_col, surf, preview_a);
    } else {
        float sub_d = max(t - t_fluid, 0.0);
        vec3 water_tint = exp(-vec3(0.65, 0.20, 0.08) * sub_d);
        vec3 sub_col = surf * water_tint * 0.78 + vec3(0.02, 0.14, 0.22) * (1.0 - water_tint);
        float sub_vis = mix(0.62, 0.34, clamp(sub_d * 0.85, 0.0, 1.0));
        return mix(base_col, sub_col, sub_vis * preview_a);
    }
}

// =============================================================================
// Interactive 3D Tool Cursor (v3.2..v11.4: Stir / Vortex / Blast + 4 Aperture Devices)
// =============================================================================
vec3 shadeToolCursor(vec3 base_col, vec3 ro, vec3 rd, float t_fluid) {
    uint  mode      = ren.tool_params.x;
    bool  is_active = (ren.tool_params.y != 0u);
    uint  eff_mode  = effectiveToolMode(mode, ren.tool_params.z);
    if (isApertureHardwareTool(eff_mode)) {
        return shadeApertureDevice(base_col, ro, rd, t_fluid, eff_mode, is_active);
    }

    vec3  c_pos   = ren.tool_pos_radius.xyz;
    float rad     = max(ren.tool_pos_radius.w, 0.12);
    vec3  t_vel   = ren.tool_vel_strength.xyz;
    bool  invert  = (ren.tool_params.z != 0u);
    float sim_t   = ren.domain_max.w;

    vec3 accent = toolAccentColor(mode, invert);

    float state_gain = is_active ? 1.0 : 0.46; // subtle hover preview vs vibrant active brush
    vec3 col = base_col;

    // 1. Ray-sphere intersection for translucent glowing brush reticle
    vec3 oc = ro - c_pos;
    float b = dot(oc, rd);
    float c = dot(oc, oc) - rad * rad;
    float disc = b * b - c;

    if (disc > 0.0) {
        float sq = sqrt(disc);
        float t0 = -b - sq;
        float t1 = -b + sq;
        float t_hit = (t0 > 0.02) ? t0 : t1;
        if (t_hit > 0.02) {
            vec3 hp = ro + rd * t_hit;
            vec3 local = (hp - c_pos) / rad;
            vec3 n = normalize(local);
            if (dot(n, rd) > 0.0) n = -n;

            // Depth-test cleanly against fluid: full brightness in front, soft x-ray tint when submerged
            float vis_depth = (t_hit <= t_fluid + 0.02) ? 1.0 : 0.36;

            float fres = pow(1.0 - clamp(dot(n, -rd), 0.0, 1.0), 2.5);
            // Crisp equatorial + meridian reticle wireframe rings
            float eq_ring = 1.0 - smoothstep(0.022, 0.055, abs(local.y));
            float mx_ring = 1.0 - smoothstep(0.020, 0.050, abs(local.x));
            float mz_ring = 1.0 - smoothstep(0.020, 0.050, abs(local.z));
            float wire = max(eq_ring, max(mx_ring, mz_ring) * 0.55);

            float fx_pattern = 0.0;
            if (mode == TOOL_VORTEX) {
                float ang = atan(local.z, local.x);
                float spin_dir = invert ? -1.0 : 1.0;
                float spiral = 0.5 + 0.5 * sin(ang * 4.0 + spin_dir * sim_t * 9.0 + local.y * 5.0);
                fx_pattern = pow(spiral, 5.0) * (1.0 - abs(local.y) * 0.7) * (is_active ? 0.65 : 0.30);
            } else if (mode == TOOL_BLAST) {
                float dir_sign = invert ? 1.0 : -1.0;
                float ring_p = fract(length(local.xz) * 2.2 + dir_sign * sim_t * 2.0);
                fx_pattern = exp(-pow(ring_p - 0.5, 2.0) * 55.0) * (is_active ? 0.72 : 0.32);
            }

            float sphere_a = clamp((0.06 + 0.58 * fres + 0.42 * wire + fx_pattern * 0.45) * state_gain * vis_depth, 0.0, 0.85);
            vec3 sphere_emit = accent * (1.05 + 0.65 * fres + 0.55 * wire + fx_pattern);
            col = col * (1.0 - sphere_a * 0.35) + sphere_emit * sphere_a;
        }
    }

    // 2. Crisp center core dot + 3D directional arrow/cone (Stir drag velocity or AirJet aim vector)
    float t_center = max(dot(c_pos - ro, rd), 0.0);
    if (t_center > 0.02) {
        float d_center = length(ro + rd * t_center - c_pos);
        float vis_c = (t_center <= t_fluid + 0.04) ? 1.0 : 0.40;
        float core = exp(-pow(d_center / (rad * 0.14), 2.0));
        col += mix(accent, vec3(1.0), 0.55) * core * 0.90 * state_gain * vis_c;
    }

    float vel_len = length(t_vel);
    if ((mode == TOOL_STIR && vel_len > 0.25) || (mode == TOOL_AIRJET && vel_len > 0.05)) {
        vec3 dir = t_vel / vel_len;
        float arrow_len = (mode == TOOL_AIRJET)
            ? (rad * 1.75)
            : clamp(vel_len * 0.14, rad * 0.55, rad * 2.1);

        // Shortest distance between camera ray (ro, rd) and 3D segment [c_pos, c_pos + dir * arrow_len]
        vec3 w0 = ro - c_pos;
        float bb = dot(rd, dir);
        float dd = dot(rd, w0);
        float ee = dot(dir, w0);
        float denom = max(1.0 - bb * bb, 1e-5);
        float s_seg = clamp((ee - bb * dd) / denom, 0.0, arrow_len);
        float t_ray = max(s_seg * bb - dd, 0.02);

        vec3 p_ray = ro + rd * t_ray;
        vec3 p_seg = c_pos + dir * s_seg;
        float d_seg = length(p_ray - p_seg);
        float vis_a = (t_ray <= t_fluid + 0.04) ? 1.0 : 0.42;

        float u_seg = s_seg / max(arrow_len, 1e-4);
        if (mode == TOOL_AIRJET) {
            // Translucent expanding pneumatic jet cone + bright centerline
            float cone_r = mix(rad * 0.28, rad * 0.85, u_seg);
            float cone_rim = exp(-pow((d_seg - cone_r) / (rad * 0.08), 2.0)) * (1.0 - u_seg * 0.35);
            float cone_axis = exp(-pow(d_seg / (rad * 0.07), 2.0)) * (1.0 - u_seg * 0.2);
            float jet_fx = (cone_rim * 0.72 + cone_axis * 0.65) * state_gain * vis_a;
            col += mix(accent, vec3(1.0, 0.92, 0.72), 0.35) * jet_fx;
        } else {
            // Crisp 3D drag-velocity arrow shaft + conical tip
            float tip_r = (u_seg > 0.70) ? (rad * 0.26 * (1.0 - u_seg) / 0.30) : (rad * 0.065);
            float arrow_mask = 1.0 - smoothstep(tip_r * 0.55, tip_r + 0.015, d_seg);
            col = mix(col, mix(accent, vec3(1.0), 0.45) * 1.25, arrow_mask * 0.88 * state_gain * vis_a);
        }
    }

    return col;
}

// =============================================================================
// Compact 3x5 Shader Bitmap Font, Air Pressure Legend & v3.3 Interactive HUD
// (100% Pure Vulkan Shader UI - zero third-party UI libraries!)
// =============================================================================
bool sampleGlyph(int ch, int cx, int cy) {
    if (cx < 0 || cx >= 3 || cy < 0 || cy >= 5) return false;
    uint bits = 0u;
    if      (ch == 65) bits = (2u<<12)|(5u<<9)|(7u<<6)|(5u<<3)|5u; // A
    else if (ch == 66) bits = (6u<<12)|(5u<<9)|(6u<<6)|(5u<<3)|6u; // B
    else if (ch == 67) bits = (3u<<12)|(4u<<9)|(4u<<6)|(4u<<3)|3u; // C
    else if (ch == 68) bits = (6u<<12)|(5u<<9)|(5u<<6)|(5u<<3)|6u; // D
    else if (ch == 69) bits = (7u<<12)|(4u<<9)|(6u<<6)|(4u<<3)|7u; // E
    else if (ch == 70) bits = (7u<<12)|(4u<<9)|(6u<<6)|(4u<<3)|4u; // F
    else if (ch == 71) bits = (3u<<12)|(4u<<9)|(5u<<6)|(5u<<3)|3u; // G
    else if (ch == 72) bits = (5u<<12)|(5u<<9)|(7u<<6)|(5u<<3)|5u; // H
    else if (ch == 73) bits = (7u<<12)|(2u<<9)|(2u<<6)|(2u<<3)|7u; // I
    else if (ch == 74) bits = (1u<<12)|(1u<<9)|(1u<<6)|(5u<<3)|2u; // J
    else if (ch == 75) bits = (5u<<12)|(5u<<9)|(6u<<6)|(5u<<3)|5u; // K
    else if (ch == 76) bits = (4u<<12)|(4u<<9)|(4u<<6)|(4u<<3)|7u; // L
    else if (ch == 77) bits = (5u<<12)|(7u<<9)|(7u<<6)|(5u<<3)|5u; // M
    else if (ch == 78) bits = (6u<<12)|(5u<<9)|(5u<<6)|(5u<<3)|5u; // N
    else if (ch == 79) bits = (2u<<12)|(5u<<9)|(5u<<6)|(5u<<3)|2u; // O
    else if (ch == 80) bits = (6u<<12)|(5u<<9)|(6u<<6)|(4u<<3)|4u; // P
    else if (ch == 82) bits = (6u<<12)|(5u<<9)|(6u<<6)|(5u<<3)|5u; // R
    else if (ch == 83) bits = (3u<<12)|(4u<<9)|(2u<<6)|(1u<<3)|6u; // S
    else if (ch == 84) bits = (7u<<12)|(2u<<9)|(2u<<6)|(2u<<3)|2u; // T
    else if (ch == 85) bits = (5u<<12)|(5u<<9)|(5u<<6)|(5u<<3)|7u; // U
    else if (ch == 86) bits = (5u<<12)|(5u<<9)|(5u<<6)|(5u<<3)|2u; // V
    else if (ch == 87) bits = (5u<<12)|(5u<<9)|(7u<<6)|(7u<<3)|5u; // W
    else if (ch == 88) bits = (5u<<12)|(5u<<9)|(2u<<6)|(5u<<3)|5u; // X
    else if (ch == 48) bits = (7u<<12)|(5u<<9)|(5u<<6)|(5u<<3)|7u; // 0
    else if (ch == 49) bits = (2u<<12)|(6u<<9)|(2u<<6)|(2u<<3)|7u; // 1
    else if (ch == 50) bits = (6u<<12)|(1u<<9)|(2u<<6)|(4u<<3)|7u; // 2
    else if (ch == 51) bits = (6u<<12)|(1u<<9)|(2u<<6)|(1u<<3)|6u; // 3
    else if (ch == 52) bits = (5u<<12)|(5u<<9)|(7u<<6)|(1u<<3)|1u; // 4
    else if (ch == 53) bits = (7u<<12)|(4u<<9)|(6u<<6)|(1u<<3)|6u; // 5
    else if (ch == 54) bits = (3u<<12)|(4u<<9)|(7u<<6)|(5u<<3)|7u; // 6
    else if (ch == 55) bits = (7u<<12)|(1u<<9)|(2u<<6)|(2u<<3)|2u; // 7
    else if (ch == 56) bits = (7u<<12)|(5u<<9)|(7u<<6)|(5u<<3)|7u; // 8
    else if (ch == 57) bits = (7u<<12)|(5u<<9)|(7u<<6)|(1u<<3)|6u; // 9
    else if (ch == 45) bits = (0u<<12)|(0u<<9)|(7u<<6)|(0u<<3)|0u; // -
    else if (ch == 43) bits = (0u<<12)|(2u<<9)|(7u<<6)|(2u<<3)|0u; // +
    else if (ch == 46) bits = (0u<<12)|(0u<<9)|(0u<<6)|(0u<<3)|2u; // .
    else if (ch == 47) bits = (1u<<12)|(1u<<9)|(2u<<6)|(4u<<3)|4u; // /
    else if (ch == 58) bits = (0u<<12)|(2u<<9)|(0u<<6)|(2u<<3)|0u; // :
    else return false;

    int bit_idx = (4 - cy) * 3 + (2 - cx);
    return ((bits >> uint(bit_idx)) & 1u) != 0u;
}

float sdRoundBox(vec2 p, vec2 bmin, vec2 bmax, float r) {
    vec2 center = 0.5 * (bmin + bmax);
    vec2 half_sz = 0.5 * (bmax - bmin);
    vec2 q = abs(p - center) - (half_sz - vec2(r));
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

// Map unified 4-row UI dropdown tool + WATER/AIR medium flag to internal TOOL_* enum
uint uiToolToInternal(uint ui_tool, bool hose_air) {
    if (ui_tool == UI_TOOL_STIR)   return TOOL_STIR;
    if (ui_tool == UI_TOOL_VORTEX) return TOOL_VORTEX;
    if (ui_tool == UI_TOOL_BLAST)  return TOOL_BLAST;
    return hose_air ? TOOL_AIRJET : TOOL_HOSE;
}

// Lookup character at index `slot` for unified 4-row UI dropdown & header (zero loop overhead!)
int uiToolNameChar(uint ui_tool, bool invert, bool hose_air, bool menu_mode, int slot) {
    if (ui_tool == UI_TOOL_STIR) {
        const int s[11] = int[](83,84,73,82,32,80,65,68,68,76,69); // "STIR PADDLE"
        return (slot >= 0 && slot < 11) ? s[slot] : 0;
    } else if (ui_tool == UI_TOOL_VORTEX) {
        const int s[6] = int[](86,79,82,84,69,88); // "VORTEX"
        return (slot >= 0 && slot < 6) ? s[slot] : 0;
    } else if (ui_tool == UI_TOOL_BLAST) {
        if (menu_mode) {
            const int s[15] = int[](66,76,65,83,84,32,47,32,83,85,67,84,73,79,78); // "BLAST / SUCTION"
            return (slot >= 0 && slot < 15) ? s[slot] : 0;
        } else if (invert) {
            const int s[7] = int[](83,85,67,84,73,79,78); // "SUCTION"
            return (slot >= 0 && slot < 7) ? s[slot] : 0;
        } else {
            const int s[5] = int[](66,76,65,83,84); // "BLAST"
            return (slot >= 0 && slot < 5) ? s[slot] : 0;
        }
    } else {
        // Unified Aperture HOSE tool
        if (menu_mode) {
            const int s[4] = int[](72,79,83,69); // "HOSE"
            return (slot >= 0 && slot < 4) ? s[slot] : 0;
        } else if (!hose_air) {
            if (!invert) {
                const int s[10] = int[](72,79,83,69,58,32,80,79,85,82); // "HOSE: POUR"
                return (slot >= 0 && slot < 10) ? s[slot] : 0;
            } else {
                const int s[10] = int[](72,79,83,69,58,32,80,85,77,80); // "HOSE: PUMP"
                return (slot >= 0 && slot < 10) ? s[slot] : 0;
            }
        } else {
            if (!invert) {
                const int s[10] = int[](72,79,83,69,58,32,66,76,79,87); // "HOSE: BLOW"
                return (slot >= 0 && slot < 10) ? s[slot] : 0;
            } else {
                const int s[10] = int[](72,79,83,69,58,32,83,85,67,75); // "HOSE: SUCK"
                return (slot >= 0 && slot < 10) ? s[slot] : 0;
            }
        }
    }
}

vec3 overlayToolHud(vec3 srgb_col, vec2 frag_xy) {
    uint flags = ren.hud_state.x;
    if ((flags & HUD_FLAG_SHOW) == 0u) return srgb_col;

    float dpi = max(float(ren.hud_state.w) * 0.01, 0.5);
    vec2 p = frag_xy / dpi;

    // Fast bounding-box early-out (>95% of pixels exit in 1 branch!)
    vec2 pmin = vec2(HUD_PANEL_X, HUD_PANEL_Y);
    vec2 pmax = vec2(HUD_PANEL_X + HUD_PANEL_W, HUD_PANEL_Y + HUD_PANEL_H);
    if (p.x < pmin.x - 10.0 || p.x > pmax.x + 10.0 ||
        p.y < pmin.y - 10.0 || p.y > pmax.y + 12.0) {
        return srgb_col;
    }

    bool dropdown_open = (flags & HUD_FLAG_DROPDOWN) != 0u;
    bool invert_on     = (flags & HUD_FLAG_INVERT) != 0u;
    bool drag_str      = (flags & HUD_FLAG_DRAG_STRENGTH) != 0u;
    bool drag_rad      = (flags & HUD_FLAG_DRAG_RADIUS) != 0u;
    bool drag_part     = (flags & HUD_FLAG_DRAG_PARTICLES) != 0u;
    bool hose_air      = (flags & HUD_FLAG_HOSE_AIR) != 0u;
    uint hover_id      = ren.hud_state.y;
    uint ui_tool       = min(ren.hud_state.z, UI_TOOL_COUNT - 1u);
    uint internal_tool = uiToolToInternal(ui_tool, hose_air);
    vec3 accent        = toolAccentColor(internal_tool, invert_on);

    // 1. Frosted obsidian-navy glass panel + soft drop shadow
    float d_panel = sdRoundBox(p, pmin, pmax, 10.0);
    float d_shad  = sdRoundBox(p - vec2(0.0, 3.0), pmin, pmax, 10.0);
    vec3 res = srgb_col;
    if (d_panel > 0.0 && d_shad < 10.0) {
        float shad = exp(-max(d_shad, 0.0) * 0.42) * 0.45;
        res *= (1.0 - shad);
    }
    if (d_panel > 1.0) return res;

    float panel_cov = smoothstep(1.0, -0.5, d_panel);
    float panel_bdr = smoothstep(1.25, 0.0, abs(d_panel));
    float top_grad  = clamp((p.y - pmin.y) / HUD_PANEL_H, 0.0, 1.0);
    vec3 panel_bg   = mix(vec3(0.068, 0.095, 0.148), vec3(0.042, 0.058, 0.094), top_grad);
    res = mix(res, panel_bg, panel_cov * 0.84);
    res = mix(res, vec3(0.32, 0.50, 0.72), panel_bdr * 0.62);

    // 2. Panel Header ("INTERACTIVE TOOL" at x=30, y=24..34, 2x crisp pixel font)
    if (p.y >= 24.0 && p.y < 34.0 && p.x >= HUD_INNER_X0) {
        int slot = int(floor((p.x - HUD_INNER_X0) / 8.0));
        float ox = p.x - HUD_INNER_X0 - float(slot) * 8.0;
        if (ox < 6.0 && slot >= 0 && slot < 16) {
            const int hdr[16] = int[](73,78,84,69,82,65,67,84,73,86,69,32,84,79,79,76);
            if (sampleGlyph(hdr[slot], int(ox * 0.5), int((p.y - 24.0) * 0.5))) {
                res = mix(res, vec3(0.62, 0.76, 0.90), 0.88);
            }
        }
    }

    // 3. Tool Dropdown Button (x = 30..250, y = 40..68)
    float d_dd = sdRoundBox(p, vec2(HUD_INNER_X0, HUD_DROPDOWN_Y0), vec2(HUD_INNER_X1, HUD_DROPDOWN_Y1), 6.0);
    if (d_dd <= 1.0) {
        bool dd_hot = (hover_id == HUD_HOVER_DROPDOWN) || dropdown_open;
        float cov = smoothstep(1.0, -0.5, d_dd);
        float bdr = smoothstep(1.2, 0.0, abs(d_dd));
        vec3 dd_bg = dd_hot ? vec3(0.115, 0.165, 0.250) : vec3(0.082, 0.118, 0.182);
        vec3 dd_bc = dd_hot ? mix(accent, vec3(0.85, 0.95, 1.0), 0.30) : vec3(0.30, 0.46, 0.66);
        res = mix(res, dd_bg, cov * 0.94);
        res = mix(res, dd_bc, bdr * (dd_hot ? 0.90 : 0.65));

        // Colored tool badge dot at (43, 54)
        float d_dot = length(p - vec2(43.0, 54.0)) - 4.2;
        if (d_dot < 3.0) {
            float glow = exp(-max(d_dot, 0.0) * 1.1) * 0.45;
            res += accent * glow;
            res = mix(res, mix(accent, vec3(1.0), 0.15), smoothstep(0.8, -0.4, d_dot));
        }

        // Active tool name at x=55, y=49..59
        if (p.y >= 49.0 && p.y < 59.0 && p.x >= 55.0 && p.x < 220.0) {
            int slot = int(floor((p.x - 55.0) / 8.0));
            float ox = p.x - 55.0 - float(slot) * 8.0;
            if (ox < 6.0) {
                int ch = uiToolNameChar(ui_tool, invert_on, hose_air, false, slot);
                if (ch != 0 && sampleGlyph(ch, int(ox * 0.5), int((p.y - 49.0) * 0.5))) {
                    res = mix(res, vec3(0.95, 0.98, 1.00), 0.96);
                }
            }
        }

        // Crisp dropdown chevron at (236, 54): down (v) when closed, up (^) when open (+Y is down!)
        vec2 cp = p - vec2(236.0, 54.0);
        if (dropdown_open) cp.y = -cp.y;
        float chev = abs(cp.y - (2.2 - abs(cp.x)));
        if (abs(cp.x) <= 4.4 && chev < 1.35) {
            res = mix(res, vec3(0.80, 0.90, 1.00), smoothstep(1.35, 0.4, chev));
        }
    }

    // 4. Strength Slider, Radius Slider & Invert Pill (rendered beneath open dropdown menu)
    // --- Strength label + numeric readout ("STRENGTH" ... "1.0X") at y=78..88 ---
    if (p.y >= 78.0 && p.y < 88.0) {
        if (p.x >= HUD_INNER_X0 && p.x < 110.0) {
            int slot = int(floor((p.x - HUD_INNER_X0) / 8.0));
            float ox = p.x - HUD_INNER_X0 - float(slot) * 8.0;
            if (ox < 6.0 && slot >= 0 && slot < 8) {
                const int lbl[8] = int[](83,84,82,69,78,71,84,72); // "STRENGTH"
                if (sampleGlyph(lbl[slot], int(ox * 0.5), int((p.y - 78.0) * 0.5))) {
                    res = mix(res, vec3(0.76, 0.85, 0.94), 0.90);
                }
            }
        } else if (p.x >= 218.0 && p.x < 250.0) {
            int slot = int(floor((p.x - 218.0) / 8.0));
            float ox = p.x - 218.0 - float(slot) * 8.0;
            if (ox < 6.0 && slot >= 0 && slot < 4) {
                int v10 = clamp(int(round(ren.hud_values.y * 10.0)), 0, 99);
                int ch = (slot == 0) ? (48 + v10 / 10) :
                         (slot == 1) ? 46 :
                         (slot == 2) ? (48 + (v10 % 10)) : 88; // "X"
                if (sampleGlyph(ch, int(ox * 0.5), int((p.y - 78.0) * 0.5))) {
                    res = mix(res, mix(accent, vec3(1.0), 0.45), 0.96);
                }
            }
        }
    }

    // --- Strength Slider Track & Thumb (y center = 103) ---
    {
        float ty = 0.5 * (HUD_STRENGTH_Y0 + HUD_STRENGTH_Y1); // 103.0
        float norm = clamp(ren.hud_values.x, 0.0, 1.0);
        float thumb_x = mix(HUD_TRACK_X0, HUD_TRACK_X1, norm);
        bool hot = (hover_id == HUD_HOVER_STRENGTH) || drag_str;

        float d_trk = sdRoundBox(p, vec2(HUD_TRACK_X0, ty - 2.6), vec2(HUD_TRACK_X1, ty + 2.6), 2.6);
        if (d_trk <= 1.0) {
            float cov = smoothstep(1.0, -0.5, d_trk);
            vec3 trk_col = (p.x <= thumb_x)
                ? mix(accent * 0.72, accent * 1.15, clamp((p.x - HUD_TRACK_X0) / max(thumb_x - HUD_TRACK_X0, 1.0), 0.0, 1.0))
                : vec3(0.11, 0.155, 0.235);
            res = mix(res, trk_col, cov * 0.95);
        }

        float thumb_r = hot ? 7.6 : 6.2;
        float d_th = length(p - vec2(thumb_x, ty)) - thumb_r;
        if (d_th < 6.0) {
            if (hot) res += accent * exp(-max(d_th, 0.0) * 0.65) * 0.42;
            float cov = smoothstep(0.9, -0.4, d_th);
            float rim = smoothstep(1.4, 0.0, abs(d_th));
            res = mix(res, vec3(0.94, 0.98, 1.00), cov);
            res = mix(res, accent, rim * (hot ? 0.95 : 0.75));
        }
    }

    // --- Radius label + numeric readout ("RADIUS" ... "0.55M") at y=124..134 ---
    if (p.y >= 124.0 && p.y < 134.0) {
        if (p.x >= HUD_INNER_X0 && p.x < 96.0) {
            int slot = int(floor((p.x - HUD_INNER_X0) / 8.0));
            float ox = p.x - HUD_INNER_X0 - float(slot) * 8.0;
            if (ox < 6.0 && slot >= 0 && slot < 6) {
                const int lbl[6] = int[](82,65,68,73,85,83); // "RADIUS"
                if (sampleGlyph(lbl[slot], int(ox * 0.5), int((p.y - 124.0) * 0.5))) {
                    res = mix(res, vec3(0.76, 0.85, 0.94), 0.90);
                }
            }
        } else if (p.x >= 210.0 && p.x < 250.0) {
            int slot = int(floor((p.x - 210.0) / 8.0));
            float ox = p.x - 210.0 - float(slot) * 8.0;
            if (ox < 6.0 && slot >= 0 && slot < 5) {
                int v100 = clamp(int(round(ren.hud_values.w * 100.0)), 0, 999);
                int ch = (slot == 0) ? (48 + v100 / 100) :
                         (slot == 1) ? 46 :
                         (slot == 2) ? (48 + (v100 / 10) % 10) :
                         (slot == 3) ? (48 + (v100 % 10)) : 77; // "M"
                if (sampleGlyph(ch, int(ox * 0.5), int((p.y - 124.0) * 0.5))) {
                    res = mix(res, mix(accent, vec3(1.0), 0.45), 0.96);
                }
            }
        }
    }

    // --- Radius Slider Track & Thumb (y center = 149) ---
    {
        float ty = 0.5 * (HUD_RADIUS_Y0 + HUD_RADIUS_Y1); // 149.0
        float norm = clamp(ren.hud_values.z, 0.0, 1.0);
        float thumb_x = mix(HUD_TRACK_X0, HUD_TRACK_X1, norm);
        bool hot = (hover_id == HUD_HOVER_RADIUS) || drag_rad;

        float d_trk = sdRoundBox(p, vec2(HUD_TRACK_X0, ty - 2.6), vec2(HUD_TRACK_X1, ty + 2.6), 2.6);
        if (d_trk <= 1.0) {
            float cov = smoothstep(1.0, -0.5, d_trk);
            vec3 trk_col = (p.x <= thumb_x)
                ? mix(vec3(0.18, 0.62, 0.88), vec3(0.36, 0.92, 1.00), clamp((p.x - HUD_TRACK_X0) / max(thumb_x - HUD_TRACK_X0, 1.0), 0.0, 1.0))
                : vec3(0.11, 0.155, 0.235);
            res = mix(res, trk_col, cov * 0.95);
        }

        float thumb_r = hot ? 7.6 : 6.2;
        float d_th = length(p - vec2(thumb_x, ty)) - thumb_r;
        if (d_th < 6.0) {
            if (hot) res += vec3(0.30, 0.88, 1.00) * exp(-max(d_th, 0.0) * 0.65) * 0.42;
            float cov = smoothstep(0.9, -0.4, d_th);
            float rim = smoothstep(1.4, 0.0, abs(d_th));
            res = mix(res, vec3(0.94, 0.98, 1.00), cov);
            res = mix(res, vec3(0.32, 0.88, 1.00), rim * (hot ? 0.95 : 0.75));
        }
    }

    // --- Toggle 1: Direction / Invert Pill (x = 30..250, y = 172..198, center y = 185) ---
    float d_inv = sdRoundBox(p, vec2(HUD_INNER_X0, HUD_INVERT_Y0), vec2(HUD_INNER_X1, HUD_INVERT_Y1), 6.0);
    if (d_inv <= 1.0) {
        bool inv_hot = (hover_id == HUD_HOVER_INVERT);
        float cov = smoothstep(1.0, -0.5, d_inv);
        float bdr = smoothstep(1.2, 0.0, abs(d_inv));
        vec3 inv_bg = invert_on
            ? (inv_hot ? vec3(0.10, 0.30, 0.46) : vec3(0.08, 0.24, 0.38))
            : (inv_hot ? vec3(0.11, 0.155, 0.235) : vec3(0.075, 0.108, 0.168));
        vec3 inv_bc = invert_on
            ? mix(accent, vec3(0.45, 0.92, 1.00), 0.40)
            : (inv_hot ? vec3(0.46, 0.64, 0.84) : vec3(0.26, 0.40, 0.58));
        res = mix(res, inv_bg, cov * 0.94);
        res = mix(res, inv_bc, bdr * (invert_on ? 0.95 : 0.65));

        // Context-smart label at x=42, y=180..190:
        // HOSE+WATER -> "FLOW: POUR" / "FLOW: PUMP", HOSE+AIR -> "FLOW: BLOW" / "FLOW: SUCK", else "MODE: NORMAL" / "MODE: INVERT"
        if (p.y >= 180.0 && p.y < 190.0 && p.x >= 42.0 && p.x < 146.0) {
            int slot = int(floor((p.x - 42.0) / 8.0));
            float ox = p.x - 42.0 - float(slot) * 8.0;
            if (ox < 6.0 && slot >= 0 && slot < 12) {
                int ch = 0;
                if (ui_tool == UI_TOOL_HOSE) {
                    if (slot < 10) {
                        if (!hose_air && !invert_on) {
                            const int s[10] = int[](70,76,79,87,58,32,80,79,85,82); // "FLOW: POUR"
                            ch = s[slot];
                        } else if (!hose_air && invert_on) {
                            const int s[10] = int[](70,76,79,87,58,32,80,85,77,80); // "FLOW: PUMP"
                            ch = s[slot];
                        } else if (hose_air && !invert_on) {
                            const int s[10] = int[](70,76,79,87,58,32,66,76,79,87); // "FLOW: BLOW"
                            ch = s[slot];
                        } else {
                            const int s[10] = int[](70,76,79,87,58,32,83,85,67,75); // "FLOW: SUCK"
                            ch = s[slot];
                        }
                    }
                } else if (invert_on) {
                    const int s[12] = int[](77,79,68,69,58,32,73,78,86,69,82,84); // "MODE: INVERT"
                    ch = s[slot];
                } else {
                    const int s[12] = int[](77,79,68,69,58,32,78,79,82,77,65,76); // "MODE: NORMAL"
                    ch = s[slot];
                }
                if (ch != 0 && sampleGlyph(ch, int(ox * 0.5), int((p.y - 180.0) * 0.5))) {
                    res = mix(res, invert_on ? vec3(0.75, 0.98, 1.00) : vec3(0.88, 0.94, 1.00), 0.94);
                }
            }
        }

        // Toggle switch indicator on right of pill (x=220..242, y=179..191, center y=185)
        float d_sw = sdRoundBox(p, vec2(220.0, 179.0), vec2(242.0, 191.0), 6.0);
        if (d_sw <= 0.8) {
            res = mix(res, invert_on ? mix(accent, vec3(0.28, 0.84, 1.0), 0.35) : vec3(0.16, 0.22, 0.32), smoothstep(0.8, -0.4, d_sw));
        }
        float knob_x = invert_on ? 236.0 : 226.0;
        float d_kn = length(p - vec2(knob_x, 185.0)) - 4.2;
        if (d_kn <= 0.8) {
            res = mix(res, vec3(0.96, 0.99, 1.00), smoothstep(0.8, -0.4, d_kn));
        }
    }

    // --- Toggle 2: Hose Medium Pill ("MEDIUM: WATER" <-> "MEDIUM: AIR", y = 206..232, center y = 219) ---
    float d_med = sdRoundBox(p, vec2(HUD_INNER_X0, HUD_MEDIUM_Y0), vec2(HUD_INNER_X1, HUD_MEDIUM_Y1), 6.0);
    if (d_med <= 1.0) {
        bool med_hot = (hover_id == HUD_HOVER_MEDIUM);
        bool is_hose_ui = (ui_tool == UI_TOOL_HOSE);
        float cov = smoothstep(1.0, -0.5, d_med);
        float bdr = smoothstep(1.2, 0.0, abs(d_med));

        vec3 med_accent = hose_air
            ? (invert_on ? vec3(0.60, 0.45, 1.00) : vec3(1.00, 0.68, 0.16))
            : vec3(0.18, 0.76, 1.00);
        vec3 med_bg_hi = hose_air
            ? (invert_on ? vec3(0.15, 0.11, 0.28) : vec3(0.24, 0.15, 0.06))
            : vec3(0.06, 0.18, 0.29);
        vec3 med_bg = is_hose_ui
            ? (med_hot ? mix(med_bg_hi, med_accent, 0.14) : med_bg_hi)
            : (med_hot ? vec3(0.11, 0.155, 0.235) : vec3(0.068, 0.095, 0.148));
        vec3 med_bc = is_hose_ui
            ? med_accent
            : (med_hot ? mix(med_accent, vec3(0.65, 0.80, 0.95), 0.4) : vec3(0.24, 0.36, 0.52));

        res = mix(res, med_bg, cov * 0.94);
        res = mix(res, med_bc, bdr * (is_hose_ui ? 0.92 : (med_hot ? 0.78 : 0.52)));

        // Label: "MEDIUM: WATER" (13) or "MEDIUM: AIR" (11) at x=42, y=214..224
        if (p.y >= 214.0 && p.y < 224.0 && p.x >= 42.0 && p.x < 154.0) {
            int slot = int(floor((p.x - 42.0) / 8.0));
            float ox = p.x - 42.0 - float(slot) * 8.0;
            if (ox < 6.0 && slot >= 0 && slot < 13) {
                int ch = 0;
                if (hose_air) {
                    if (slot < 11) {
                        const int s[11] = int[](77,69,68,73,85,77,58,32,65,73,82); // "MEDIUM: AIR"
                        ch = s[slot];
                    }
                } else {
                    const int s[13] = int[](77,69,68,73,85,77,58,32,87,65,84,69,82); // "MEDIUM: WATER"
                    ch = s[slot];
                }
                if (ch != 0 && sampleGlyph(ch, int(ox * 0.5), int((p.y - 214.0) * 0.5))) {
                    vec3 mtxt = is_hose_ui ? mix(vec3(0.92, 0.97, 1.00), med_accent, 0.28) : vec3(0.72, 0.82, 0.92);
                    res = mix(res, mtxt, is_hose_ui ? 0.96 : 0.82);
                }
            }
        }

        // Toggle switch indicator on right of pill (x=220..242, y=213..225, center y=219)
        float d_sw = sdRoundBox(p, vec2(220.0, 213.0), vec2(242.0, 225.0), 6.0);
        if (d_sw <= 0.8) {
            vec3 sw_c = is_hose_ui ? mix(med_accent * 0.85, vec3(0.18, 0.26, 0.38), 0.15) : vec3(0.16, 0.22, 0.32);
            res = mix(res, sw_c, smoothstep(0.8, -0.4, d_sw));
        }
        float knob_x = hose_air ? 236.0 : 226.0;
        float d_kn = length(p - vec2(knob_x, 219.0)) - 4.2;
        if (d_kn <= 0.8) {
            res = mix(res, vec3(0.96, 0.99, 1.00), smoothstep(0.8, -0.4, d_kn));
        }
    }

    // --- Subtle separator above v10 Particle Count Resolution Slider (y = 237.5) ---
    if (abs(p.y - 237.5) < 0.6 && p.x >= HUD_INNER_X0 && p.x <= HUD_INNER_X1) {
        res = mix(res, vec3(0.24, 0.36, 0.54), 0.55);
    }

    // --- v10 Particles label + dynamic readout ("PARTICLES" ... "8.0M" / "64.0M" / "500M") at y=242..252 ---
    if (p.y >= 242.0 && p.y < 252.0) {
        if (p.x >= HUD_INNER_X0 && p.x < 110.0) {
            int slot = int(floor((p.x - HUD_INNER_X0) / 8.0));
            float ox = p.x - HUD_INNER_X0 - float(slot) * 8.0;
            if (ox < 6.0 && slot >= 0 && slot < 9) {
                const int lbl[9] = int[](80,65,82,84,73,67,76,69,83); // "PARTICLES"
                if (sampleGlyph(lbl[slot], int(ox * 0.5), int((p.y - 242.0) * 0.5))) {
                    res = mix(res, vec3(0.76, 0.85, 0.94), 0.90);
                }
            }
        } else if (p.x >= 210.0 && p.x < 250.0) {
            float n_m = max(float(ren.hud_particles_u.x) * 1.0e-6, 0.05);
            int ch = 0;
            float x_start = 218.0;
            int n_chars = 4;
            if (n_m >= 9.95 && n_m < 99.95) {
                x_start = 210.0;
                n_chars = 5;
            }
            if (p.x >= x_start) {
                int slot = int(floor((p.x - x_start) / 8.0));
                float ox = p.x - x_start - float(slot) * 8.0;
                if (ox < 6.0 && slot >= 0 && slot < n_chars) {
                    if (n_m < 9.95) {
                        int v10 = clamp(int(round(n_m * 10.0)), 1, 99);
                        ch = (slot == 0) ? (48 + v10 / 10) :
                             (slot == 1) ? 46 :
                             (slot == 2) ? (48 + (v10 % 10)) : 77; // "8.0M"
                    } else if (n_m < 99.95) {
                        int v10 = clamp(int(round(n_m * 10.0)), 100, 999);
                        ch = (slot == 0) ? (48 + v10 / 100) :
                             (slot == 1) ? (48 + (v10 / 10) % 10) :
                             (slot == 2) ? 46 :
                             (slot == 3) ? (48 + (v10 % 10)) : 77; // "32.0M"
                    } else {
                        int v1 = clamp(int(round(n_m)), 100, 999);
                        ch = (slot == 0) ? (48 + v1 / 100) :
                             (slot == 1) ? (48 + (v1 / 10) % 10) :
                             (slot == 2) ? (48 + (v1 % 10)) : 77; // "500M"
                    }
                    if (ch != 0 && sampleGlyph(ch, int(ox * 0.5), int((p.y - 242.0) * 0.5))) {
                        vec3 part_col = mix(vec3(0.32, 0.96, 0.80), vec3(1.00, 0.80, 0.34), clamp(ren.hud_particles.x, 0.0, 1.0));
                        res = mix(res, part_col, 0.96);
                    }
                }
            }
        }
    }

    // --- v10 Logarithmic Particles Slider Track & Thumb (y center = 267) ---
    {
        float ty = 0.5 * (HUD_PARTICLES_Y0 + HUD_PARTICLES_Y1); // 267.0
        float norm = clamp(ren.hud_particles.x, 0.0, 1.0);
        float thumb_x = mix(HUD_TRACK_X0, HUD_TRACK_X1, norm);
        bool hot = (hover_id == HUD_HOVER_PARTICLES) || drag_part;
        vec3 p_acc = mix(vec3(0.18, 0.88, 0.74), vec3(1.00, 0.72, 0.18), norm);

        // Subtle logarithmic decade tick marks (5M, 50M at 1/3 and 2/3 of 0.5M..500M range)
        if (p.y >= ty + 4.5 && p.y <= ty + 8.0) {
            float tx1 = mix(HUD_TRACK_X0, HUD_TRACK_X1, 0.333333);
            float tx2 = mix(HUD_TRACK_X0, HUD_TRACK_X1, 0.666667);
            if (abs(p.x - tx1) < 0.7 || abs(p.x - tx2) < 0.7) {
                res = mix(res, vec3(0.38, 0.54, 0.72), 0.55);
            }
        }

        float d_trk = sdRoundBox(p, vec2(HUD_TRACK_X0, ty - 2.6), vec2(HUD_TRACK_X1, ty + 2.6), 2.6);
        if (d_trk <= 1.0) {
            float cov = smoothstep(1.0, -0.5, d_trk);
            float u_trk = clamp((p.x - HUD_TRACK_X0) / max(HUD_TRACK_X1 - HUD_TRACK_X0, 1.0), 0.0, 1.0);
            vec3 trk_col = (p.x <= thumb_x)
                ? mix(vec3(0.14, 0.78, 0.68), vec3(1.00, 0.72, 0.18), u_trk)
                : vec3(0.11, 0.155, 0.235);
            res = mix(res, trk_col, cov * 0.95);
        }

        float thumb_r = hot ? 7.6 : 6.2;
        float d_th = length(p - vec2(thumb_x, ty)) - thumb_r;
        if (d_th < 6.0) {
            if (hot) res += p_acc * exp(-max(d_th, 0.0) * 0.65) * 0.42;
            float cov = smoothstep(0.9, -0.4, d_th);
            float rim = smoothstep(1.4, 0.0, abs(d_th));
            res = mix(res, vec3(0.94, 0.98, 1.00), cov);
            res = mix(res, p_acc, rim * (hot ? 0.95 : 0.78));
        }
    }

    // 5. Open Dropdown Menu Popover (4 unified rows, rendered ON TOP of sliders when HUD_FLAG_DROPDOWN is set!)
    if (dropdown_open) {
        vec2 mmin = vec2(HUD_INNER_X0, HUD_MENU_Y0);
        vec2 mmax = vec2(HUD_INNER_X1, HUD_MENU_Y0 + float(UI_TOOL_COUNT) * HUD_MENU_ROW_H);
        float d_menu = sdRoundBox(p, mmin, mmax, 7.0);
        float d_mshd = sdRoundBox(p - vec2(0.0, 4.0), mmin, mmax, 7.0);
        if (d_menu > 0.0 && d_mshd < 10.0) {
            res *= (1.0 - exp(-max(d_mshd, 0.0) * 0.45) * 0.62);
        }
        if (d_menu <= 1.0) {
            float mcov = smoothstep(1.0, -0.5, d_menu);
            float mbdr = smoothstep(1.25, 0.0, abs(d_menu));
            res = mix(res, vec3(0.052, 0.078, 0.128), mcov * 0.97);

            // Identify row 0..3 (Stir Paddle, Vortex, Blast / Suction, Hose)
            int row = clamp(int(floor((p.y - HUD_MENU_Y0) / HUD_MENU_ROW_H)), 0, int(UI_TOOL_COUNT) - 1);
            uint urow = uint(row);
            float row_y0 = HUD_MENU_Y0 + float(row) * HUD_MENU_ROW_H;
            float row_cy = row_y0 + 0.5 * HUD_MENU_ROW_H;
            bool row_sel = (urow == ui_tool);
            bool row_hot = (hover_id == (HUD_HOVER_ITEM_0 + urow));
            uint row_int = uiToolToInternal(urow, hose_air);
            vec3 row_acc = toolAccentColor(row_int, (urow == UI_TOOL_BLAST || urow == UI_TOOL_HOSE) ? invert_on : false);

            if (row_hot) {
                res = mix(res, mix(vec3(0.14, 0.21, 0.32), row_acc, 0.22), mcov * 0.92);
            } else if (row_sel) {
                res = mix(res, mix(vec3(0.09, 0.14, 0.22), row_acc, 0.16), mcov * 0.90);
            }

            // Selected row left accent bar
            if (row_sel && p.x >= HUD_INNER_X0 + 2.0 && p.x <= HUD_INNER_X0 + 5.0 &&
                p.y >= row_y0 + 5.0 && p.y <= row_y0 + HUD_MENU_ROW_H - 5.0) {
                res = mix(res, row_acc, 0.95);
            }

            // Row separator lines
            if (row > 0 && abs(p.y - row_y0) < 0.6 && p.x > HUD_INNER_X0 + 8.0 && p.x < HUD_INNER_X1 - 8.0) {
                res = mix(res, vec3(0.22, 0.34, 0.50), 0.55);
            }

            // Colored tool badge dot at (44, row_cy)
            float d_rdot = length(p - vec2(44.0, row_cy)) - 4.0;
            if (d_rdot < 2.5) {
                res += row_acc * exp(-max(d_rdot, 0.0) * 1.1) * 0.38;
                res = mix(res, mix(row_acc, vec3(1.0), 0.15), smoothstep(0.8, -0.4, d_rdot));
            }

            // Row label at x=56, y=row_cy-5..row_cy+5 (exact 2x crisp pixel font)
            float ty0 = row_cy - 5.0;
            if (p.y >= ty0 && p.y < ty0 + 10.0 && p.x >= 56.0 && p.x < 242.0) {
                int slot = int(floor((p.x - 56.0) / 8.0));
                float ox = p.x - 56.0 - float(slot) * 8.0;
                if (ox < 6.0) {
                    int ch = uiToolNameChar(urow, invert_on, hose_air, true, slot);
                    if (ch != 0 && sampleGlyph(ch, int(ox * 0.5), int((p.y - ty0) * 0.5))) {
                        vec3 txt_c = (row_sel || row_hot) ? vec3(0.97, 0.99, 1.00) : vec3(0.80, 0.88, 0.96);
                        res = mix(res, txt_c, 0.96);
                    }
                }
            }

            res = mix(res, vec3(0.42, 0.64, 0.88), mbdr * 0.88);
        }
    }

    return res;
}

vec3 overlayLegend(vec3 srgb_col, vec2 frag_xy, vec2 vp, uint viz_mode) {
    if (viz_mode == VIZ_FLUID_ONLY) return srgb_col;

    float s = clamp(vp.y / 720.0, 0.75, 1.8);
    float box_w = 244.0 * s;
    float box_h = 56.0  * s;
    float pad   = 16.0  * s;

    vec2 bmin = vec2(vp.x - pad - box_w, vp.y - pad - box_h);
    vec2 bmax = vec2(vp.x - pad,         vp.y - pad);

    if (frag_xy.x < bmin.x - 2.0 || frag_xy.x > bmax.x + 2.0 ||
        frag_xy.y < bmin.y - 2.0 || frag_xy.y > bmax.y + 2.0) {
        return srgb_col;
    }

    vec2 local = (frag_xy - bmin) / s;
    vec2 half_sz = vec2(122.0, 28.0);
    vec2 q = abs(local - half_sz) - (half_sz - vec2(7.0));
    float sdf = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - 7.0;
    if (sdf > 1.0) return srgb_col;

    float panel_alpha = smoothstep(1.0, -0.5, sdf);
    float border = smoothstep(1.2, 0.0, abs(sdf));

    vec3 res = mix(srgb_col, vec3(0.045, 0.062, 0.098), panel_alpha * 0.82);
    res = mix(res, vec3(0.30, 0.48, 0.68), border * 0.58);

    if (local.x >= 12.0 && local.x <= 232.0 && local.y >= 23.0 && local.y <= 35.0) {
        float t = (local.x - 12.0) / 220.0;
        vec3 bar_col;
        if (viz_mode == VIZ_PRESSURE_PARTICLES) {
            bar_col = particleEnergyColor(t, 0.0);
        } else {
            float p_val = t * 2.0 - 1.0;
            bar_col = mix(vec3(0.06, 0.09, 0.14), airPressureColor(p_val), smoothstep(0.03, 0.35, abs(p_val)));
        }
        if (viz_mode != VIZ_PRESSURE_PARTICLES && abs(t - 0.5) < 0.004) {
            bar_col = vec3(0.85, 0.90, 0.95);
        }
        res = bar_col;
    }

    if (local.x >= 11.0 && local.x <= 233.0 && local.y >= 22.0 && local.y <= 36.0) {
        bool on_edge = (local.x < 12.0 || local.x > 232.0 || local.y < 23.0 || local.y > 35.0);
        if (on_edge) res = mix(res, vec3(0.42, 0.56, 0.72), 0.75);
    }

    int ch = 0;
    int cx = -1;
    int cy = -1;
    if (local.y >= 8.0 && local.y < 18.0 && local.x >= 12.0) {
        int slot = int(floor((local.x - 12.0) / 8.0));
        float ox = local.x - 12.0 - float(slot) * 8.0;
        if (ox < 6.0) {
            cx = int(ox * 0.5);
            cy = int((local.y - 8.0) * 0.5);
            if (viz_mode == VIZ_PRESSURE_PARTICLES) {
                const int title_p[16] = int[](83,80,69,69,68, 32, 47, 32, 80,82,69,83,83,85,82,69);
                if (slot >= 0 && slot < 16) ch = title_p[slot];
            } else {
                const int title_a[12] = int[](65,73,82, 32, 80,82,69,83,83,85,82,69);
                if (slot >= 0 && slot < 12) ch = title_a[slot];
            }
        }
    } else if (local.y >= 40.0 && local.y < 50.0 && local.x >= 12.0) {
        int slot = int(floor((local.x - 12.0) / 8.0));
        float ox = local.x - 12.0 - float(slot) * 8.0;
        if (ox < 6.0) {
            cx = int(ox * 0.5);
            cy = int((local.y - 40.0) * 0.5);
            if (viz_mode == VIZ_PRESSURE_PARTICLES) {
                if (slot == 0) ch = 48;
                else if (slot == 25) ch = 43;
                else if (slot == 26) ch = 86;
            } else {
                if (slot == 0) ch = 45;
                else if (slot == 1) ch = 68;
                else if (slot == 2) ch = 80;
                else if (slot == 13) ch = 48;
                else if (slot == 24) ch = 43;
                else if (slot == 25) ch = 68;
                else if (slot == 26) ch = 80;
            }
        }
    }
    if (ch != 0 && sampleGlyph(ch, cx, cy)) {
        res = mix(res, vec3(0.92, 0.96, 1.00), 0.92);
    }
    return res;
}

// =============================================================================
// Filmic ACES Tone Mapping & Exact sRGB Encoding
// =============================================================================
vec3 acesToneMap(vec3 x) {
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

vec3 linearToSrgb(vec3 c) {
    vec3 lo = c * 12.92;
    vec3 hi = 1.055 * pow(max(c, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055;
    return mix(lo, hi, step(vec3(0.0031308), c));
}

// =============================================================================
// Main Composite Pass (Zero Volumetric Loop -> Ultra-Fast Bilinear Composite!)
// =============================================================================
void main() {
    vec2 vp = ren.viewport_viz.xy;
    int W = int(vp.x + 0.5);
    int H = int(vp.y + 0.5);
    vec2 texel = 1.0 / max(vp, vec2(1.0));
    const uint viz_mode = VIZ_MODE_SPEC;
    uint scenario_id = uint(ren.viewport_viz.w + 0.5);

    vec2 ndc = v_uv * 2.0 - 1.0;
    vec3 view_ray = normalize(vec3(ndc.x * ren.inv_proj[0][0], ndc.y * ren.inv_proj[1][1], -1.0));
    vec3 ray_orig = ren.cam_pos.xyz;
    vec3 ray_dir  = normalize((ren.inv_view * vec4(view_ray, 0.0)).xyz);

    float ref_depth = ren.depth_bounds.w;

    vec2 box_t = intersectBox(ray_orig, ray_dir, DOMAIN_MIN, DOMAIN_MAX);
    bool hit_box = (box_t.y > max(box_t.x, 0.0));

    vec2 baf_t = vec2(1e9, -1e9);
    bool hit_baffle = false;
    if (scenario_id == SCENARIO_DAM_CHAMBER) {
        baf_t = intersectBox(ray_orig, ray_dir, DAM_BAFFLE_MIN, DAM_BAFFLE_MAX);
        hit_baffle = (baf_t.y > max(baf_t.x, 0.0)) && (baf_t.x > 0.0);
    }

    float t_nozzle = 1e9;
    vec3  n_nozzle = vec3(0.0, 1.0, 0.0);
    bool  nozzle_ring = false;
    bool  hit_nozzle = false;
    if (scenario_id == SCENARIO_AIR_CANNON) {
        hit_nozzle = intersectNozzle(ray_orig, ray_dir, t_nozzle, n_nozzle, nozzle_ring);
    }

    // 1. Sample smoothed fluid buffer via exact texelFetch (strictly clipped to glass tank box!)
    ivec2 max_pix = ivec2(max(W - 1, 0), max(H - 1, 0));
    ivec2 pix     = clamp(ivec2(gl_FragCoord.xy), ivec2(0), max_pix);
    vec4 fluid_smooth = hit_box ? texelFetch(tex_fluid_smooth, pix, 0) : vec4(1.0e4, 0.0, 0.0, 0.0);
    bool has_fluid = hit_box && isFluidDepth(fluid_smooth.r);
    float t_fluid = 1e5;
    vec3 fluid_world_pos = vec3(0.0);
    vec3 fluid_N_world   = vec3(0.0, 1.0, 0.0);

    float t_floor_fast = (ray_dir.y < -1e-4) ? ((-0.005 - ray_orig.y) / ray_dir.y) : 1e5;
    if (t_floor_fast <= 0.001 || t_floor_fast >= 120.0) t_floor_fast = 1e5;

    if (has_fluid) {
        float lin_d = max(fluid_smooth.r + ref_depth, 0.05);
        vec3 vpos = vec3(ndc.x * ren.inv_proj[0][0] * lin_d,
                         ndc.y * ren.inv_proj[1][1] * lin_d,
                         -lin_d);
        t_fluid = length(vpos);
        if (t_fluid < max(box_t.x - 0.04, 0.0) || t_fluid > box_t.y + 0.04) {
            has_fluid = false;
            t_fluid = 1e5;
        } else {
            fluid_world_pos = ray_orig + ray_dir * t_fluid;
            if (t_fluid < t_floor_fast + 0.05 || viz_mode == VIZ_AIR_VOLUME) {
                vec3 N_view = computeFluidNormalView(pix, max_pix, v_uv, texel, fluid_smooth.r, ref_depth, vpos, view_ray);
                fluid_N_world = normalize((ren.inv_view * vec4(N_view, 0.0)).xyz);
            }
        }
    }

    // 2. Trace background ONLY when visible (non-fluid, viz 2, or thin translucent spray droplets!)
    bool fluid_visible = has_fluid && (t_fluid < t_floor_fast + 0.05);
    vec2 fluid_thick = vec2(0.0);
    bool need_bg = true;
    if (fluid_visible) {
        if (viz_mode == VIZ_COMBINED || viz_mode == VIZ_FLUID_ONLY) {
            fluid_thick = texture(tex_fluid_thick, v_uv).rg;
            // Opaque bulk water (raw_thick >= 0.15) has droplet_alpha == 1.0 -> skips bg_direct completely!
            need_bg = (fluid_thick.r < 0.15);
        } else if (viz_mode == VIZ_PRESSURE_PARTICLES) {
            need_bg = false;
        }
    }

    float t_bg = t_floor_fast;
    vec3 color = vec3(0.0);
    if (need_bg) {
        color = traceBackground(ray_orig, ray_dir, viz_mode, t_bg);
        if (hit_baffle && baf_t.x >= t_fluid && viz_mode != VIZ_AIR_VOLUME) {
            vec4 baf = shadeBaffleWall(ray_orig, ray_dir, baf_t.x, DAM_BAFFLE_MIN, DAM_BAFFLE_MAX);
            color = mix(color, baf.rgb, baf.a);
        }
    }

    // 3. Shade fluid surface
    if (fluid_visible) {
        if (viz_mode == VIZ_COMBINED || viz_mode == VIZ_FLUID_ONLY) {
            color = shadeRealisticWater(
                fluid_world_pos, fluid_N_world, ray_dir,
                fluid_smooth, fluid_thick, color, viz_mode
            );
        } else if (viz_mode == VIZ_PRESSURE_PARTICLES) {
            uint raw_u = raster_vis[uint(pix.y * W + pix.x)];
            vec4 fluid_raw = unpackRasterVis(raw_u, ren.depth_bounds);
            bool has_raw = (raw_u != RASTER_EMPTY_U32);
            vec4 attr = has_raw ? fluid_raw : fluid_smooth;

            float speed_norm = clamp(attr.g / 7.5, 0.0, 1.0);
            float p_norm = clamp(attr.a / max(ren.render_params.x, 0.25), -1.0, 1.0);
            vec3 p_albedo = particleEnergyColor(speed_norm, p_norm);

            float micro = has_raw ? clamp((fluid_smooth.r - fluid_raw.r) * 18.0, -0.22, 0.32) : 0.0;
            float ndl = max(dot(fluid_N_world, SUN_DIR), 0.0);
            vec3 H = normalize(SUN_DIR - ray_dir);
            float spec = pow(max(dot(fluid_N_world, H), 0.0), 80.0);
            float fres = pow(1.0 - clamp(dot(fluid_N_world, -ray_dir), 0.0, 1.0), 4.0);

            color = p_albedo * (0.40 + 0.74 * ndl + micro * 0.35)
                  + SUN_COL * spec * 0.85
                  + vec3(0.32, 0.66, 0.98) * fres * 0.26;
        }
    }

    if (hit_baffle && (baf_t.x < t_fluid || viz_mode == VIZ_AIR_VOLUME)) {
        vec4 baf = shadeBaffleWall(ray_orig, ray_dir, baf_t.x, DAM_BAFFLE_MIN, DAM_BAFFLE_MAX);
        color = mix(color, baf.rgb, baf.a);
    }

    if (hit_nozzle && (t_nozzle < t_fluid || viz_mode == VIZ_AIR_VOLUME)) {
        color = shadeNozzle(ray_orig + ray_dir * t_nozzle, n_nozzle, ray_dir, nozzle_ring);
    }

    // 4. Composite half-res volumetric 3D air pressure + full-res 192x128x128 midplane slice (viz 2)
    if (hit_box && viz_mode != VIZ_FLUID_ONLY) {
        vec4 air_ray = texture(tex_air_ray, v_uv);

        if (viz_mode == VIZ_COMBINED) {
            color = color * (1.0 - air_ray.a * 0.62) + air_ray.rgb;
        } else if (viz_mode == VIZ_PRESSURE_PARTICLES) {
            color = color * (1.0 - air_ray.a * 0.48) + air_ray.rgb;
        } else if (viz_mode == VIZ_AIR_VOLUME) {
            float t_near = max(box_t.x, 0.0);
            float t_far  = box_t.y;
            float slice_z = mix(DOMAIN_MIN.z, DOMAIN_MAX.z, clamp(ren.render_params.w, 0.05, 0.95));
            bool hit_slice = false;
            float t_slice = -1.0;
            if (abs(ray_dir.z) > 1e-5) {
                float ts = (slice_z - ray_orig.z) / ray_dir.z;
                if (ts > t_near && ts < t_far) {
                    vec3 ps = ray_orig + ray_dir * ts;
                    if (ps.x >= DOMAIN_MIN.x && ps.x <= DOMAIN_MAX.x &&
                        ps.y >= DOMAIN_MIN.y && ps.y <= DOMAIN_MAX.y) {
                        hit_slice = true;
                        t_slice = ts;
                    }
                }
            }

            if (hit_slice) {
                // Blend far volumetric glow, razor-sharp 192x128x128 slice, then near volumetric glow
                color = color * (1.0 - air_ray.a * 0.30) + air_ray.rgb * 0.48;
                vec4 slice_rgba = evaluatePressureSlice(ray_orig + ray_dir * t_slice, scenario_id);
                color = mix(color, slice_rgba.rgb, slice_rgba.a);
                color = color * (1.0 - air_ray.a * 0.28) + air_ray.rgb * 0.52;
            } else {
                color = color * (1.0 - air_ray.a * 0.58) + air_ray.rgb;
            }

            if (has_fluid) {
                float fres = pow(1.0 - clamp(dot(fluid_N_world, -ray_dir), 0.0, 1.0), 2.5);
                color += vec3(0.28, 0.80, 1.0) * (0.35 + 1.15 * fres) * (0.05 + 0.22 * fres);
            }
        }
    }

    // 5. Interactive 3D tool cursor (v3.2) & Space blast pulse indicator
    if (ren.tool_params.y != 0u || ren.tool_params.w != 0u) {
        color = shadeToolCursor(color, ray_orig, ray_dir, t_fluid);
    }

    if (ren.blast_info.w > 0.01) {
        vec3 oc = ren.blast_info.xyz - ray_orig;
        float t_proj = max(dot(oc, ray_dir), 0.0);
        float d_ray = length(ray_orig + ray_dir * t_proj - ren.blast_info.xyz);
        float ring = exp(-pow(d_ray - 0.35, 2.0) * 45.0) + 0.45 * exp(-d_ray * d_ray * 8.0);
        color += vec3(1.0, 0.45, 0.12) * ring * clamp(ren.blast_info.w, 0.0, 1.5) * 0.85;
    }

    // 6. Front glass tank Fresnel sheen & architectural wireframe edges
    if (hit_box && box_t.x > 0.0) {
        vec3 p_front = ray_orig + ray_dir * box_t.x;
        vec3 n_front = boxNormal(p_front, DOMAIN_MIN, DOMAIN_MAX);
        float fres = pow(1.0 - clamp(dot(n_front, -ray_dir), 0.0, 1.0), 4.0);
        float edge = boxEdgeMask(p_front, DOMAIN_MIN, DOMAIN_MAX, 0.024);

        color += sampleStudioSky(reflect(ray_dir, n_front)) * fres * 0.18;
        color = mix(color, vec3(0.50, 0.78, 0.96), edge * 0.66);
    }

    // 7. Filmic ACES Tone Mapping + Exact sRGB + Shader Legend + Interactive HUD + Dither
    vec3 mapped = acesToneMap(max(color, vec3(0.0)) * 1.14);
    vec3 display_srgb = linearToSrgb(mapped);
    display_srgb = overlayLegend(display_srgb, gl_FragCoord.xy, vp, viz_mode);
    display_srgb = overlayToolHud(display_srgb, gl_FragCoord.xy);

    float dither = (ign(gl_FragCoord.xy + vec2(17.0, 31.0)) - 0.5) / 255.0;
    display_srgb = clamp(display_srgb + dither, 0.0, 1.0);

    vec3 final_out = (ren.render_params.z > 0.5)
        ? pow(max(display_srgb, vec3(0.0)), vec3(2.2))
        : display_srgb;

    out_color = vec4(final_out, 1.0);
}
