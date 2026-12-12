/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host GCC ASan/UBSan + Clang UBSan-trap + G++ C++17 TDD suite for FastCharge v2.2
 * (PC USB-C passive Rp=3A/1.5A VBAT-adaptive VINDPM + IINDPM/ICHG optimization,
 *  preserving 100% of FastCharge v1 + Plan C FastCharge v2 invariants).
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "XringFastChargeCore.h"
#include "XringBuckCtrlCore.h"
#include "XringPdSinkCore.h"
#include "XringChargePumpCore.h"
#include "XringMiPpsAuthCore.h"

/* Real Xiaomi 120W post-auth Source_Capabilities fixture */
static const uint32_t kXmCaps[5] = {
    (100u << 10) | 300u,                                 /* PDO1: Fixed 5V / 3A */
    (180u << 10) | 300u,                                 /* PDO2: Fixed 9V / 3A */
    (300u << 10) | 300u,                                 /* PDO3: Fixed 15V / 3A */
    (400u << 10) | 325u,                                 /* PDO4: Fixed 20V / 3.25A */
    (3u << 30) | (200u << 17) | (36u << 8) | 120u,       /* PDO5: PPS 3.6..20V / 6A */
};

static uint16_t make_src_hdr(uint8_t type, uint8_t msg_id, uint8_t nobj)
{
    return (uint16_t)(((uint16_t)nobj << 12) | ((uint16_t)msg_id << 9) |
                      (1u << 8) | ((uint16_t)XRING_PD_REV_30 << 6) | type);
}

/* Regression: Plan C v2 FC-1..FC-4 remain 100% green */
static void test_fc_v2_regressions(void)
{
    xring_pd_sink_ctx_t ctx;
    xring_pd_tx_frame_t tx;
    xring_pd_sink_init(&ctx, XRING_PD_PPS_MAX_VBUS_MV);
    xring_pd_sink_on_attach(&ctx, 1000u, true);

    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, make_src_hdr(XRING_PD_DATA_SOURCE_CAP, 0u, 5u),
                        kXmCaps, 5u, 1020u, &tx);
    assert(tx.has_tx && ctx.state == XRING_PD_ST_SENT_REQUEST && ctx.req_mv == 9000u);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, make_src_hdr(XRING_PD_CTRL_ACCEPT, 1u, 0u), NULL, 0u, 1040u, &tx);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, make_src_hdr(XRING_PD_CTRL_PS_RDY, 2u, 0u), NULL, 0u, 1080u, &tx);
    assert(ctx.contract_active && !ctx.contract_is_pps && ctx.contract_mv == 9000u);

    assert(xring_pd_sink_build_pps_request(&ctx, 5u, 18480u, 6000u, true, 2000u, &tx));
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, make_src_hdr(XRING_PD_CTRL_ACCEPT, 3u, 0u), NULL, 0u, 2020u, &tx);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, make_src_hdr(XRING_PD_CTRL_PS_RDY, 4u, 0u), NULL, 0u, 2060u, &tx);
    assert(ctx.contract_active && ctx.contract_is_pps && ctx.contract_mv == 18480u);

    assert(xring_pd_sink_build_safe_5v_request_at(&ctx, 3000u, &tx));
    assert(ctx.state == XRING_PD_ST_SENT_REQUEST);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, make_src_hdr(XRING_PD_CTRL_ACCEPT, 5u, 0u), NULL, 0u, 3020u, &tx);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, make_src_hdr(XRING_PD_CTRL_PS_RDY, 6u, 0u), NULL, 0u, 3060u, &tx);
    assert(ctx.contract_active && !ctx.contract_is_pps && ctx.contract_mv == 5000u);

    assert(xring_pd_sink_build_fixed_buck_request(&ctx, 4000u, &tx));
    assert(ctx.req_mv == 9000u && ctx.req_ma == 3000u);

    /* FC-2 thermal stepdown */
    xring_cp_target_t tgt;
    xring_cp_compute_atl_1s2p_target(350, 389, 4000u, 50u, 4u, true, &tgt);
    assert(tgt.cp_allowed && tgt.max_ibat_ma == 21600u);
    xring_cp_compute_atl_1s2p_target(450, 472, 4000u, 50u, 4u, true, &tgt);
    assert(tgt.cp_allowed && tgt.max_ibat_ma == 4000u);
    xring_cp_compute_atl_1s2p_target(460, 480, 4000u, 50u, 4u, true, &tgt);
    assert(!tgt.cp_allowed);

    /* FC-4 Buck JEITA */
    xring_buck_target_t t;
    xring_buck_compute_policy(true, 4100u, 4700, true, 9000u, 3000u, 3000u, 0u, false, &t);
    assert(t.chg_enable && t.ichg_ma == 3000u && t.vbat_reg_mv == 4350u && t.vindpm_mv == 8200u);
    xring_buck_compute_policy(true, 4100u, 4980, true, 9000u, 3000u, 3000u, 0u, false, &t);
    assert(t.chg_enable && t.ichg_ma == 2250u && t.vbat_reg_mv == 4200u && t.vindpm_mv == 8200u);
}

