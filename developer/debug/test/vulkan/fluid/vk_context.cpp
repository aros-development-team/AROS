#include "vk_context.hpp"
#include "sim_shared.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <set>
#ifdef __AROS__
#include "vkfluid_shaders.h"
#else
#include <filesystem>
#include <fstream>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

void vk_check(VkResult res, const char* what) {
    if (res != VK_SUCCESS) {
        throw std::runtime_error(std::string("Vulkan error in ") + what +
                                 " (VkResult=" + std::to_string(static_cast<int>(res)) + ")");
    }
}

namespace {

#ifndef __AROS__
std::filesystem::path executable_dir() {
#ifdef __APPLE__
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size > 0) {
        std::string buf(size, '\0');
        if (_NSGetExecutablePath(buf.data(), &size) == 0) {
            std::error_code ec;
            auto canon = std::filesystem::weakly_canonical(std::filesystem::path(buf.c_str()), ec);
            if (!ec) return canon.parent_path();
            return std::filesystem::path(buf.c_str()).parent_path();
        }
    }
#endif
    return std::filesystem::current_path();
}
#endif

void ensure_moltenvk_icd_env() {
#ifdef __APPLE__
    if (std::getenv("VK_DRIVER_FILES") != nullptr || std::getenv("VK_ICD_FILENAMES") != nullptr) {
        return;
    }
    const auto exe_dir = executable_dir();
    std::vector<std::filesystem::path> candidates = {
        exe_dir / ".." / "Resources" / "vulkan" / "icd.d" / "MoltenVK_icd.json",
        "/opt/homebrew/opt/molten-vk/etc/vulkan/icd.d/MoltenVK_icd.json",
        "/opt/homebrew/share/vulkan/icd.d/MoltenVK_icd.json",
        "/usr/local/opt/molten-vk/etc/vulkan/icd.d/MoltenVK_icd.json",
        "/usr/local/share/vulkan/icd.d/MoltenVK_icd.json",
    };
    for (const auto& path : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) {
            const auto resolved = std::filesystem::weakly_canonical(path, ec);
            const std::string p_str = ec ? path.string() : resolved.string();
            setenv("VK_DRIVER_FILES", p_str.c_str(), 0);
            setenv("VK_ICD_FILENAMES", p_str.c_str(), 0);
            break;
        }
    }
#endif
}

bool has_extension(const std::vector<VkExtensionProperties>& exts, const char* name) {
    for (const auto& e : exts) {
        if (std::strcmp(e.extensionName, name) == 0) return true;
    }
    return false;
}

} // namespace

VkContext::~VkContext() {
    destroy();
}

