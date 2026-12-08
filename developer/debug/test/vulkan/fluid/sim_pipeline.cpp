#include "sim_pipeline.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

SimPipeline::~SimPipeline() {
    destroy();
}

VkPipeline SimPipeline::create_compute_pipeline(const std::string& spv_rel_path,
                                                VkPipelineLayout layout,
                                                const VkSpecializationInfo* spec) {
    VkShaderModule mod = ctx_->load_shader_module(spv_rel_path);

    VkPipelineShaderStageCreateInfo stage{};
    stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = mod;
    stage.pName = "main";
    stage.pSpecializationInfo = spec;

    VkComputePipelineCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    ci.stage = stage;
    ci.layout = layout;

    VkPipeline pipe = VK_NULL_HANDLE;
    vk_check(vkCreateComputePipelines(ctx_->device(), VK_NULL_HANDLE, 1, &ci, nullptr, &pipe),
             ("vkCreateComputePipelines(" + spv_rel_path + ")").c_str());

    vkDestroyShaderModule(ctx_->device(), mod, nullptr);
    return pipe;
}

uint32_t SimPipeline::choose_tier_capacity(uint32_t needed) const {
    const uint32_t clamped = std::clamp(needed, sim_abi::PARTICLES_MIN, max_particles_);
    constexpr uint32_t tiers[] = {
        8000000u, 16000000u, 32000000u, 64000000u, 128000000u, 256000000u, 500000000u
    };
    for (uint32_t t : tiers) {
        if (t >= clamped) return std::min(t, max_particles_);
    }
    return max_particles_;
}

