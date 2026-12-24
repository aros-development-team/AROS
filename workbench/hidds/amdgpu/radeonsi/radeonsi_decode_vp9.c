/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    Desc: radeonsi.amdd's video decoder, VP9: VA parameter buffers into
          the gallium picture description. The translation is that of
          Mesa's VA frontend (src/gallium/frontends/va/picture_vp9.c):

    Copyright 2018 Advanced Micro Devices, Inc.
    All Rights Reserved.

    Permission is hereby granted, free of charge, to any person obtaining a
    copy of this software and associated documentation files (the
    "Software"), to deal in the Software without restriction, including
    without limitation the rights to use, copy, modify, merge, publish,
    distribute, sub license, and/or sell copies of the Software, and to
    permit persons to whom the Software is furnished to do so, subject to
    the following conditions:

    The above copyright notice and this permission notice (including the
    next paragraph) shall be included in all copies or substantial portions
    of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
    OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
    MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT.
    IN NO EVENT SHALL THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR
    ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
    TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
    SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/

#include "util/macros.h"
#include "util/u_math.h"
#include "util/vl_vlc.h"

#include <assert.h>
#include <string.h>

#include "radeonsi_decode.h"

#define NUM_VP9_REFS 8

static BOOL vp9_picture(struct amdd_decode *dec, struct dec_session_args *a)
{
   VADecPictureParameterBufferVP9 *vp9 = a->data;
   struct pipe_vp9_picture_desc *pic = &dec->desc.vp9;
   int i;

   if (a->size < sizeof(VADecPictureParameterBufferVP9) || a->count != 1)
      return FALSE;

   pic->picture_parameter.prev_frame_width = pic->picture_parameter.frame_width;
   pic->picture_parameter.prev_frame_height = pic->picture_parameter.frame_height;
   pic->picture_parameter.frame_width = vp9->frame_width;
   pic->picture_parameter.frame_height = vp9->frame_height;

   pic->picture_parameter.pic_fields.subsampling_x = vp9->pic_fields.bits.subsampling_x;
   pic->picture_parameter.pic_fields.subsampling_y = vp9->pic_fields.bits.subsampling_y;
   pic->picture_parameter.pic_fields.frame_type = vp9->pic_fields.bits.frame_type;
   pic->picture_parameter.pic_fields.prev_show_frame = pic->picture_parameter.pic_fields.show_frame;
   pic->picture_parameter.pic_fields.show_frame = vp9->pic_fields.bits.show_frame;
   pic->picture_parameter.pic_fields.error_resilient_mode = vp9->pic_fields.bits.error_resilient_mode;
   pic->picture_parameter.pic_fields.intra_only = vp9->pic_fields.bits.intra_only;
   pic->picture_parameter.pic_fields.allow_high_precision_mv = vp9->pic_fields.bits.allow_high_precision_mv;
   pic->picture_parameter.pic_fields.mcomp_filter_type = vp9->pic_fields.bits.mcomp_filter_type;
   pic->picture_parameter.pic_fields.frame_parallel_decoding_mode = vp9->pic_fields.bits.frame_parallel_decoding_mode;
   pic->picture_parameter.pic_fields.reset_frame_context = vp9->pic_fields.bits.reset_frame_context;
   pic->picture_parameter.pic_fields.refresh_frame_context = vp9->pic_fields.bits.refresh_frame_context;
   pic->picture_parameter.pic_fields.frame_context_idx = vp9->pic_fields.bits.frame_context_idx;
   pic->picture_parameter.pic_fields.segmentation_enabled = vp9->pic_fields.bits.segmentation_enabled;
   pic->picture_parameter.pic_fields.segmentation_temporal_update =
      vp9->pic_fields.bits.segmentation_enabled && vp9->pic_fields.bits.segmentation_temporal_update;
   pic->picture_parameter.pic_fields.segmentation_update_map =
      vp9->pic_fields.bits.segmentation_enabled && vp9->pic_fields.bits.segmentation_update_map;
   pic->picture_parameter.pic_fields.last_ref_frame = vp9->pic_fields.bits.last_ref_frame;
   pic->picture_parameter.pic_fields.last_ref_frame_sign_bias = vp9->pic_fields.bits.last_ref_frame_sign_bias;
   pic->picture_parameter.pic_fields.golden_ref_frame = vp9->pic_fields.bits.golden_ref_frame;
   pic->picture_parameter.pic_fields.golden_ref_frame_sign_bias = vp9->pic_fields.bits.golden_ref_frame_sign_bias;
   pic->picture_parameter.pic_fields.alt_ref_frame = vp9->pic_fields.bits.alt_ref_frame;
   pic->picture_parameter.pic_fields.alt_ref_frame_sign_bias = vp9->pic_fields.bits.alt_ref_frame_sign_bias;
   pic->picture_parameter.pic_fields.lossless_flag = vp9->pic_fields.bits.lossless_flag;
   pic->picture_parameter.pic_fields.use_prev_frame_mvs =
      pic->picture_parameter.pic_fields.prev_show_frame &&
      !pic->picture_parameter.pic_fields.error_resilient_mode &&
      pic->picture_parameter.prev_frame_width == pic->picture_parameter.frame_width &&
      pic->picture_parameter.prev_frame_height == pic->picture_parameter.frame_height;

   pic->picture_parameter.filter_level = vp9->filter_level;
   pic->picture_parameter.sharpness_level = vp9->sharpness_level;

   pic->picture_parameter.log2_tile_rows = vp9->log2_tile_rows;
   pic->picture_parameter.log2_tile_columns = vp9->log2_tile_columns;

   pic->picture_parameter.frame_header_length_in_bytes = vp9->frame_header_length_in_bytes;
   pic->picture_parameter.first_partition_size = vp9->first_partition_size;

   for (i = 0; i < 7; ++i)
      pic->picture_parameter.mb_segment_tree_probs[i] = vp9->mb_segment_tree_probs[i];
   for (i = 0; i < 3; ++i)
      pic->picture_parameter.segment_pred_probs[i] = vp9->segment_pred_probs[i];

   pic->picture_parameter.profile = vp9->profile;

   pic->picture_parameter.bit_depth = vp9->bit_depth;

   for (i = 0 ; i < NUM_VP9_REFS ; i++) {
      if (vp9->pic_fields.bits.frame_type == 0)
         pic->ref[i] = NULL;
      else
         pic->ref[i] = dec_target_buffer(a->refs[i]);
   }

   pic->slice_parameter.slice_count = 0;
   pic->slice_parameter.slice_info_present = false;
   memset(pic->slice_parameter.slice_data_flag, 0,
      sizeof(pic->slice_parameter.slice_data_flag));
   memset(pic->slice_parameter.slice_data_offset, 0,
      sizeof(pic->slice_parameter.slice_data_offset));
   memset(pic->slice_parameter.slice_data_size, 0,
      sizeof(pic->slice_parameter.slice_data_size));

   if (!dec->codec && !dec_codec_create(dec))
      return FALSE;
   /* the stream's frames may change size */
   dec->codec->width = pic->picture_parameter.frame_width;
   dec->codec->height = pic->picture_parameter.frame_height;
   return TRUE;
}

