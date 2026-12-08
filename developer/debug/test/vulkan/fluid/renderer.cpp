#include "renderer.hpp"
#include "png_writer.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>

Renderer::~Renderer() {
    destroy();
}

void Renderer::init_headless(const VkContext& ctx, VkDescriptorSetLayout sim_set_layout,
                             uint32_t width, uint32_t height) {
    ctx_ = &ctx;
    sim_set_layout_ = sim_set_layout;
    headless_ = true;
    width_ = std::max(width, 2u);
    height_ = std::max(height, 2u);
    output_format_ = VK_FORMAT_R8G8B8A8_UNORM;
    output_is_srgb_ = false;
    output_is_bgra_ = false;

    create_static_resources(sim_set_layout);
    create_render_pass();
    create_pipelines();
    create_size_dependent_resources();
    update_descriptors();
}

void Renderer::init_interactive(const VkContext& ctx, VkDescriptorSetLayout sim_set_layout,
                                VkSurfaceKHR surface, uint32_t width, uint32_t height) {
    ctx_ = &ctx;
    sim_set_layout_ = sim_set_layout;
    surface_ = surface;
    headless_ = false;
    width_ = std::max(width, 2u);
    height_ = std::max(height, 2u);

    create_static_resources(sim_set_layout);
    create_swapchain(width_, height_);
    create_render_pass();
    create_pipelines();
    create_size_dependent_resources();
    update_descriptors();
}