void SimPipeline::write_particle_descriptors() {
    auto write_set = [&](VkDescriptorSet ds, const VkBufferResource& ubo_buf,
                         const VkBufferResource& pos_buf, const VkBufferResource& vel_buf,
                         const VkBufferResource& air_prev, const VkBufferResource& air_curr) {
        const VkBufferResource* bufs[14] = {
            &ubo_buf, &pos_buf, &vel_buf, &p2g_accum_,
            &grid_fluid_vel_, &air_prev, &air_curr, &grid_mac_old_,
            &grid_mac_new_, &grid_pressure_, &grid_pressure_rhs_, &stats_buf_,
            &mg_p_coarse_, &mg_rhs_coarse_
        };
        std::array<VkDescriptorBufferInfo, 14> infos{};
        std::array<VkWriteDescriptorSet, 14> writes{};
        for (uint32_t i = 0; i < 14; ++i) {
            infos[i].buffer = bufs[i]->buffer;
            infos[i].offset = 0;
            infos[i].range = bufs[i]->size;

            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = ds;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = (i == 0) ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                                                : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &infos[i];
        }
        vkUpdateDescriptorSets(ctx_->device(), static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    };

    write_set(desc_sets_[0][0], sim_ubo_[0], pos_aux_a_, vel_aux_a_, grid_air_a_, grid_air_b_);
    write_set(desc_sets_[0][1], sim_ubo_[0], pos_aux_b_, vel_aux_b_, grid_air_a_, grid_air_b_);
    write_set(desc_sets_[1][0], sim_ubo_[1], pos_aux_a_, vel_aux_a_, grid_air_b_, grid_air_a_);
    write_set(desc_sets_[1][1], sim_ubo_[1], pos_aux_b_, vel_aux_b_, grid_air_b_, grid_air_a_);

    constexpr uint32_t sort_binding_ids[5] = {0u, 1u, 3u, 4u, 5u};
    auto write_sort_set = [&](VkDescriptorSet ds, const VkBufferResource& vel_in,
                              const VkBufferResource& pos_out, const VkBufferResource& vel_out) {
        const VkBufferResource* bufs[5] = {
            &sort_counts_, &sort_block_base_, &vel_in, &pos_out, &vel_out
        };
        std::array<VkDescriptorBufferInfo, 5> infos{};
        std::array<VkWriteDescriptorSet, 5> writes{};
        for (uint32_t i = 0; i < 5; ++i) {
            infos[i].buffer = bufs[i]->buffer;
            infos[i].offset = 0;
            infos[i].range = bufs[i]->size;

            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = ds;
            writes[i].dstBinding = sort_binding_ids[i];
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &infos[i];
        }
        vkUpdateDescriptorSets(ctx_->device(), static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    };
    write_sort_set(sort_sets_[0], vel_aux_a_, pos_aux_b_, vel_aux_b_); // bank 0 (A -> B)
    write_sort_set(sort_sets_[1], vel_aux_b_, pos_aux_a_, vel_aux_a_); // bank 1 (B -> A)
}

void SimPipeline::init(const VkContext& ctx, uint32_t num_particles) {
    ctx_ = &ctx;
    max_particles_ = ctx.max_supported_particles();
    num_particles_ = std::clamp(num_particles, sim_abi::PARTICLES_MIN, max_particles_);
    // Start at max(num_particles, 8M) so small runs stay lean (256 MB) while large CLI runs allocate exact requested size
    capacity_ = std::max(num_particles_, sim_abi::DEFAULT_PARTICLES);
    capacity_ = std::min(capacity_, max_particles_);
    mass_scale_ = static_cast<float>(sim_abi::REFERENCE_PARTICLES) / static_cast<float>(std::max(num_particles_, 1u));
    sim_set_idx_ = 0;
    particle_bank_ = 0;
    steps_since_sort_ = 0;

    // v10: 16B/particle total with ping-pong A/B banks + 2-pass hierarchical spatial binning + live GPU resampler
    const VkDeviceSize pos_bytes        = static_cast<VkDeviceSize>(capacity_) * 8;
    const VkDeviceSize vel_bytes        = static_cast<VkDeviceSize>(capacity_) * 8;
    const VkDeviceSize sort_count_bytes = static_cast<VkDeviceSize>(sim_abi::SORT_MAX_BINS) * sizeof(uint32_t);
    const VkDeviceSize sort_block_bytes = static_cast<VkDeviceSize>(sim_abi::SORT_MAX_BLOCKS) * sizeof(uint32_t);
    const VkDeviceSize g_i32x4_bytes    = static_cast<VkDeviceSize>(sim_abi::GRID_CELLS) * 16;
    const VkDeviceSize g_f16x4_bytes    = static_cast<VkDeviceSize>(sim_abi::GRID_CELLS) * 8;
    const VkDeviceSize g_f32_bytes      = static_cast<VkDeviceSize>(sim_abi::GRID_CELLS) * 4;
    const VkDeviceSize g_f16x2_bytes    = static_cast<VkDeviceSize>(sim_abi::GRID_CELLS) * 4;
    const VkDeviceSize mg_f32_bytes     = static_cast<VkDeviceSize>(sim_abi::MG_COARSE_CELLS) * 4;
    const VkDeviceSize mg_f16x2_bytes   = static_cast<VkDeviceSize>(sim_abi::MG_COARSE_CELLS) * 4;

    const VkBufferUsageFlags ssbo_usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const VkMemoryPropertyFlags dev_mem = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    const VkMemoryPropertyFlags host_mem = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

    for (uint32_t i = 0; i < 2; ++i) {
        sim_ubo_[i] = ctx_->create_buffer(sizeof(sim_abi::SimUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, host_mem, true);
        stats_readback_[i] = ctx_->create_buffer(sizeof(sim_abi::SimStats), VK_BUFFER_USAGE_TRANSFER_DST_BIT, host_mem, true);
        pump_count_readback_[i] = ctx_->create_buffer(sizeof(uint32_t), VK_BUFFER_USAGE_TRANSFER_DST_BIT, host_mem, true);
    }
    pos_aux_a_        = ctx_->create_buffer(pos_bytes, ssbo_usage, dev_mem);
    vel_aux_a_        = ctx_->create_buffer(vel_bytes, ssbo_usage, dev_mem);
    pos_aux_b_        = ctx_->create_buffer(pos_bytes, ssbo_usage, dev_mem);
    vel_aux_b_        = ctx_->create_buffer(vel_bytes, ssbo_usage, dev_mem);
    sort_counts_      = ctx_->create_buffer(sort_count_bytes,
                                            ssbo_usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                            dev_mem);
    sort_block_base_  = ctx_->create_buffer(sort_block_bytes, ssbo_usage, dev_mem);
    p2g_accum_        = ctx_->create_buffer(g_i32x4_bytes, ssbo_usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, dev_mem);
    grid_fluid_vel_   = ctx_->create_buffer(g_f16x4_bytes, ssbo_usage, dev_mem);
    grid_air_a_       = ctx_->create_buffer(g_f16x4_bytes, ssbo_usage, dev_mem);
    grid_air_b_       = ctx_->create_buffer(g_f16x4_bytes, ssbo_usage, dev_mem);
    grid_mac_old_     = ctx_->create_buffer(g_f16x4_bytes, ssbo_usage, dev_mem);
    grid_mac_new_     = ctx_->create_buffer(g_f16x4_bytes, ssbo_usage, dev_mem);
    grid_pressure_    = ctx_->create_buffer(g_f32_bytes, ssbo_usage, dev_mem);
    grid_pressure_rhs_= ctx_->create_buffer(g_f16x2_bytes, ssbo_usage, dev_mem);
    stats_buf_        = ctx_->create_buffer(sizeof(sim_abi::SimStats),
                                            ssbo_usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, dev_mem);
    mg_p_coarse_      = ctx_->create_buffer(mg_f32_bytes, ssbo_usage, dev_mem);
    mg_rhs_coarse_    = ctx_->create_buffer(mg_f16x2_bytes, ssbo_usage, dev_mem);

    // Descriptor Set 0 layout: b0 = SimUBO, b1..b13 = SSBOs (14 bindings)
    std::array<VkDescriptorSetLayoutBinding, 14> bindings{};
    for (uint32_t i = 0; i < 14; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = (i == 0) ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                                              : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    }

    VkDescriptorSetLayoutCreateInfo dsl_ci{};
    dsl_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dsl_ci.bindingCount = static_cast<uint32_t>(bindings.size());
    dsl_ci.pBindings = bindings.data();
    vk_check(vkCreateDescriptorSetLayout(ctx_->device(), &dsl_ci, nullptr, &set_layout_),
             "vkCreateDescriptorSetLayout(sim)");

    // Descriptor Set 1 layout for sort passes: b0, b1, b3, b4, b5 = SSBOs
    constexpr uint32_t sort_binding_ids[5] = {0u, 1u, 3u, 4u, 5u};
    std::array<VkDescriptorSetLayoutBinding, 5> sort_bindings{};
    for (uint32_t i = 0; i < 5; ++i) {
        sort_bindings[i].binding = sort_binding_ids[i];
        sort_bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        sort_bindings[i].descriptorCount = 1;
        sort_bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dsl_sort_ci{};
    dsl_sort_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dsl_sort_ci.bindingCount = static_cast<uint32_t>(sort_bindings.size());
    dsl_sort_ci.pBindings = sort_bindings.data();
    vk_check(vkCreateDescriptorSetLayout(ctx_->device(), &dsl_sort_ci, nullptr, &dsl_sort_),
             "vkCreateDescriptorSetLayout(sort)");

    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pcr.offset = 0;
    pcr.size = sizeof(sim_abi::SimPushConstants);

    VkPipelineLayoutCreateInfo pl_ci{};
    pl_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl_ci.setLayoutCount = 1;
    pl_ci.pSetLayouts = &set_layout_;
    pl_ci.pushConstantRangeCount = 1;
    pl_ci.pPushConstantRanges = &pcr;
    vk_check(vkCreatePipelineLayout(ctx_->device(), &pl_ci, nullptr, &pipeline_layout_),
             "vkCreatePipelineLayout(sim)");

    VkDescriptorSetLayout sort_pl_sets[2] = {set_layout_, dsl_sort_};
    VkPipelineLayoutCreateInfo pl_sort_ci{};
    pl_sort_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl_sort_ci.setLayoutCount = 2;
    pl_sort_ci.pSetLayouts = sort_pl_sets;
    pl_sort_ci.pushConstantRangeCount = 1;
    pl_sort_ci.pPushConstantRanges = &pcr;
    vk_check(vkCreatePipelineLayout(ctx_->device(), &pl_sort_ci, nullptr, &pl_sort_),
             "vkCreatePipelineLayout(sort)");

    std::array<VkDescriptorPoolSize, 2> pool_sizes{{
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4 * 13 + 2 * 5},
    }};
    VkDescriptorPoolCreateInfo dp_ci{};
    dp_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dp_ci.maxSets = 6;
    dp_ci.poolSizeCount = static_cast<uint32_t>(pool_sizes.size());
    dp_ci.pPoolSizes = pool_sizes.data();
    vk_check(vkCreateDescriptorPool(ctx_->device(), &dp_ci, nullptr, &desc_pool_),
             "vkCreateDescriptorPool(sim)");

    VkDescriptorSetLayout layouts[6] = {
        set_layout_, set_layout_, set_layout_, set_layout_, dsl_sort_, dsl_sort_
    };
    VkDescriptorSet flat_sets[6] = {};
    VkDescriptorSetAllocateInfo ds_ai{};
    ds_ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ds_ai.descriptorPool = desc_pool_;
    ds_ai.descriptorSetCount = 6;
    ds_ai.pSetLayouts = layouts;
    vk_check(vkAllocateDescriptorSets(ctx_->device(), &ds_ai, flat_sets),
             "vkAllocateDescriptorSets(sim)");
    desc_sets_[0][0] = flat_sets[0];
    desc_sets_[0][1] = flat_sets[1];
    desc_sets_[1][0] = flat_sets[2];
    desc_sets_[1][1] = flat_sets[3];
    sort_sets_[0]    = flat_sets[4];
    sort_sets_[1]    = flat_sets[5];

    write_particle_descriptors();

    VkSpecializationMapEntry sort_map_entry{0, 0, sizeof(uint32_t)};
    const uint32_t shift_vals[2] = {1u, 2u};
    VkSpecializationInfo sort_spec[2] = {
        {1, &sort_map_entry, sizeof(uint32_t), &shift_vals[0]},
        {1, &sort_map_entry, sizeof(uint32_t), &shift_vals[1]},
    };

    pipe_init_particles_     = create_compute_pipeline("sim/init_particles.comp.spv",      pipeline_layout_);
    pipe_init_grid_          = create_compute_pipeline("sim/init_grid.comp.spv",           pipeline_layout_);
    pipe_sort_hist_[0]       = create_compute_pipeline("sim/sort_hist.comp.spv",           pl_sort_, &sort_spec[0]);
    pipe_sort_hist_[1]       = create_compute_pipeline("sim/sort_hist.comp.spv",           pl_sort_, &sort_spec[1]);
    pipe_sort_scan_blocks_   = create_compute_pipeline("sim/sort_scan_blocks.comp.spv",    pl_sort_);
    pipe_sort_scan_top_      = create_compute_pipeline("sim/sort_scan_top.comp.spv",       pl_sort_);
    pipe_sort_scatter_[0]    = create_compute_pipeline("sim/sort_scatter.comp.spv",        pl_sort_, &sort_spec[0]);
    pipe_sort_scatter_[1]    = create_compute_pipeline("sim/sort_scatter.comp.spv",        pl_sort_, &sort_spec[1]);
    pipe_resample_particles_ = create_compute_pipeline("sim/resample_particles.comp.spv",  pl_sort_);
    pipe_portal_emit_        = create_compute_pipeline("sim/portal_emit.comp.spv",         pipeline_layout_);
    pipe_portal_compact_     = create_compute_pipeline("sim/portal_compact.comp.spv",      pl_sort_);
    pipe_p2g_                = create_compute_pipeline("sim/p2g.comp.spv",                 pipeline_layout_);
    pipe_grid_normalize_air_ = create_compute_pipeline("sim/grid_normalize_air.comp.spv",  pipeline_layout_);
    pipe_pressure_divergence_= create_compute_pipeline("sim/pressure_divergence.comp.spv", pipeline_layout_);
    pipe_mg_smooth_          = create_compute_pipeline("sim/mg_smooth.comp.spv",           pipeline_layout_);
    pipe_mg_restrict_        = create_compute_pipeline("sim/mg_restrict.comp.spv",         pipeline_layout_);
    pipe_mg_prolong_         = create_compute_pipeline("sim/mg_prolong.comp.spv",          pipeline_layout_);
    pipe_grid_project_couple_= create_compute_pipeline("sim/grid_project_couple.comp.spv", pipeline_layout_);
    pipe_stats_reduce_       = create_compute_pipeline("sim/stats_reduce.comp.spv",        pipeline_layout_);
}

void SimPipeline::init_g2p_pipeline(VkDescriptorSetLayout dsl_raster) {
    VkDescriptorSetLayout sets[2] = {set_layout_, dsl_raster};
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(sim_abi::SimPushConstants)};
    VkPipelineLayoutCreateInfo pl_ci{};
    pl_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl_ci.setLayoutCount = 2;
    pl_ci.pSetLayouts = sets;
    pl_ci.pushConstantRangeCount = 1;
    pl_ci.pPushConstantRanges = &pcr;
    vk_check(vkCreatePipelineLayout(ctx_->device(), &pl_ci, nullptr, &g2p_pipeline_layout_),
             "vkCreatePipelineLayout(g2p_fused)");

    struct G2pSpecData {
        uint32_t stats_enabled;
        uint32_t wg_size;
    };
    const std::array<VkSpecializationMapEntry, 2> map_entries{{
        {0, offsetof(G2pSpecData, stats_enabled), sizeof(uint32_t)},
        {1, offsetof(G2pSpecData, wg_size),       sizeof(uint32_t)},
    }};
    const G2pSpecData d_fast_256{0u, 256u};
    const G2pSpecData d_stat_256{1u, 256u};
    const G2pSpecData d_fast_128{0u, 128u};
    const G2pSpecData d_stat_128{1u, 128u};
    VkSpecializationInfo s_fast_256{2, map_entries.data(), sizeof(G2pSpecData), &d_fast_256};
    VkSpecializationInfo s_stat_256{2, map_entries.data(), sizeof(G2pSpecData), &d_stat_256};
    VkSpecializationInfo s_fast_128{2, map_entries.data(), sizeof(G2pSpecData), &d_fast_128};
    VkSpecializationInfo s_stat_128{2, map_entries.data(), sizeof(G2pSpecData), &d_stat_128};

    pipe_g2p_advect_fast_256_  = create_compute_pipeline("sim/g2p_advect.comp.spv", g2p_pipeline_layout_, &s_fast_256);
    pipe_g2p_advect_stats_256_ = create_compute_pipeline("sim/g2p_advect.comp.spv", g2p_pipeline_layout_, &s_stat_256);
    pipe_g2p_advect_fast_128_  = create_compute_pipeline("sim/g2p_advect.comp.spv", g2p_pipeline_layout_, &s_fast_128);
    pipe_g2p_advect_stats_128_ = create_compute_pipeline("sim/g2p_advect.comp.spv", g2p_pipeline_layout_, &s_stat_128);
}

void SimPipeline::destroy() {
    if (!ctx_ || ctx_->device() == VK_NULL_HANDLE) return;
    VkDevice dev = ctx_->device();
    vkDeviceWaitIdle(dev);

    auto destroy_pipe = [&](VkPipeline& p) {
        if (p != VK_NULL_HANDLE) {
            vkDestroyPipeline(dev, p, nullptr);
            p = VK_NULL_HANDLE;
        }
    };
    destroy_pipe(pipe_init_particles_);
    destroy_pipe(pipe_init_grid_);
    destroy_pipe(pipe_sort_hist_[0]);
    destroy_pipe(pipe_sort_hist_[1]);
    destroy_pipe(pipe_sort_scan_blocks_);
    destroy_pipe(pipe_sort_scan_top_);
    destroy_pipe(pipe_sort_scatter_[0]);
    destroy_pipe(pipe_sort_scatter_[1]);
    destroy_pipe(pipe_resample_particles_);
    destroy_pipe(pipe_portal_emit_);
    destroy_pipe(pipe_portal_compact_);
    destroy_pipe(pipe_p2g_);
    destroy_pipe(pipe_grid_normalize_air_);
    destroy_pipe(pipe_pressure_divergence_);
    destroy_pipe(pipe_mg_smooth_);
    destroy_pipe(pipe_mg_restrict_);
    destroy_pipe(pipe_mg_prolong_);
    destroy_pipe(pipe_grid_project_couple_);
    destroy_pipe(pipe_g2p_advect_fast_256_);
    destroy_pipe(pipe_g2p_advect_stats_256_);
    destroy_pipe(pipe_g2p_advect_fast_128_);
    destroy_pipe(pipe_g2p_advect_stats_128_);
    destroy_pipe(pipe_stats_reduce_);

    if (desc_pool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(dev, desc_pool_, nullptr);
        desc_pool_ = VK_NULL_HANDLE;
    }
    if (pl_sort_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, pl_sort_, nullptr);
        pl_sort_ = VK_NULL_HANDLE;
    }
    if (g2p_pipeline_layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, g2p_pipeline_layout_, nullptr);
        g2p_pipeline_layout_ = VK_NULL_HANDLE;
    }
    if (pipeline_layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, pipeline_layout_, nullptr);
        pipeline_layout_ = VK_NULL_HANDLE;
    }
    if (dsl_sort_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(dev, dsl_sort_, nullptr);
        dsl_sort_ = VK_NULL_HANDLE;
    }
    if (set_layout_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(dev, set_layout_, nullptr);
        set_layout_ = VK_NULL_HANDLE;
    }

    ctx_->destroy_buffer(mg_rhs_coarse_);
    ctx_->destroy_buffer(mg_p_coarse_);
    for (uint32_t i = 0; i < 2; ++i) {
        ctx_->destroy_buffer(pump_count_readback_[i]);
        ctx_->destroy_buffer(stats_readback_[i]);
        ctx_->destroy_buffer(sim_ubo_[i]);
    }
    ctx_->destroy_buffer(stats_buf_);
    ctx_->destroy_buffer(grid_pressure_rhs_);
    ctx_->destroy_buffer(grid_pressure_);
    ctx_->destroy_buffer(grid_mac_new_);
    ctx_->destroy_buffer(grid_mac_old_);
    ctx_->destroy_buffer(grid_air_b_);
    ctx_->destroy_buffer(grid_air_a_);
    ctx_->destroy_buffer(grid_fluid_vel_);
    ctx_->destroy_buffer(p2g_accum_);
    ctx_->destroy_buffer(sort_block_base_);
    ctx_->destroy_buffer(sort_counts_);
    ctx_->destroy_buffer(vel_aux_b_);
    ctx_->destroy_buffer(pos_aux_b_);
    ctx_->destroy_buffer(vel_aux_a_);
    ctx_->destroy_buffer(pos_aux_a_);
    ctx_ = nullptr;
}

