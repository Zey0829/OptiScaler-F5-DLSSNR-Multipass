// Launch block size (threads) per kernel name, from real launches of the network. Names and numbers only.
// A kernel not listed here has no recorded launch (0 in report.txt).
#pragma once

namespace nrkit
{

struct LaunchSize
{
    const char* name;
    int threads;
};

inline constexpr LaunchSize kLaunchSizes[] = {
    { "cc_cb_clear", 256 },
    { "cc_dec_input_upsample_1024_512_tilesync_fp8", 64 },
    { "cc_split_swin_16h_ffwd_512_chained_fp8", 256 },
    { "cc_split_swin_16h_ffwd_inpview_512_tilesync_fp8", 128 },
    { "cc_split_swin_16h_ffwd_proj_512_chained_fp8", 128 },
    { "cc_split_swin_16h_ffwd_proj_inpview_512_chained_fp8", 128 },
    { "cc_split_swin_16h_final_head_512_wait_fp8", 256 },
    { "cc_split_swin_16h_proj_512_chained_fp8", 256 },
    { "cc_split_swin_16h_proj_512_outview_wait_fp8", 128 },
    { "cc_split_swin_16h_proj_pool_512_chained_fp8", 128 },
    { "cc_split_swin_16h_qkv_512_chained_fp8", 128 },
    { "cc_tinlayout_fused_post_block_swin_1h_32_fp8", 32 },
    { "cc_tinlayout_fused_pre_block_swin_1h_32_1_ds_fp8", 32 },
    { "cc_tinlayout_fused_swin_1h_32_1_chained_fp8", 32 },
    { "cc_tinlayout_fused_swin_1h_32_1_ds_wait_fp8", 32 },
    { "cc_tinlayout_fused_swin_1h_32_1_inpview_tilesync_fp8", 32 },
    { "cc_tinlayout_fused_swin_1h_32_1_outview_wait_fp8", 32 },
    { "cc_tinlayout_fused_swin_1h_32_1_upsample_tilesync_fp8", 32 },
    { "cc_tinlayout_fused_swin_2h_64_2_chained_fp8", 64 },
    { "cc_tinlayout_fused_swin_2h_64_2_ds_wait_fp8", 64 },
    { "cc_tinlayout_fused_swin_2h_64_2_inpview_tilesync_fp8", 64 },
    { "cc_tinlayout_fused_swin_2h_64_2_outview_wait_fp8", 64 },
    { "cc_tinlayout_fused_swin_2h_64_2_upsample_tilesync_fp8", 64 },
    { "cc_tinlayout_fused_swin_4h_128_4_chained_fp8", 128 },
    { "cc_tinlayout_fused_swin_4h_128_4_ds_wait_fp8", 128 },
    { "cc_tinlayout_fused_swin_4h_128_4_inpview_tilesync_fp8", 128 },
    { "cc_tinlayout_fused_swin_4h_128_4_outview_wait_fp8", 128 },
    { "cc_tinlayout_fused_swin_4h_128_4_upsample_tilesync_fp8", 128 },
    { "cc_tinlayout_fused_swin_8h_256_8_chained_fp8", 256 },
    { "cc_tinlayout_fused_swin_8h_256_8_ds_wait_fp8", 256 },
    { "cc_tinlayout_fused_swin_8h_256_8_inpview_tilesync_fp8", 256 },
    { "cc_tinlayout_fused_swin_8h_256_8_outview_wait_fp8", 256 },
    { "cc_tinlayout_fused_swin_8h_256_8_upsample_tilesync_fp8", 256 },
    { "cc_vit_1d_attention_chained_fp8", 128 },
    { "cc_vit_1d_ffn_contract_chained_fp8", 128 },
    { "cc_vit_1d_ffn_expand_chained_fp8", 128 },
    { "cc_vit_1d_ffn_expand_publish_fp8", 128 },
    { "cc_vit_1d_projection_chained_fp8", 128 },
    { "cc_vit_1d_projection_wait_fp8", 128 },
    { "cc_vit_1d_qkv_chained_fp8", 128 },
    { "cc_vit_1d_repack_1d_to_2d_fp8", 256 },
    { "cc_vit_1d_repack_2d_to_1d_fp8", 256 },
};

} // namespace nrkit
