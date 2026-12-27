#pragma once

#include <vulkan/vulkan.h>

#include <functional>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

struct VkBufferResource {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr;
};

struct VkImageResource {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent3D extent{0, 0, 0};
    VkImageLayout current_layout = VK_IMAGE_LAYOUT_UNDEFINED;
};

// Fixed GPU timestamp slot indices (all written outside render passes)
enum GpuTimestampSlot : uint32_t {
    TS_SIM_START = 0,
    TS_GRID_CLEAR_END = 1,
    TS_P2G_END = 2,
    TS_GRID_NORM_AIR_END = 3,
    TS_PRESSURE_DIV_END = 4,
    TS_PRESSURE_SOLVE_END = 5,
    TS_GRID_PROJECT_END = 6,
    TS_G2P_ADVECT_END = 7,
    TS_STATS_REDUCE_END = 8,
    TS_RENDER_START = 9,
    TS_PACK_VOLUME_END = 10,
    TS_PARTICLE_SPLAT_END = 11,
    TS_PARTICLE_THICK_END = 12,
    TS_DEPTH_SMOOTH_END = 13,
    TS_AIR_RAYMARCH_END = 14,
    TS_COMPOSITE_END = 15,
    TS_COUNT = 16
};

struct GpuPassTimingsMs {
    double grid_clear = 0.0;
    double p2g = 0.0;
    double grid_normalize_air = 0.0;
    double pressure_divergence = 0.0;
    double pressure_solve = 0.0;
    double grid_project_couple = 0.0;
    double g2p_advect = 0.0;
    double stats_reduce = 0.0;
    double sim_total = 0.0;

    double pack_volume = 0.0;
    double particle_splat = 0.0;
    double particle_thickness = 0.0;
    double depth_smooth = 0.0;
    double air_raymarch = 0.0;
    double fluid_composite = 0.0;
    double render_total = 0.0;
    double frame_total = 0.0;
};

void vk_check(VkResult res, const char* what);

class VkContext {
public:
    static constexpr uint32_t MAX_FRAMES_IN_FLIGHT = 2;

    VkContext() = default;
    ~VkContext();

    VkContext(const VkContext&) = delete;
    VkContext& operator=(const VkContext&) = delete;

    // make_surface, when given, is called with the new instance before a
    // physical device is looked for: the window the application draws to
    // decides the device, so the surface has to exist first, and the device
    // taken is one that presents to it.
    void init(bool headless, const std::vector<const char*>& extra_instance_exts,
              const std::function<VkSurfaceKHR(VkInstance)>& make_surface = {});
    void destroy();

    uint32_t find_memory_type(uint32_t type_filter, VkMemoryPropertyFlags props) const;

    VkBufferResource create_buffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                   VkMemoryPropertyFlags mem_props, bool map_memory = false) const;
    void destroy_buffer(VkBufferResource& buf) const;

    VkImageResource create_image_2d(uint32_t width, uint32_t height, VkFormat format,
                                    VkImageUsageFlags usage, VkImageAspectFlags aspect) const;
    VkImageResource create_image_3d(uint32_t width, uint32_t height, uint32_t depth,
                                    VkFormat format, VkImageUsageFlags usage) const;
    void destroy_image(VkImageResource& img) const;

    VkShaderModule load_shader_module(const std::string& rel_spv_path) const;

    void transition_image(VkCommandBuffer cmd, VkImageResource& img,
                          VkImageLayout new_layout, VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT) const;

    struct ImageTransition {
        VkImageResource* img;
        VkImageLayout new_layout;
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    };
    void transition_images(VkCommandBuffer cmd, const ImageTransition* items, uint32_t count) const;

    void compute_barrier(VkCommandBuffer cmd) const;

    VkCommandBuffer begin_single_time_cmd() const;
    void end_single_time_cmd(VkCommandBuffer cmd) const;

    void reset_query_pool(VkCommandBuffer cmd, uint32_t frame_slot, bool detailed = true) const;
    void write_timestamp(VkCommandBuffer cmd, uint32_t frame_slot, GpuTimestampSlot slot) const;
    GpuPassTimingsMs read_timings_ms(uint32_t frame_slot, bool detailed = true) const;

    VkInstance instance() const { return instance_; }
    VkPhysicalDevice physical_device() const { return physical_device_; }
    VkDevice device() const { return device_; }
    VkQueue queue() const { return queue_; }
    uint32_t queue_family() const { return queue_family_; }
    VkCommandPool command_pool() const { return command_pool_; }
    bool timestamps_supported() const { return timestamps_supported_; }

    const std::string& device_name() const { return device_name_; }
    const std::string& driver_info() const { return driver_info_; }
    const VkPhysicalDeviceLimits& limits() const { return limits_; }
    uint64_t device_vram_bytes() const { return device_vram_bytes_; }
    uint32_t max_supported_particles() const;
    double timestamp_period_ns() const { return timestamp_period_ns_; }

private:
    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queue_family_ = 0;
    VkCommandPool command_pool_ = VK_NULL_HANDLE;
    VkQueryPool query_pools_[MAX_FRAMES_IN_FLIGHT] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    bool timestamps_supported_ = false;
    double timestamp_period_ns_ = 1.0;

    std::string device_name_;
    std::string driver_info_;
    VkPhysicalDeviceLimits limits_{};
    uint64_t device_vram_bytes_ = 0;
};
