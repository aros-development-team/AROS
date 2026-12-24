/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    Desc: radeonsi.amdd's video decoder, HEVC: VA parameter buffers into
          the gallium picture description. The translation is that of
          Mesa's VA frontend (src/gallium/frontends/va/picture_hevc.c):

    Copyright 2014 Advanced Micro Devices, Inc.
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
#include "util/vl_rbsp.h"
#include "util/vl_zscan_data.h"

#include <string.h>

#include "radeonsi_decode.h"

/* Sort a reference picture set by picture order count */
static void hevc_sort_refs(struct pipe_h265_picture_desc *pic, uint8_t *refs, uint8_t num_refs, bool asc)
{
   for (unsigned i = 1; i < num_refs; i++) {
      uint8_t r = refs[i];
      int32_t poc = pic->PicOrderCntVal[r];
      unsigned j = i;

      while (j > 0 && (asc ? pic->PicOrderCntVal[refs[j - 1]] > poc
                           : pic->PicOrderCntVal[refs[j - 1]] < poc)) {
         refs[j] = refs[j - 1];
         j--;
      }
      refs[j] = r;
   }
}

static BOOL hevc_picture(struct amdd_decode *dec, struct dec_session_args *a)
{
   VAPictureParameterBufferHEVC *hevc = a->data;
   struct pipe_h265_picture_desc *pic = &dec->desc.h265;
   struct pipe_h265_pps *pps = &dec->h265_pps;
   struct pipe_h265_sps *sps = &dec->h265_sps;
   unsigned i;

   if (a->size < sizeof(VAPictureParameterBufferHEVC) || a->count != 1)
      return FALSE;
   sps->chroma_format_idc = hevc->pic_fields.bits.chroma_format_idc;
   sps->separate_colour_plane_flag =
      hevc->pic_fields.bits.separate_colour_plane_flag;
   sps->no_pic_reordering_flag =
      hevc->pic_fields.bits.NoPicReorderingFlag;
   sps->no_bi_pred_flag =
      hevc->pic_fields.bits.NoBiPredFlag;
   sps->pic_width_in_luma_samples = hevc->pic_width_in_luma_samples;
   sps->pic_height_in_luma_samples = hevc->pic_height_in_luma_samples;
   sps->bit_depth_luma_minus8 = hevc->bit_depth_luma_minus8;
   sps->bit_depth_chroma_minus8 = hevc->bit_depth_chroma_minus8;
   sps->log2_max_pic_order_cnt_lsb_minus4 =
      hevc->log2_max_pic_order_cnt_lsb_minus4;
   sps->sps_max_dec_pic_buffering_minus1 =
      hevc->sps_max_dec_pic_buffering_minus1;
   sps->log2_min_luma_coding_block_size_minus3 =
      hevc->log2_min_luma_coding_block_size_minus3;
   sps->log2_diff_max_min_luma_coding_block_size =
      hevc->log2_diff_max_min_luma_coding_block_size;
   sps->log2_min_transform_block_size_minus2 =
      hevc->log2_min_transform_block_size_minus2;
   sps->log2_diff_max_min_transform_block_size =
      hevc->log2_diff_max_min_transform_block_size;
   sps->max_transform_hierarchy_depth_inter =
      hevc->max_transform_hierarchy_depth_inter;
   sps->max_transform_hierarchy_depth_intra =
      hevc->max_transform_hierarchy_depth_intra;
   sps->scaling_list_enabled_flag =
      hevc->pic_fields.bits.scaling_list_enabled_flag;
   sps->amp_enabled_flag = hevc->pic_fields.bits.amp_enabled_flag;
   sps->sample_adaptive_offset_enabled_flag =
      hevc->slice_parsing_fields.bits.sample_adaptive_offset_enabled_flag;
   sps->pcm_enabled_flag = hevc->pic_fields.bits.pcm_enabled_flag;
   if (hevc->pic_fields.bits.pcm_enabled_flag == 1) {
      sps->pcm_sample_bit_depth_luma_minus1 =
         hevc->pcm_sample_bit_depth_luma_minus1;
      sps->pcm_sample_bit_depth_chroma_minus1 =
         hevc->pcm_sample_bit_depth_chroma_minus1;
      sps->log2_min_pcm_luma_coding_block_size_minus3 =
         hevc->log2_min_pcm_luma_coding_block_size_minus3;
      sps->log2_diff_max_min_pcm_luma_coding_block_size =
         hevc->log2_diff_max_min_pcm_luma_coding_block_size;
      sps->pcm_loop_filter_disabled_flag =
         hevc->pic_fields.bits.pcm_loop_filter_disabled_flag;
   }
   sps->num_short_term_ref_pic_sets = hevc->num_short_term_ref_pic_sets;
   sps->long_term_ref_pics_present_flag =
      hevc->slice_parsing_fields.bits.long_term_ref_pics_present_flag;
   sps->num_long_term_ref_pics_sps = hevc->num_long_term_ref_pic_sps;
   sps->sps_temporal_mvp_enabled_flag =
      hevc->slice_parsing_fields.bits.sps_temporal_mvp_enabled_flag;
   sps->strong_intra_smoothing_enabled_flag =
      hevc->pic_fields.bits.strong_intra_smoothing_enabled_flag;

   pps->dependent_slice_segments_enabled_flag =
      hevc->slice_parsing_fields.bits.dependent_slice_segments_enabled_flag;
   pps->output_flag_present_flag =
      hevc->slice_parsing_fields.bits.output_flag_present_flag;
   pps->num_extra_slice_header_bits = hevc->num_extra_slice_header_bits;
   pps->sign_data_hiding_enabled_flag =
      hevc->pic_fields.bits.sign_data_hiding_enabled_flag;
   pps->cabac_init_present_flag =
      hevc->slice_parsing_fields.bits.cabac_init_present_flag;
   pps->num_ref_idx_l0_default_active_minus1 =
      hevc->num_ref_idx_l0_default_active_minus1;
   pps->num_ref_idx_l1_default_active_minus1 =
      hevc->num_ref_idx_l1_default_active_minus1;
   pps->init_qp_minus26 = hevc->init_qp_minus26;
   pps->constrained_intra_pred_flag =
      hevc->pic_fields.bits.constrained_intra_pred_flag;
   pps->transform_skip_enabled_flag =
      hevc->pic_fields.bits.transform_skip_enabled_flag;
   pps->cu_qp_delta_enabled_flag =
      hevc->pic_fields.bits.cu_qp_delta_enabled_flag;
   pps->diff_cu_qp_delta_depth = hevc->diff_cu_qp_delta_depth;
   pps->pps_cb_qp_offset = hevc->pps_cb_qp_offset;
   pps->pps_cr_qp_offset = hevc->pps_cr_qp_offset;
   pps->pps_slice_chroma_qp_offsets_present_flag =
      hevc->slice_parsing_fields.bits.pps_slice_chroma_qp_offsets_present_flag;
   pps->weighted_pred_flag = hevc->pic_fields.bits.weighted_pred_flag;
   pps->weighted_bipred_flag = hevc->pic_fields.bits.weighted_bipred_flag;
   pps->transquant_bypass_enabled_flag =
      hevc->pic_fields.bits.transquant_bypass_enabled_flag;
   pps->tiles_enabled_flag = hevc->pic_fields.bits.tiles_enabled_flag;
   pps->entropy_coding_sync_enabled_flag =
      hevc->pic_fields.bits.entropy_coding_sync_enabled_flag;
   if (hevc->pic_fields.bits.tiles_enabled_flag == 1) {
      pps->num_tile_columns_minus1 = hevc->num_tile_columns_minus1;
      pps->num_tile_rows_minus1 = hevc->num_tile_rows_minus1;
      for (i = 0 ; i < 19 ; i++)
         pps->column_width_minus1[i] = hevc->column_width_minus1[i];
      for (i = 0 ; i < 21 ; i++)
         pps->row_height_minus1[i] = hevc->row_height_minus1[i];
      pps->loop_filter_across_tiles_enabled_flag =
         hevc->pic_fields.bits.loop_filter_across_tiles_enabled_flag;
   }
   pps->pps_loop_filter_across_slices_enabled_flag =
      hevc->pic_fields.bits.pps_loop_filter_across_slices_enabled_flag;
   pps->deblocking_filter_override_enabled_flag =
      hevc->slice_parsing_fields.bits.deblocking_filter_override_enabled_flag;
   pps->pps_deblocking_filter_disabled_flag =
      hevc->slice_parsing_fields.bits.pps_disable_deblocking_filter_flag;
   pps->pps_beta_offset_div2 = hevc->pps_beta_offset_div2;
   pps->pps_tc_offset_div2 = hevc->pps_tc_offset_div2;
   pps->lists_modification_present_flag =
      hevc->slice_parsing_fields.bits.lists_modification_present_flag;
   pps->log2_parallel_merge_level_minus2 =
      hevc->log2_parallel_merge_level_minus2;
   pps->slice_segment_header_extension_present_flag =
      hevc->slice_parsing_fields.bits.slice_segment_header_extension_present_flag;

   pic->IDRPicFlag = hevc->slice_parsing_fields.bits.IdrPicFlag;
   pic->RAPPicFlag = hevc->slice_parsing_fields.bits.RapPicFlag;
   pic->IntraPicFlag = hevc->slice_parsing_fields.bits.IntraPicFlag;

   pic->CurrPicOrderCntVal = hevc->CurrPic.pic_order_cnt;

   for (i = 0 ; i < 8 ; i++) {
      pic->RefPicSetStCurrBefore[i] = 0xFF;
      pic->RefPicSetStCurrAfter[i] = 0xFF;
      pic->RefPicSetLtCurr[i] = 0xFF;
   }
   pic->NumPocStCurrBefore = 0;
   pic->NumPocStCurrAfter = 0;
   pic->NumPocLtCurr = 0;
   unsigned int iBefore = 0;
   unsigned int iAfter = 0;
   unsigned int iCurr = 0;
   for (i = 0 ; i < 15 ; i++) {
      pic->PicOrderCntVal[i] = hevc->ReferenceFrames[i].pic_order_cnt;

      pic->ref[i] = dec_target_buffer(a->refs[i]);

      if ((hevc->ReferenceFrames[i].flags & VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE) && (iBefore < 8)) {
         pic->RefPicSetStCurrBefore[iBefore++] = i;
         pic->NumPocStCurrBefore++;
      }
      if ((hevc->ReferenceFrames[i].flags & VA_PICTURE_HEVC_RPS_ST_CURR_AFTER) && (iAfter < 8)) {
         pic->RefPicSetStCurrAfter[iAfter++] = i;
         pic->NumPocStCurrAfter++;
      }
      if ((hevc->ReferenceFrames[i].flags & VA_PICTURE_HEVC_RPS_LT_CURR) && (iCurr < 8)) {
         pic->RefPicSetLtCurr[iCurr++] = i;
         pic->NumPocLtCurr++;
      }
      pic->IsLongTerm[i] = ((hevc->ReferenceFrames[i].flags & VA_PICTURE_HEVC_LONG_TERM_REFERENCE) != 0) ? 1 : 0;
   }
   hevc_sort_refs(pic, pic->RefPicSetStCurrBefore, pic->NumPocStCurrBefore, false);
   hevc_sort_refs(pic, pic->RefPicSetStCurrAfter, pic->NumPocStCurrAfter, true);
   pic->LtCurrDone = pic->NumPocLtCurr < 2;

   pic->NumShortTermPictureSliceHeaderBits = hevc->st_rps_bits;

   pic->slice_parameter.slice_count = 0;
   pic->slice_parameter.slice_info_present = false;
   memset(pic->slice_parameter.slice_data_flag, 0, sizeof(pic->slice_parameter.slice_data_flag));
   memset(pic->slice_parameter.slice_data_offset, 0, sizeof(pic->slice_parameter.slice_data_offset));
   memset(pic->slice_parameter.slice_data_size, 0, sizeof(pic->slice_parameter.slice_data_size));

   return dec->codec || dec_codec_create(dec);
}