static BOOL vp9_slice(struct amdd_decode *dec, struct dec_session_args *a)
{
   VASliceParameterBufferVP9 *vp9 = a->data;
   struct pipe_vp9_picture_desc *pic = &dec->desc.vp9;
   int i;

   if (a->size < sizeof(VASliceParameterBufferVP9) || a->count != 1)
      return FALSE;

   if (pic->slice_parameter.slice_count >= ARRAY_SIZE(pic->slice_parameter.slice_data_offset))
      return FALSE;

   pic->slice_parameter.slice_info_present = true;
   pic->slice_parameter.slice_data_size[pic->slice_parameter.slice_count] =
      vp9->slice_data_size;
   pic->slice_parameter.slice_data_offset[pic->slice_parameter.slice_count] =
      vp9->slice_data_offset;

   switch (vp9->slice_data_flag) {
   case VA_SLICE_DATA_FLAG_ALL:
      pic->slice_parameter.slice_data_flag[pic->slice_parameter.slice_count] =
         PIPE_SLICE_BUFFER_PLACEMENT_TYPE_WHOLE;
      break;
   case VA_SLICE_DATA_FLAG_BEGIN:
      pic->slice_parameter.slice_data_flag[pic->slice_parameter.slice_count] =
         PIPE_SLICE_BUFFER_PLACEMENT_TYPE_BEGIN;
      break;
   case VA_SLICE_DATA_FLAG_MIDDLE:
      pic->slice_parameter.slice_data_flag[pic->slice_parameter.slice_count] =
         PIPE_SLICE_BUFFER_PLACEMENT_TYPE_MIDDLE;
      break;
   case VA_SLICE_DATA_FLAG_END:
      pic->slice_parameter.slice_data_flag[pic->slice_parameter.slice_count] =
         PIPE_SLICE_BUFFER_PLACEMENT_TYPE_END;
      break;
   default:
      break;
   }

   pic->slice_parameter.slice_count++;
   dec->nslices++;

   for (i = 0; i < 8; ++i) {
      pic->slice_parameter.seg_param[i].segment_flags.segment_reference_enabled =
         vp9->seg_param[i].segment_flags.fields.segment_reference_enabled;
      pic->slice_parameter.seg_param[i].segment_flags.segment_reference =
         vp9->seg_param[i].segment_flags.fields.segment_reference;
      pic->slice_parameter.seg_param[i].segment_flags.segment_reference_skipped =
         vp9->seg_param[i].segment_flags.fields.segment_reference_skipped;

      memcpy(pic->slice_parameter.seg_param[i].filter_level, vp9->seg_param[i].filter_level, 4 * 2);

      pic->slice_parameter.seg_param[i].luma_ac_quant_scale = vp9->seg_param[i].luma_ac_quant_scale;
      pic->slice_parameter.seg_param[i].luma_dc_quant_scale = vp9->seg_param[i].luma_dc_quant_scale;
      pic->slice_parameter.seg_param[i].chroma_ac_quant_scale = vp9->seg_param[i].chroma_ac_quant_scale;
      pic->slice_parameter.seg_param[i].chroma_dc_quant_scale = vp9->seg_param[i].chroma_dc_quant_scale;
   }
   return TRUE;
}