/* FC-6A: Passive PC USB-C Rp=3.0A (non-PD) raises IINDPM=2500mA, ICHG=3000mA, VBAT-adaptive VINDPM */
static void test_fc22_passive_rp3a_policy(void)
{
    xring_buck_target_t t;

    /* Live Wave 2.2 operating point: vbat=4073mV, temp=30.2C, non-PD, Rp=3000mA */
    xring_buck_compute_policy(true, 4073u, 3020, false, 0u, 0u, 3000u, 0u, false, &t);
    assert(t.chg_enable && !t.hiz_enable && t.reason == XRING_BUCK_REASON_OK);
    assert(t.iindpm_ma == 2500u);
    assert(t.ichg_ma == 3000u);
    assert(t.vindpm_mv == 4300u);
    assert(t.vbat_reg_mv == 4480u);
    assert(t.vac_ovp_mv == 14000u && t.vbus_ovp_mv == 14000u);

    /* Boundary vbat=4150mV stays at 4300mV; vbat=4151mV steps up to 4400mV */
    xring_buck_compute_policy(true, 4150u, 3000, false, 0u, 0u, 3000u, 0u, false, &t);
    assert(t.vindpm_mv == 4300u);
    xring_buck_compute_policy(true, 4151u, 3000, false, 0u, 0u, 3000u, 0u, false, &t);
    assert(t.vindpm_mv == 4400u);

    /* Boundary vbat=4300mV stays at 4400mV; vbat=4301mV steps up to 4500mV (Android DTS default) */
    xring_buck_compute_policy(true, 4300u, 3000, false, 0u, 0u, 3000u, 0u, false, &t);
    assert(t.vindpm_mv == 4400u);
    xring_buck_compute_policy(true, 4301u, 3000, false, 0u, 0u, 3000u, 0u, false, &t);
    assert(t.vindpm_mv == 4500u);

    /* JEITA still caps ICHG under Rp=3.0A (e.g. cold 5C -> 1000mA, warm 50C -> 2250mA) */
    xring_buck_compute_policy(true, 3900u, 500, false, 0u, 0u, 3000u, 0u, false, &t);
    assert(t.chg_enable && t.iindpm_ma == 2500u && t.ichg_ma == 1000u && t.vbat_reg_mv == 4450u);
    xring_buck_compute_policy(true, 3900u, 5050, false, 0u, 0u, 3000u, 0u, false, &t);
    assert(t.chg_enable && t.iindpm_ma == 2500u && t.ichg_ma == 2250u && t.vbat_reg_mv == 4200u);
}

/* FC-6B: Passive Rp=1.5A and legacy USB 2.0 SDP safety */
static void test_fc22_passive_rp1p5a_and_sdp_safety(void)
{
    xring_buck_target_t t;

    /* Passive Rp=1.5A -> 1500mA IINDPM, 2000mA ICHG, VBAT-adaptive VINDPM */
    xring_buck_compute_policy(true, 3900u, 3000, false, 0u, 0u, 1500u, 0u, false, &t);
    assert(t.chg_enable && t.iindpm_ma == 1500u && t.ichg_ma == 2000u && t.vindpm_mv == 4300u);
    xring_buck_compute_policy(true, 4250u, 3000, false, 0u, 0u, 1500u, 0u, false, &t);
    assert(t.vindpm_mv == 4400u);
    xring_buck_compute_policy(true, 4400u, 3000, false, 0u, 0u, 1500u, 0u, false, &t);
    assert(t.vindpm_mv == 4500u);

    /* Legacy SDP (rp=500mA or rp=0mA): MUST NEVER exceed 500mA/500mA, VINDPM=4500mV! */
    xring_buck_compute_policy(true, 3800u, 3000, false, 0u, 0u, 500u, 0u, false, &t);
    assert(t.chg_enable && t.iindpm_ma == 500u && t.ichg_ma == 500u && t.vindpm_mv == 4500u);
    xring_buck_compute_policy(true, 3800u, 3000, false, 0u, 0u, 0u, 0u, false, &t);
    assert(t.chg_enable && t.iindpm_ma == 500u && t.ichg_ma == 500u && t.vindpm_mv == 4500u);
}