void Renderer::create_static_resources(VkDescriptorSetLayout sim_set_layout) {
    VkDevice dev = ctx_->device();

    for (uint32_t i = 0; i < 2; ++i) {
        render_ubo_[i] = ctx_->create_buffer(
            sizeof(sim_abi::RenderUBO),
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            true);
    }

    // Downsampled 3D volumes (96 x 64 x 64 - 8x smaller, SLC-resident)
    air_vol_ = ctx_->create_image_3d(
        sim_abi::VOL_X, sim_abi::VOL_Y, sim_abi::VOL_Z,
        VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    aux_vol_ = ctx_->create_image_3d(
        sim_abi::VOL_X, sim_abi::VOL_Y, sim_abi::VOL_Z,
        VK_FORMAT_R16G16_SFLOAT,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);

    VkSamplerCreateInfo samp_ci{};
    samp_ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samp_ci.magFilter = VK_FILTER_LINEAR;
    samp_ci.minFilter = VK_FILTER_LINEAR;
    samp_ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samp_ci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp_ci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp_ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp_ci.maxLod = 1.0f;
    vk_check(vkCreateSampler(dev, &samp_ci, nullptr, &linear_sampler_), "vkCreateSampler");

    // Set 1: pack_volume (b0 = img_air_vol, b1 = img_aux_vol)
    {
        std::array<VkDescriptorSetLayoutBinding, 2> b{};
        for (uint32_t i = 0; i < 2; ++i) {
            b[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        }
        VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
                                           static_cast<uint32_t>(b.size()), b.data()};
        vk_check(vkCreateDescriptorSetLayout(dev, &ci, nullptr, &dsl_pack_), "dsl_pack");
    }

    // Set 1: particle_raster & fused g2p_advect (b0 = RenderUBO, b1 = raster_vis, b2 = raster_thick)
    {
        std::array<VkDescriptorSetLayoutBinding, 3> b{};
        b[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[2] = {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
                                           static_cast<uint32_t>(b.size()), b.data()};
        vk_check(vkCreateDescriptorSetLayout(dev, &ci, nullptr, &dsl_raster_), "dsl_raster");
    }

    // Set 1: thick_blur (b0 = RenderUBO, b1 = raster_thick, b2 = img_fluid_thick)
    {
        std::array<VkDescriptorSetLayoutBinding, 3> b{};
        b[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[2] = {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
                                           static_cast<uint32_t>(b.size()), b.data()};
        vk_check(vkCreateDescriptorSetLayout(dev, &ci, nullptr, &dsl_thick_blur_), "dsl_thick_blur");
    }

    // Set 1: depth_smooth (b0 = RenderUBO, b1 = raster_vis, b2 = sampler2D, b3 = img_smooth_out)
    {
        std::array<VkDescriptorSetLayoutBinding, 4> b{};
        b[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,         1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[2] = {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[3] = {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,          1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
                                           static_cast<uint32_t>(b.size()), b.data()};
        vk_check(vkCreateDescriptorSetLayout(dev, &ci, nullptr, &dsl_smooth_), "dsl_smooth");
    }

    // Set 1: air_raymarch (b0 = UBO, b1 = fluid_smooth, b2 = air_vol, b3 = aux_vol, b4 = img_air_ray)
    {
        std::array<VkDescriptorSetLayoutBinding, 5> b{};
        b[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,         1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[1] = {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[2] = {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[3] = {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[4] = {4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,          1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
                                           static_cast<uint32_t>(b.size()), b.data()};
        vk_check(vkCreateDescriptorSetLayout(dev, &ci, nullptr, &dsl_air_ray_), "dsl_air_ray");
    }

    // Set 1: fluid_composite (b0 = UBO, b1..b4 = samplers, b5 = raster_vis SSBO, b6 = tex_air_ray)
    {
        std::array<VkDescriptorSetLayoutBinding, 7> b{};
        b[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,         1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        b[1] = {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        b[2] = {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        b[3] = {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        b[4] = {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        b[5] = {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        b[6] = {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
                                           static_cast<uint32_t>(b.size()), b.data()};
        vk_check(vkCreateDescriptorSetLayout(dev, &ci, nullptr, &dsl_composite_), "dsl_composite");
    }

    auto make_pl = [&](VkDescriptorSetLayout set1, const VkPushConstantRange* pcr, const char* name) {
        VkDescriptorSetLayout sets[2] = {sim_set_layout, set1};
        VkPipelineLayoutCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        ci.setLayoutCount = 2;
        ci.pSetLayouts = sets;
        if (pcr) {
            ci.pushConstantRangeCount = 1;
            ci.pPushConstantRanges = pcr;
        }
        VkPipelineLayout pl = VK_NULL_HANDLE;
        vk_check(vkCreatePipelineLayout(dev, &ci, nullptr, &pl), name);
        return pl;
    };

    VkPushConstantRange smooth_pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(sim_abi::SmoothPushConstants)};
    pl_pack_       = make_pl(dsl_pack_, nullptr, "pl_pack");
    pl_raster_     = make_pl(dsl_raster_, nullptr, "pl_raster");
    pl_thick_blur_ = make_pl(dsl_thick_blur_, nullptr, "pl_thick_blur");
    pl_smooth_     = make_pl(dsl_smooth_, &smooth_pcr, "pl_smooth");
    pl_air_ray_    = make_pl(dsl_air_ray_, nullptr, "pl_air_ray");
    pl_composite_  = make_pl(dsl_composite_, nullptr, "pl_composite");

    std::array<VkDescriptorPoolSize, 4> pool_sizes{{
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 16},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 16},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 16},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 24},
    }};
    VkDescriptorPoolCreateInfo dp_ci{};
    dp_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dp_ci.maxSets = 13;
    dp_ci.poolSizeCount = static_cast<uint32_t>(pool_sizes.size());
    dp_ci.pPoolSizes = pool_sizes.data();
    vk_check(vkCreateDescriptorPool(dev, &dp_ci, nullptr, &desc_pool_), "desc_pool(render)");

    auto alloc_set = [&](VkDescriptorSetLayout layout) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, desc_pool_, 1, &layout};
        VkDescriptorSet ds = VK_NULL_HANDLE;
        vk_check(vkAllocateDescriptorSets(dev, &ai, &ds), "vkAllocateDescriptorSets(render)");
        return ds;
    };
    ds_pack_ = alloc_set(dsl_pack_);
    for (uint32_t i = 0; i < 2; ++i) {
        ds_raster_[i]     = alloc_set(dsl_raster_);
        ds_thick_blur_[i] = alloc_set(dsl_thick_blur_);
        ds_smooth_h_[i]   = alloc_set(dsl_smooth_);
        ds_smooth_v_[i]   = alloc_set(dsl_smooth_);
        ds_air_ray_[i]    = alloc_set(dsl_air_ray_);
        ds_composite_[i]  = alloc_set(dsl_composite_);
    }
}

void Renderer::create_swapchain(uint32_t width, uint32_t height) {
    VkPhysicalDevice pd = ctx_->physical_device();
    VkDevice dev = ctx_->device();

    VkSurfaceCapabilitiesKHR caps{};
    vk_check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surface_, &caps), "SurfaceCapabilities");

    uint32_t fmt_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface_, &fmt_count, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(fmt_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface_, &fmt_count, fmts.data());

    VkSurfaceFormatKHR chosen = fmts[0];
    for (const auto& f : fmts) {
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = f;
            break;
        }
        if (f.format == VK_FORMAT_B8G8R8A8_SRGB && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = f;
        }
    }
    output_format_ = chosen.format;
    output_is_srgb_ = (output_format_ == VK_FORMAT_B8G8R8A8_SRGB || output_format_ == VK_FORMAT_R8G8B8A8_SRGB);
    output_is_bgra_ = (output_format_ == VK_FORMAT_B8G8R8A8_SRGB || output_format_ == VK_FORMAT_B8G8R8A8_UNORM);

    uint32_t pm_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surface_, &pm_count, nullptr);
    std::vector<VkPresentModeKHR> pms(pm_count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surface_, &pm_count, pms.data());

    VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;
    for (auto pm : pms) {
        if (pm == VK_PRESENT_MODE_MAILBOX_KHR) {
            present_mode = pm;
            break;
        }
    }

    VkExtent2D extent{};
    if (caps.currentExtent.width != UINT32_MAX) {
        extent = caps.currentExtent;
    } else {
        extent.width = std::clamp(width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    width_ = std::max(extent.width, 2u);
    height_ = std::max(extent.height, 2u);

    uint32_t img_count = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && img_count > caps.maxImageCount) {
        img_count = caps.maxImageCount;
    }

    swapchain_supports_transfer_src_ = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (swapchain_supports_transfer_src_) {
        usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }

    VkSwapchainCreateInfoKHR sc_ci{};
    sc_ci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sc_ci.surface = surface_;
    sc_ci.minImageCount = img_count;
    sc_ci.imageFormat = chosen.format;
    sc_ci.imageColorSpace = chosen.colorSpace;
    sc_ci.imageExtent = {width_, height_};
    sc_ci.imageArrayLayers = 1;
    sc_ci.imageUsage = usage;
    sc_ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sc_ci.preTransform = caps.currentTransform;
    sc_ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sc_ci.presentMode = present_mode;
    sc_ci.clipped = VK_TRUE;

    vk_check(vkCreateSwapchainKHR(dev, &sc_ci, nullptr, &swapchain_), "vkCreateSwapchainKHR");

    uint32_t sc_img_count = 0;
    vkGetSwapchainImagesKHR(dev, swapchain_, &sc_img_count, nullptr);
    swapchain_images_.resize(sc_img_count);
    vkGetSwapchainImagesKHR(dev, swapchain_, &sc_img_count, swapchain_images_.data());

    swapchain_views_.resize(sc_img_count);
    for (uint32_t i = 0; i < sc_img_count; ++i) {
        VkImageViewCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image = swapchain_images_[i];
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = output_format_;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vk_check(vkCreateImageView(dev, &vi, nullptr, &swapchain_views_[i]), "swapchain view");
    }
}

void Renderer::destroy_swapchain() {
    if (!ctx_ || ctx_->device() == VK_NULL_HANDLE) return;
    VkDevice dev = ctx_->device();
    for (auto fb : composite_fbs_) {
        if (fb != VK_NULL_HANDLE) vkDestroyFramebuffer(dev, fb, nullptr);
    }
    composite_fbs_.clear();
    for (auto v : swapchain_views_) {
        if (v != VK_NULL_HANDLE) vkDestroyImageView(dev, v, nullptr);
    }
    swapchain_views_.clear();
    swapchain_images_.clear();
    if (swapchain_ != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(dev, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
}

void Renderer::create_render_pass() {
    VkDevice dev = ctx_->device();

    VkAttachmentDescription att{};
    att.format = output_format_;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = headless_ ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &color_ref;

    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    ci.attachmentCount = 1;
    ci.pAttachments = &att;
    ci.subpassCount = 1;
    ci.pSubpasses = &sub;
    ci.dependencyCount = 1;
    ci.pDependencies = &dep;
    vk_check(vkCreateRenderPass(dev, &ci, nullptr, &rp_composite_), "rp_composite");
}

void Renderer::destroy_render_pass() {
    if (!ctx_ || ctx_->device() == VK_NULL_HANDLE) return;
    if (rp_composite_ != VK_NULL_HANDLE) {
        vkDestroyRenderPass(ctx_->device(), rp_composite_, nullptr);
        rp_composite_ = VK_NULL_HANDLE;
    }
}

void Renderer::create_pipelines() {
    VkDevice dev = ctx_->device();

    auto make_comp = [&](const std::string& spv, VkPipelineLayout pl, const char* name) {
        VkShaderModule mod = ctx_->load_shader_module(spv);
        VkComputePipelineCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                    VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
        ci.layout = pl;
        VkPipeline p = VK_NULL_HANDLE;
        vk_check(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &p), name);
        vkDestroyShaderModule(dev, mod, nullptr);
        return p;
    };

    pipe_pack_       = make_comp("render/pack_volume.comp.spv",     pl_pack_,       "pipe_pack");
    pipe_raster_     = make_comp("render/particle_raster.comp.spv", pl_raster_,     "pipe_raster");
    pipe_thick_blur_ = make_comp("render/thick_blur.comp.spv",      pl_thick_blur_, "pipe_thick_blur");
    pipe_smooth_     = make_comp("render/depth_smooth.comp.spv",    pl_smooth_,     "pipe_smooth");
    pipe_air_ray_    = make_comp("render/air_raymarch.comp.spv",    pl_air_ray_,    "pipe_air_ray");

    // Fullscreen composite graphics pipeline
    {
        VkShaderModule vm = ctx_->load_shader_module("render/fluid_composite.vert.spv");
        VkShaderModule fm = ctx_->load_shader_module("render/fluid_composite.frag.spv");

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                     VK_SHADER_STAGE_VERTEX_BIT, vm, "main", nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                     VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", nullptr};

        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                                nullptr, 0, 0, nullptr, 0, nullptr};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  nullptr, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                             nullptr, 0, 1, nullptr, 1, nullptr};
        VkDynamicState dyn_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                             nullptr, 0, 2, dyn_states};

        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        VkPipelineColorBlendAttachmentState cba{};
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                             VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = 1;
        cb.pAttachments = &cba;

        VkGraphicsPipelineCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        ci.stageCount = 2;
        ci.pStages = stages;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vp;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &ms;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &dyn;
        ci.layout = pl_composite_;
        ci.renderPass = rp_composite_;
        ci.subpass = 0;

        for (uint32_t viz = 0; viz < 4; ++viz) {
            VkSpecializationMapEntry map_e{0, 0, sizeof(uint32_t)};
            VkSpecializationInfo spec{1, &map_e, sizeof(uint32_t), &viz};
            stages[1].pSpecializationInfo = &spec;
            vk_check(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe_composite_[viz]),
                     "pipe_composite");
        }
        vkDestroyShaderModule(dev, fm, nullptr);
        vkDestroyShaderModule(dev, vm, nullptr);
    }
}

void Renderer::destroy_pipelines() {
    if (!ctx_ || ctx_->device() == VK_NULL_HANDLE) return;
    VkDevice dev = ctx_->device();
    auto kill_p = [&](VkPipeline& p) {
        if (p != VK_NULL_HANDLE) { vkDestroyPipeline(dev, p, nullptr); p = VK_NULL_HANDLE; }
    };
    for (uint32_t i = 0; i < 4; ++i) {
        kill_p(pipe_composite_[i]);
    }
    kill_p(pipe_air_ray_);
    kill_p(pipe_smooth_);
    kill_p(pipe_thick_blur_);
    kill_p(pipe_raster_);
    kill_p(pipe_pack_);
}

void Renderer::create_size_dependent_resources() {
    VkDevice dev = ctx_->device();
    const uint32_t hw = std::max(1u, width_ / 2);
    const uint32_t hh = std::max(1u, height_ / 2);

    raster_vis_ = ctx_->create_buffer(
        static_cast<VkDeviceSize>(width_) * height_ * sizeof(uint32_t),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

    raster_thick_ = ctx_->create_buffer(
        static_cast<VkDeviceSize>(hw) * hh * 2 * sizeof(uint32_t),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

    fluid_tmp_ = ctx_->create_image_2d(
        width_, height_, VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);

    fluid_smooth_ = ctx_->create_image_2d(
        width_, height_, VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);

    fluid_thick_ = ctx_->create_image_2d(
        hw, hh, VK_FORMAT_R16G16_SFLOAT,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);

    air_ray_ = ctx_->create_image_2d(
        hw, hh, VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);

    readback_staging_ = ctx_->create_buffer(
        static_cast<VkDeviceSize>(width_) * height_ * 4,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
        true);

    if (headless_) {
        offscreen_color_ = ctx_->create_image_2d(
            width_, height_, output_format_,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT);

        composite_fbs_.resize(1);
        VkFramebufferCreateInfo ci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, nullptr, 0,
                                   rp_composite_, 1, &offscreen_color_.view, width_, height_, 1};
        vk_check(vkCreateFramebuffer(dev, &ci, nullptr, &composite_fbs_[0]), "fb_composite(headless)");
    } else {
        composite_fbs_.resize(swapchain_views_.size());
        for (size_t i = 0; i < swapchain_views_.size(); ++i) {
            VkFramebufferCreateInfo ci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, nullptr, 0,
                                       rp_composite_, 1, &swapchain_views_[i], width_, height_, 1};
            vk_check(vkCreateFramebuffer(dev, &ci, nullptr, &composite_fbs_[i]), "fb_composite(swapchain)");
        }
    }
}

void Renderer::destroy_size_dependent_resources() {
    if (!ctx_ || ctx_->device() == VK_NULL_HANDLE) return;
    VkDevice dev = ctx_->device();
    for (auto fb : composite_fbs_) {
        if (fb != VK_NULL_HANDLE) vkDestroyFramebuffer(dev, fb, nullptr);
    }
    composite_fbs_.clear();

    ctx_->destroy_buffer(readback_staging_);
    ctx_->destroy_image(offscreen_color_);
    ctx_->destroy_image(air_ray_);
    ctx_->destroy_image(fluid_thick_);
    ctx_->destroy_image(fluid_smooth_);
    ctx_->destroy_image(fluid_tmp_);
    ctx_->destroy_buffer(raster_thick_);
    ctx_->destroy_buffer(raster_vis_);
}

void Renderer::update_descriptors() {
    VkDevice dev = ctx_->device();

    VkDescriptorBufferInfo vis_info{raster_vis_.buffer, 0, raster_vis_.size};
    VkDescriptorBufferInfo thk_info{raster_thick_.buffer, 0, raster_thick_.size};

    // ds_pack_: b0 = air_vol, b1 = aux_vol
    {
        VkDescriptorImageInfo i0{VK_NULL_HANDLE, air_vol_.view, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorImageInfo i1{VK_NULL_HANDLE, aux_vol_.view, VK_IMAGE_LAYOUT_GENERAL};
        std::array<VkWriteDescriptorSet, 2> w{};
        w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_pack_, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &i0, nullptr, nullptr};
        w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_pack_, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &i1, nullptr, nullptr};
        vkUpdateDescriptorSets(dev, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
    }

    for (uint32_t s = 0; s < 2; ++s) {
        VkDescriptorBufferInfo ubo_info{render_ubo_[s].buffer, 0, sizeof(sim_abi::RenderUBO)};

        // ds_raster_[s]
        {
            std::array<VkWriteDescriptorSet, 3> w{};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_raster_[s], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ubo_info, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_raster_[s], 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &vis_info, nullptr};
            w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_raster_[s], 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &thk_info, nullptr};
            vkUpdateDescriptorSets(dev, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
        }

        // ds_thick_blur_[s]
        {
            VkDescriptorImageInfo out_i{VK_NULL_HANDLE, fluid_thick_.view, VK_IMAGE_LAYOUT_GENERAL};
            std::array<VkWriteDescriptorSet, 3> w{};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_thick_blur_[s], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ubo_info, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_thick_blur_[s], 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &thk_info, nullptr};
            w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_thick_blur_[s], 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  &out_i,  nullptr, nullptr};
            vkUpdateDescriptorSets(dev, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
        }

        // ds_smooth_h_[s]
        {
            VkDescriptorImageInfo dummy_in{linear_sampler_, fluid_thick_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo out_tmp{VK_NULL_HANDLE, fluid_tmp_.view, VK_IMAGE_LAYOUT_GENERAL};
            std::array<VkWriteDescriptorSet, 4> w{};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_smooth_h_[s], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,         nullptr,   &ubo_info, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_smooth_h_[s], 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         nullptr,   &vis_info, nullptr};
            w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_smooth_h_[s], 2, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dummy_in, nullptr,   nullptr};
            w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_smooth_h_[s], 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,          &out_tmp,  nullptr,   nullptr};
            vkUpdateDescriptorSets(dev, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
        }

        // ds_smooth_v_[s]
        {
            VkDescriptorImageInfo in_tmp{linear_sampler_, fluid_tmp_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo out_sm{VK_NULL_HANDLE, fluid_smooth_.view, VK_IMAGE_LAYOUT_GENERAL};
            std::array<VkWriteDescriptorSet, 4> w{};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_smooth_v_[s], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,         nullptr, &ubo_info, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_smooth_v_[s], 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         nullptr, &vis_info, nullptr};
            w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_smooth_v_[s], 2, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &in_tmp, nullptr,   nullptr};
            w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_smooth_v_[s], 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,          &out_sm, nullptr,   nullptr};
            vkUpdateDescriptorSets(dev, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
        }

        // ds_air_ray_[s]: b0=UBO, b1=fluid_smooth, b2=air_vol, b3=aux_vol, b4=img_air_ray
        {
            VkDescriptorImageInfo i1{linear_sampler_, fluid_smooth_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo i2{linear_sampler_, air_vol_.view,      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo i3{linear_sampler_, aux_vol_.view,      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo i4{VK_NULL_HANDLE,  air_ray_.view,      VK_IMAGE_LAYOUT_GENERAL};
            std::array<VkWriteDescriptorSet, 5> w{};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_air_ray_[s], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,         nullptr, &ubo_info, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_air_ray_[s], 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &i1,     nullptr,   nullptr};
            w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_air_ray_[s], 2, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &i2,     nullptr,   nullptr};
            w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_air_ray_[s], 3, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &i3,     nullptr,   nullptr};
            w[4] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_air_ray_[s], 4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,          &i4,     nullptr,   nullptr};
            vkUpdateDescriptorSets(dev, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
        }

        // ds_composite_[s]: b0=UBO, b1=fluid_smooth, b2=fluid_thick, b3=air_vol, b4=aux_vol, b5=raster_vis, b6=air_ray
        {
            VkDescriptorImageInfo i1{linear_sampler_, fluid_smooth_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo i2{linear_sampler_, fluid_thick_.view,  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo i3{linear_sampler_, air_vol_.view,      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo i4{linear_sampler_, aux_vol_.view,      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo i6{linear_sampler_, air_ray_.view,      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};

            std::array<VkWriteDescriptorSet, 7> w{};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_composite_[s], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,         nullptr, &ubo_info, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_composite_[s], 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &i1,     nullptr,   nullptr};
            w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_composite_[s], 2, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &i2,     nullptr,   nullptr};
            w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_composite_[s], 3, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &i3,     nullptr,   nullptr};
            w[4] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_composite_[s], 4, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &i4,     nullptr,   nullptr};
            w[5] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_composite_[s], 5, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         nullptr, &vis_info, nullptr};
            w[6] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds_composite_[s], 6, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &i6,     nullptr,   nullptr};
            vkUpdateDescriptorSets(dev, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
        }
    }
}

