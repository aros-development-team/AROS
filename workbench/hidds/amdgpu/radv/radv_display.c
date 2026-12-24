/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    radv.amdd: Hidd_Vulkan::DisplayResource - an application's image onto
    a RastPort.

    The image is the application's VkImage, in TRANSFER_SRC_OPTIMAL (or
    GENERAL) layout, its rendering submitted to a queue of its device. The
    region is copied on that device's queue into a host buffer kept per
    device, and written to the RastPort with WritePixelArray, which clips it
    to the RastPort's layer.
*/

#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include <graphics/rastport.h>
#include <cybergraphx/cybergraphics.h>

#include "vk_device.h"
#include "vk_image.h"
#include "vk_instance.h"
#include "vk_physical_device.h"
#include "vk_queue.h"

#include "amdd_vulkan.h"

#include <string.h>

#define RADV_SHOW_DEVICES   4
#define RADV_SHOW_TIMEOUT   (2ULL * 1000000000ULL)

struct radv_show
{
    VkDevice        device;
    VkQueue         queue;
    uint32_t        family;
    VkCommandPool   pool;
    VkCommandBuffer cmd;
    VkFence         fence;
    VkBuffer        buffer;
    VkDeviceMemory  memory;
    VkDeviceSize    size;
    void            *map;
    BOOL            pending;    /* a copy was submitted and not seen finished */
};

static struct radv_show radv_shows[RADV_SHOW_DEVICES];
static struct SignalSemaphore radv_show_lock;
static BOOL radv_show_lock_init;
static ULONG radv_show_warned;

#define DFN(dev, name) ((PFN_vk##name)vk_common_GetDeviceProcAddr((dev), "vk" #name))

PFN_vkVoidFunction vk_common_GetDeviceProcAddr(VkDevice device, const char *pName);
PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance instance, const char *pName);

void radv_aros_display_init(void)
{
    if (!radv_show_lock_init)
    {
        InitSemaphore(&radv_show_lock);
        radv_show_lock_init = TRUE;
    }
}

static void radv_show_free(struct radv_show *s)
{
    VkDevice dev = s->device;

    if (!dev)
        return;
    if (s->map)
        DFN(dev, UnmapMemory)(dev, s->memory);
    if (s->buffer)
        DFN(dev, DestroyBuffer)(dev, s->buffer, NULL);
    if (s->memory)
        DFN(dev, FreeMemory)(dev, s->memory, NULL);
    if (s->fence)
        DFN(dev, DestroyFence)(dev, s->fence, NULL);
    if (s->pool)
        DFN(dev, DestroyCommandPool)(dev, s->pool, NULL);
    memset(s, 0, sizeof(*s));
}

/* The device is going away: drop what was made on it */
void radv_aros_device_gone(void *device)
{
    VkDevice dev = (VkDevice)device;
    ULONG i;

    ObtainSemaphore(&radv_show_lock);
    for (i = 0; i < RADV_SHOW_DEVICES; i++)
        if (radv_shows[i].device == dev)
        {
            DFN(dev, DeviceWaitIdle)(dev);
            radv_show_free(&radv_shows[i]);
        }
    ReleaseSemaphore(&radv_show_lock);
}

/* host-visible, preferably cached: the CPU reads every pixel back */
static int radv_show_memtype(struct vk_device *vdev, uint32_t allowed)
{
    VkPhysicalDevice pdev = vk_physical_device_to_handle(vdev->physical);
    VkInstance inst = vk_instance_to_handle(vdev->physical->instance);
    PFN_vkGetPhysicalDeviceMemoryProperties getprops =
        (PFN_vkGetPhysicalDeviceMemoryProperties)vk_icdGetInstanceProcAddr(inst, "vkGetPhysicalDeviceMemoryProperties");
    VkPhysicalDeviceMemoryProperties mp;
    const VkMemoryPropertyFlags want[2] = {
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
    };
    uint32_t t, k;

    if (!getprops)
        return -1;
    getprops(pdev, &mp);
    for (k = 0; k < 2; k++)
        for (t = 0; t < mp.memoryTypeCount; t++)
            if ((allowed & (1u << t)) && (mp.memoryTypes[t].propertyFlags & want[k]) == want[k])
                return (int)t;
    return -1;
}

/* The state for `vdev`, made on first use; the buffer holds `size` bytes */
static struct radv_show *radv_show_get(struct vk_device *vdev, VkDeviceSize size)
{
    VkDevice dev = vk_device_to_handle(vdev);
    struct radv_show *s = NULL;
    struct vk_queue *q, *queue = NULL;
    ULONG i;

