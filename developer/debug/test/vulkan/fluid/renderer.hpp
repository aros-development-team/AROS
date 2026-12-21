#pragma once

#include "sim_shared.h"
#include "vk_context.hpp"

#include <cstdint>
#include <string>
#include <vector>

class Renderer {
public:
    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    void init_headless(const VkContext& ctx, VkDescriptorSetLayout sim_set_layout,
                       uint32_t width, uint32_t height);

    void init_interactive(const VkContext& ctx, VkDescriptorSetLayout sim_set_layout,
                          VkSurfaceKHR surface, uint32_t width, uint32_t height);

    void resize(uint32_t new_width, uint32_t new_height);
    void destroy();

    // Interactive swapchain acquire; returns false if swapchain needs resize
    bool acquire_next_image(VkSemaphore image_available, uint32_t& out_image_index);

    // Uploads RenderUBO for frame_slot (call before SimPipeline::record_step so fused g2p sees it)
    void upload_ubo(uint32_t frame_slot, const sim_abi::RenderUBO& ubo);

    // Pre-step inter-frame synchronization (before TS_SIM_START) + vkCmdFillBuffer clears
    void record_prepare_raster(VkCommandBuffer cmd);
    void record_clear_raster_buffers(VkCommandBuffer cmd);

    // Records v3 render passes (pack_volume, optional standalone particle_raster, thick_blur,
    // depth_smooth H+V, air_raymarch, fluid_composite) + optional screenshot copy.
    void record_render(VkCommandBuffer cmd,
                       uint32_t frame_slot,
                       VkDescriptorSet sim_set,
                       uint32_t num_particles,
                       uint32_t swapchain_image_index,
                       bool already_rasterized,
                       bool capture_screenshot,
                       bool detailed_timestamps);

    // Interactive present; returns false if swapchain needs resize
    bool present(VkSemaphore render_finished, uint32_t image_index);

    // Writes the captured staging buffer to a PNG file (call after fence wait)
    bool save_captured_png(const std::string& path) const;

    VkDescriptorSetLayout raster_set_layout() const { return dsl_raster_; }
    VkDescriptorSet raster_set(uint32_t frame_slot) const { return ds_raster_[frame_slot % 2u]; }

    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    bool output_is_srgb() const { return output_is_srgb_; }
    bool is_headless() const { return headless_; }

private:
    void create_static_resources(VkDescriptorSetLayout sim_set_layout);
    void create_swapchain(uint32_t width, uint32_t height);
    void destroy_swapchain();
    void create_size_dependent_resources();
    void destroy_size_dependent_resources();
    void create_render_pass();
    void destroy_render_pass();
    void create_pipelines();
    void destroy_pipelines();
    void update_descriptors();

    const VkContext* ctx_ = nullptr;
    VkDescriptorSetLayout sim_set_layout_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    bool headless_ = true;
    uint32_t width_ = 1280;
    uint32_t height_ = 720;
    bool output_is_srgb_ = false;
    bool output_is_bgra_ = false;
    bool swapchain_supports_transfer_src_ = false;

    // Swapchain (interactive mode)
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat output_format_ = VK_FORMAT_R8G8B8A8_UNORM;
    std::vector<VkImage> swapchain_images_;
    std::vector<VkImageView> swapchain_views_;
    std::vector<VkFramebuffer> composite_fbs_;

    // Offscreen target (headless mode) + screenshot readback
    VkImageResource offscreen_color_{};
    VkBufferResource readback_staging_{};

    // Downsampled 3D volumes (static size: VOL_X x VOL_Y x VOL_Z = 96x64x64)
    VkImageResource air_vol_{};
    VkImageResource aux_vol_{};

    // v3 Compute rasterizer SSBOs & 2D intermediate targets (size-dependent)
    VkBufferResource raster_vis_{};   // uint[W * H]
    VkBufferResource raster_thick_{}; // uint[2 * (W/2) * (H/2)]
    VkImageResource fluid_tmp_{};     // RGBA16F (W x H)
    VkImageResource fluid_smooth_{};  // RGBA16F (W x H)
    VkImageResource fluid_thick_{};   // RG16F   (W/2 x H/2)
    VkImageResource air_ray_{};       // RGBA16F (W/2 x H/2)

    VkRenderPass rp_composite_ = VK_NULL_HANDLE;
    VkSampler linear_sampler_ = VK_NULL_HANDLE;
    VkBufferResource render_ubo_[2]{};

    // Descriptor layouts, pool, sets (double-buffered for 2-frame-in-flight)
    VkDescriptorSetLayout dsl_pack_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl_raster_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl_thick_blur_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl_smooth_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl_air_ray_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl_composite_ = VK_NULL_HANDLE;

    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet ds_pack_ = VK_NULL_HANDLE;
    VkDescriptorSet ds_raster_[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDescriptorSet ds_thick_blur_[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDescriptorSet ds_smooth_h_[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDescriptorSet ds_smooth_v_[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDescriptorSet ds_air_ray_[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDescriptorSet ds_composite_[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};

    // Pipeline layouts & pipelines
    VkPipelineLayout pl_pack_ = VK_NULL_HANDLE;
    VkPipelineLayout pl_raster_ = VK_NULL_HANDLE;
    VkPipelineLayout pl_thick_blur_ = VK_NULL_HANDLE;
    VkPipelineLayout pl_smooth_ = VK_NULL_HANDLE;
    VkPipelineLayout pl_air_ray_ = VK_NULL_HANDLE;
    VkPipelineLayout pl_composite_ = VK_NULL_HANDLE;

    VkPipeline pipe_pack_ = VK_NULL_HANDLE;
    VkPipeline pipe_raster_ = VK_NULL_HANDLE;
    VkPipeline pipe_thick_blur_ = VK_NULL_HANDLE;
    VkPipeline pipe_smooth_ = VK_NULL_HANDLE;
    VkPipeline pipe_air_ray_ = VK_NULL_HANDLE;
    VkPipeline pipe_composite_[4] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    uint32_t last_viz_mode_[2] = {0u, 0u};
};