void SimPipeline::reset(const sim_abi::SimUBO& initial_ubo, bool sort_init, uint32_t sort_shift) {
    const uint32_t target_n = std::clamp(initial_ubo.num_particles, sim_abi::PARTICLES_MIN, max_particles_);
    if (target_n > capacity_) {
        vkDeviceWaitIdle(ctx_->device());
        const uint32_t new_cap = choose_tier_capacity(target_n);
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(new_cap) * 8;
        ctx_->destroy_buffer(pos_aux_a_);
        ctx_->destroy_buffer(vel_aux_a_);
        ctx_->destroy_buffer(pos_aux_b_);
        ctx_->destroy_buffer(vel_aux_b_);
        pos_aux_a_ = ctx_->create_buffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vel_aux_a_ = ctx_->create_buffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        pos_aux_b_ = ctx_->create_buffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vel_aux_b_ = ctx_->create_buffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        capacity_ = new_cap;
        write_particle_descriptors();
    }
    num_particles_ = target_n;
    mass_scale_ = static_cast<float>(sim_abi::REFERENCE_PARTICLES) / static_cast<float>(std::max(num_particles_, 1u));
    sim_set_idx_ = 0;
    particle_bank_ = 0;
    steps_since_sort_ = 0;
    sim_abi::SimUBO ubo = initial_ubo;
    ubo.num_particles = num_particles_;
    ubo.mass_scale = mass_scale_;
    const uint32_t t_stride = sim_abi::compute_thick_stride(num_particles_);
    ubo.thick_weight_scale = static_cast<float>(t_stride) * mass_scale_;
    ubo.thick_mask = t_stride - 1u;
    ubo.particle_spacing = 0.0175f * std::cbrt(mass_scale_);
    ubo.flags = sim_abi::SIM_FLAG_STATS;
    std::memcpy(sim_ubo_[0].mapped, &ubo, sizeof(sim_abi::SimUBO));

    const uint32_t gx = sim_abi::GRID_X / sim_abi::WG_GRID_X;
    const uint32_t gy = sim_abi::GRID_Y / sim_abi::WG_GRID_Y;
    const uint32_t gz = sim_abi::GRID_Z / sim_abi::WG_GRID_Z;
    const uint32_t px = (num_particles_ + sim_abi::WG_PARTICLE_X - 1) / sim_abi::WG_PARTICLE_X;
    const uint32_t cx = (sim_abi::GRID_CELLS + sim_abi::WG_PARTICLE_X - 1) / sim_abi::WG_PARTICLE_X;

    VkCommandBuffer cmd = ctx_->begin_single_time_cmd();
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout_,
                            0, 1, &desc_sets_[0][0], 0, nullptr);

    // Pure GPU init of 3D grid (also clears p2g_accum + stats) + all N particles
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_init_grid_);
    vkCmdDispatch(cmd, gx, gy, gz);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_init_particles_);
    vkCmdDispatch(cmd, px, 1, 1);

    ctx_->compute_barrier(cmd);

    if (sort_init) {
        record_sort(cmd, ubo, sort_shift);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout_,
                                0, 1, &desc_sets_[0][particle_bank_], 0, nullptr);
    }

    // Populate initial GPU stats (both pass 0 particles & pass 1 grid)
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_stats_reduce_);
    sim_abi::SimPushConstants pc{0, 0, 0.0f, 0.0f};
    vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, px, 1, 1);
    ctx_->compute_barrier(cmd);

    pc.pass_param = 1;
    vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, cx, 1, 1);

    VkBufferMemoryBarrier bmb{};
    bmb.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    bmb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    bmb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    bmb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bmb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bmb.buffer = stats_buf_.buffer;
    bmb.size = sizeof(sim_abi::SimStats);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 1, &bmb, 0, nullptr);

    VkBufferCopy region{0, 0, sizeof(sim_abi::SimStats)};
    vkCmdCopyBuffer(cmd, stats_buf_.buffer, stats_readback_[0].buffer, 1, &region);
    vkCmdCopyBuffer(cmd, stats_buf_.buffer, stats_readback_[1].buffer, 1, &region);

    ctx_->end_single_time_cmd(cmd);
}