/* FC-6C: PD 5V adaptive VINDPM + PD 9V unchanged + usb_opt=0 legacy fallback */
static void test_fc22_pd_and_fallback_knob(void)
{
    xring_buck_target_t t;

    /* PD 5V/3A gets VBAT-adaptive VINDPM (4300/4400/4500) while respecting pd_ma cap */
    xring_buck_compute_policy(true, 3950u, 3000, true, 5000u, 3000u, 3000u, 0u, false, &t);
    assert(t.chg_enable && t.iindpm_ma == 3000u && t.ichg_ma == 3000u && t.vindpm_mv == 4300u);
    xring_buck_compute_policy(true, 3950u, 3000, true, 5000u, 2000u, 3000u, 0u, false, &t);
    assert(t.chg_enable && t.iindpm_ma == 2000u && t.ichg_ma == 3000u && t.vindpm_mv == 4300u);
    xring_buck_compute_policy(true, 4350u, 3000, true, 5000u, 3000u, 3000u, 0u, false, &t);
    assert(t.vindpm_mv == 4500u);

    /* PD 9V/3A strictly unchanged */
    xring_buck_compute_policy(true, 3950u, 3000, true, 9000u, 3000u, 3000u, 0u, false, &t);
    assert(t.chg_enable && t.iindpm_ma == 2500u && t.ichg_ma == 3600u && t.vindpm_mv == 8200u);

    /* usb_opt_enabled == false (fc.usb_opt=0 runtime fallback): exact v2.0 limits */
    xring_buck_compute_policy_ex(true, 4073u, 3020, false, 0u, 0u, 3000u, 0u, false, false, &t);
    assert(t.chg_enable && t.iindpm_ma == 1500u && t.ichg_ma == 1800u && t.vindpm_mv == 4600u);
    xring_buck_compute_policy_ex(true, 3900u, 3000, false, 0u, 0u, 1500u, 0u, false, false, &t);
    assert(t.chg_enable && t.iindpm_ma == 1400u && t.ichg_ma == 1500u && t.vindpm_mv == 4600u);
    xring_buck_compute_policy_ex(true, 3900u, 3000, true, 5000u, 3000u, 3000u, 0u, false, false, &t);
    assert(t.chg_enable && t.iindpm_ma == 3000u && t.ichg_ma == 3000u && t.vindpm_mv == 4500u);
}

/* FC-6D: 50mV VINDPM step-down hysteresis prevents VBAT ripple ping-pong */
static void test_fc22_vindpm_hysteresis(void)
{
    /* Immediate step-up (no lag) */
    assert(xring_buck_v22_apply_vindpm_hyst(4160u, 4400u, 4300u) == 4400u);
    assert(xring_buck_v22_apply_vindpm_hyst(4310u, 4500u, 4400u) == 4500u);
    assert(xring_buck_v22_apply_vindpm_hyst(4310u, 4500u, 4300u) == 4500u);

    /* Step-down held inside 50mV deadband */
    assert(xring_buck_v22_apply_vindpm_hyst(4145u, 4300u, 4400u) == 4400u);
    assert(xring_buck_v22_apply_vindpm_hyst(4101u, 4300u, 4400u) == 4400u);
    assert(xring_buck_v22_apply_vindpm_hyst(4100u, 4300u, 4400u) == 4300u);

    assert(xring_buck_v22_apply_vindpm_hyst(4295u, 4400u, 4500u) == 4500u);
    assert(xring_buck_v22_apply_vindpm_hyst(4251u, 4400u, 4500u) == 4500u);
    assert(xring_buck_v22_apply_vindpm_hyst(4250u, 4400u, 4500u) == 4400u);

    /* Multi-tier drop 4500 -> target 4300 respects intermediate thresholds */
    assert(xring_buck_v22_apply_vindpm_hyst(4150u, 4300u, 4500u) == 4400u);
    assert(xring_buck_v22_apply_vindpm_hyst(4090u, 4300u, 4500u) == 4300u);

    /* Outside 5V adaptive band (initial 0 or PD 8200mV -> 4300mV): bypass hysteresis */
    assert(xring_buck_v22_apply_vindpm_hyst(4140u, 4300u, 0u) == 4300u);
    assert(xring_buck_v22_apply_vindpm_hyst(4140u, 4300u, 8200u) == 4300u);
    assert(xring_buck_v22_apply_vindpm_hyst(4140u, 8200u, 4300u) == 8200u);
}