    for (i = 0; i < RADV_SHOW_DEVICES; i++)
        if (radv_shows[i].device == dev)
        {
            s = &radv_shows[i];
            break;
        }
    /* the command buffer, fence and buffer are that copy's until it ends */
    if (s && s->pending)
    {
        if (DFN(dev, WaitForFences)(dev, 1, &s->fence, VK_TRUE, RADV_SHOW_TIMEOUT) != VK_SUCCESS)
            return NULL;
        s->pending = FALSE;
    }
    if (!s)
    {
        for (i = 0; i < RADV_SHOW_DEVICES; i++)
            if (!radv_shows[i].device)
            {
                s = &radv_shows[i];
                break;
            }
        if (!s)
            return NULL;

        /* the device's first queue that can copy */
        vk_foreach_queue(q, vdev)
        {
            queue = q;
            break;
        }
        if (!queue)
            return NULL;

        s->device = dev;
        s->queue = vk_queue_to_handle(queue);
        s->family = queue->queue_family_index;
        {
            VkCommandPoolCreateInfo pci = {
                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                .queueFamilyIndex = s->family,
            };
            VkCommandBufferAllocateInfo cai = {
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                .commandBufferCount = 1,
            };
            VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };

            if (DFN(dev, CreateCommandPool)(dev, &pci, NULL, &s->pool) != VK_SUCCESS)
                goto fail;
            cai.commandPool = s->pool;
            if (DFN(dev, AllocateCommandBuffers)(dev, &cai, &s->cmd) != VK_SUCCESS)
                goto fail;
            if (DFN(dev, CreateFence)(dev, &fci, NULL, &s->fence) != VK_SUCCESS)
                goto fail;
        }
    }

    if (s->size < size)
    {
        VkBufferCreateInfo bci = {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = size,
            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        };
        VkMemoryRequirements req;
        VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        int type;

        if (s->map)
            DFN(dev, UnmapMemory)(dev, s->memory);
        if (s->buffer)
            DFN(dev, DestroyBuffer)(dev, s->buffer, NULL);
        if (s->memory)
            DFN(dev, FreeMemory)(dev, s->memory, NULL);
        s->map = NULL;
        s->buffer = VK_NULL_HANDLE;
        s->memory = VK_NULL_HANDLE;
        s->size = 0;

        if (DFN(dev, CreateBuffer)(dev, &bci, NULL, &s->buffer) != VK_SUCCESS)
            goto fail;
        DFN(dev, GetBufferMemoryRequirements)(dev, s->buffer, &req);
        if ((type = radv_show_memtype(vdev, req.memoryTypeBits)) < 0)
            goto fail;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = (uint32_t)type;
        if (DFN(dev, AllocateMemory)(dev, &mai, NULL, &s->memory) != VK_SUCCESS)
            goto fail;
        if (DFN(dev, BindBufferMemory)(dev, s->buffer, s->memory, 0) != VK_SUCCESS)
            goto fail;
        if (DFN(dev, MapMemory)(dev, s->memory, 0, VK_WHOLE_SIZE, 0, &s->map) != VK_SUCCESS)
            goto fail;
        s->size = size;
    }
    return s;

fail:
    radv_show_free(s);
    return NULL;
}

/* WritePixelArray's name for the image's byte order, 0 when it has none */
static ULONG radv_show_rectfmt(VkFormat format)
{
    switch (format)
    {
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SRGB:
            return RECTFMT_RGBA32;
        case VK_FORMAT_B8G8R8A8_UNORM:
        case VK_FORMAT_B8G8R8A8_SRGB:
            return RECTFMT_BGRA32;
        case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
        case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
            return RECTFMT_RGBA32;      /* R, G, B, A in memory on little-endian */
        default:
            return ~0u;
    }
}

BOOL radv_aros_display(APTR image, ULONG srcx, ULONG srcy, struct RastPort *rp,
                       ULONG dstx, ULONG dsty, ULONG width, ULONG height)
{
    struct vk_image *img = vk_image_from_handle((VkImage)(uintptr_t)image);
    struct vk_device *vdev;
    struct radv_show *s;
    VkDevice dev;
    ULONG fmt;
    BOOL done = FALSE;

    if (!img || !rp || !width || !height || !CyberGfxBase)
        return FALSE;
    if (srcx >= img->extent.width || srcy >= img->extent.height)
        return FALSE;
    if (width > img->extent.width - srcx)
        width = img->extent.width - srcx;
    if (height > img->extent.height - srcy)
        height = img->extent.height - srcy;

    fmt = radv_show_rectfmt(img->format);
    if (fmt == ~0u)
    {
        if (!radv_show_warned++)
            amdd_log("[RADV] DisplayResource: image format %d is not shown\n", (int)img->format);
        return FALSE;
    }

    vdev = img->base.device;
    dev = vk_device_to_handle(vdev);

    ObtainSemaphore(&radv_show_lock);
    s = radv_show_get(vdev, (VkDeviceSize)width * height * 4);
    if (s)
    {
        VkCommandBufferBeginInfo bi = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        /* the rendering submitted before on this queue, then the copy, then the CPU */
        VkMemoryBarrier before = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        };
        VkMemoryBarrier after = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
        };
        VkBufferImageCopy region = {
            .bufferOffset = 0,
            .bufferRowLength = width,
            .bufferImageHeight = height,
            .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .imageOffset = { (int32_t)srcx, (int32_t)srcy, 0 },
            .imageExtent = { width, height, 1 },
        };
        VkSubmitInfo si = {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1,
            .pCommandBuffers = &s->cmd,
        };

        DFN(dev, ResetCommandBuffer)(s->cmd, 0);
        DFN(dev, BeginCommandBuffer)(s->cmd, &bi);
        DFN(dev, CmdPipelineBarrier)(s->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 1, &before, 0, NULL, 0, NULL);
        DFN(dev, CmdCopyImageToBuffer)(s->cmd, (VkImage)(uintptr_t)image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       s->buffer, 1, &region);
        DFN(dev, CmdPipelineBarrier)(s->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                     0, 1, &after, 0, NULL, 0, NULL);
        DFN(dev, EndCommandBuffer)(s->cmd);
        DFN(dev, ResetFences)(dev, 1, &s->fence);
        if (DFN(dev, QueueSubmit)(s->queue, 1, &si, s->fence) == VK_SUCCESS)
            s->pending = TRUE;
        if (s->pending &&
            DFN(dev, WaitForFences)(dev, 1, &s->fence, VK_TRUE, RADV_SHOW_TIMEOUT) == VK_SUCCESS)
        {
            s->pending = FALSE;
            WritePixelArray(s->map, 0, 0, width * 4, rp, dstx, dsty, width, height, fmt);
            done = TRUE;
        }
        else if (!radv_show_warned++)
            amdd_log("[RADV] DisplayResource: the copy did not complete\n");
    }
    ReleaseSemaphore(&radv_show_lock);

    return done;
}
