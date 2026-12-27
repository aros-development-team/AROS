#pragma once

#include "sim_shared.h"
#include "vk_context.hpp"

#include <cstdint>

class SimPipeline {
public:
    SimPipeline() = default;
    ~SimPipeline();

    SimPipeline(const SimPipeline&) = delete;
    SimPipeline& operator=(const SimPipeline&) = delete;

    void init(const VkContext& ctx, uint32_t num_particles);
    // Called after Renderer creates dsl_raster so g2p_advect can bind Set 1 (raster_vis + raster_thick)
    void init_g2p_pipeline(VkDescriptorSetLayout dsl_raster);
    void destroy();

    // Pure-GPU initialization of all particles and 3D grid (zero CPU physics loops)
    void reset(const sim_abi::SimUBO& initial_ubo, bool sort_init = false, uint32_t sort_shift = sim_abi::DEFAULT_SORT_SHIFT);

    // Pure-GPU periodic spatial binning (2-pass hierarchical scan; S=1 -> 2^3, S=2 -> 4^3; flips particle_bank_)
    void record_sort(VkCommandBuffer cmd, const sim_abi::SimUBO& ubo, uint32_t sort_shift);

    // Zero-stall in-place GPU particle resampler (requires n_new <= capacity_; flips particle_bank_)
    void record_resample(VkCommandBuffer cmd, const sim_abi::SimUBO& ubo, uint32_t n_new, uint32_t sort_shift);

    // Tiered on-demand GPU buffer growth + single-pass GPU resample when n_new > capacity_ (minimal peak VRAM)
    void grow_and_resample(const sim_abi::SimUBO& ubo, uint32_t n_new, uint32_t sort_shift);

    // Grow particle buffer capacity while preserving exact existing particles & mass_scale_ (for Portal HOSE emit)
    void ensure_capacity_preserve(uint32_t needed_particles, const sim_abi::SimUBO& ubo);

    // Computes volume-consistent emit count for Portal HOSE (0 if tank safety volume cap reached)
    uint32_t compute_hose_emit_count(float strength, float radius) const;

    // Appends emit_count fresh water particles into active bank BEFORE P2G (holds mass_scale_ constant!)
    void record_portal_emit(VkCommandBuffer cmd, const sim_abi::SimUBO& ubo, uint32_t emit_count, float jet_speed);

    // Compacts surviving particles after active Blue Portal PUMP frame (flips particle_bank_, copies survivor count)
    void record_portal_compact(VkCommandBuffer cmd, uint32_t frame_slot);
    uint32_t read_pump_survived_count(uint32_t frame_slot) const;
    void set_active_particles_after_pump(uint32_t n_survived);

    // Records all simulation compute passes (including fused G2P + raster + pass-0 stats)
    void record_step(VkCommandBuffer cmd,
                     uint32_t frame_slot,
                     const sim_abi::SimUBO& ubo,
                     uint32_t mg_cycles,
                     uint32_t mg_mode,
                     uint32_t mg_sweeps,
                     uint32_t g2p_wg,
                     float sor_omega,
                     bool run_stats,
                     bool detailed_timestamps,
                     VkDescriptorSet ds_raster,
                     bool fused_raster,
                     bool flip_z_order);

    // Call after renderer has recorded pack_volume/composite passes for the current frame
    void advance_ping_pong() { sim_set_idx_ ^= 1u; }

    // Reads the latest GPU-reduced telemetry struct for frame_slot (call after fence wait)
    sim_abi::SimStats read_stats(uint32_t frame_slot) const;

    VkDescriptorSetLayout sim_set_layout() const { return set_layout_; }
    VkDescriptorSet current_sim_set() const { return desc_sets_[sim_set_idx_][particle_bank_]; }
    uint32_t current_set_idx() const { return sim_set_idx_; }
    uint32_t num_particles() const { return num_particles_; }
    uint32_t capacity() const { return capacity_; }
    uint32_t max_particles() const { return max_particles_; }
    float mass_scale() const { return mass_scale_; }

private:
    VkPipeline create_compute_pipeline(const std::string& spv_rel_path,
                                       VkPipelineLayout layout,
                                       const VkSpecializationInfo* spec = nullptr);
    void write_particle_descriptors();
    uint32_t choose_tier_capacity(uint32_t needed) const;