static BOOL hevc_iqmatrix(struct amdd_decode *dec, struct dec_session_args *a)
{
   VAIQMatrixBufferHEVC *h265 = a->data;
   struct pipe_h265_sps *sps = &dec->h265_sps;
   int i, j;

   if (a->size < sizeof(VAIQMatrixBufferHEVC) || a->count != 1)
      return FALSE;

   for (i = 0; i < 6; i++) {
      for (j = 0; j < 16; j++)
         sps->ScalingList4x4[i][j] =
                                h265->ScalingList4x4[i][vl_zscan_h265_up_right_diagonal_16[j]];

      for (j = 0; j < 64; j++) {
         sps->ScalingList8x8[i][j] =
                                h265->ScalingList8x8[i][vl_zscan_h265_up_right_diagonal[j]];
         sps->ScalingList16x16[i][j] =
                                h265->ScalingList16x16[i][vl_zscan_h265_up_right_diagonal[j]];

         if (i < 2)
            sps->ScalingList32x32[i][j] =
                                   h265->ScalingList32x32[i][vl_zscan_h265_up_right_diagonal[j]];
      }

      sps->ScalingListDCCoeff16x16[i] =
                             h265->ScalingListDC16x16[i];
      if (i < 2)
         sps->ScalingListDCCoeff32x32[i] =
                                h265->ScalingListDC32x32[i];
   }
   return TRUE;
}