static unsigned vp9_u(struct vl_vlc *vlc, unsigned n)
{
   unsigned valid = vl_vlc_valid_bits(vlc);

   if (n == 0)
      return 0;

   if (valid < 32)
      vl_vlc_fillbits(vlc);

   return vl_vlc_get_uimsbf(vlc, n);
}

static signed vp9_s(struct vl_vlc *vlc, unsigned n)
{
   unsigned v;
   bool s;

   v = vp9_u(vlc, n);
   s = vp9_u(vlc, 1);

   return s ? -v : v;
}

static void bitdepth_colorspace_sampling(struct vl_vlc *vlc, unsigned profile)
{
   unsigned cs;

   if (profile == 2)
      /* bit_depth */
      vp9_u(vlc, 1);

   cs = vp9_u(vlc, 3);
   if (cs != 7)
      /* yuv_range_flag */
      vp9_u(vlc, 1);
}

static void frame_size(struct vl_vlc *vlc)
{
      /* width_minus_one */
      vp9_u(vlc, 16);
      /* height_minus_one */
      vp9_u(vlc, 16);

      /* has_scaling */
      if (vp9_u(vlc, 1)) {
         /* render_width_minus_one */
         vp9_u(vlc, 16);
         /* render_height_minus_one */
         vp9_u(vlc, 16);
      }
}