void Renderer::resize(uint32_t new_width, uint32_t new_height) {
    if (headless_ || new_width < 2 || new_height < 2) return;
    vkDeviceWaitIdle(ctx_->device());
    destroy_size_dependent_resources();
    destroy_swapchain();
    create_swapchain(new_width, new_height);
    create_size_dependent_resources();
    update_descriptors();
}

void Renderer::destroy() {
    if (!ctx_ || ctx_->device() == VK_NULL_HANDLE) return;
    VkDevice dev = ctx_->device();
    vkDeviceWaitIdle(dev);

    destroy_size_dependent_resources();
    destroy_swapchain();
    destroy_pipelines();
    destroy_render_pass();

    auto kill_pl = [&](VkPipelineLayout& pl) {
        if (pl != VK_NULL_HANDLE) { vkDestroyPipelineLayout(dev, pl, nullptr); pl = VK_NULL_HANDLE; }
    };
    kill_pl(pl_composite_);
    kill_pl(pl_air_ray_);
    kill_pl(pl_smooth_);
    kill_pl(pl_thick_blur_);
    kill_pl(pl_raster_);
    kill_pl(pl_pack_);

    if (desc_pool_ != VK_NULL_HANDLE) { vkDestroyDescriptorPool(dev, desc_pool_, nullptr); desc_pool_ = VK_NULL_HANDLE; }

    auto kill_dsl = [&](VkDescriptorSetLayout& dsl) {
        if (dsl != VK_NULL_HANDLE) { vkDestroyDescriptorSetLayout(dev, dsl, nullptr); dsl = VK_NULL_HANDLE; }
    };
    kill_dsl(dsl_composite_);
    kill_dsl(dsl_air_ray_);
    kill_dsl(dsl_smooth_);
    kill_dsl(dsl_thick_blur_);
    kill_dsl(dsl_raster_);
    kill_dsl(dsl_pack_);

    if (linear_sampler_ != VK_NULL_HANDLE) { vkDestroySampler(dev, linear_sampler_, nullptr); linear_sampler_ = VK_NULL_HANDLE; }

    ctx_->destroy_image(aux_vol_);
    ctx_->destroy_image(air_vol_);
    for (uint32_t i = 0; i < 2; ++i) {
        ctx_->destroy_buffer(render_ubo_[i]);
    }
    ctx_ = nullptr;
}