static BOOL hevc_slices(struct amdd_decode *dec, struct dec_session_args *a)
{
   struct pipe_h265_picture_desc *pic = &dec->desc.h265;

   if (a->size < sizeof(VASliceParameterBufferHEVC) || !a->count)
      return FALSE;
   for (uint32_t buffer_idx = 0; buffer_idx < a->count; buffer_idx++) {
      VASliceParameterBufferHEVC *h265 = (void *)((uint8_t *)a->data + (size_t)buffer_idx * a->size);
      uint32_t slice_index = pic->slice_parameter.slice_count + buffer_idx;

      if (slice_index >= ARRAY_SIZE(pic->slice_parameter.slice_data_offset))
         return FALSE;

      switch(h265->LongSliceFlags.fields.slice_type) {
      /* Depending on slice_type, only update relevant reference */
      case 0: /* HEVC_SLICE_B */
         for (int j = 0 ; j < 15 ; j++)
            pic->RefPicList[1][j] = h265->RefPicList[1][j];
         FALLTHROUGH;
      case 1: /* HEVC_SLICE_P */
         for (int j = 0 ; j < 15 ; j++)
            pic->RefPicList[0][j] = h265->RefPicList[0][j];
         FALLTHROUGH;
      default:
         break;
      }

      pic->slice_parameter.slice_info_present = true;
      pic->slice_parameter.slice_data_size[slice_index] = h265->slice_data_size;
      pic->slice_parameter.slice_data_offset[slice_index] = h265->slice_data_offset;

      switch (h265->slice_data_flag) {
      case VA_SLICE_DATA_FLAG_ALL:
         pic->slice_parameter.slice_data_flag[slice_index] = PIPE_SLICE_BUFFER_PLACEMENT_TYPE_WHOLE;
         break;
      case VA_SLICE_DATA_FLAG_BEGIN:
         pic->slice_parameter.slice_data_flag[slice_index] = PIPE_SLICE_BUFFER_PLACEMENT_TYPE_BEGIN;
         break;
      case VA_SLICE_DATA_FLAG_MIDDLE:
         pic->slice_parameter.slice_data_flag[slice_index] = PIPE_SLICE_BUFFER_PLACEMENT_TYPE_MIDDLE;
         break;
      case VA_SLICE_DATA_FLAG_END:
         pic->slice_parameter.slice_data_flag[slice_index] = PIPE_SLICE_BUFFER_PLACEMENT_TYPE_END;
         break;
      default:
         break;
      }
   }
   pic->slice_parameter.slice_count += a->count;
   dec->nslices += a->count;
   return TRUE;
}

