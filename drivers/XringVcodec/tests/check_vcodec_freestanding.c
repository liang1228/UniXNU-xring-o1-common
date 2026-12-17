/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * check_vcodec_freestanding.c — Strict bare-metal freestanding compile check
 * for XringMediaSmmuCore.h and XringVcodecCore.h (must compile with
 * -ffreestanding -nostdlib -Wall -Wextra -Werror and produce EMPTY nm -u).
 */
#include "XringMediaSmmuCore.h"
#include "XringVcodecCore.h"
#include "XringVdecH264IdrCore.h"
#include "XringD5500AbiCore.h"
#include "XringVdecH264Core.h"
#include "XringVdecHevcCore.h"
#include "XringHevcTestVectors.h"

static void fs_vcmd_reset(void *ctx) { (void)ctx; }
static uint32_t fs_vcd_rd32(void *ctx, uint32_t off) { (void)ctx; (void)off; return 0u; }
static void fs_vcd_wr32(void *ctx, uint32_t off, uint32_t val) { (void)ctx; (void)off; (void)val; }
static int fs_smmu_bypass(void *ctx) { (void)ctx; return XRING_MSMMU_OK; }

int xring_vcodec_freestanding_anchor(uint32_t idr0, uint32_t idr1, uint32_t idr3, uint32_t idr5)
{
    struct XringMsmmuCaps caps;
    struct XringVcodecPolicy pol;
    struct XringVcodecDiagSnap snap;
    char line[256];
    size_t n;

    if (xring_msmmu_decode_caps(idr0, idr1, idr3, idr5, &caps) != XRING_MSMMU_OK) {
        return -1;
    }
    if (xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA2_VENC) != XRING_MSMMU_OK) {
        return -2;
    }
    if (xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA1_VDEC) != XRING_MSMMU_OK) {
        return -3;
    }
    if (!xring_vcodec_smc_is_forbidden(XRING_VCODEC_SMC_FORBIDDEN_FLOWCTRL)) {
        return -4;
    }

    xring_vcodec_policy_init(&pol);
    xring_vcodec_policy_apply(&pol, 0u, 0u, 0u);
    if (xring_vcodec_policy_allows_live_hw(&pol)) {
        return -5;
    }

    xring_msmmu_memzero(&snap, sizeof(snap));
    snap.hw_mode = pol.hw_mode;
    snap.last_fail_stage = 22u;
    snap.last_fail_rc = -13;
    snap.last_smmu_cr0 = 0x0Du;
    snap.last_smmu_cons = 0x01000001u;
    snap.last_smmu_gerr = 0x0001u;
    snap.last_vote_ack = 0x01u;
    snap.last_vote_msg2 = 0x00u;
    n = xring_vcodec_format_diag_line(&snap, line, sizeof(line));
    if (n == 0u) {
        return -6;
    }

    {
        uint32_t words[16];
        uint32_t out_bytes = 0u;
        uint32_t cerror = xring_msmmu_cmdq_cerror(0x01000001u);
        if (cerror != 1u) {
            return -7;
        }
        if (xring_vcodec_build_venc_id_rreg_cmdbuf(
                words, 0x100040000ULL, (uint32_t)sizeof(words), 0x100042000ULL, &out_bytes) != 0 ||
            out_bytes == 0u) {
            return -8;
        }
        if (!xring_vcodec_vtpv_client_is_decode_only("mediaplaybackd") ||
            !xring_vcodec_vtpv_client_is_decode_only("VTDecoderXPCSer") ||
            !xring_vcodec_vtpv_client_is_decode_only("com.apple.WebKi") ||
            xring_vcodec_vtpv_client_is_decode_only("VTEncoderXPCSer") ||
            xring_vcodec_vtpv_client_is_decode_only("vt_enc_probe")) {
            return -9;
        }
        if (xring_vcodec_build_vdec_rreg_probe_cmdbuf(
                words, (uint32_t)sizeof(words), 0x100042000ULL, &out_bytes) != 0 ||
            out_bytes != 56u) {
            return -10;
        }
        {
            static uint32_t s2a1_regs[XRING_VC9000D_SWREG_COUNT];
            static uint32_t s2a1_cmd[1024];
            struct XringVdecH264IdrParams p = xring_vdec_s2a1_default_params();
            struct XringVdecH264IdrBuffers b = {
                0x100002000ULL, 0x100003000ULL, 0x100004000ULL, 0x100005000ULL,
                0x100006000ULL, 0x100008000ULL, 0x100009000ULL, 0x100001000ULL
            };
            const uint8_t chk[9] = { '1','2','3','4','5','6','7','8','9' };
            if (xring_vdec_crc32(chk, sizeof(chk)) != 0xCBF43926u) {
                return -11;
            }
            if (xring_vdec_h264_idr_build_regs(&p, &b, s2a1_regs) != 0) {
                return -12;
            }
            if (xring_vdec_h264_idr_build_vcmd(s2a1_regs, b.status_pa, s2a1_cmd,
                                               (uint32_t)sizeof(s2a1_cmd), &out_bytes) != 0 ||
                out_bytes != XRING_VDEC_S2A1_VCMD_BYTES) {
                return -13;
            }
            /* Slice 2A-2 freestanding anchor (XringD5500AbiCore + XringVdecH264Core) */
            {
                static struct XringH264Sps fs_sps[XRING_H264_MAX_SPS];
                static struct XringH264Pps fs_pps[XRING_H264_MAX_PPS];
                static struct XringH264Dpb fs_dpb;
                static uint8_t fs_rbsp[XRING_H264_RBSP_SCRATCH_BYTES];
                static uint8_t fs_qtable[4096];
                static uint8_t fs_au[512];
                static uint8_t fs_clash_in[512];
                static struct XringD5500CreateOut fs_cout;
                static struct XringD5500ResultRec fs_rec;
                static struct XringVdecH264FrameBuffers fs_fb;
                struct XringH264AuScanResult scan;
                struct XringH264SliceHeader sh;
                size_t norm_len = 0u;
                const uint8_t avcc_one[7] = { 0u, 0u, 0u, 3u, 0x65u, 0x88u, 0x84u };
                if (xring_d5500_normalize_au_to_annexb(avcc_one, sizeof(avcc_one), NULL, NULL, 0u, 4u,
                                                       fs_au, sizeof(fs_au), &norm_len) != 0 ||
                    norm_len != 7u) {
                    return -14;
                }
                /* v2.5: 349 B (00 00 01 5D) AVCC length clash check */
                fs_clash_in[0] = 0u; fs_clash_in[1] = 0u; fs_clash_in[2] = 1u; fs_clash_in[3] = 0x5Du;
                fs_clash_in[4] = 0x41u; fs_clash_in[5] = 0x9Au;
                if (xring_d5500_normalize_au_to_annexb(fs_clash_in, 353u, NULL, NULL, 0u, 4u,
                                                       fs_au, sizeof(fs_au), &norm_len) != 0 ||
                    norm_len != 353u || fs_au[3] != 1u || fs_au[4] != 0x41u) {
                    return -14;
                }
                xring_d5500_fill_create_out_info(&fs_cout, 16u, 4u, 192u, 112u, 192u, 108u, 1u, 0u, 0u, 0u);
                if (fs_cout.info_words[XRING_D5500_INFO_CODED_W_MBS] != 12u ||
                    fs_cout.info_words[XRING_D5500_INFO_CODED_H_MBS] != 7u ||
                    fs_cout.info_words[XRING_D5500_INFO_CHROMA_FORMAT_IDC] != 1u ||
                    fs_cout.info_words[XRING_D5500_INFO_DISPLAY_WIDTH] != 192u ||
                    fs_cout.info_words[XRING_D5500_INFO_DISPLAY_HEIGHT] != 108u) {
                    return -15;
                }
                xring_d5500_build_async_result_rec(&fs_rec, 1u, 2u, 0x100u, 0x200u, 0u, 0u);
                if (fs_rec.display_buf_index != 2u || fs_rec.ring_release_offset != 0x100u ||
                    fs_rec.ring_release_size != 0x200u || fs_rec.released_count != 1u ||
                    fs_rec.released_buf_indices[0] != 2u) {
                    return -15;
                }
                xring_d5500_build_async_result_rec(&fs_rec, 2u, 2u, 0x300u, 0x200u, 11u, 0u);
                if (fs_rec.decode_err != 11u || fs_rec.released_count != 0u ||
                    !xring_d5500_fourcc_is_10bit_p010(XRING_D5500_FOURCC_X420) ||
                    xring_d5500_fourcc_is_10bit_p010(XRING_D5500_FOURCC_P420) ||
                    !xring_d5500_fourcc_is_10bit_packed(XRING_D5500_FOURCC_P420)) {
                    return -15;
                }
                if (xring_h264_scan_annexb_au(kXringVdecS2a1IdrSliceAnnexB, XRING_VDEC_S2A1_IDR_SLICE_LEN,
                                              fs_sps, fs_pps, fs_rbsp, &scan) != 0) {
                    return -16;
                }
                fs_sps[0].valid = true; fs_sps[0].coded_width = 64u; fs_sps[0].coded_height = 64u;
                fs_sps[0].pic_width_in_mbs = 4u; fs_sps[0].pic_height_in_mbs = 4u;
                fs_sps[0].pic_order_cnt_type = 2u; fs_sps[0].max_num_ref_frames = 2u;
                fs_sps[0].frame_mbs_only_flag = 1u; fs_sps[0].display_width = 64u; fs_sps[0].display_height = 64u;
                xring_h264_fill_flat_scaling(&fs_sps[0].scaling);
                fs_pps[0].valid = true; fs_pps[0].sps_id = 0u; fs_pps[0].deblocking_filter_control_present_flag = 1u;
                xring_h264_fill_flat_scaling(&fs_pps[0].scaling);
                if (xring_h264_parse_slice_header(scan.slice_nal_hdr,
                                                  kXringVdecS2a1IdrSliceAnnexB + scan.slice_payload_offset,
                                                  scan.slice_payload_len, fs_sps, fs_pps,
                                                  fs_rbsp, sizeof(fs_rbsp), &sh) != 0) {
                    return -17;
                }
                xring_h264_dpb_reset(&fs_dpb, 2u, 3u);
                if (xring_vdec_h264_build_qtable(&fs_dpb, &fs_sps[0], &fs_pps[0], 0,
                                                 fs_qtable, sizeof(fs_qtable)) != 0) {
                    return -18;
                }
                fs_fb.stream_pa = 0x100002000ULL; fs_fb.stream_len = (uint32_t)scan.vcl_stream_len; fs_fb.stream_buf_len = 4096u;
                fs_fb.qtable_pa = 0x100003000ULL; fs_fb.vert_mv_pa = 0x100004000ULL; fs_fb.aux_edge_pa = 0x100005000ULL; fs_fb.vert_filt_pa = 0x100006000ULL;
                fs_fb.cur_dpb_y_pa = 0x100010000ULL; fs_fb.cur_dpb_uv_pa = 0x100014000ULL; fs_fb.cur_dpb_dmv_pa = 0x100018000ULL;
                fs_fb.ppu_y_pa = 0x100020000ULL; fs_fb.ppu_uv_pa = 0x100024000ULL; fs_fb.ppu_y_stride = 64u; fs_fb.ppu_uv_stride = 64u;
                fs_fb.status_pa = 0x100001000ULL;
                if (xring_vdec_h264_build_regs(&fs_sps[0], &fs_pps[0], &sh, &fs_dpb, &fs_fb, 1u, s2a1_regs) != 0) {
                    return -19;
                }
                if (s2a1_regs[174] != (uint32_t)(fs_fb.qtable_pa >> 32) ||
                    s2a1_regs[175] != (uint32_t)(fs_fb.qtable_pa & 0xFFFFFFFFULL) ||
                    s2a1_regs[170] != 0u || s2a1_regs[171] != 0u ||
                    s2a1_regs[172] != 0u || s2a1_regs[173] != 0u ||
                    s2a1_regs[176] != 0u || s2a1_regs[177] != 0u ||
                    (s2a1_regs[3] & 0xE0u) != 0u || (s2a1_regs[3] & 0x10Cu) != 0x10Cu ||
                    (s2a1_regs[8] & 0xFFFFu) != 0u ||
                    s2a1_regs[297] != 0x00406000u ||
                    XRING_H264_QTABLE_SCALE_OFFSET != 0xEF0u) {
                    return -19;
                }
                if (xring_vcodec_vdec_classify_fault(
                        XRING_VCODEC_VCMD_IRQ_END,
                        XRING_VCODEC_VCD_SW1_DEC_ERROR_INT | XRING_VCODEC_VCD_SW1_DEC_IRQ,
                        0u) != XRING_VCODEC_FAULT_SOFT_VCMD_RESET ||
                    xring_vcodec_vdec_classify_fault(0u, 0u, 0u) != XRING_VCODEC_FAULT_HARD_POWER_CYCLE) {
                    return -20;
                }
                {
                    static struct XringVcodecVdecPmFsm fs_pm;
                    struct XringVcodecVdecRecoverOps fs_rops;
                    struct XringVcodecVdecRecoverResult fs_rres;
                    xring_msmmu_memzero(&fs_pm, sizeof(fs_pm));
                    xring_msmmu_memzero(&fs_rops, sizeof(fs_rops));
                    fs_rops.vcmd_reset = fs_vcmd_reset;
                    fs_rops.vcd_rd32 = fs_vcd_rd32;
                    fs_rops.vcd_wr32 = fs_vcd_wr32;
                    fs_rops.smmu_enable_bypass = fs_smmu_bypass;
                    if (xring_vcodec_vdec_recover_fault(
                            &fs_pm, &fs_rops, NULL, XRING_VCODEC_VCMD_IRQ_END,
                            XRING_VCODEC_VCD_SW1_DEC_ERROR_INT | XRING_VCODEC_VCD_SW1_DEC_IRQ,
                            0u, &fs_rres) != 0 ||
                        fs_rres.action != XRING_VCODEC_FAULT_SOFT_VCMD_RESET) {
                        return -20;
                    }
                }
                if (xring_vcodec_safe_dt_us(500ULL, 100ULL, 24000000ULL, 777u) != 777u) {
                    return -20;
                }
                /* Slice 2B freestanding anchor (XringVdecHevcCore + XringHevcTestVectors) */
                {
                    static struct XringHevcVps fs_hvps[XRING_HEVC_MAX_VPS];
                    static struct XringHevcSps fs_hsps[XRING_HEVC_MAX_SPS];
                    static struct XringHevcPps fs_hpps[XRING_HEVC_MAX_PPS];
                    static struct XringHevcDpb fs_hdpb;
                    static struct XringHevcScanScratch fs_hscratch;
                    static uint16_t fs_htile[64];
                    static uint8_t fs_hscale[XRING_HEVC_SCALING_LIST_DMA_BYTES];
                    static struct XringVdecHevcFrameBuffers fs_hfb;
                    static uint8_t fs_hvcc_out[256];
                    struct XringHevcAuScanResult hscan;
                    struct XringHevcSliceHeader hsh;
                    struct XringD5500HvccInfo hinfo;
                    if (xring_d5500_parse_hvcc(kXringHevc10IdrHvcc, XRING_HEVC10_IDR_HVCC_LEN,
                                               fs_hvcc_out, sizeof(fs_hvcc_out), &hinfo) != 0) {
                        return -21;
                    }
                    if (xring_hevc_scan_annexb_au(kXringHevc10IdrAnnexB, XRING_HEVC10_IDR_ANNEXB_LEN,
                                                  fs_hvps, fs_hsps, fs_hpps, &fs_hscratch, &hscan) != 0) {
                        return -22;
                    }
                    if (xring_hevc_parse_slice_header(hscan.slice_nal_hdr0, hscan.slice_nal_hdr1,
                                                      kXringHevc10IdrAnnexB + hscan.slice_payload_offset,
                                                      hscan.slice_payload_len, fs_hsps, fs_hpps,
                                                      fs_hscratch.rbsp, sizeof(fs_hscratch.rbsp), &hsh) != 0) {
                        return -23;
                    }
                    xring_hevc_dpb_reset(&fs_hdpb, 4u);
                    xring_hevc_dpb_prepare_refs(&fs_hdpb, &fs_hsps[0], &hsh, 0);
                    if (xring_vdec_hevc_build_tile_info(&fs_hsps[0], &fs_hpps[0], fs_htile, sizeof(fs_htile)) != 0) {
                        return -24;
                    }
                    xring_hevc_pack_scaling_list_dma(&fs_hsps[0].scaling, fs_hscale, sizeof(fs_hscale));
                    fs_hfb.stream_pa = 0x100002000ULL; fs_hfb.stream_len = (uint32_t)hscan.vcl_stream_len; fs_hfb.stream_buf_len = 4096u;
                    fs_hfb.tile_info_pa = 0x100003000ULL; fs_hfb.scale_list_pa = 0x100004000ULL;
                    fs_hfb.vert_filt_pa = 0x100005000ULL; fs_hfb.sao_filt_pa = 0x100006000ULL;
                    fs_hfb.bsd_ctrl_pa = 0x100007000ULL; fs_hfb.vert_mv_pa = 0x100008000ULL;
                    fs_hfb.aux_edge_pa = 0x100009000ULL;
                    fs_hfb.cur_dpb_y_pa = 0x100010000ULL; fs_hfb.cur_dpb_uv_pa = 0x100014000ULL; fs_hfb.cur_dpb_dmv_pa = 0x100018000ULL;
                    fs_hfb.ppu_y_pa = 0x100020000ULL; fs_hfb.ppu_uv_pa = 0x100024000ULL;
                    fs_hfb.ppu_out_mode = XRING_HEVC_PPU0_OUT_P010_10BIT;
                    fs_hfb.status_pa = 0x100001000ULL;
                    if (xring_vdec_hevc_build_regs(&fs_hsps[0], &fs_hpps[0], &hsh, &fs_hdpb, &fs_hfb, 1u, s2a1_regs) != 0) {
                        return -25;
                    }
                    if (xring_vdec_hevc_build_vcmd(s2a1_regs, fs_hfb.status_pa, s2a1_cmd,
                                                   (uint32_t)sizeof(s2a1_cmd), &out_bytes) != 0 ||
                        out_bytes != XRING_HEVC_VCMD_EXPECTED_BYTES) {
                        return -26;
                    }
                    /* v2.6 freestanding anchor: H.264 B-slice L0/L1 reflists + L1 swap +
                     * HEVC NumPocTotalCurr (swreg[4][4:0]) + boot-default policy truth table */
                    {
                        uint8_t bl0[XRING_H264_MAX_DPB_REFS];
                        uint8_t bl1[XRING_H264_MAX_DPB_REFS];
                        xring_h264_dpb_reset(&fs_dpb, 4u, 6u);
                        fs_dpb.refs[0].in_use = true; fs_dpb.refs[0].poc = 0; fs_dpb.refs[0].pool_idx = 0u;
                        fs_dpb.refs[1].in_use = true; fs_dpb.refs[1].poc = 8; fs_dpb.refs[1].pool_idx = 1u;
                        xring_h264_build_b_init_reflists(&fs_dpb, 4, bl0, bl1);
                        if (bl0[0] != 0u || bl1[0] != 1u) {
                            return -27;
                        }
                        xring_h264_set_binit_rlist(s2a1_regs, bl0, bl1);
                        if ((s2a1_regs[14] & 0x3FFu) != (0u | (1u << 5)) ||
                            s2a1_regs[14] != s2a1_regs[42]) {
                            return -27;
                        }
                        if (xring_d5500_boot_default_enable(false, 0u, 0u) != 1u ||
                            xring_d5500_boot_default_enable(true, 0u, 0u) != 0u ||
                            xring_d5500_boot_default_enable(false, 0u, 1u) != 0u ||
                            xring_d5500_boot_default_enable(true, 1u, 1u) != 0u) {
                            return -28;
                        }
                    }
                }
            }
        }
    }
    return 0;
}