bool Renderer::acquire_next_image(VkSemaphore image_available, uint32_t& out_image_index) {
    VkResult r = vkAcquireNextImageKHR(ctx_->device(), swapchain_, UINT64_MAX,
                                       image_available, VK_NULL_HANDLE, &out_image_index);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) return false;
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
        vk_check(r, "vkAcquireNextImageKHR");
    }
    return true;
}

void Renderer::upload_ubo(uint32_t frame_slot, const sim_abi::RenderUBO& ubo) {
    const uint32_t s = frame_slot % 2u;
    std::memcpy(render_ubo_[s].mapped, &ubo, sizeof(sim_abi::RenderUBO));
    last_viz_mode_[s] = std::min(static_cast<uint32_t>(ubo.viewport_viz[2] + 0.5f), 3u);
}

void Renderer::record_prepare_raster(VkCommandBuffer cmd) {
    // Inter-frame barrier BEFORE frame start timestamp (ensures previous in-flight frame finished)
    VkMemoryBarrier inter_frame{};
    inter_frame.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    inter_frame.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    inter_frame.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &inter_frame, 0, nullptr, 0, nullptr);
}

void Renderer::record_clear_raster_buffers(VkCommandBuffer cmd) {
    vkCmdFillBuffer(cmd, raster_vis_.buffer, 0, raster_vis_.size, 0xFFFFFFFFu);
    vkCmdFillBuffer(cmd, raster_thick_.buffer, 0, raster_thick_.size, 0u);
}