/* The slice header is the stream's: a read past its end or of more bits
   than there are fails, and every read after it */
struct hevc_hdr
{
   struct vl_rbsp rbsp;
   bool bad;
};

static unsigned hdr_u(struct hevc_hdr *h, unsigned n)
{
   if (h->bad || n > 32 || vl_vlc_bits_left(&h->rbsp.nal) < n) {
      h->bad = true;
      return 0;
   }
   return vl_rbsp_u(&h->rbsp, n);
}

static unsigned hdr_ue(struct hevc_hdr *h)
{
   unsigned bits = 0;

   while (!hdr_u(h, 1)) {
      if (h->bad || ++bits > 31) {
         h->bad = true;
         return 0;
      }
   }
   return (1u << bits) - 1 + hdr_u(h, bits);
}

/* The order of the long term references is in the slice header only */
void dec_hevc_slice_header(struct amdd_decode *dec, const void *data, unsigned size)
{
   struct pipe_h265_picture_desc *pic = &dec->desc.h265;
   struct pipe_h265_pps *pps = pic->pps;
   struct pipe_h265_sps *sps = pic->pps->sps;

   /* Only need to parse slice header if the LtCurr order is unknown */
   if (pic->LtCurrDone)
      return;

   /* what the reads below shift and index by, within the standard's ranges */
   if (size < 3 || sps->log2_max_pic_order_cnt_lsb_minus4 > 12
       || sps->log2_min_luma_coding_block_size_minus3 + 3 + sps->log2_diff_max_min_luma_coding_block_size > 6
       || pic->NumPocStCurrBefore + pic->NumPocStCurrAfter + pic->NumPocLtCurr > 15)
      return;

   struct vl_vlc vlc;
   vl_vlc_init(&vlc, 1, (const void * const*)&data, &size);
   vl_vlc_eatbits(&vlc, 1);
   unsigned nal_unit_type = vl_vlc_get_uimsbf(&vlc, 6);
   vl_vlc_eatbits(&vlc, 9);

   struct hevc_hdr h = { .bad = false };
   vl_rbsp_init(&h.rbsp, &vlc, ~0, true);

   unsigned first_slice_segment_in_pic_flag = hdr_u(&h, 1);

   if (nal_unit_type >= PIPE_H265_NAL_BLA_W_LP && nal_unit_type <= PIPE_H265_NAL_RSV_IRAP_VCL23)
      hdr_u(&h, 1); /* no_output_of_prior_pics_flag */

   hdr_ue(&h); /* slice_pic_parameter_set_id */

   if (!first_slice_segment_in_pic_flag) {
      if (pps->dependent_slice_segments_enabled_flag &&
          hdr_u(&h, 1)) /* dependent_slice_segment_flag */
         return;
      unsigned ctb_size = 1 <<
         (sps->log2_min_luma_coding_block_size_minus3 + 3 +
          sps->log2_diff_max_min_luma_coding_block_size);
      unsigned size_in_ctbs =
         DIV_ROUND_UP(pps->sps->pic_width_in_luma_samples, ctb_size) *
         DIV_ROUND_UP(pps->sps->pic_height_in_luma_samples, ctb_size);
      hdr_u(&h, util_logbase2(size_in_ctbs - 1) + 1); /* slice_segment_address */
   }

   for (uint8_t i = 0; i < pps->num_extra_slice_header_bits; i++)
      hdr_u(&h, 1);

   unsigned slice_type = hdr_ue(&h);

   if (pps->output_flag_present_flag)
      hdr_u(&h, 1); /* pic_output_flag */

   if (sps->separate_colour_plane_flag)
      hdr_u(&h, 2); /* colour_plane_id */

   struct {
      uint32_t poc;
      bool msb;
   } ltr_tmp[8];
   uint8_t ltr_idx = 0;

   unsigned max_poc = 1 << (sps->log2_max_pic_order_cnt_lsb_minus4 + 4);
   unsigned num_long_term_sps = 0;

   if (nal_unit_type != PIPE_H265_NAL_IDR_W_RADL && nal_unit_type != PIPE_H265_NAL_IDR_N_LP) {
      hdr_u(&h, sps->log2_max_pic_order_cnt_lsb_minus4 + 4); /* slice_pic_order_cnt_lsb */
      if (!hdr_u(&h, 1)) { /* short_term_ref_pic_set_sps_flag */
         for (unsigned i = 0; i < pic->NumShortTermPictureSliceHeaderBits && !h.bad; i++)
            hdr_u(&h, 1);
      } else if (sps->num_short_term_ref_pic_sets > 1) {
          hdr_u(&h, util_logbase2_ceil(sps->num_short_term_ref_pic_sets)); /* short_term_ref_pic_set_idx */
      }
      if (sps->long_term_ref_pics_present_flag) {
         if (sps->num_long_term_ref_pics_sps > 0)
            num_long_term_sps = hdr_ue(&h);
         unsigned num_long_term_pics = hdr_ue(&h);
         unsigned prev_delta = 0;
         if (h.bad || num_long_term_sps > 32 || num_long_term_pics > 32)
            return;
         for (unsigned i = 0; i < (num_long_term_sps + num_long_term_pics); i++) {
            unsigned poc = 0;
            unsigned used_by_curr_pic_lt_flag = 0;
            if (i < num_long_term_sps) {
               if (sps->num_long_term_ref_pics_sps > 1)
                  hdr_u(&h, util_logbase2_ceil(sps->num_long_term_ref_pics_sps)); /* lt_idx_sps[i] */
            } else {
               poc = hdr_u(&h, sps->log2_max_pic_order_cnt_lsb_minus4 + 4);
               used_by_curr_pic_lt_flag = hdr_u(&h, 1);
            }
            unsigned delta_poc_msb_present_flag = hdr_u(&h, 1);
            if (delta_poc_msb_present_flag) {
               unsigned delta = hdr_ue(&h);
               if (i && i != num_long_term_sps)
                  delta += prev_delta;
               poc += pic->CurrPicOrderCntVal - delta * max_poc - (pic->CurrPicOrderCntVal % max_poc);
               prev_delta = delta;
            }
            if (used_by_curr_pic_lt_flag && ltr_idx < 8) {
               ltr_tmp[ltr_idx].poc = poc;
               ltr_tmp[ltr_idx++].msb = delta_poc_msb_present_flag;
            }
         }
      }
      if (sps->sps_temporal_mvp_enabled_flag)
         hdr_u(&h, 1); /* slice_temporal_mvp_enabled_flag */
   }

   if (h.bad)
      return;

   /* We don't know how many SPS LTRs are used, but we do know how many LTRs
    * from slice header are used, so derive the SPS LTRs this way. */
   if (pic->NumPocLtCurr >= ltr_idx)
      num_long_term_sps = pic->NumPocLtCurr - ltr_idx;
   else
      num_long_term_sps = 0;

   /* We know the POCs for all LTRs from slice header, fill the LTR ref pic
    * set with them. */
   for (uint8_t i = 0; i < ltr_idx; i++) {
      for (uint8_t j = 0; j < 15; ++j) {
         if (!pic->ref[j])
            continue;
         uint32_t refpoc = pic->PicOrderCntVal[j];
         if ((ltr_tmp[i].msb && ltr_tmp[i].poc == refpoc) ||
             (!ltr_tmp[i].msb && ltr_tmp[i].poc == refpoc % max_poc)) {
            pic->RefPicSetLtCurr[i + num_long_term_sps] = j;
            break;
         }
      }
   }

   /* If there are no SPS LTRs, the complete LtCurr set was built above. */
   if (!num_long_term_sps) {
      pic->LtCurrDone = true;
      return;
   }

   if (sps->sample_adaptive_offset_enabled_flag) {
       hdr_u(&h, 1); /* slice_sao_luma_flag */
       if (sps->chroma_format_idc)
          hdr_u(&h, 1); /* slice_sao_chroma_flag */
   }

   unsigned ltr_start = pic->NumPocStCurrBefore + pic->NumPocStCurrAfter;
   unsigned ref_pic_list_modification_flag_l0 = 0, ref_pic_list_modification_flag_l1 = 0;

   if (slice_type == PIPE_H265_SLICE_TYPE_P || slice_type == PIPE_H265_SLICE_TYPE_B) {
      unsigned num_ref_idx_active_override_flag = hdr_u(&h, 1);
      unsigned num_ref_idx_l0_active_minus1 = 0, num_ref_idx_l1_active_minus1 = 0;
      if (num_ref_idx_active_override_flag) {
         num_ref_idx_l0_active_minus1 = hdr_ue(&h);
         if (slice_type == PIPE_H265_SLICE_TYPE_B)
            num_ref_idx_l1_active_minus1 = hdr_ue(&h);
      }
      if (pps->lists_modification_present_flag) {
         unsigned num_bits = util_logbase2_ceil(ltr_start + pic->NumPocLtCurr);
         unsigned num_ref_l0_minus1 = num_ref_idx_active_override_flag ?
            num_ref_idx_l0_active_minus1 : pps->num_ref_idx_l0_default_active_minus1;
         if (h.bad || num_ref_l0_minus1 > 14)
            return;
         ref_pic_list_modification_flag_l0 = hdr_u(&h, 1);
         if (ref_pic_list_modification_flag_l0) {
            for (unsigned i = 0; i <= num_ref_l0_minus1; i++) {
               unsigned idx = hdr_u(&h, num_bits);
               if (h.bad)
                  return;
               if (idx >= ltr_start && idx < ltr_start + num_long_term_sps)
                  pic->RefPicSetLtCurr[idx - ltr_start] = pic->RefPicList[0][i];
            }
         }
         if (slice_type == PIPE_H265_SLICE_TYPE_B) {
            unsigned num_ref_l1_minus1 = num_ref_idx_active_override_flag ?
               num_ref_idx_l1_active_minus1 : pps->num_ref_idx_l1_default_active_minus1;
            if (h.bad || num_ref_l1_minus1 > 14)
               return;
            ref_pic_list_modification_flag_l1 = hdr_u(&h, 1);
            if (ref_pic_list_modification_flag_l1) {
               for (unsigned i = 0; i <= num_ref_l1_minus1; i++) {
                  unsigned idx = hdr_u(&h, num_bits);
                  if (h.bad)
                     return;
                  if (idx >= ltr_start && idx < ltr_start + num_long_term_sps)
                     pic->RefPicSetLtCurr[idx - ltr_start] = pic->RefPicList[1][i];
               }
            }
         }
      }
      if (h.bad)
         return;
      /* If no modification is used, we can use the RefPicList directly. */
      if (!ref_pic_list_modification_flag_l0) {
         for (unsigned i = 0; i < pic->NumPocLtCurr; i++) {
            uint8_t idx = pic->RefPicList[0][i + ltr_start];
            if (i < num_long_term_sps && idx < 15)
               pic->RefPicSetLtCurr[i] = idx;
         }
         pic->LtCurrDone = true;
      } else if (slice_type == PIPE_H265_SLICE_TYPE_B && !ref_pic_list_modification_flag_l1) {
         for (unsigned i = 0; i < pic->NumPocLtCurr; i++) {
            uint8_t idx = pic->RefPicList[1][i + ltr_start];
            if (i < num_long_term_sps && idx < 15)
               pic->RefPicSetLtCurr[i] = idx;
         }
         pic->LtCurrDone = true;
      }
   }
}

BOOL dec_hevc_params(struct amdd_decode *dec, struct dec_session_args *a)
{
   switch (a->type) {
   case VAPictureParameterBufferType:  return hevc_picture(dec, a);
   case VAIQMatrixBufferType:          return hevc_iqmatrix(dec, a);
   case VASliceParameterBufferType:    return hevc_slices(dec, a);
   }
   return FALSE;
}

void dec_hevc_surfaces(APTR data, ULONG size, ULONG *ids)
{
   VAPictureParameterBufferHEVC *hevc = data;

   if (size < sizeof(*hevc))
      return;
   for (unsigned i = 0; i < 15; i++) {
      if (!(hevc->ReferenceFrames[i].flags & VA_PICTURE_HEVC_INVALID))
         ids[i] = hevc->ReferenceFrames[i].picture_id;
   }
}