void SimPipeline::record_sort(VkCommandBuffer cmd, const sim_abi::SimUBO& ubo, uint32_t sort_shift) {
    std::memcpy(sim_ubo_[sim_set_idx_].mapped, &ubo, sizeof(sim_abi::SimUBO));

    const uint32_t s = (sort_shift == 2u) ? 2u : 1u;
    const uint32_t s_idx = s - 1u;
    const uint32_t num_bins = sim_abi::sort_num_bins(s);
    const uint32_t num_blocks = sim_abi::sort_num_blocks(s);
    const VkDeviceSize fill_bytes = static_cast<VkDeviceSize>(num_bins) * sizeof(uint32_t);
    const uint32_t px = (num_particles_ + sim_abi::WG_PARTICLE_X - 1) / sim_abi::WG_PARTICLE_X;

    // 1. Zero-fill active histogram counts slice
    VkBufferMemoryBarrier b_pre{};
    b_pre.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    b_pre.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    b_pre.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b_pre.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b_pre.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b_pre.buffer = sort_counts_.buffer;
    b_pre.size = fill_bytes;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 1, &b_pre, 0, nullptr);

    vkCmdFillBuffer(cmd, sort_counts_.buffer, 0, fill_bytes, 0);

    VkBufferMemoryBarrier b_post{};
    b_post.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    b_post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b_post.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    b_post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b_post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b_post.buffer = sort_counts_.buffer;
    b_post.size = fill_bytes;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, nullptr, 1, &b_post, 0, nullptr);

    // 2. Bind active particle bank (Set 0) + sort destination bank (Set 1)
    VkDescriptorSet sets[2] = {desc_sets_[sim_set_idx_][particle_bank_], sort_sets_[particle_bank_]};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_sort_, 0, 2, sets, 0, nullptr);

    // 3. Histogram (8M particles -> 2^3 [393,216] or 4^3 [49,152] Z-slab major bins)
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_sort_hist_[s_idx]);
    vkCmdDispatch(cmd, px, 1, 1);
    ctx_->compute_barrier(cmd);

    // 4a. Block-local exclusive prefix sum (1024 bins/WG -> 384 or 48 WGs)
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_sort_scan_blocks_);
    vkCmdDispatch(cmd, num_blocks, 1, 1);
    ctx_->compute_barrier(cmd);

    // 4b. Top-level exclusive prefix sum over block totals (1 WG, 2 KB LDS)
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_sort_scan_top_);
    sim_abi::SimPushConstants pc_top{static_cast<int32_t>(num_blocks), 0, 0.0f, 0.0f};
    vkCmdPushConstants(cmd, pl_sort_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_top), &pc_top);
    vkCmdDispatch(cmd, 1, 1, 1);
    ctx_->compute_barrier(cmd);

    // 5. Hierarchical bin-coalesced scatter into alternate particle bank
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_sort_scatter_[s_idx]);
    vkCmdDispatch(cmd, px, 1, 1);
    ctx_->compute_barrier(cmd);

    particle_bank_ ^= 1u;
    steps_since_sort_ = 0u;
}