void Renderer::record_render(VkCommandBuffer cmd,
                             uint32_t frame_slot,
                             VkDescriptorSet sim_set,
                             uint32_t num_particles,
                             uint32_t swapchain_image_index,
                             bool already_rasterized,
                             bool capture_screenshot,
                             bool detailed_timestamps) {
    const uint32_t s = frame_slot % 2u;
    const uint32_t viz_mode = last_viz_mode_[s];
    const bool run_air_ray = (viz_mode != sim_abi::VIZ_FLUID_ONLY);
    const uint32_t hw = std::max(1u, width_ / 2);
    const uint32_t hh = std::max(1u, height_ / 2);
    const uint32_t tx = (hw + sim_abi::WG_IMAGE_X - 1) / sim_abi::WG_IMAGE_X;
    const uint32_t ty = (hh + sim_abi::WG_IMAGE_Y - 1) / sim_abi::WG_IMAGE_Y;
    const uint32_t ax = (hw + sim_abi::WG_AIR_RAY_X - 1) / sim_abi::WG_AIR_RAY_X;
    const uint32_t ay = (hh + sim_abi::WG_AIR_RAY_Y - 1) / sim_abi::WG_AIR_RAY_Y;
    const uint32_t dx = (width_ + sim_abi::WG_IMAGE_X - 1) / sim_abi::WG_IMAGE_X;
    const uint32_t dy = (height_ + sim_abi::WG_IMAGE_Y - 1) / sim_abi::WG_IMAGE_Y;

    if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_RENDER_START);

    if (!detailed_timestamps && already_rasterized) {
        // Wave v4 fast path: batch all 4 independent GENERAL transitions into 1 barrier and
        // dispatch pack_volume + thick_blur + depth_smooth H back-to-back with zero bubbles!
        VkContext::ImageTransition pre_gen[4] = {
            {&air_vol_,     VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT},
            {&aux_vol_,     VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT},
            {&fluid_thick_, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT},
            {&fluid_tmp_,   VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT},
        };
        ctx_->transition_images(cmd, pre_gen, 4);

        // Pass 1: pack_volume (96x64x64)
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_pack_);
        VkDescriptorSet pack_sets[2] = {sim_set, ds_pack_};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_pack_, 0, 2, pack_sets, 0, nullptr);
        vkCmdDispatch(cmd,
                      sim_abi::VOL_X / sim_abi::WG_GRID_X,
                      sim_abi::VOL_Y / sim_abi::WG_GRID_Y,
                      sim_abi::VOL_Z / sim_abi::WG_GRID_Z);

        // Pass 3: thick_blur (independent: reads raster_thick -> writes fluid_thick)
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_thick_blur_);
        VkDescriptorSet tb_sets[2] = {sim_set, ds_thick_blur_[s]};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_thick_blur_, 0, 2, tb_sets, 0, nullptr);
        vkCmdDispatch(cmd, tx, ty, 1);

        // Pass 4a: depth_smooth H (independent: reads raster_vis -> writes fluid_tmp)
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_smooth_);
        VkDescriptorSet sets_h[2] = {sim_set, ds_smooth_h_[s]};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_smooth_, 0, 2, sets_h, 0, nullptr);
        sim_abi::SmoothPushConstants pc_h{1, 0, 6, 0};
        vkCmdPushConstants(cmd, pl_smooth_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_h), &pc_h);
        vkCmdDispatch(cmd, dx, dy, 1);

        // Single batched barrier: air_vol/aux_vol/fluid_thick/fluid_tmp -> READ_ONLY, fluid_smooth -> GENERAL
        VkContext::ImageTransition mid[5] = {
            {&air_vol_,      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
            {&aux_vol_,      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
            {&fluid_thick_,  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
            {&fluid_tmp_,    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
            {&fluid_smooth_, VK_IMAGE_LAYOUT_GENERAL,                  VK_IMAGE_ASPECT_COLOR_BIT},
        };
        ctx_->transition_images(cmd, mid, 5);

        // Pass 4b: depth_smooth V (reads fluid_tmp -> writes fluid_smooth)
        VkDescriptorSet sets_v[2] = {sim_set, ds_smooth_v_[s]};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_smooth_, 0, 2, sets_v, 0, nullptr);
        sim_abi::SmoothPushConstants pc_v{0, 1, 6, 1};
        vkCmdPushConstants(cmd, pl_smooth_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_v), &pc_v);
        vkCmdDispatch(cmd, dx, dy, 1);

        // Pass 5: air_raymarch (skipped when viz_mode == VIZ_FLUID_ONLY!)
        if (run_air_ray) {
            VkContext::ImageTransition pre_ray[2] = {
                {&fluid_smooth_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
                {&air_ray_,      VK_IMAGE_LAYOUT_GENERAL,                  VK_IMAGE_ASPECT_COLOR_BIT},
            };
            ctx_->transition_images(cmd, pre_ray, 2);

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_air_ray_);
            VkDescriptorSet ray_sets[2] = {sim_set, ds_air_ray_[s]};
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_air_ray_, 0, 2, ray_sets, 0, nullptr);
            vkCmdDispatch(cmd, ax, ay, 1);

            ctx_->transition_image(cmd, air_ray_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        } else {
            VkContext::ImageTransition post_sm[2] = {
                {&fluid_smooth_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
                {&air_ray_,      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
            };
            ctx_->transition_images(cmd, post_sm, 2);
        }
    } else {
        // Detailed-timestamp or paused/standalone-raster path
        VkContext::ImageTransition pack_in[2] = {
            {&air_vol_, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT},
            {&aux_vol_, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT},
        };
        ctx_->transition_images(cmd, pack_in, 2);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_pack_);
        VkDescriptorSet pack_sets[2] = {sim_set, ds_pack_};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_pack_, 0, 2, pack_sets, 0, nullptr);
        vkCmdDispatch(cmd,
                      sim_abi::VOL_X / sim_abi::WG_GRID_X,
                      sim_abi::VOL_Y / sim_abi::WG_GRID_Y,
                      sim_abi::VOL_Z / sim_abi::WG_GRID_Z);

        VkContext::ImageTransition pack_out[2] = {
            {&air_vol_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
            {&aux_vol_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
        };
        ctx_->transition_images(cmd, pack_out, 2);
        if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_PACK_VOLUME_END);

        if (!already_rasterized) {
            vkCmdFillBuffer(cmd, raster_vis_.buffer, 0, raster_vis_.size, 0xFFFFFFFFu);
            vkCmdFillBuffer(cmd, raster_thick_.buffer, 0, raster_thick_.size, 0u);

            VkMemoryBarrier fill_bar{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                                     VK_ACCESS_TRANSFER_WRITE_BIT,
                                     VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0, 1, &fill_bar, 0, nullptr, 0, nullptr);

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_raster_);
            VkDescriptorSet sets[2] = {sim_set, ds_raster_[s]};
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_raster_, 0, 2, sets, 0, nullptr);
            const uint32_t px = (num_particles + sim_abi::WG_PARTICLE_X - 1) / sim_abi::WG_PARTICLE_X;
            vkCmdDispatch(cmd, px, 1, 1);

            ctx_->compute_barrier(cmd);
        }
        if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_PARTICLE_SPLAT_END);

        ctx_->transition_image(cmd, fluid_thick_, VK_IMAGE_LAYOUT_GENERAL);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_thick_blur_);
        VkDescriptorSet tb_sets[2] = {sim_set, ds_thick_blur_[s]};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_thick_blur_, 0, 2, tb_sets, 0, nullptr);
        vkCmdDispatch(cmd, tx, ty, 1);
        ctx_->transition_image(cmd, fluid_thick_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_PARTICLE_THICK_END);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_smooth_);
        ctx_->transition_image(cmd, fluid_tmp_, VK_IMAGE_LAYOUT_GENERAL);
        VkDescriptorSet sets_h[2] = {sim_set, ds_smooth_h_[s]};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_smooth_, 0, 2, sets_h, 0, nullptr);
        sim_abi::SmoothPushConstants pc_h{1, 0, 6, 0};
        vkCmdPushConstants(cmd, pl_smooth_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_h), &pc_h);
        vkCmdDispatch(cmd, dx, dy, 1);

        VkContext::ImageTransition sm_mid[2] = {
            {&fluid_tmp_,    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
            {&fluid_smooth_, VK_IMAGE_LAYOUT_GENERAL,                  VK_IMAGE_ASPECT_COLOR_BIT},
        };
        ctx_->transition_images(cmd, sm_mid, 2);

        VkDescriptorSet sets_v[2] = {sim_set, ds_smooth_v_[s]};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_smooth_, 0, 2, sets_v, 0, nullptr);
        sim_abi::SmoothPushConstants pc_v{0, 1, 6, 1};
        vkCmdPushConstants(cmd, pl_smooth_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_v), &pc_v);
        vkCmdDispatch(cmd, dx, dy, 1);

        if (run_air_ray) {
            VkContext::ImageTransition pre_ray[2] = {
                {&fluid_smooth_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
                {&air_ray_,      VK_IMAGE_LAYOUT_GENERAL,                  VK_IMAGE_ASPECT_COLOR_BIT},
            };
            ctx_->transition_images(cmd, pre_ray, 2);
            if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_DEPTH_SMOOTH_END);

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_air_ray_);
            VkDescriptorSet ray_sets[2] = {sim_set, ds_air_ray_[s]};
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl_air_ray_, 0, 2, ray_sets, 0, nullptr);
            vkCmdDispatch(cmd, ax, ay, 1);
            ctx_->transition_image(cmd, air_ray_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        } else {
            VkContext::ImageTransition post_sm[2] = {
                {&fluid_smooth_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
                {&air_ray_,      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
            };
            ctx_->transition_images(cmd, post_sm, 2);
            if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_DEPTH_SMOOTH_END);
        }
        if (detailed_timestamps) ctx_->write_timestamp(cmd, frame_slot, TS_AIR_RAYMARCH_END);
    }

    // -------------------------------------------------------------------------
    // Pass 6: fluid_composite (fullscreen triangle: water + bilinear air_ray + sharp viz 2 slice)
    // -------------------------------------------------------------------------
    {
        const uint32_t fb_idx = headless_ ? 0u : swapchain_image_index;
        VkRenderPassBeginInfo rpbi{};
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = rp_composite_;
        rpbi.framebuffer = composite_fbs_[fb_idx];
        rpbi.renderArea = {{0, 0}, {width_, height_}};
        vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport vp{0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_), 0.0f, 1.0f};
        VkRect2D sc{{0, 0}, {width_, height_}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_composite_[viz_mode]);
        VkDescriptorSet sets[2] = {sim_set, ds_composite_[s]};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pl_composite_, 0, 2, sets, 0, nullptr);
        vkCmdDraw(cmd, 3, 1, 0, 0);

        vkCmdEndRenderPass(cmd);
    }
    ctx_->write_timestamp(cmd, frame_slot, TS_COMPOSITE_END);

    // Optional screenshot readback copy
    if (capture_screenshot) {
        if (headless_) {
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {width_, height_, 1};
            vkCmdCopyImageToBuffer(cmd, offscreen_color_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   readback_staging_.buffer, 1, &region);
        } else if (swapchain_supports_transfer_src_) {
            VkImage sc_img = swapchain_images_[swapchain_image_index];
            VkImageMemoryBarrier to_src{};
            to_src.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            to_src.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            to_src.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            to_src.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            to_src.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            to_src.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to_src.image = sc_img;
            to_src.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_src);

            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {width_, height_, 1};
            vkCmdCopyImageToBuffer(cmd, sc_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   readback_staging_.buffer, 1, &region);

            VkImageMemoryBarrier to_pres = to_src;
            to_pres.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            to_pres.dstAccessMask = 0;
            to_pres.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            to_pres.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_pres);
        }
    }
}

bool Renderer::present(VkSemaphore render_finished, uint32_t image_index) {
    VkPresentInfoKHR pi{};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &render_finished;
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &image_index;

    VkResult r = vkQueuePresentKHR(ctx_->queue(), &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) {
        return false;
    }
    vk_check(r, "vkQueuePresentKHR");
    return true;
}

bool Renderer::save_captured_png(const std::string& path) const {
    if (!readback_staging_.mapped) return false;
    const auto* pixels = static_cast<const uint8_t*>(readback_staging_.mapped);
    return png_writer::write_rgba_png(path, width_, height_, pixels, output_is_bgra_);
}
