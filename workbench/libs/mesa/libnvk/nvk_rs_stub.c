/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    The C side of nvk_rs without the Rust crate. Since 26.3 NVK's video
    decode (H.264) is written in Rust (src/nouveau/vulkan/rust), and these
    are the functions it exports to the driver (nvk_rust.h, which cbindgen
    writes from the crate). Video is experimental and needs both
    NVK_EXPERIMENTAL_VIDEO and VIDEO_CODEC_H264DEC, which this build does
    not define: nvk_video_enabled() is false, no video queue family or
    VDEC engine exists, and nothing here is reached.
*/

#include "nvk_cmd_buffer.h"
#include "nvk_queue.h"
#include "nvk_rust.h"

void
nvk_video_create_video_session(struct nvk_video_session *vid)
{
   (void)vid;
}

void
nvk_video_destroy_video_session(struct nvk_video_session *vid)
{
   (void)vid;
}

VkResult
nvk_push_video_decode_state_init(struct nvk_queue *queue, struct nv_push *p)
{
   (void)queue;
   (void)p;
   return VK_ERROR_FEATURE_NOT_PRESENT;
}

void
nvk_cmd_buffer_begin_video_decode(struct nvk_cmd_buffer *cmd,
                                  const VkCommandBufferBeginInfo *begin_info)
{
   (void)cmd;
   (void)begin_info;
}

void
nvk_video_cmd_begin_video_coding_khr(struct nvk_cmd_buffer *cmd,
                                     const VkVideoBeginCodingInfoKHR *begin_info)
{
   (void)cmd;
   (void)begin_info;
}

VkResult
nvk_video_cmd_decode_video_khr(struct nvk_cmd_buffer *cmd,
                               const VkVideoDecodeInfoKHR *frame_info)
{
   (void)cmd;
   (void)frame_info;
   return VK_ERROR_FEATURE_NOT_PRESENT;
}