void VkContext::init(bool headless, const std::vector<const char*>& extra_instance_exts,
                     const std::function<VkSurfaceKHR(VkInstance)>& make_surface) {
    ensure_moltenvk_icd_env();

    uint32_t inst_ext_count = 0;
    vk_check(vkEnumerateInstanceExtensionProperties(nullptr, &inst_ext_count, nullptr),
             "vkEnumerateInstanceExtensionProperties");
    std::vector<VkExtensionProperties> avail_inst_exts(inst_ext_count);
    vk_check(vkEnumerateInstanceExtensionProperties(nullptr, &inst_ext_count, avail_inst_exts.data()),
             "vkEnumerateInstanceExtensionProperties(list)");

    std::vector<const char*> enabled_inst_exts;
    std::set<std::string> added_exts;
    auto add_ext = [&](const char* name) {
        if (added_exts.insert(name).second) {
            enabled_inst_exts.push_back(name);
        }
    };

    for (const char* e : extra_instance_exts) {
        add_ext(e);
    }

    VkInstanceCreateFlags inst_flags = 0;
    if (has_extension(avail_inst_exts, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        add_ext(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        inst_flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
    if (has_extension(avail_inst_exts, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME)) {
        add_ext(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
    }

    VkApplicationInfo app_info{};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "Vulkan 8M Fluid + Air Pressure";
    app_info.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    app_info.pEngineName = "PureVulkanShaderEngine";
    app_info.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    app_info.apiVersion = VK_API_VERSION_1_2;

    VkInstanceCreateInfo inst_ci{};
    inst_ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    inst_ci.flags = inst_flags;
    inst_ci.pApplicationInfo = &app_info;
    inst_ci.enabledExtensionCount = static_cast<uint32_t>(enabled_inst_exts.size());
    inst_ci.ppEnabledExtensionNames = enabled_inst_exts.data();

    vk_check(vkCreateInstance(&inst_ci, nullptr, &instance_), "vkCreateInstance");

    // The surface comes before the device: the physical devices of an
    // instance that draws are those of its surface.
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (make_surface) {
        surface = make_surface(instance_);
    }

    uint32_t gpu_count = 0;
    vk_check(vkEnumeratePhysicalDevices(instance_, &gpu_count, nullptr), "vkEnumeratePhysicalDevices");
    if (gpu_count == 0) {
        throw std::runtime_error("No Vulkan physical devices found");
    }
    std::vector<VkPhysicalDevice> gpus(gpu_count);
    vk_check(vkEnumeratePhysicalDevices(instance_, &gpu_count, gpus.data()), "vkEnumeratePhysicalDevices(list)");

    // Select first GPU supporting Graphics + Compute + Transfer
    physical_device_ = VK_NULL_HANDLE;
    for (VkPhysicalDevice pd : gpus) {
        uint32_t qf_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qf_count);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, qfs.data());
        for (uint32_t i = 0; i < qf_count; ++i) {
            const VkQueueFlags req = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
            if ((qfs[i].queueFlags & req) != req) continue;
            if (surface != VK_NULL_HANDLE) {
                VkBool32 presents = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface, &presents);
                if (!presents) continue;
            }
            {
                physical_device_ = pd;
                queue_family_ = i;
                timestamps_supported_ = (qfs[i].timestampValidBits > 0);
                break;
            }
        }
        if (physical_device_ != VK_NULL_HANDLE) break;
    }
    if (physical_device_ == VK_NULL_HANDLE) {
        throw std::runtime_error("No Vulkan device with unified Graphics+Compute+Transfer queue found");
    }

    VkPhysicalDeviceProperties2 props2{};
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    VkPhysicalDeviceDriverProperties driver_props{};
    driver_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
    props2.pNext = &driver_props;
    vkGetPhysicalDeviceProperties2(physical_device_, &props2);

    device_name_ = props2.properties.deviceName;
    driver_info_ = std::string(driver_props.driverName) + " " + driver_props.driverInfo;
    limits_ = props2.properties.limits;
    timestamp_period_ns_ = static_cast<double>(limits_.timestampPeriod);
    if (!limits_.timestampComputeAndGraphics || timestamp_period_ns_ <= 0.0) {
        timestamps_supported_ = false;
    }

    VkPhysicalDeviceMemoryProperties mem_props{};
    vkGetPhysicalDeviceMemoryProperties(physical_device_, &mem_props);
    device_vram_bytes_ = 0;
    for (uint32_t i = 0; i < mem_props.memoryHeapCount; ++i) {
        if (mem_props.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
            device_vram_bytes_ = std::max<uint64_t>(device_vram_bytes_, mem_props.memoryHeaps[i].size);
        }
    }

    uint32_t dev_ext_count = 0;
    vk_check(vkEnumerateDeviceExtensionProperties(physical_device_, nullptr, &dev_ext_count, nullptr),
             "vkEnumerateDeviceExtensionProperties");
    std::vector<VkExtensionProperties> avail_dev_exts(dev_ext_count);
    vk_check(vkEnumerateDeviceExtensionProperties(physical_device_, nullptr, &dev_ext_count, avail_dev_exts.data()),
             "vkEnumerateDeviceExtensionProperties(list)");

    std::vector<const char*> enabled_dev_exts;
    if (!headless) {
        enabled_dev_exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }
    if (has_extension(avail_dev_exts, "VK_KHR_portability_subset")) {
        enabled_dev_exts.push_back("VK_KHR_portability_subset");
    }
    const bool has_atomic_float = has_extension(avail_dev_exts, VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME);
    if (has_atomic_float) {
        enabled_dev_exts.push_back(VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME);
    }

    float queue_priority = 1.0f;
    VkDeviceQueueCreateInfo q_ci{};
    q_ci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    q_ci.queueFamilyIndex = queue_family_;
    q_ci.queueCount = 1;
    q_ci.pQueuePriorities = &queue_priority;

    // Query and enable Vulkan 1.1/1.2 FP16/Int8/16-bit storage + float atomics
    VkPhysicalDeviceShaderAtomicFloatFeaturesEXT atomic_float_feats{};
    atomic_float_feats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT;

    VkPhysicalDeviceVulkan12Features vk12_feats{};
    vk12_feats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    vk12_feats.pNext = has_atomic_float ? &atomic_float_feats : nullptr;

    VkPhysicalDeviceVulkan11Features vk11_feats{};
    vk11_feats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    vk11_feats.pNext = &vk12_feats;

    VkPhysicalDeviceFeatures2 feats2{};
    feats2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    feats2.pNext = &vk11_feats;
    vkGetPhysicalDeviceFeatures2(physical_device_, &feats2);

    // Build clean minimal enabled feature chain
    VkPhysicalDeviceShaderAtomicFloatFeaturesEXT en_atomic_float{};
    en_atomic_float.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT;
    en_atomic_float.shaderBufferFloat32Atomics   = atomic_float_feats.shaderBufferFloat32Atomics;
    en_atomic_float.shaderBufferFloat32AtomicAdd = atomic_float_feats.shaderBufferFloat32AtomicAdd;
    en_atomic_float.shaderSharedFloat32Atomics   = atomic_float_feats.shaderSharedFloat32Atomics;
    en_atomic_float.shaderSharedFloat32AtomicAdd = atomic_float_feats.shaderSharedFloat32AtomicAdd;

    VkPhysicalDeviceVulkan12Features en_vk12{};
    en_vk12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    en_vk12.pNext = has_atomic_float ? &en_atomic_float : nullptr;
    en_vk12.shaderFloat16 = vk12_feats.shaderFloat16;
    en_vk12.shaderInt8 = vk12_feats.shaderInt8;
    en_vk12.storageBuffer8BitAccess = vk12_feats.storageBuffer8BitAccess;
    en_vk12.uniformAndStorageBuffer8BitAccess = vk12_feats.uniformAndStorageBuffer8BitAccess;

    VkPhysicalDeviceVulkan11Features en_vk11{};
    en_vk11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    en_vk11.pNext = &en_vk12;
    en_vk11.storageBuffer16BitAccess = vk11_feats.storageBuffer16BitAccess;
    en_vk11.uniformAndStorageBuffer16BitAccess = vk11_feats.uniformAndStorageBuffer16BitAccess;

    VkPhysicalDeviceFeatures2 en_feats2{};
    en_feats2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    en_feats2.pNext = &en_vk11;
    en_feats2.features.shaderInt16 = feats2.features.shaderInt16;
    en_feats2.features.shaderInt64 = feats2.features.shaderInt64;

    VkDeviceCreateInfo dev_ci{};
    dev_ci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dev_ci.pNext = &en_feats2;
    dev_ci.queueCreateInfoCount = 1;
    dev_ci.pQueueCreateInfos = &q_ci;
    dev_ci.enabledExtensionCount = static_cast<uint32_t>(enabled_dev_exts.size());
    dev_ci.ppEnabledExtensionNames = enabled_dev_exts.data();
    dev_ci.pEnabledFeatures = nullptr;

    vk_check(vkCreateDevice(physical_device_, &dev_ci, nullptr, &device_), "vkCreateDevice");
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);

    VkCommandPoolCreateInfo pool_ci{};
    pool_ci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_ci.queueFamilyIndex = queue_family_;
    vk_check(vkCreateCommandPool(device_, &pool_ci, nullptr, &command_pool_), "vkCreateCommandPool");

    if (timestamps_supported_) {
        VkQueryPoolCreateInfo qp_ci{};
        qp_ci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        qp_ci.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qp_ci.queryCount = TS_COUNT;
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
            vk_check(vkCreateQueryPool(device_, &qp_ci, nullptr, &query_pools_[i]), "vkCreateQueryPool");
        }
    }
}