void SimPipeline::record_resample(VkCommandBuffer cmd, const sim_abi::SimUBO& ubo, uint32_t n_new, uint32_t /*sort_shift*/) {
    const uint32_t target_n = std::clamp(n_new, sim_abi::PARTICLES_MIN, capacity_);
    if (target_n == num_particles_) return;

    std::memcpy(sim_ubo_[sim_set_idx_].mapped, &ubo, sizeof(sim_abi::SimUBO));

    const uint32_t n_old = num_particles_;
    const uint32_t px_new = (target_n + sim_abi::WG_PARTICLE_X - 1u) / sim_abi::WG_PARTICLE_X;
    const float new_mass_scale = mass_scale_ * (static_cast<float>(n_old) / static_cast<float>(target_n));
    const float spacing = 0.0175f * std::cbrt(new_mass_scale);
    const float jitter_r = 0.38f * spacing;

    VkDescriptorSet sets[2] = {desc_sets_[sim_set_idx_][particle_bank_], sort_sets_[particle_bank_]};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_sort_, 0, 2, sets, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_resample_particles_);

    sim_abi::SimPushConstants pc_res{
        static_cast<int32_t>(n_old),
        static_cast<int32_t>(target_n),
        jitter_r,
        0.0f
    };
    vkCmdPushConstants(cmd, pl_sort_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_res), &pc_res);
    vkCmdDispatch(cmd, px_new, 1, 1);
    ctx_->compute_barrier(cmd);

    particle_bank_ ^= 1u;
    num_particles_ = target_n;
    mass_scale_ = new_mass_scale;
}

void SimPipeline::grow_and_resample(const sim_abi::SimUBO& ubo, uint32_t n_new, uint32_t /*sort_shift*/) {
    const uint32_t target_n = std::clamp(n_new, sim_abi::PARTICLES_MIN, max_particles_);
    if (target_n <= capacity_) {
        if (target_n == num_particles_) return;
        VkCommandBuffer cmd = ctx_->begin_single_time_cmd();
        record_resample(cmd, ubo, target_n, sim_abi::DEFAULT_SORT_SHIFT);
        ctx_->end_single_time_cmd(cmd);
        return;
    }

    vkDeviceWaitIdle(ctx_->device());

    const uint32_t new_cap = choose_tier_capacity(target_n);
    const VkDeviceSize new_bytes = static_cast<VkDeviceSize>(new_cap) * 8;
    const VkBufferUsageFlags ssbo_usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const VkMemoryPropertyFlags dev_mem = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

    const uint32_t src_bank = particle_bank_;
    VkBufferResource& old_pos_src  = (src_bank == 0u) ? pos_aux_a_ : pos_aux_b_;
    VkBufferResource& old_vel_src  = (src_bank == 0u) ? vel_aux_a_ : vel_aux_b_;
    VkBufferResource& old_pos_idle = (src_bank == 0u) ? pos_aux_b_ : pos_aux_a_;
    VkBufferResource& old_vel_idle = (src_bank == 0u) ? vel_aux_b_ : vel_aux_a_;

    // 1. Free inactive old bank FIRST so peak VRAM never holds two full A+B pairs
    ctx_->destroy_buffer(old_pos_idle);
    ctx_->destroy_buffer(old_vel_idle);

    // 2. Allocate destination bank at new_cap
    VkBufferResource new_pos_dst = ctx_->create_buffer(new_bytes, ssbo_usage, dev_mem);
    VkBufferResource new_vel_dst = ctx_->create_buffer(new_bytes, ssbo_usage, dev_mem);

    // 3. Point sort_sets_[src_bank] b4/b5 at new_pos_dst / new_vel_dst and run single-pass GPU resampler
    std::array<VkDescriptorBufferInfo, 2> dst_infos{};
    dst_infos[0] = {new_pos_dst.buffer, 0, new_pos_dst.size};
    dst_infos[1] = {new_vel_dst.buffer, 0, new_vel_dst.size};
    std::array<VkWriteDescriptorSet, 2> dst_writes{};
    for (uint32_t i = 0; i < 2; ++i) {
        dst_writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        dst_writes[i].dstSet = sort_sets_[src_bank];
        dst_writes[i].dstBinding = 4u + i;
        dst_writes[i].descriptorCount = 1;
        dst_writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        dst_writes[i].pBufferInfo = &dst_infos[i];
    }
    vkUpdateDescriptorSets(ctx_->device(), 2, dst_writes.data(), 0, nullptr);

    std::memcpy(sim_ubo_[sim_set_idx_].mapped, &ubo, sizeof(sim_abi::SimUBO));

    const uint32_t n_old = num_particles_;
    const uint32_t px_new = (target_n + sim_abi::WG_PARTICLE_X - 1u) / sim_abi::WG_PARTICLE_X;
    const float new_mass_scale = mass_scale_ * (static_cast<float>(n_old) / static_cast<float>(target_n));
    const float spacing = 0.0175f * std::cbrt(new_mass_scale);
    const float jitter_r = 0.38f * spacing;

    VkCommandBuffer cmd = ctx_->begin_single_time_cmd();
    VkDescriptorSet sets[2] = {desc_sets_[sim_set_idx_][src_bank], sort_sets_[src_bank]};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_sort_, 0, 2, sets, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_resample_particles_);
    sim_abi::SimPushConstants pc_res{
        static_cast<int32_t>(n_old),
        static_cast<int32_t>(target_n),
        jitter_r,
        0.0f
    };
    vkCmdPushConstants(cmd, pl_sort_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_res), &pc_res);
    vkCmdDispatch(cmd, px_new, 1, 1);
    ctx_->end_single_time_cmd(cmd);

    // 4. Free old active source bank and allocate partner bank at new_cap
    ctx_->destroy_buffer(old_pos_src);
    ctx_->destroy_buffer(old_vel_src);

    VkBufferResource new_pos_partner = ctx_->create_buffer(new_bytes, ssbo_usage, dev_mem);
    VkBufferResource new_vel_partner = ctx_->create_buffer(new_bytes, ssbo_usage, dev_mem);

    pos_aux_a_ = new_pos_dst;
    vel_aux_a_ = new_vel_dst;
    pos_aux_b_ = new_pos_partner;
    vel_aux_b_ = new_vel_partner;
    particle_bank_ = 0u;
    capacity_ = new_cap;
    num_particles_ = target_n;
    mass_scale_ = new_mass_scale;
    write_particle_descriptors();
}