/* What the VA parameters leave out, from the frame header */
void dec_vp9_frame_header(struct amdd_decode *dec, const void *data, unsigned size)
{
   struct pipe_vp9_picture_desc *pic = &dec->desc.vp9;
   struct vl_vlc vlc;
   unsigned profile;
   bool frame_type, show_frame, error_resilient_mode, intra_only = false;
   bool mode_ref_delta_enabled, mode_ref_delta_update = false;
   int i;

   vl_vlc_init(&vlc, 1, (const void * const*)&data, &size);

   /* frame_marker */
   if (vp9_u(&vlc, 2) != 0x2)
      return;

   profile = vp9_u(&vlc, 1) | vp9_u(&vlc, 1) << 1;

   if (profile == 3)
      profile += vp9_u(&vlc, 1);

   if (profile != 0 && profile != 2)
      return;

   /* show_existing_frame */
   if (vp9_u(&vlc, 1))
      return;

   frame_type = vp9_u(&vlc, 1);
   show_frame = vp9_u(&vlc, 1);
   error_resilient_mode = vp9_u(&vlc, 1);

   if (frame_type == 0) {
      /* sync_code */
      if (vp9_u(&vlc, 24) != 0x498342)
         return;

      bitdepth_colorspace_sampling(&vlc, profile);
      frame_size(&vlc);
   } else {
      bool size_in_refs = false;

      intra_only = show_frame ? 0 : vp9_u(&vlc, 1);
      if (!error_resilient_mode)
         /* reset_frame_context */
         vp9_u(&vlc, 2);

      if (intra_only) {
         /* sync_code */
         if (vp9_u(&vlc, 24) != 0x498342)
            return;

         if (profile > 0)
            bitdepth_colorspace_sampling(&vlc, profile);
         /* refresh_frame_flags */
         vp9_u(&vlc, 8);
         frame_size(&vlc);
      } else {
         /* refresh_frame_flags */
         vp9_u(&vlc, 8);

         for (i = 0; i < 3; ++i) {
            /* frame refs */
            vp9_u(&vlc, 3);
            vp9_u(&vlc, 1);
         }

         for (i = 0; i < 3; ++i) {
            size_in_refs = vp9_u(&vlc, 1);
            if (size_in_refs)
               break;
         }

         if (!size_in_refs) {
            /* width/height_minus_one */
            vp9_u(&vlc, 16);
            vp9_u(&vlc, 16);
         }

         if (vp9_u(&vlc, 1)) {
            /* render_width/height_minus_one */
            vp9_u(&vlc, 16);
            vp9_u(&vlc, 16);
         }

         /* high_precision_mv */
         vp9_u(&vlc, 1);
         /* filter_switchable */
         if (!vp9_u(&vlc, 1))
            /* filter_index */
            vp9_u(&vlc, 2);
      }
   }
   if (!error_resilient_mode) {
      /* refresh_frame_context */
      vp9_u(&vlc, 1);
      /* frame_parallel_decoding_mode */
      vp9_u(&vlc, 1);
   }
   /* frame_context_index */
   vp9_u(&vlc, 2);

   /* loop filter */

   /* filter_level */
   vp9_u(&vlc, 6);
   /* sharpness_level */
   vp9_u(&vlc, 3);

   if (frame_type == 0 || intra_only || error_resilient_mode) {
      pic->picture_parameter.ref_deltas[0] = 1;
      pic->picture_parameter.ref_deltas[1] = 0;
      pic->picture_parameter.ref_deltas[2] = -1;
      pic->picture_parameter.ref_deltas[3] = -1;

      pic->picture_parameter.mode_deltas[0] = 0;
      pic->picture_parameter.mode_deltas[1] = 0;
   }

   mode_ref_delta_enabled = vp9_u(&vlc, 1);
   if (mode_ref_delta_enabled) {
      mode_ref_delta_update = vp9_u(&vlc, 1);
      if (mode_ref_delta_update) {
         for (i = 0; i < 4; ++i) {
            /* update_ref_delta */
            if (vp9_u(&vlc, 1))
               /* ref_deltas */
               pic->picture_parameter.ref_deltas[i] = vp9_s(&vlc, 6);
         }
         for (i = 0; i < 2; ++i) {
            /* update_mode_delta */
            if (vp9_u(&vlc, 1))
               /* mode_deltas */
               pic->picture_parameter.mode_deltas[i] = vp9_s(&vlc, 6);
         }
      }
   }
   pic->picture_parameter.mode_ref_delta_enabled = mode_ref_delta_enabled;
   pic->picture_parameter.mode_ref_delta_update = mode_ref_delta_update;

   /* quantization */

   pic->picture_parameter.base_qindex = vp9_u(&vlc, 8);
   pic->picture_parameter.y_dc_delta_q = vp9_u(&vlc, 1) ? vp9_s(&vlc, 4) : 0;
   pic->picture_parameter.uv_ac_delta_q = vp9_u(&vlc, 1) ? vp9_s(&vlc, 4) : 0;
   pic->picture_parameter.uv_dc_delta_q = vp9_u(&vlc, 1) ? vp9_s(&vlc, 4) : 0;

   /* segmentation */

   /* enabled */
   if (!vp9_u(&vlc, 1))
      return;

   /* update_map */
   if (vp9_u(&vlc, 1)) {
      for (i = 0; i < 7; ++i) {
         /* tree_probs_set */
         if (vp9_u(&vlc, 1)) {
            /* tree_probs */
            vp9_u(&vlc, 8);
         }
      }

      /* temporal_update */
      if (vp9_u(&vlc, 1)) {
         for (i = 0; i < 3; ++i) {
            /* pred_probs_set */
            if (vp9_u(&vlc, 1))
               /* pred_probs */
               vp9_u(&vlc, 8);
         }
      }
   }

   pic->picture_parameter.pic_fields.segmentation_update_data = vp9_u(&vlc, 1);

   /* update_data */
   if (pic->picture_parameter.pic_fields.segmentation_update_data) {
      /* abs_delta */
      pic->picture_parameter.abs_delta = vp9_u(&vlc, 1);
      for (i = 0; i < 8; ++i) {
         /* Use alternate quantizer */
         if ((pic->slice_parameter.seg_param[i].alt_quant_enabled = vp9_u(&vlc, 1)))
            pic->slice_parameter.seg_param[i].alt_quant = vp9_s(&vlc, 8);
         /* Use alternate loop filter value */
         if ((pic->slice_parameter.seg_param[i].alt_lf_enabled = vp9_u(&vlc, 1)))
            pic->slice_parameter.seg_param[i].alt_lf = vp9_s(&vlc, 6);
         /* Optional Segment reference frame */
         if (vp9_u(&vlc, 1))
            vp9_u(&vlc, 2);
         /* Optional Segment skip mode */
         vp9_u(&vlc, 1);
      }
   }
}

BOOL dec_vp9_params(struct amdd_decode *dec, struct dec_session_args *a)
{
   switch (a->type) {
   case VAPictureParameterBufferType:  return vp9_picture(dec, a);
   case VASliceParameterBufferType:    return vp9_slice(dec, a);
   }
   return FALSE;
}

void dec_vp9_surfaces(APTR data, ULONG size, ULONG *ids)
{
   VADecPictureParameterBufferVP9 *vp9 = data;

   if (size < sizeof(*vp9) || vp9->pic_fields.bits.frame_type == 0)
      return;
   for (unsigned i = 0; i < NUM_VP9_REFS; i++)
      ids[i] = vp9->reference_frames[i];
}