void VkContext::destroy() {
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
            if (query_pools_[i] != VK_NULL_HANDLE) {
                vkDestroyQueryPool(device_, query_pools_[i], nullptr);
                query_pools_[i] = VK_NULL_HANDLE;
            }
        }
        if (command_pool_ != VK_NULL_HANDLE) {
            vkDestroyCommandPool(device_, command_pool_, nullptr);
            command_pool_ = VK_NULL_HANDLE;
        }
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }
    if (instance_ != VK_NULL_HANDLE) {
        vkDestroyInstance(instance_, nullptr);
        instance_ = VK_NULL_HANDLE;
    }
}

uint32_t VkContext::max_supported_particles() const {
    const uint64_t max_by_ssbo = static_cast<uint64_t>(limits_.maxStorageBufferRange) / 8ULL;
    // Budget up to 36% of device-local unified VRAM for A+B particle ping-pong banks (32 B/particle total)
    const uint64_t max_by_vram = (device_vram_bytes_ > 0)
        ? static_cast<uint64_t>(0.36 * static_cast<double>(device_vram_bytes_)) / 32ULL
        : static_cast<uint64_t>(sim_abi::DEFAULT_PARTICLES);
    uint64_t cap = std::min<uint64_t>({max_by_ssbo, max_by_vram, sim_abi::PARTICLES_MAX_HARD_CAP});
    cap = (cap / 1000000ULL) * 1000000ULL;
    cap = std::max<uint64_t>(sim_abi::DEFAULT_PARTICLES, cap);
    return static_cast<uint32_t>(cap);
}