void SimPipeline::ensure_capacity_preserve(uint32_t needed_particles, const sim_abi::SimUBO& ubo) {
    const uint32_t clamped = std::min(needed_particles, max_particles_);
    if (clamped <= capacity_) return;

    vkDeviceWaitIdle(ctx_->device());

    const uint32_t new_cap = choose_tier_capacity(clamped);
    const VkDeviceSize new_bytes = static_cast<VkDeviceSize>(new_cap) * 8;
    const VkBufferUsageFlags ssbo_usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const VkMemoryPropertyFlags dev_mem = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

    const uint32_t src_bank = particle_bank_;
    VkBufferResource& old_pos_src  = (src_bank == 0u) ? pos_aux_a_ : pos_aux_b_;
    VkBufferResource& old_vel_src  = (src_bank == 0u) ? vel_aux_a_ : vel_aux_b_;
    VkBufferResource& old_pos_idle = (src_bank == 0u) ? pos_aux_b_ : pos_aux_a_;
    VkBufferResource& old_vel_idle = (src_bank == 0u) ? vel_aux_b_ : vel_aux_a_;

    ctx_->destroy_buffer(old_pos_idle);
    ctx_->destroy_buffer(old_vel_idle);

    VkBufferResource new_pos_dst = ctx_->create_buffer(new_bytes, ssbo_usage, dev_mem);
    VkBufferResource new_vel_dst = ctx_->create_buffer(new_bytes, ssbo_usage, dev_mem);

    std::array<VkDescriptorBufferInfo, 2> dst_infos{};
    dst_infos[0] = {new_pos_dst.buffer, 0, new_pos_dst.size};
    dst_infos[1] = {new_vel_dst.buffer, 0, new_vel_dst.size};
    std::array<VkWriteDescriptorSet, 2> dst_writes{};
    for (uint32_t i = 0; i < 2; ++i) {
        dst_writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        dst_writes[i].dstSet = sort_sets_[src_bank];
        dst_writes[i].dstBinding = 4u + i;
        dst_writes[i].descriptorCount = 1;
        dst_writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        dst_writes[i].pBufferInfo = &dst_infos[i];
    }
    vkUpdateDescriptorSets(ctx_->device(), 2, dst_writes.data(), 0, nullptr);

    std::memcpy(sim_ubo_[sim_set_idx_].mapped, &ubo, sizeof(sim_abi::SimUBO));

    const uint32_t n_live = num_particles_;
    const uint32_t px_live = (n_live + sim_abi::WG_PARTICLE_X - 1u) / sim_abi::WG_PARTICLE_X;

    // Verbatim 1-to-1 copy of [0..n_live) into the larger destination bank
    VkCommandBuffer cmd = ctx_->begin_single_time_cmd();
    VkDescriptorSet sets[2] = {desc_sets_[sim_set_idx_][src_bank], sort_sets_[src_bank]};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_sort_, 0, 2, sets, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_resample_particles_);
    sim_abi::SimPushConstants pc_copy{
        static_cast<int32_t>(n_live),
        static_cast<int32_t>(n_live),
        0.0f,
        0.0f
    };
    vkCmdPushConstants(cmd, pl_sort_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_copy), &pc_copy);
    vkCmdDispatch(cmd, px_live, 1, 1);
    ctx_->end_single_time_cmd(cmd);

    ctx_->destroy_buffer(old_pos_src);
    ctx_->destroy_buffer(old_vel_src);

    VkBufferResource new_pos_partner = ctx_->create_buffer(new_bytes, ssbo_usage, dev_mem);
    VkBufferResource new_vel_partner = ctx_->create_buffer(new_bytes, ssbo_usage, dev_mem);

    pos_aux_a_ = new_pos_dst;
    vel_aux_a_ = new_vel_dst;
    pos_aux_b_ = new_pos_partner;
    vel_aux_b_ = new_vel_partner;
    particle_bank_ = 0u;
    capacity_ = new_cap;
    write_particle_descriptors();
}

uint32_t SimPipeline::compute_hose_emit_count(float strength, float radius) const {
    if (strength <= 0.0f || num_particles_ >= max_particles_) return 0u;
    constexpr double kMaxTankVolumeRef = 22000000.0; // ~92% full tank safety cap in 8M reference units
    const double ms = std::max(1.0e-5, static_cast<double>(mass_scale_));
    const double cur_vol = static_cast<double>(num_particles_) * ms;
    if (cur_vol >= kMaxTankVolumeRef) return 0u;

    const double r_ratio = static_cast<double>(std::clamp(radius, 0.15f, 2.0f)) / 0.55;
    const double raw_emit = 28000.0 * static_cast<double>(strength) * r_ratio * r_ratio / ms;
    const uint32_t desired = static_cast<uint32_t>(std::clamp(std::llround(raw_emit), 512LL, 250000LL));
    const uint32_t room_n = max_particles_ - num_particles_;
    const uint32_t room_vol = static_cast<uint32_t>(std::max(0.0, (kMaxTankVolumeRef - cur_vol) / ms));
    return std::min({desired, room_n, room_vol});
}