/* FC-6E: SC6601A REG 0x33 decoder + REG 0x43 (CHG_INT_STAT2) constants */
static void test_fc22_reg33_and_stat2_decoders(void)
{
    assert(XRING_SC_REG_CHG_INT_STAT2 == 0x43u);
    assert(XRING_SC_STAT2_VINDPM_BIT == 0x01u);
    assert(XRING_SC_STAT2_IINDPM_BIT == 0x02u);
    assert(XRING_SC_STAT2_ICO_BIT == 0x04u);

    /* Verify round-trip across key LUT entries while preserving [7:5] VBAT_TRK */
    assert(xring_sc6601a_encode_vindpm(4300u, 0x20u) == 0x23u);
    assert(xring_sc6601a_decode_vindpm_mv(0x23u) == 4300u);
    assert(xring_sc6601a_decode_vindpm_vbat_trk(0x23u) == 1u);

    assert(xring_sc6601a_encode_vindpm(4400u, 0x00u) == 0x04u);
    assert(xring_sc6601a_decode_vindpm_mv(0x04u) == 4400u);
    assert(xring_sc6601a_decode_vindpm_vbat_trk(0x04u) == 0u);

    assert(xring_sc6601a_encode_vindpm(4500u, 0x60u) == 0x65u);
    assert(xring_sc6601a_decode_vindpm_mv(0x65u) == 4500u);
    assert(xring_sc6601a_decode_vindpm_vbat_trk(0x65u) == 3u);

    assert(xring_sc6601a_decode_vindpm_mv(0x06u) == 4600u);
    assert(xring_sc6601a_decode_vindpm_mv(0x0Au) == 8200u);
    assert(xring_sc6601a_decode_vindpm_mv(0x0Fu) == 10700u);
}

/* FC-6F: All hard hardware safety stops remain absolute */
static void test_fc22_safety_stops(void)
{
    xring_buck_target_t t;
    /* No VBUS */
    xring_buck_compute_policy(false, 4000u, 3000, false, 0u, 0u, 3000u, 0u, false, &t);
    assert(!t.chg_enable && t.reason == XRING_BUCK_REASON_NO_VBUS);
    /* Emergency VBAT >= 4550mV */
    xring_buck_compute_policy(true, 4550u, 3000, false, 0u, 0u, 3000u, 0u, false, &t);
    assert(!t.chg_enable && t.ichg_ma == 0u && t.reason == XRING_BUCK_REASON_VBAT_OVP_STOP);
    /* Cold < 0C & Hot >= 55C */
    xring_buck_compute_policy(true, 4000u, -1, false, 0u, 0u, 3000u, 0u, false, &t);
    assert(!t.chg_enable && t.ichg_ma == 0u && t.reason == XRING_BUCK_REASON_TEMP_COLD_STOP);
    xring_buck_compute_policy(true, 4000u, 5500, false, 0u, 0u, 3000u, 0u, false, &t);
    assert(!t.chg_enable && t.ichg_ma == 0u && t.reason == XRING_BUCK_REASON_TEMP_HOT_STOP);
    /* I2C error streak >= 3 & CP suspend */
    xring_buck_compute_policy(true, 4000u, 3000, false, 0u, 0u, 3000u, 3u, false, &t);
    assert(!t.chg_enable && t.ichg_ma == 0u && t.reason == XRING_BUCK_REASON_I2C_ERR_STOP);
    xring_buck_compute_policy(true, 4000u, 3000, false, 0u, 0u, 3000u, 0u, true, &t);
    assert(!t.chg_enable && t.iindpm_ma == 100u && t.reason == XRING_BUCK_REASON_CP_SUSPEND);
}

int main(void)
{
    test_fc_v2_regressions();
    test_fc22_passive_rp3a_policy();
    test_fc22_passive_rp1p5a_and_sdp_safety();
    test_fc22_pd_and_fallback_knob();
    test_fc22_vindpm_hysteresis();
    test_fc22_reg33_and_stat2_decoders();
    test_fc22_safety_stops();

    uint32_t p0 = 0u, pb = 0u, ppd = 0u, pcp = 0u, pmi = 0u;
    uint32_t pdv2 = 0u, cpv2 = 0u, bv2 = 0u, bv22 = 0u;
    assert(xring_fc_stage0_run_selftest(&p0) == 0 && p0 == 8u);
    assert(xring_buck_ctrl_run_selftest(&pb) == 0 && pb == 8u);
    assert(xring_pd_sink_run_selftest(&ppd) == 0 && ppd == 10u);
    assert(xring_cp_run_selftest(&pcp) == 0 && pcp == 10u);
    assert(xring_mipps_auth_run_selftest(&pmi) == 0 && pmi == 8u);
    assert(xring_pd_sink_v2_run_selftest(&pdv2) == 0 && pdv2 == 4u);
    assert(xring_cp_v2_run_selftest(&cpv2) == 0 && cpv2 == 4u);
    assert(xring_buck_v2_run_selftest(&bv2) == 0 && bv2 == 2u);
    assert(xring_buck_v22_run_selftest(&bv22) == 0 && bv22 == 6u);

    printf("ALL PASS: FastCharge v2.2 host TDD + selftests "
           "(fc0=%u/8 buck=%u/8 pd=%u/10 cp=%u/10 mi=%u/8 v2=%u+%u+%u v22=%u/6)\n",
           p0, pb, ppd, pcp, pmi, pdv2, cpv2, bv2, bv22);
    return 0;
}