uint32_t VkContext::find_memory_type(uint32_t type_filter, VkMemoryPropertyFlags props) const {
    VkPhysicalDeviceMemoryProperties mem_props{};
    vkGetPhysicalDeviceMemoryProperties(physical_device_, &mem_props);
    for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
        if ((type_filter & (1u << i)) && (mem_props.memoryTypes[i].propertyFlags & props) == props) {
            return i;
        }
    }
    throw std::runtime_error("Failed to find suitable Vulkan memory type");
}

VkBufferResource VkContext::create_buffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                          VkMemoryPropertyFlags mem_props, bool map_memory) const {
    VkBufferResource res{};
    res.size = size;

    VkBufferCreateInfo b_ci{};
    b_ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    b_ci.size = size;
    b_ci.usage = usage;
    b_ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    vk_check(vkCreateBuffer(device_, &b_ci, nullptr, &res.buffer), "vkCreateBuffer");

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, res.buffer, &req);

    VkMemoryAllocateInfo alloc_ci{};
    alloc_ci.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc_ci.allocationSize = req.size;
    alloc_ci.memoryTypeIndex = find_memory_type(req.memoryTypeBits, mem_props);
    vk_check(vkAllocateMemory(device_, &alloc_ci, nullptr, &res.memory), "vkAllocateMemory(buffer)");
    vk_check(vkBindBufferMemory(device_, res.buffer, res.memory, 0), "vkBindBufferMemory");

    if (map_memory) {
        vk_check(vkMapMemory(device_, res.memory, 0, size, 0, &res.mapped), "vkMapMemory");
    }
    return res;
}

void VkContext::destroy_buffer(VkBufferResource& buf) const {
    if (buf.mapped && buf.memory != VK_NULL_HANDLE) {
        vkUnmapMemory(device_, buf.memory);
        buf.mapped = nullptr;
    }
    if (buf.buffer != VK_NULL_HANDLE) {
        vkDestroyBuffer(device_, buf.buffer, nullptr);
        buf.buffer = VK_NULL_HANDLE;
    }
    if (buf.memory != VK_NULL_HANDLE) {
        vkFreeMemory(device_, buf.memory, nullptr);
        buf.memory = VK_NULL_HANDLE;
    }
    buf.size = 0;
}

VkImageResource VkContext::create_image_2d(uint32_t width, uint32_t height, VkFormat format,
                                           VkImageUsageFlags usage, VkImageAspectFlags aspect) const {
    VkImageResource res{};
    res.format = format;
    res.extent = {width, height, 1};
    res.current_layout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImageCreateInfo i_ci{};
    i_ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    i_ci.imageType = VK_IMAGE_TYPE_2D;
    i_ci.format = format;
    i_ci.extent = res.extent;
    i_ci.mipLevels = 1;
    i_ci.arrayLayers = 1;
    i_ci.samples = VK_SAMPLE_COUNT_1_BIT;
    i_ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    i_ci.usage = usage;
    i_ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    i_ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    vk_check(vkCreateImage(device_, &i_ci, nullptr, &res.image), "vkCreateImage(2D)");

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, res.image, &req);

    VkMemoryAllocateInfo alloc_ci{};
    alloc_ci.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc_ci.allocationSize = req.size;
    alloc_ci.memoryTypeIndex = find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vk_check(vkAllocateMemory(device_, &alloc_ci, nullptr, &res.memory), "vkAllocateMemory(image2D)");
    vk_check(vkBindImageMemory(device_, res.image, res.memory, 0), "vkBindImageMemory(2D)");

    VkImageViewCreateInfo v_ci{};
    v_ci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    v_ci.image = res.image;
    v_ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    v_ci.format = format;
    v_ci.subresourceRange.aspectMask = aspect;
    v_ci.subresourceRange.baseMipLevel = 0;
    v_ci.subresourceRange.levelCount = 1;
    v_ci.subresourceRange.baseArrayLayer = 0;
    v_ci.subresourceRange.layerCount = 1;
    vk_check(vkCreateImageView(device_, &v_ci, nullptr, &res.view), "vkCreateImageView(2D)");

    return res;
}