void SimPipeline::record_portal_emit(VkCommandBuffer cmd, const sim_abi::SimUBO& ubo,
                                     uint32_t emit_count, float jet_speed) {
    if (emit_count == 0u || num_particles_ + emit_count > capacity_) return;

    std::memcpy(sim_ubo_[sim_set_idx_].mapped, &ubo, sizeof(sim_abi::SimUBO));

    const uint32_t start_idx = num_particles_;
    const uint32_t px_emit = (emit_count + sim_abi::WG_PARTICLE_X - 1u) / sim_abi::WG_PARTICLE_X;

    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout_,
                            0, 1, &desc_sets_[sim_set_idx_][particle_bank_], 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_portal_emit_);
    sim_abi::SimPushConstants pc_emit{
        static_cast<int32_t>(start_idx),
        static_cast<int32_t>(emit_count),
        jet_speed,
        0.0f
    };
    vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_emit), &pc_emit);
    vkCmdDispatch(cmd, px_emit, 1, 1);
    ctx_->compute_barrier(cmd);

    num_particles_ += emit_count;
}

void SimPipeline::record_portal_compact(VkCommandBuffer cmd, uint32_t frame_slot) {
    const uint32_t n_in = num_particles_;
    const uint32_t px = (n_in + sim_abi::WG_PARTICLE_X - 1u) / sim_abi::WG_PARTICLE_X;

    // 1. Zero 4-byte survivor counter at sort_counts[0]
    VkBufferMemoryBarrier b_pre{};
    b_pre.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    b_pre.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    b_pre.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b_pre.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b_pre.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b_pre.buffer = sort_counts_.buffer;
    b_pre.size = sizeof(uint32_t);
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 1, &b_pre, 0, nullptr);

    vkCmdFillBuffer(cmd, sort_counts_.buffer, 0, sizeof(uint32_t), 0);

    VkBufferMemoryBarrier b_post{};
    b_post.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    b_post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b_post.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    b_post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b_post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b_post.buffer = sort_counts_.buffer;
    b_post.size = sizeof(uint32_t);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, nullptr, 1, &b_post, 0, nullptr);

    // 2. Subgroup-coalesced stream compaction into opposite particle bank
    VkDescriptorSet sets[2] = {desc_sets_[sim_set_idx_][particle_bank_], sort_sets_[particle_bank_]};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_sort_, 0, 2, sets, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_portal_compact_);
    sim_abi::SimPushConstants pc_cmp{static_cast<int32_t>(n_in), 0, 0.0f, 0.0f};
    vkCmdPushConstants(cmd, pl_sort_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_cmp), &pc_cmp);
    vkCmdDispatch(cmd, px, 1, 1);

    // 3. Copy 4-byte survivor count to host-visible readback buffer + compute barrier for destination bank
    VkBufferMemoryBarrier b_rb{};
    b_rb.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    b_rb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    b_rb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b_rb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b_rb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b_rb.buffer = sort_counts_.buffer;
    b_rb.size = sizeof(uint32_t);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 1, &b_rb, 0, nullptr);

    VkBufferCopy region{0, 0, sizeof(uint32_t)};
    vkCmdCopyBuffer(cmd, sort_counts_.buffer, pump_count_readback_[frame_slot % 2u].buffer, 1, &region);

    ctx_->compute_barrier(cmd);
    particle_bank_ ^= 1u;
}

uint32_t SimPipeline::read_pump_survived_count(uint32_t frame_slot) const {
    uint32_t cnt = num_particles_;
    const auto& rb = pump_count_readback_[frame_slot % 2u];
    if (rb.mapped) {
        std::memcpy(&cnt, rb.mapped, sizeof(uint32_t));
    }
    return std::clamp(cnt, 1u, num_particles_);
}

void SimPipeline::set_active_particles_after_pump(uint32_t n_survived) {
    num_particles_ = std::clamp(n_survived, 1u, capacity_);
}

