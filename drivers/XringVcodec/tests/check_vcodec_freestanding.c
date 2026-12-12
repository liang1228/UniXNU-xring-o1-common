/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * check_vcodec_freestanding.c — Strict bare-metal freestanding compile check
 * for XringMediaSmmuCore.h and XringVcodecCore.h (must compile with
 * -ffreestanding -nostdlib -Wall -Wextra -Werror and produce EMPTY nm -u).
 */
#include "XringMediaSmmuCore.h"
#include "XringVcodecCore.h"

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
    }
    return 0;
}