VkImageResource VkContext::create_image_3d(uint32_t width, uint32_t height, uint32_t depth,
                                           VkFormat format, VkImageUsageFlags usage) const {
    VkImageResource res{};
    res.format = format;
    res.extent = {width, height, depth};
    res.current_layout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImageCreateInfo i_ci{};
    i_ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    i_ci.imageType = VK_IMAGE_TYPE_3D;
    i_ci.format = format;
    i_ci.extent = res.extent;
    i_ci.mipLevels = 1;
    i_ci.arrayLayers = 1;
    i_ci.samples = VK_SAMPLE_COUNT_1_BIT;
    i_ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    i_ci.usage = usage;
    i_ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    i_ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    vk_check(vkCreateImage(device_, &i_ci, nullptr, &res.image), "vkCreateImage(3D)");

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, res.image, &req);

    VkMemoryAllocateInfo alloc_ci{};
    alloc_ci.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc_ci.allocationSize = req.size;
    alloc_ci.memoryTypeIndex = find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vk_check(vkAllocateMemory(device_, &alloc_ci, nullptr, &res.memory), "vkAllocateMemory(image3D)");
    vk_check(vkBindImageMemory(device_, res.image, res.memory, 0), "vkBindImageMemory(3D)");

    VkImageViewCreateInfo v_ci{};
    v_ci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    v_ci.image = res.image;
    v_ci.viewType = VK_IMAGE_VIEW_TYPE_3D;
    v_ci.format = format;
    v_ci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    v_ci.subresourceRange.baseMipLevel = 0;
    v_ci.subresourceRange.levelCount = 1;
    v_ci.subresourceRange.baseArrayLayer = 0;
    v_ci.subresourceRange.layerCount = 1;
    vk_check(vkCreateImageView(device_, &v_ci, nullptr, &res.view), "vkCreateImageView(3D)");

    return res;
}

void VkContext::destroy_image(VkImageResource& img) const {
    if (img.view != VK_NULL_HANDLE) {
        vkDestroyImageView(device_, img.view, nullptr);
        img.view = VK_NULL_HANDLE;
    }
    if (img.image != VK_NULL_HANDLE) {
        vkDestroyImage(device_, img.image, nullptr);
        img.image = VK_NULL_HANDLE;
    }
    if (img.memory != VK_NULL_HANDLE) {
        vkFreeMemory(device_, img.memory, nullptr);
        img.memory = VK_NULL_HANDLE;
    }
    img.current_layout = VK_IMAGE_LAYOUT_UNDEFINED;
}

#ifdef __AROS__
// The shaders are built into the program (vkfluid_shaders.h)
VkShaderModule VkContext::load_shader_module(const std::string& rel_spv_path) const {
    for (const auto& s : vkfluid_spv_table) {
        if (rel_spv_path == s.name) {
            VkShaderModuleCreateInfo ci{};
            ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            ci.codeSize = s.size;
            ci.pCode = s.code;

            VkShaderModule mod = VK_NULL_HANDLE;
            vk_check(vkCreateShaderModule(device_, &ci, nullptr, &mod), "vkCreateShaderModule");
            return mod;
        }
    }
    throw std::runtime_error("Cannot find compiled SPIR-V shader: " + rel_spv_path);
}
#else
VkShaderModule VkContext::load_shader_module(const std::string& rel_spv_path) const {
    const auto exe_dir = executable_dir();
    std::vector<std::filesystem::path> candidates;
    candidates.emplace_back(exe_dir / ".." / "Resources" / "shaders" / rel_spv_path);
    candidates.emplace_back(exe_dir / "shaders" / rel_spv_path);
#ifdef SHADER_DIR
    candidates.emplace_back(std::filesystem::path(SHADER_DIR) / rel_spv_path);
#endif
    candidates.emplace_back(std::filesystem::path("shaders") / rel_spv_path);
    candidates.emplace_back(std::filesystem::path("build/shaders") / rel_spv_path);

    std::filesystem::path chosen;
    for (const auto& c : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(c, ec)) {
            chosen = c;
            break;
        }
    }
    if (chosen.empty()) {
        throw std::runtime_error("Cannot find compiled SPIR-V shader: " + rel_spv_path);
    }

    std::ifstream file(chosen, std::ios::ate | std::ios::binary);
    if (!file) {
        throw std::runtime_error("Failed to open SPIR-V shader: " + chosen.string());
    }
    const size_t file_size = static_cast<size_t>(file.tellg());
    if (file_size == 0 || (file_size % 4) != 0) {
        throw std::runtime_error("Invalid SPIR-V file size: " + chosen.string());
    }
    std::vector<uint32_t> code(file_size / 4);
    file.seekg(0);
    file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(file_size));

    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = file_size;
    ci.pCode = code.data();

    VkShaderModule mod = VK_NULL_HANDLE;
    vk_check(vkCreateShaderModule(device_, &ci, nullptr, &mod), "vkCreateShaderModule");
    return mod;
}
#endif