    const VkContext* ctx_ = nullptr;
    uint32_t num_particles_ = sim_abi::DEFAULT_PARTICLES;
    uint32_t capacity_ = sim_abi::DEFAULT_PARTICLES;
    uint32_t max_particles_ = sim_abi::DEFAULT_PARTICLES;
    float mass_scale_ = 1.0f;
    uint32_t sim_set_idx_ = 0;
    uint32_t particle_bank_ = 0;
    uint32_t steps_since_sort_ = 0;

    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl_sort_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout g2p_pipeline_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout pl_sort_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    // [air_ping_pong][particle_bank]
    VkDescriptorSet desc_sets_[2][2] = {
        {VK_NULL_HANDLE, VK_NULL_HANDLE},
        {VK_NULL_HANDLE, VK_NULL_HANDLE}
    };
    // [0]: bank A -> bank B; [1]: bank B -> bank A
    VkDescriptorSet sort_sets_[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};

    // GPU buffers (v8: 16B ping-pong particles + 2-pass hierarchical sort + FP16 grid + 4-level MG)
    VkBufferResource sim_ubo_[2]{};
    VkBufferResource pos_aux_a_{};
    VkBufferResource vel_aux_a_{}; // f16vec4[N] (64 MB)
    VkBufferResource pos_aux_b_{};
    VkBufferResource vel_aux_b_{}; // f16vec4[N] (64 MB)
    VkBufferResource sort_counts_{};     // max 393,216 * 4 B = 1.57 MB
    VkBufferResource sort_block_base_{}; // max 384 * 4 B = 1,536 B
    VkBufferResource p2g_accum_{};
    VkBufferResource grid_fluid_vel_{};
    VkBufferResource grid_air_a_{};
    VkBufferResource grid_air_b_{};
    VkBufferResource grid_mac_old_{};
    VkBufferResource grid_mac_new_{};
    VkBufferResource grid_pressure_{};
    VkBufferResource grid_pressure_rhs_{};
    VkBufferResource stats_buf_{};
    VkBufferResource stats_readback_[2]{};
    VkBufferResource pump_count_readback_[2]{};
    VkBufferResource mg_p_coarse_{};
    VkBufferResource mg_rhs_coarse_{};

    // Compute pipelines (100% SPIR-V)
    VkPipeline pipe_init_particles_      = VK_NULL_HANDLE;
    VkPipeline pipe_init_grid_           = VK_NULL_HANDLE;
    VkPipeline pipe_sort_hist_[2]        = {VK_NULL_HANDLE, VK_NULL_HANDLE}; // [0]: S=1 (2^3), [1]: S=2 (4^3)
    VkPipeline pipe_sort_scan_blocks_    = VK_NULL_HANDLE;
    VkPipeline pipe_sort_scan_top_       = VK_NULL_HANDLE;
    VkPipeline pipe_sort_scatter_[2]     = {VK_NULL_HANDLE, VK_NULL_HANDLE}; // [0]: S=1 (2^3), [1]: S=2 (4^3)
    VkPipeline pipe_resample_particles_  = VK_NULL_HANDLE;
    VkPipeline pipe_portal_emit_         = VK_NULL_HANDLE;
    VkPipeline pipe_portal_compact_      = VK_NULL_HANDLE;
    VkPipeline pipe_p2g_                 = VK_NULL_HANDLE;
    VkPipeline pipe_grid_normalize_air_  = VK_NULL_HANDLE;
    VkPipeline pipe_pressure_divergence_ = VK_NULL_HANDLE;
    VkPipeline pipe_mg_smooth_           = VK_NULL_HANDLE;
    VkPipeline pipe_mg_restrict_         = VK_NULL_HANDLE;
    VkPipeline pipe_mg_prolong_          = VK_NULL_HANDLE;
    VkPipeline pipe_grid_project_couple_ = VK_NULL_HANDLE;
    VkPipeline pipe_g2p_advect_fast_256_ = VK_NULL_HANDLE; // STATS=0, WG=256
    VkPipeline pipe_g2p_advect_stats_256_= VK_NULL_HANDLE; // STATS=1, WG=256
    VkPipeline pipe_g2p_advect_fast_128_ = VK_NULL_HANDLE; // STATS=0, WG=128
    VkPipeline pipe_g2p_advect_stats_128_= VK_NULL_HANDLE; // STATS=1, WG=128
    VkPipeline pipe_stats_reduce_        = VK_NULL_HANDLE;
};