void SimPipeline::record_step(VkCommandBuffer cmd,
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
                              bool flip_z_order) {
    sim_abi::SimUBO step_ubo = ubo;
    step_ubo.flags = (run_stats ? sim_abi::SIM_FLAG_STATS : 0u) |
                     (fused_raster ? sim_abi::SIM_FLAG_FUSED_RASTER : 0u) |
                     (flip_z_order ? sim_abi::SIM_FLAG_FLIP_Z_ORDER : 0u);
    std::memcpy(sim_ubo_[sim_set_idx_].mapped, &step_ubo, sizeof(sim_abi::SimUBO));

    const uint32_t gx = sim_abi::GRID_X / sim_abi::WG_GRID_X;
    const uint32_t gy = sim_abi::GRID_Y / sim_abi::WG_GRID_Y;
    const uint32_t gz = sim_abi::GRID_Z / sim_abi::WG_GRID_Z;
    const uint32_t px = (num_particles_ + sim_abi::WG_PARTICLE_X - 1) / sim_abi::WG_PARTICLE_X;
    const uint32_t cx = (sim_abi::GRID_CELLS + sim_abi::WG_PARTICLE_X - 1) / sim_abi::WG_PARTICLE_X;

    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout_,
                            0, 1, &desc_sets_[sim_set_idx_][particle_bank_], 0, nullptr);

    if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_GRID_CLEAR_END);

    // 1. P2G scatter (8,000,000 particles -> 3D grid)
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_p2g_);
    vkCmdDispatch(cmd, px, 1, 1);
    ctx_->compute_barrier(cmd);
    if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_P2G_END);

    // 2. Normalize fluid velocity + conditional p2g_accum clear + advect air + reset stats
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_grid_normalize_air_);
    vkCmdDispatch(cmd, gx, gy, gz);
    ctx_->compute_barrier(cmd);
    if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_GRID_NORM_AIR_END);

    // 3. Coupled fluid+air divergence & compressibility RHS
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_pressure_divergence_);
    vkCmdDispatch(cmd, gx, gy, gz);
    ctx_->compute_barrier(cmd);
    if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_PRESSURE_DIV_END);

    // 4. 4-Level Geometric Multigrid V-Cycle Pressure Solver (LDS halo-tiled RB-GS)
    auto dispatch_mg_level = [&](int level) {
        const uint32_t d = 1u << static_cast<uint32_t>(level);
        vkCmdDispatch(cmd, gx / d, gy / d, gz / d);
    };

    auto smooth_lvl = [&](int level, int sweeps) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_mg_smooth_);
        sim_abi::SimPushConstants pc{level, sweeps, sor_omega, 0.0f};
        vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        dispatch_mg_level(level);
        ctx_->compute_barrier(cmd);
    };

    auto restrict_to = [&](int coarse_level) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_mg_restrict_);
        sim_abi::SimPushConstants pc{coarse_level, 0, 0.0f, 0.0f};
        vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        dispatch_mg_level(coarse_level);
        ctx_->compute_barrier(cmd);
    };

    auto prolong_to = [&](int fine_level) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_mg_prolong_);
        sim_abi::SimPushConstants pc{fine_level, 0, 0.0f, 0.0f};
        vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        dispatch_mg_level(fine_level);
        ctx_->compute_barrier(cmd);
    };

    int l0_pre = 2, l0_post = 2, l1_pre = 2, l1_post = 2, l2_pre = 3, l2_post = 3, l3_sweeps = 4;
    bool l3_pair = true;
    switch (mg_sweeps) {
        case sim_abi::MG_SWEEPS_33:
            l0_pre = 3; l0_post = 3; l1_pre = 3; l1_post = 3; l2_pre = 4; l2_post = 4; l3_pair = true;  l3_sweeps = 4; break;
        case sim_abi::MG_SWEEPS_23:
            l0_pre = 2; l0_post = 3; l1_pre = 3; l1_post = 3; l2_pre = 4; l2_post = 4; l3_pair = true;  l3_sweeps = 4; break;
        case sim_abi::MG_SWEEPS_22:
            l0_pre = 2; l0_post = 2; l1_pre = 3; l1_post = 3; l2_pre = 4; l2_post = 4; l3_pair = true;  l3_sweeps = 4; break;
        case sim_abi::MG_SWEEPS_22C:
            l0_pre = 2; l0_post = 2; l1_pre = 2; l1_post = 3; l2_pre = 4; l2_post = 4; l3_pair = true;  l3_sweeps = 4; break;
        case sim_abi::MG_SWEEPS_22CC:
            l0_pre = 2; l0_post = 2; l1_pre = 2; l1_post = 2; l2_pre = 3; l2_post = 3; l3_pair = true;  l3_sweeps = 4; break;
        case sim_abi::MG_SWEEPS_22CC6:
            l0_pre = 2; l0_post = 2; l1_pre = 2; l1_post = 2; l2_pre = 3; l2_post = 3; l3_pair = false; l3_sweeps = 6; break;
        default:
            break;
    }

    auto coarse_v_cycle = [&]() {
        smooth_lvl(1, l1_pre);
        restrict_to(2);
        smooth_lvl(2, l2_pre);
        restrict_to(3);
        smooth_lvl(3, l3_sweeps);
        if (l3_pair) smooth_lvl(3, l3_sweeps);
        prolong_to(2);
        smooth_lvl(2, l2_post);
        prolong_to(1);
        smooth_lvl(1, l1_post);
    };

    if (mg_mode == sim_abi::MG_MODE_V1) {
        // Variant B: 1 strong V-cycle (14 dispatches)
        smooth_lvl(0, l0_pre);
        restrict_to(1);
        coarse_v_cycle();
        prolong_to(0);
        smooth_lvl(0, l0_post);
    } else if (mg_mode == sim_abi::MG_MODE_W1) {
        // Variant C: 1 fine L0 visit + 2x SLC-resident coarse L1-L3 W-cycle (24 dispatches)
        smooth_lvl(0, l0_pre);
        restrict_to(1);
        coarse_v_cycle();
        coarse_v_cycle();
        prolong_to(0);
        smooth_lvl(0, l0_post);
    } else {
        // Legacy v2/v4: mg_cycles full V-cycles (28 dispatches for 2 cycles)
        const uint32_t cycles = std::max(1u, mg_cycles);
        const int l0_sweeps = (cycles == 1u) ? 3 : 2;
        for (uint32_t c = 0; c < cycles; ++c) {
            smooth_lvl(0, l0_sweeps);
            restrict_to(1);
            coarse_v_cycle();
            prolong_to(0);
            smooth_lvl(0, l0_sweeps);
        }
    }
    if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_PRESSURE_SOLVE_END);

    // 5. Pressure projection + two-way fluid-air drag/compression coupling
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_grid_project_couple_);
    vkCmdDispatch(cmd, gx, gy, gz);

    // Combined compute + transfer barrier (ensures both grid_project_couple AND pre-step raster fills completed)
    {
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_GRID_PROJECT_END);

    // 6. Specialized Mega-Fused G2P + RK2 Advection + 8M Compute Raster (+ optional Pass-0 Stats)
    const bool use_128 = (g2p_wg == 128u);
    const uint32_t wg = use_128 ? 128u : 256u;
    const uint32_t g2p_px = (num_particles_ + wg - 1u) / wg;
    VkPipeline g2p_pipe = use_128
        ? (run_stats ? pipe_g2p_advect_stats_128_ : pipe_g2p_advect_fast_128_)
        : (run_stats ? pipe_g2p_advect_stats_256_ : pipe_g2p_advect_fast_256_);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g2p_pipe);
    VkDescriptorSet g2p_sets[2] = {desc_sets_[sim_set_idx_][particle_bank_], ds_raster};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g2p_pipeline_layout_,
                            0, 2, g2p_sets, 0, nullptr);
    sim_abi::SimPushConstants pc_g2p{
        0, 0,
        std::exp(-0.15f * step_ubo.dt),
        std::exp(-1.5f  * step_ubo.dt)
    };
    vkCmdPushConstants(cmd, g2p_pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_g2p), &pc_g2p);
    vkCmdDispatch(cmd, g2p_px, 1, 1);
    ctx_->compute_barrier(cmd);
    if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_G2P_ADVECT_END);

    // 7. Grid-only stats reduction (pass 1; particle pass 0 was fused into g2p_advect!)
    if (run_stats) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout_,
                                0, 1, &desc_sets_[sim_set_idx_][particle_bank_], 0, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_stats_reduce_);
        sim_abi::SimPushConstants pc1{1, 0, 0.0f, 0.0f};
        vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc1), &pc1);
        vkCmdDispatch(cmd, cx, 1, 1);

        VkBufferMemoryBarrier bmb{};
        bmb.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        bmb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        bmb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        bmb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bmb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bmb.buffer = stats_buf_.buffer;
        bmb.size = sizeof(sim_abi::SimStats);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 1, &bmb, 0, nullptr);

        VkBufferCopy region{0, 0, sizeof(sim_abi::SimStats)};
        vkCmdCopyBuffer(cmd, stats_buf_.buffer, stats_readback_[frame_slot % 2u].buffer, 1, &region);
    }

    if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_STATS_REDUCE_END);
    ++steps_since_sort_;
}

sim_abi::SimStats SimPipeline::read_stats(uint32_t frame_slot) const {
    sim_abi::SimStats out{};
    const auto& rb = stats_readback_[frame_slot % 2u];
    if (rb.mapped) {
        std::memcpy(&out, rb.mapped, sizeof(sim_abi::SimStats));
    }
    return out;
}