void VkContext::transition_image(VkCommandBuffer cmd, VkImageResource& img,
                                 VkImageLayout new_layout, VkImageAspectFlags aspect) const {
    ImageTransition one{&img, new_layout, aspect};
    transition_images(cmd, &one, 1);
}

void VkContext::transition_images(VkCommandBuffer cmd, const ImageTransition* items, uint32_t count) const {
    if (count == 0) return;

    VkImageMemoryBarrier barriers[8]{};
    uint32_t n = 0;
    VkPipelineStageFlags src_stages = 0;
    VkPipelineStageFlags dst_stages = 0;

    for (uint32_t i = 0; i < count && n < 8; ++i) {
        VkImageResource& img = *items[i].img;
        const VkImageLayout new_layout = items[i].new_layout;
        if (img.current_layout == new_layout) continue;

        VkImageMemoryBarrier& b = barriers[n++];
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout = img.current_layout;
        b.newLayout = new_layout;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img.image;
        b.subresourceRange.aspectMask = items[i].aspect;
        b.subresourceRange.baseMipLevel = 0;
        b.subresourceRange.levelCount = 1;
        b.subresourceRange.baseArrayLayer = 0;
        b.subresourceRange.layerCount = 1;

        switch (img.current_layout) {
            case VK_IMAGE_LAYOUT_UNDEFINED:
                b.srcAccessMask = 0;
                src_stages |= VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
                break;
            case VK_IMAGE_LAYOUT_GENERAL:
                b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
                src_stages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
                break;
            case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
                b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                src_stages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                break;
            case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
                b.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
                src_stages |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
                break;
            case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
                b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                src_stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
                break;
            default:
                b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
                src_stages |= VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
                break;
        }

        switch (new_layout) {
            case VK_IMAGE_LAYOUT_GENERAL:
                b.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
                dst_stages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
                break;
            case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
                b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                dst_stages |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
                break;
            case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
                b.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
                dst_stages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                break;
            case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
                b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                dst_stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
                break;
            default:
                b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
                dst_stages |= VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
                break;
        }

        img.current_layout = new_layout;
    }

    if (n > 0) {
        vkCmdPipelineBarrier(cmd, src_stages, dst_stages, 0, 0, nullptr, 0, nullptr, n, barriers);
    }
}

void VkContext::compute_barrier(VkCommandBuffer cmd) const {
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);
}

VkCommandBuffer VkContext::begin_single_time_cmd() const {
    VkCommandBufferAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandPool = command_pool_;
    ai.commandBufferCount = 1;

    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vk_check(vkAllocateCommandBuffers(device_, &ai, &cmd), "vkAllocateCommandBuffers(single)");

    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer(single)");
    return cmd;
}

void VkContext::end_single_time_cmd(VkCommandBuffer cmd) const {
    vk_check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer(single)");
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vk_check(vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit(single)");
    vk_check(vkQueueWaitIdle(queue_), "vkQueueWaitIdle(single)");
    vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
}

void VkContext::reset_query_pool(VkCommandBuffer cmd, uint32_t frame_slot, bool detailed) const {
    if (!timestamps_supported_) return;
    VkQueryPool qp = query_pools_[frame_slot % MAX_FRAMES_IN_FLIGHT];
    if (qp == VK_NULL_HANDLE) return;
    if (detailed) {
        vkCmdResetQueryPool(cmd, qp, 0, TS_COUNT);
    } else {
        vkCmdResetQueryPool(cmd, qp, static_cast<uint32_t>(TS_SIM_START), 1);
        vkCmdResetQueryPool(cmd, qp, static_cast<uint32_t>(TS_COMPOSITE_END), 1);
    }
}

void VkContext::write_timestamp(VkCommandBuffer cmd, uint32_t frame_slot, GpuTimestampSlot slot) const {
    if (!timestamps_supported_) return;
    VkQueryPool qp = query_pools_[frame_slot % MAX_FRAMES_IN_FLIGHT];
    if (qp == VK_NULL_HANDLE) return;
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, static_cast<uint32_t>(slot));
}

GpuPassTimingsMs VkContext::read_timings_ms(uint32_t frame_slot, bool detailed) const {
    GpuPassTimingsMs out{};
    if (!timestamps_supported_) return out;
    VkQueryPool qp = query_pools_[frame_slot % MAX_FRAMES_IN_FLIGHT];
    if (qp == VK_NULL_HANDLE) return out;

    if (!detailed) {
        uint64_t ts_start = 0, ts_end = 0;
        VkResult r0 = vkGetQueryPoolResults(device_, qp, static_cast<uint32_t>(TS_SIM_START), 1,
                                            sizeof(ts_start), &ts_start, sizeof(uint64_t),
                                            VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        VkResult r1 = vkGetQueryPoolResults(device_, qp, static_cast<uint32_t>(TS_COMPOSITE_END), 1,
                                            sizeof(ts_end), &ts_end, sizeof(uint64_t),
                                            VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        if (r0 == VK_SUCCESS && r1 == VK_SUCCESS && ts_end >= ts_start) {
            out.frame_total = static_cast<double>(ts_end - ts_start) * timestamp_period_ns_ * 1e-6;
        }
        return out;
    }

    uint64_t ts[TS_COUNT] = {};
    VkResult r = vkGetQueryPoolResults(device_, qp, 0, TS_COUNT,
                                       sizeof(ts), ts, sizeof(uint64_t),
                                       VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    if (r != VK_SUCCESS) return out;

    auto delta_ms = [&](GpuTimestampSlot a, GpuTimestampSlot b) -> double {
        if (ts[b] < ts[a]) return 0.0;
        return static_cast<double>(ts[b] - ts[a]) * timestamp_period_ns_ * 1e-6;
    };

    out.grid_clear          = delta_ms(TS_SIM_START, TS_GRID_CLEAR_END);
    out.p2g                 = delta_ms(TS_GRID_CLEAR_END, TS_P2G_END);
    out.grid_normalize_air  = delta_ms(TS_P2G_END, TS_GRID_NORM_AIR_END);
    out.pressure_divergence = delta_ms(TS_GRID_NORM_AIR_END, TS_PRESSURE_DIV_END);
    out.pressure_solve      = delta_ms(TS_PRESSURE_DIV_END, TS_PRESSURE_SOLVE_END);
    out.grid_project_couple = delta_ms(TS_PRESSURE_SOLVE_END, TS_GRID_PROJECT_END);
    out.g2p_advect          = delta_ms(TS_GRID_PROJECT_END, TS_G2P_ADVECT_END);
    out.stats_reduce        = delta_ms(TS_G2P_ADVECT_END, TS_STATS_REDUCE_END);
    out.sim_total           = delta_ms(TS_SIM_START, TS_STATS_REDUCE_END);

    out.pack_volume         = delta_ms(TS_RENDER_START, TS_PACK_VOLUME_END);
    out.particle_splat      = delta_ms(TS_PACK_VOLUME_END, TS_PARTICLE_SPLAT_END);
    out.particle_thickness  = delta_ms(TS_PARTICLE_SPLAT_END, TS_PARTICLE_THICK_END);
    out.depth_smooth        = delta_ms(TS_PARTICLE_THICK_END, TS_DEPTH_SMOOTH_END);
    out.air_raymarch        = delta_ms(TS_DEPTH_SMOOTH_END, TS_AIR_RAYMARCH_END);
    out.fluid_composite     = delta_ms(TS_AIR_RAYMARCH_END, TS_COMPOSITE_END);
    out.render_total        = delta_ms(TS_RENDER_START, TS_COMPOSITE_END);
    out.frame_total         = delta_ms(TS_SIM_START, TS_COMPOSITE_END);
    return out;
}
