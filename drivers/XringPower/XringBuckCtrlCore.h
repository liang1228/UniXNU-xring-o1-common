/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringBuckCtrlCore.h — Pure C11 Freestanding SC6601A Buck Policy, Register Encoders,
 * JEITA Safety Limits & Offline Charging History Ring Buffer (Stage 1..3).
 *
 * Verified verbatim against MiCode violin-v-oss (commit 99a9aff00a2856f065954672660bd0fe0ad0a064):
 *   - subpmic.h + subpmic_sc6601a_driver.c:
 *     * 0x04 VAC_VBUS_OVP: [7:4]=VAC_OVP (4=14V), [2:0]=VBUS_OVP (3=14V) -> 0x43 = 14V/14V
 *     * 0x07 HK_CTRL: [7:4]=ACDRV, [3]=WD_TIME_RST, [2:0]=WD_TIMER (5=40s)
 *     * 0x0F..0x10 HK_ADC_CTRL: 0x0F bit7=ADC_EN, bit5=ADC_FREEZE; 0x10=CH_DIS (0x02=TSBAT dis)
 *     * 0x31 VBAT: [6:0]=(mv-3840)/8 (Stage 1 hard cap <= 4480 mV)
 *     * 0x32 ICHG_CC: [6:0]=ma/50 (hard cap <= 3600 mA)
 *     * 0x33 VINDPM: [3:0]=index into vindpm[] (6=4600 mV, 10=8200 mV)
 *     * 0x34 IINDPM: [5:0]=(ma-100)/50 (100..3250 mA)
 *     * 0x35 ICO_CTRL: bit6=ICO_EN (must be 0 for deterministic IINDPM)
 *     * 0x3C CHG_CTRL: bit7=HIZ_EN(0), bit2=QB_EN(0), bit1=BOOST_EN(0), bit0=CHG_EN
 */
#ifndef XRING_BUCK_CTRL_CORE_H
#define XRING_BUCK_CTRL_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "XringFastChargeCore.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_SC_REG_ICO_CTRL              0x35u
#define XRING_SC_REG_CHG_INT_STAT2         0x43u
#define XRING_SC_STAT2_VINDPM_BIT          (1u << 0)
#define XRING_SC_STAT2_IINDPM_BIT          (1u << 1)
#define XRING_SC_STAT2_ICO_BIT             (1u << 2)

/* SC6601A WDT field values (0x07[2:0]) */
#define XRING_SC_WDT_OFF                   0u
#define XRING_SC_WDT_40S                   5u
#define XRING_SC_HK_WD_RST_BIT             (1u << 3)

/* SC6601A ADC control bits (0x0F) */
#define XRING_SC_ADC_EN_BIT                (1u << 7)
#define XRING_SC_ADC_FREEZE_BIT            (1u << 5)
#define XRING_SC_ADC_CH_DIS_TSBAT_ONLY     0x02u

/* SC6601A CHG_CTRL bits (0x3C) */
#define XRING_SC_CHG_CTRL_HIZ_EN           (1u << 7)
#define XRING_SC_CHG_CTRL_BOOST_EN         (1u << 1)
#define XRING_SC_CHG_CTRL_CHG_EN           (1u << 0)

/* Stage 1 hard hardware safety limits */
#define XRING_FC1_MAX_VBAT_MV              4480u
#define XRING_FC1_EMERGENCY_VBAT_MV        4550u
#define XRING_FC1_MAX_ICHG_MA              3600u
#define XRING_FC1_MAX_PD9V_IINDPM_MA       2500u
#define XRING_FC1_MAX_PD5V_IINDPM_MA       3000u
#define XRING_FC1_MAX_PASSIVE_RP3A_MA      1500u /* Legacy v2.0 conservative cap (fc.usb_opt=0) */
#define XRING_FC1_MAX_PASSIVE_RP1P5A_MA    1400u
#define XRING_FC1_MAX_PASSIVE_SDP_MA       500u
/* FastCharge v2.2 PC USB-C passive Rp optimization (fc.usb_opt=1, default) */
#define XRING_FC22_MAX_PASSIVE_RP3A_MA     2500u /* 500mA safety margin under Type-C 3.0A Rp */
#define XRING_FC22_PASSIVE_RP3A_ICHG_MA    3000u
#define XRING_FC22_MAX_PASSIVE_RP1P5A_MA   1500u /* Exact Type-C 1.5A Rp / Android in_dcp */
#define XRING_FC22_PASSIVE_RP1P5A_ICHG_MA  2000u /* Android chg_dcp */
#define XRING_FC22_VINDPM_5V_LOW_MV        4300u /* +300mV above USB-C 4.00V min, +500mV above VBUS_VALID */
#define XRING_FC22_VINDPM_5V_MID_MV        4400u
#define XRING_FC22_VINDPM_5V_HIGH_MV       4500u /* Exact Android O81A DTS sc,vindpm=<4500> */
#define XRING_FC22_VINDPM_VBAT_LOW_MAX_MV  4150u
#define XRING_FC22_VINDPM_VBAT_MID_MAX_MV  4300u
#define XRING_FC22_VINDPM_HYST_MV          50u
#define XRING_FC1_TEMP_STOP_LOW_CC         0     /* < 0.0 C -> stop charging */
#define XRING_FC1_TEMP_STOP_HIGH_CC        5500  /* >= 55.0 C -> stop charging */
#define XRING_FC1_MAX_I2C_ERR_STREAK       3u

#define XRING_FC_HIST_CAP                  32u

typedef enum {
    XRING_BUCK_REASON_OK = 0,
    XRING_BUCK_REASON_NO_VBUS,
    XRING_BUCK_REASON_TEMP_COLD_STOP,
    XRING_BUCK_REASON_TEMP_HOT_STOP,
    XRING_BUCK_REASON_VBAT_OVP_STOP,
    XRING_BUCK_REASON_I2C_ERR_STOP,
    XRING_BUCK_REASON_CP_SUSPEND,
} xring_buck_reason_t;

typedef struct {
    bool                 chg_enable;
    bool                 hiz_enable;
    uint32_t             vac_ovp_mv;
    uint32_t             vbus_ovp_mv;
    uint32_t             vbat_reg_mv;
    uint32_t             ichg_ma;
    uint32_t             iindpm_ma;
    uint32_t             vindpm_mv;
    uint8_t              wdt_code;
    xring_buck_reason_t  reason;
} xring_buck_target_t;

/* Compact offline/online charging history entry (survives USB-C unplug/replug). */
typedef struct {
    uint32_t uptime_s;
    uint8_t  stage;
    uint8_t  pd_state;
    uint8_t  soc_pct;
    uint8_t  chg_stat;       /* SC6601A CHG_STAT1[7:5] */
    uint16_t pd_mv;
    uint16_t pd_ma;
    uint16_t sc_vbus_mv;
    uint16_t sc_ibus_ma;
    uint16_t batt_mv;
    int16_t  batt_ma;
    int16_t  temp_deci_c;
    uint16_t ichg_set_ma;
    uint16_t iin_set_ma;
} xring_fc_hist_entry_t;

typedef struct {
    uint32_t              total_written;
    uint32_t              head;
    xring_fc_hist_entry_t entries[XRING_FC_HIST_CAP];
} xring_fc_hist_ring_t;

/* =========================================================================
 * 1. Exact SC6601A Register Field Encoders
 * ========================================================================= */
static inline uint8_t
xring_sc6601a_encode_ovp(uint32_t vac_mv, uint32_t vbus_mv)
{
    uint8_t vac_idx;
    if (vac_mv <= 6500u) vac_idx = 0u;
    else if (vac_mv <= 11000u) vac_idx = 1u;
    else if (vac_mv <= 12000u) vac_idx = 2u;
    else if (vac_mv <= 13000u) vac_idx = 3u;
    else if (vac_mv <= 14000u) vac_idx = 4u;
    else if (vac_mv <= 15000u) vac_idx = 5u;
    else if (vac_mv <= 16000u) vac_idx = 6u;
    else vac_idx = 7u;

    uint8_t vbus_idx;
    if (vbus_mv <= 6000u) vbus_idx = 0u;
    else if (vbus_mv <= 10000u) vbus_idx = 1u;
    else if (vbus_mv <= 12000u) vbus_idx = 2u;
    else vbus_idx = 3u;

    return (uint8_t)((vac_idx << 4) | vbus_idx);
}

static inline uint8_t
xring_sc6601a_encode_vbat(uint32_t mv, uint8_t orig_reg31)
{
    if (mv < 3840u) mv = 3840u;
    if (mv > XRING_FC1_MAX_VBAT_MV) mv = XRING_FC1_MAX_VBAT_MV;
    uint8_t code = (uint8_t)((mv - 3840u) / 8u);
    return (uint8_t)((orig_reg31 & 0x80u) | (code & 0x7Fu));
}

static inline uint8_t
xring_sc6601a_encode_ichg(uint32_t ma)
{
    if (ma > XRING_FC1_MAX_ICHG_MA) ma = XRING_FC1_MAX_ICHG_MA;
    return (uint8_t)((ma / 50u) & 0x7Fu);
}

static inline uint8_t
xring_sc6601a_encode_iindpm(uint32_t ma)
{
    if (ma < 100u) ma = 100u;
    if (ma > 3250u) ma = 3250u;
    /* bit7 IINDPM_DIS = 0 (always enforced) */
    return (uint8_t)(((ma - 100u) / 50u) & 0x3Fu);
}

static inline uint8_t
xring_sc6601a_encode_vindpm(uint32_t mv, uint8_t orig_reg33)
{
    static const uint16_t kVindpm[16] = {
        4000u, 4100u, 4200u, 4300u, 4400u, 4500u, 4600u, 4700u,
        4800u, 7600u, 8200u, 8400u, 8600u, 10000u, 10500u, 10700u,
    };
    uint8_t idx = 0u;
    for (uint8_t i = 0u; i < 16u; ++i) {
        idx = i;
        if (mv <= kVindpm[i]) {
            break;
        }
    }
    /* Clear bit4 (F_VINDPM_DIS = 0), preserve [7:5] (including F_VINDPM_VBAT[6:5]) */
    return (uint8_t)((orig_reg33 & 0xE0u) | (idx & 0x0Fu));
}

static inline uint32_t
xring_sc6601a_decode_vindpm_mv(uint8_t reg33)
{
    static const uint16_t kVindpm[16] = {
        4000u, 4100u, 4200u, 4300u, 4400u, 4500u, 4600u, 4700u,
        4800u, 7600u, 8200u, 8400u, 8600u, 10000u, 10500u, 10700u,
    };
    return (uint32_t)kVindpm[reg33 & 0x0Fu];
}

static inline uint8_t
xring_sc6601a_decode_vindpm_vbat_trk(uint8_t reg33)
{
    return (uint8_t)((reg33 >> 5) & 0x03u);
}

/* VBAT-adaptive 5V VINDPM ladder: guarantees >= 150..200mV buck headroom and >= 300mV above USB-C 4.00V min. */
static inline uint32_t
xring_buck_v22_5v_vindpm_mv(uint32_t vbat_mv)
{
    if (vbat_mv <= XRING_FC22_VINDPM_VBAT_LOW_MAX_MV) {
        return XRING_FC22_VINDPM_5V_LOW_MV;
    }
    if (vbat_mv <= XRING_FC22_VINDPM_VBAT_MID_MAX_MV) {
        return XRING_FC22_VINDPM_5V_MID_MV;
    }
    return XRING_FC22_VINDPM_5V_HIGH_MV;
}

/* 50mV step-down hysteresis inside 4300..4500mV band (step-up is immediate; band exits bypass hysteresis). */
static inline uint32_t
xring_buck_v22_apply_vindpm_hyst(uint32_t vbat_mv, uint32_t target_vindpm_mv, uint32_t prev_vindpm_mv)
{
    if (prev_vindpm_mv < XRING_FC22_VINDPM_5V_LOW_MV || prev_vindpm_mv > XRING_FC22_VINDPM_5V_HIGH_MV) {
        return target_vindpm_mv;
    }
    if (target_vindpm_mv < XRING_FC22_VINDPM_5V_LOW_MV || target_vindpm_mv > XRING_FC22_VINDPM_5V_HIGH_MV) {
        return target_vindpm_mv;
    }
    if (target_vindpm_mv >= prev_vindpm_mv) {
        return target_vindpm_mv;
    }
    if (prev_vindpm_mv == XRING_FC22_VINDPM_5V_HIGH_MV) {
        if (vbat_mv > (XRING_FC22_VINDPM_VBAT_MID_MAX_MV - XRING_FC22_VINDPM_HYST_MV)) {
            return XRING_FC22_VINDPM_5V_HIGH_MV;
        }
        if (target_vindpm_mv == XRING_FC22_VINDPM_5V_LOW_MV &&
            vbat_mv > (XRING_FC22_VINDPM_VBAT_LOW_MAX_MV - XRING_FC22_VINDPM_HYST_MV)) {
            return XRING_FC22_VINDPM_5V_MID_MV;
        }
        return target_vindpm_mv;
    }
    if (prev_vindpm_mv == XRING_FC22_VINDPM_5V_MID_MV && target_vindpm_mv == XRING_FC22_VINDPM_5V_LOW_MV) {
        if (vbat_mv > (XRING_FC22_VINDPM_VBAT_LOW_MAX_MV - XRING_FC22_VINDPM_HYST_MV)) {
            return XRING_FC22_VINDPM_5V_MID_MV;
        }
    }
    return target_vindpm_mv;
}

static inline uint8_t
xring_sc6601a_encode_hk_ctrl_wdt(uint8_t orig_reg07, uint8_t wdt_code, bool kick_reset)
{
    uint8_t hi = (uint8_t)(orig_reg07 & 0xF0u);
    uint8_t rst = kick_reset ? XRING_SC_HK_WD_RST_BIT : 0u;
    return (uint8_t)(hi | rst | (wdt_code & 0x07u));
}

static inline uint8_t
xring_sc6601a_encode_chg_ctrl(uint8_t orig_reg3c, bool chg_en, bool hiz_en)
{
    /* NEVER enable BOOST_EN (bit1); keep QB_EN (bit2)=0 */
    uint8_t v = (uint8_t)(orig_reg3c & (uint8_t)~(XRING_SC_CHG_CTRL_HIZ_EN |
                                                  XRING_SC_CHG_CTRL_BOOST_EN |
                                                  XRING_SC_CHG_CTRL_CHG_EN |
                                                  (1u << 2)));
    if (hiz_en) v |= XRING_SC_CHG_CTRL_HIZ_EN;
    if (chg_en && !hiz_en) v |= XRING_SC_CHG_CTRL_CHG_EN;
    return v;
}

/* =========================================================================
 * 2. JEITA Thermal + Voltage + Source Power Policy (Stage 1)
 * ========================================================================= */
static inline void
xring_buck_compute_policy_ex(bool vbus_present,
                             uint32_t vbat_mv,
                             int32_t temp_centi_c,
                             bool pd_contract_active,
                             uint32_t pd_mv,
                             uint32_t pd_ma,
                             uint32_t rp_ma,
                             uint32_t i2c_err_streak,
                             bool cp_suspend_buck,
                             bool usb_opt_enabled,
                             xring_buck_target_t *out)
{
    if (out == NULL) return;

    /* Safe defaults (explicit init: zero hidden memset calls under -ffreestanding -fno-builtin) */
    out->chg_enable = false;
    out->hiz_enable = false;
    out->vac_ovp_mv = 14000u;
    out->vbus_ovp_mv = 14000u;
    out->vbat_reg_mv = XRING_FC1_MAX_VBAT_MV;
    out->ichg_ma = 500u;
    out->iindpm_ma = XRING_FC1_MAX_PASSIVE_SDP_MA;
    out->vindpm_mv = 4500u;
    out->wdt_code = XRING_SC_WDT_40S;
    out->reason = XRING_BUCK_REASON_NO_VBUS;

    if (i2c_err_streak >= XRING_FC1_MAX_I2C_ERR_STREAK) {
        out->ichg_ma = 0u;
        out->reason = XRING_BUCK_REASON_I2C_ERR_STOP;
        return;
    }
    if (!vbus_present) {
        out->ichg_ma = 500u;
        out->reason = XRING_BUCK_REASON_NO_VBUS;
        return;
    }
    if (cp_suspend_buck) {
        out->iindpm_ma = 100u;
        out->ichg_ma = 0u;
        out->chg_enable = false;
        out->reason = XRING_BUCK_REASON_CP_SUSPEND;
        return;
    }
    if (vbat_mv >= XRING_FC1_EMERGENCY_VBAT_MV) {
        out->ichg_ma = 0u;
        out->reason = XRING_BUCK_REASON_VBAT_OVP_STOP;
        return;
    }
    if (temp_centi_c < XRING_FC1_TEMP_STOP_LOW_CC) {
        out->ichg_ma = 0u;
        out->reason = XRING_BUCK_REASON_TEMP_COLD_STOP;
        return;
    }
    if (temp_centi_c >= XRING_FC1_TEMP_STOP_HIGH_CC) {
        out->ichg_ma = 0u;
        out->reason = XRING_BUCK_REASON_TEMP_HOT_STOP;
        return;
    }

    /* JEITA thermal envelope (aligned with O81A ATL 1S2P pack limits) */
    uint32_t jeita_ichg_ma;
    uint32_t jeita_vbat_mv;
    if (temp_centi_c < 1000) {
        jeita_ichg_ma = 1000u;
        jeita_vbat_mv = 4450u;
    } else if (temp_centi_c < 1500) {
        jeita_ichg_ma = 2000u;
        jeita_vbat_mv = 4480u;
    } else if (temp_centi_c < 4500) {
        jeita_ichg_ma = XRING_FC1_MAX_ICHG_MA;
        jeita_vbat_mv = 4480u;
    } else if (temp_centi_c < 4800) {
        /* Android jeita_para <48C envelope with 4.35V safety margin */
        jeita_ichg_ma = 3000u;
        jeita_vbat_mv = 4350u;
    } else {
        /* Android jeita_para 48..60C: 2250 mA (hard stop still enforced at >=55C) */
        jeita_ichg_ma = 2250u;
        jeita_vbat_mv = 4200u;
    }

    /* Source-specific IINDPM & VINDPM */
    uint32_t src_iin_ma;
    uint32_t src_ichg_cap_ma;
    if (pd_contract_active && pd_mv >= 8500u && pd_mv <= 9500u) {
        src_iin_ma = (pd_ma > XRING_FC1_MAX_PD9V_IINDPM_MA) ? XRING_FC1_MAX_PD9V_IINDPM_MA : pd_ma;
        if (src_iin_ma < 500u) src_iin_ma = 500u;
        src_ichg_cap_ma = XRING_FC1_MAX_ICHG_MA;
        out->vindpm_mv = 8200u;
    } else if (pd_contract_active && pd_mv >= 4500u) {
        src_iin_ma = (pd_ma > XRING_FC1_MAX_PD5V_IINDPM_MA) ? XRING_FC1_MAX_PD5V_IINDPM_MA : pd_ma;
        if (src_iin_ma < 500u) src_iin_ma = 500u;
        src_ichg_cap_ma = 3000u;
        out->vindpm_mv = usb_opt_enabled ? xring_buck_v22_5v_vindpm_mv(vbat_mv) : 4500u;
    } else if (rp_ma >= 3000u) {
        if (usb_opt_enabled) {
            src_iin_ma = XRING_FC22_MAX_PASSIVE_RP3A_MA;
            src_ichg_cap_ma = XRING_FC22_PASSIVE_RP3A_ICHG_MA;
            out->vindpm_mv = xring_buck_v22_5v_vindpm_mv(vbat_mv);
        } else {
            src_iin_ma = XRING_FC1_MAX_PASSIVE_RP3A_MA;
            src_ichg_cap_ma = 1800u;
            out->vindpm_mv = 4600u;
        }
    } else if (rp_ma >= 1500u) {
        if (usb_opt_enabled) {
            src_iin_ma = XRING_FC22_MAX_PASSIVE_RP1P5A_MA;
            src_ichg_cap_ma = XRING_FC22_PASSIVE_RP1P5A_ICHG_MA;
            out->vindpm_mv = xring_buck_v22_5v_vindpm_mv(vbat_mv);
        } else {
            src_iin_ma = XRING_FC1_MAX_PASSIVE_RP1P5A_MA;
            src_ichg_cap_ma = 1500u;
            out->vindpm_mv = 4600u;
        }
    } else {
        /* Legacy USB 2.0 SDP: NEVER exceed 500mA! */
        src_iin_ma = XRING_FC1_MAX_PASSIVE_SDP_MA;
        src_ichg_cap_ma = 500u;
        out->vindpm_mv = usb_opt_enabled ? XRING_FC22_VINDPM_5V_HIGH_MV : 4600u;
    }

    out->vbat_reg_mv = jeita_vbat_mv;
    out->iindpm_ma = src_iin_ma;
    out->ichg_ma = (jeita_ichg_ma < src_ichg_cap_ma) ? jeita_ichg_ma : src_ichg_cap_ma;
    out->chg_enable = true;
    out->reason = XRING_BUCK_REASON_OK;
}

static inline void
xring_buck_compute_policy(bool vbus_present,
                          uint32_t vbat_mv,
                          int32_t temp_centi_c,
                          bool pd_contract_active,
                          uint32_t pd_mv,
                          uint32_t pd_ma,
                          uint32_t rp_ma,
                          uint32_t i2c_err_streak,
                          bool cp_suspend_buck,
                          xring_buck_target_t *out)
{
    xring_buck_compute_policy_ex(vbus_present, vbat_mv, temp_centi_c,
                                 pd_contract_active, pd_mv, pd_ma,
                                 rp_ma, i2c_err_streak, cp_suspend_buck,
                                 true, out);
}

/* =========================================================================
 * 3. Charging History Ring Buffer (for Offline Charger Sessions)
 * ========================================================================= */
static inline void
xring_fc_hist_push(xring_fc_hist_ring_t *r, const xring_fc_hist_entry_t *e)
{
    if (r == NULL || e == NULL) return;
    r->entries[r->head % XRING_FC_HIST_CAP] = *e;
    r->head = (r->head + 1u) % XRING_FC_HIST_CAP;
    r->total_written++;
}

static inline uint32_t
xring_fc_hist_count(const xring_fc_hist_ring_t *r)
{
    if (r == NULL) return 0u;
    return (r->total_written < XRING_FC_HIST_CAP) ? r->total_written : XRING_FC_HIST_CAP;
}

static inline const xring_fc_hist_entry_t *
xring_fc_hist_get_oldest(const xring_fc_hist_ring_t *r, uint32_t idx)
{
    uint32_t cnt = xring_fc_hist_count(r);
    if (r == NULL || idx >= cnt) return NULL;
    uint32_t start = (r->total_written >= XRING_FC_HIST_CAP) ? r->head : 0u;
    return &r->entries[(start + idx) % XRING_FC_HIST_CAP];
}

static inline size_t
xring_fc_hist_append_text(const xring_fc_hist_ring_t *r, uint32_t max_rows,
                          char *out, size_t cap, size_t pos)
{
    if (r == NULL || out == NULL || cap < 2u || pos >= cap) return pos;
    uint32_t cnt = xring_fc_hist_count(r);
    if (cnt == 0u) return pos;
    uint32_t start_i = (cnt > max_rows) ? (cnt - max_rows) : 0u;

    xring_cdiag_puts(out, cap, &pos, "fc_hist: total=");
    xring_cdiag_putu(out, cap, &pos, r->total_written);
    xring_cdiag_puts(out, cap, &pos, " showing=");
    xring_cdiag_putu(out, cap, &pos, cnt - start_i);
    xring_cdiag_puts(out, cap, &pos, "\n");

    for (uint32_t i = start_i; i < cnt; ++i) {
        const xring_fc_hist_entry_t *e = xring_fc_hist_get_oldest(r, i);
        if (e == NULL) continue;
        xring_cdiag_puts(out, cap, &pos, "  t=");
        xring_cdiag_putu(out, cap, &pos, e->uptime_s);
        xring_cdiag_puts(out, cap, &pos, "s stg=");
        xring_cdiag_putu(out, cap, &pos, e->stage);
        xring_cdiag_puts(out, cap, &pos, " pd=");
        xring_cdiag_putu(out, cap, &pos, e->pd_state);
        xring_cdiag_puts(out, cap, &pos, "(");
        xring_cdiag_putu(out, cap, &pos, e->pd_mv);
        xring_cdiag_puts(out, cap, &pos, "mV/");
        xring_cdiag_putu(out, cap, &pos, e->pd_ma);
        xring_cdiag_puts(out, cap, &pos, "mA) vb=");
        xring_cdiag_putu(out, cap, &pos, e->sc_vbus_mv);
        xring_cdiag_puts(out, cap, &pos, " ib=");
        xring_cdiag_putu(out, cap, &pos, e->sc_ibus_ma);
        xring_cdiag_puts(out, cap, &pos, " bat=");
        xring_cdiag_putu(out, cap, &pos, e->batt_mv);
        xring_cdiag_puts(out, cap, &pos, "mV/");
        xring_cdiag_puti(out, cap, &pos, (int32_t)e->batt_ma);
        xring_cdiag_puts(out, cap, &pos, "mA soc=");
        xring_cdiag_putu(out, cap, &pos, e->soc_pct);
        xring_cdiag_puts(out, cap, &pos, "% T=");
        xring_cdiag_puti(out, cap, &pos, (int32_t)e->temp_deci_c);
        xring_cdiag_puts(out, cap, &pos, " set=");
        xring_cdiag_putu(out, cap, &pos, e->iin_set_ma);
        xring_cdiag_puts(out, cap, &pos, "/");
        xring_cdiag_putu(out, cap, &pos, e->ichg_set_ma);
        xring_cdiag_puts(out, cap, &pos, "\n");
    }
    out[pos] = '\0';
    return pos;
}

/* =========================================================================
 * 4. Built-in Freestanding Selftest (8 Checks, Zero Hardware I/O)
 * ========================================================================= */
static inline int
xring_buck_ctrl_run_selftest(uint32_t *out_passed)
{
    uint32_t passed = 0u;
    xring_buck_target_t t;

    /* 1. OVP / VBAT / ICHG / IINDPM / VINDPM / WDT register encoding */
    if (xring_sc6601a_encode_ovp(14000u, 14000u) != 0x43u ||
        xring_sc6601a_encode_ovp(6500u, 6000u) != 0x00u ||
        xring_sc6601a_encode_vbat(4480u, 0x80u) != 0xD0u ||
        xring_sc6601a_encode_vbat(4600u, 0x00u) != 0x50u || /* hard clamped to 4480 */
        xring_sc6601a_encode_ichg(3600u) != 72u ||
        xring_sc6601a_encode_ichg(5000u) != 72u ||
        xring_sc6601a_encode_iindpm(2000u) != 38u ||
        xring_sc6601a_encode_vindpm(8200u, 0x10u) != 10u ||
        xring_sc6601a_encode_hk_ctrl_wdt(0xB0u, XRING_SC_WDT_40S, true) != 0xBDu ||
        xring_sc6601a_encode_chg_ctrl(0x86u, true, false) != 0x01u) {
        return -1;
    }
    passed++;

    /* 2. PD 9V/3A normal temp -> 14V OVP, 8.2V VINDPM, 2500mA IINDPM, 3600mA ICHG */
    xring_buck_compute_policy(true, 4000u, 3000, true, 9000u, 3000u, 3000u, 0u, false, &t);
    if (!t.chg_enable || t.vac_ovp_mv != 14000u || t.vbus_ovp_mv != 14000u ||
        t.vindpm_mv != 8200u || t.iindpm_ma != 2500u || t.ichg_ma != 3600u ||
        t.vbat_reg_mv != 4480u || t.wdt_code != XRING_SC_WDT_40S) {
        return -2;
    }
    passed++;

    /* 3. PC USB-C passive 3A Rp without PD -> FastCharge v2.2 2500mA/3000mA/4300mV */
    xring_buck_compute_policy(true, 4000u, 3000, false, 0u, 0u, 3000u, 0u, false, &t);
    if (!t.chg_enable || t.iindpm_ma != 2500u || t.ichg_ma != 3000u || t.vindpm_mv != 4300u) {
        return -3;
    }
    passed++;

    /* 4. Cold (< 0 C) and Hot (>= 55 C) hard stop */
    xring_buck_compute_policy(true, 4000u, -100, true, 9000u, 3000u, 3000u, 0u, false, &t);
    if (t.chg_enable || t.ichg_ma != 0u || t.reason != XRING_BUCK_REASON_TEMP_COLD_STOP) {
        return -4;
    }
    xring_buck_compute_policy(true, 4000u, 5500, true, 9000u, 3000u, 3000u, 0u, false, &t);
    if (t.chg_enable || t.ichg_ma != 0u || t.reason != XRING_BUCK_REASON_TEMP_HOT_STOP) {
        return -4;
    }
    passed++;

    /* 5. Warm JEITA derating (Android-aligned: 47 C -> 3000 mA/4350 mV; 52 C -> 2250 mA/4200 mV) */
    xring_buck_compute_policy(true, 4000u, 4700, true, 9000u, 3000u, 3000u, 0u, false, &t);
    if (!t.chg_enable || t.ichg_ma != 3000u || t.vbat_reg_mv != 4350u) {
        return -5;
    }
    xring_buck_compute_policy(true, 4000u, 5200, true, 9000u, 3000u, 3000u, 0u, false, &t);
    if (!t.chg_enable || t.ichg_ma != 2250u || t.vbat_reg_mv != 4200u) {
        return -5;
    }
    passed++;

    /* 6. Emergency Vbat >= 4550 mV stop */
    xring_buck_compute_policy(true, 4550u, 3000, true, 9000u, 3000u, 3000u, 0u, false, &t);
    if (t.chg_enable || t.reason != XRING_BUCK_REASON_VBAT_OVP_STOP) {
        return -6;
    }
    passed++;

    /* 7. 3 consecutive I2C errors stop + CP Buck-suspend mode */
    xring_buck_compute_policy(true, 4000u, 3000, true, 9000u, 3000u, 3000u, 3u, false, &t);
    if (t.chg_enable || t.reason != XRING_BUCK_REASON_I2C_ERR_STOP) {
        return -7;
    }
    xring_buck_compute_policy(true, 4000u, 3000, true, 9000u, 3000u, 3000u, 0u, true, &t);
    if (t.chg_enable || t.iindpm_ma != 100u || t.reason != XRING_BUCK_REASON_CP_SUSPEND) {
        return -7;
    }
    passed++;

    /* 8. Ring buffer wraparound & formatting */
    xring_fc_hist_ring_t ring;
    memset(&ring, 0, sizeof(ring));
    for (uint32_t i = 0u; i < XRING_FC_HIST_CAP + 5u; ++i) {
        xring_fc_hist_entry_t e;
        memset(&e, 0, sizeof(e));
        e.uptime_s = i * 5u;
        e.stage = 1u;
        e.pd_mv = 9000u;
        e.pd_ma = 2000u;
        e.batt_mv = 4100u;
        e.batt_ma = 3100;
        xring_fc_hist_push(&ring, &e);
    }
    if (xring_fc_hist_count(&ring) != XRING_FC_HIST_CAP ||
        xring_fc_hist_get_oldest(&ring, 0u)->uptime_s != 25u ||
        xring_fc_hist_get_oldest(&ring, XRING_FC_HIST_CAP - 1u)->uptime_s != (XRING_FC_HIST_CAP + 4u) * 5u) {
        return -8;
    }
    char hbuf[512];
    size_t hlen = xring_fc_hist_append_text(&ring, 3u, hbuf, sizeof(hbuf), 0u);
    if (hlen < 80u || hlen >= sizeof(hbuf) || hbuf[hlen] != '\0') {
        return -8;
    }
    passed++;

    if (out_passed != NULL) {
        *out_passed = passed;
    }
    return 0;
}

static inline int
xring_buck_v2_run_selftest(uint32_t *out_passed)
{
    uint32_t passed = 0u;
    xring_buck_target_t t;
    xring_buck_compute_policy(true, 4050u, 4750, true, 9000u, 3000u, 3000u, 0u, false, &t);
    if (!t.chg_enable || t.ichg_ma != 3000u || t.vbat_reg_mv != 4350u || t.iindpm_ma != 2500u) return -1;
    passed++;
    xring_buck_compute_policy(true, 4050u, 4980, true, 9000u, 3000u, 3000u, 0u, false, &t);
    if (!t.chg_enable || t.ichg_ma != 2250u || t.vbat_reg_mv != 4200u || t.iindpm_ma != 2500u) return -2;
    passed++;
    if (out_passed != NULL) *out_passed = passed;
    return 0;
}

static inline int
xring_buck_v22_run_selftest(uint32_t *out_passed)
{
    uint32_t passed = 0u;
    xring_buck_target_t t;

    /* 1. Passive Rp=3.0A VBAT-adaptive ladder (4300/4400/4500mV) */
    xring_buck_compute_policy(true, 4073u, 3020, false, 0u, 0u, 3000u, 0u, false, &t);
    if (!t.chg_enable || t.iindpm_ma != 2500u || t.ichg_ma != 3000u || t.vindpm_mv != 4300u) return -1;
    xring_buck_compute_policy(true, 4250u, 3020, false, 0u, 0u, 3000u, 0u, false, &t);
    if (!t.chg_enable || t.vindpm_mv != 4400u) return -1;
    xring_buck_compute_policy(true, 4350u, 3020, false, 0u, 0u, 3000u, 0u, false, &t);
    if (!t.chg_enable || t.vindpm_mv != 4500u) return -1;
    passed++;

    /* 2. Passive Rp=1.5A (1500/2000mA) + legacy SDP strict 500mA/500mA/4500mV */
    xring_buck_compute_policy(true, 3900u, 3000, false, 0u, 0u, 1500u, 0u, false, &t);
    if (!t.chg_enable || t.iindpm_ma != 1500u || t.ichg_ma != 2000u || t.vindpm_mv != 4300u) return -2;
    xring_buck_compute_policy(true, 3800u, 3000, false, 0u, 0u, 500u, 0u, false, &t);
    if (!t.chg_enable || t.iindpm_ma != 500u || t.ichg_ma != 500u || t.vindpm_mv != 4500u) return -2;
    passed++;

    /* 3. 50mV step-down hysteresis + immediate step-up + band-exit bypass */
    if (xring_buck_v22_apply_vindpm_hyst(4160u, 4400u, 4300u) != 4400u ||
        xring_buck_v22_apply_vindpm_hyst(4140u, 4300u, 4400u) != 4400u ||
        xring_buck_v22_apply_vindpm_hyst(4100u, 4300u, 4400u) != 4300u ||
        xring_buck_v22_apply_vindpm_hyst(4280u, 4400u, 4500u) != 4500u ||
        xring_buck_v22_apply_vindpm_hyst(4250u, 4400u, 4500u) != 4400u ||
        xring_buck_v22_apply_vindpm_hyst(4140u, 4300u, 8200u) != 4300u) {
        return -3;
    }
    passed++;

    /* 4. fc.usb_opt=0 legacy fallback + PD 5V adaptive + PD 9V untouched */
    xring_buck_compute_policy_ex(true, 4073u, 3020, false, 0u, 0u, 3000u, 0u, false, false, &t);
    if (!t.chg_enable || t.iindpm_ma != 1500u || t.ichg_ma != 1800u || t.vindpm_mv != 4600u) return -4;
    xring_buck_compute_policy(true, 3950u, 3000, true, 5000u, 3000u, 3000u, 0u, false, &t);
    if (!t.chg_enable || t.iindpm_ma != 3000u || t.ichg_ma != 3000u || t.vindpm_mv != 4300u) return -4;
    xring_buck_compute_policy(true, 3950u, 3000, true, 9000u, 3000u, 3000u, 0u, false, &t);
    if (!t.chg_enable || t.iindpm_ma != 2500u || t.ichg_ma != 3600u || t.vindpm_mv != 8200u) return -4;
    passed++;

    /* 5. Hard safety stops remain absolute under v2.2 */
    xring_buck_compute_policy(true, 4550u, 3000, false, 0u, 0u, 3000u, 0u, false, &t);
    if (t.chg_enable || t.reason != XRING_BUCK_REASON_VBAT_OVP_STOP) return -5;
    xring_buck_compute_policy(true, 4000u, 5500, false, 0u, 0u, 3000u, 0u, false, &t);
    if (t.chg_enable || t.reason != XRING_BUCK_REASON_TEMP_HOT_STOP) return -5;
    xring_buck_compute_policy(true, 4000u, 3000, false, 0u, 0u, 3000u, 3u, false, &t);
    if (t.chg_enable || t.reason != XRING_BUCK_REASON_I2C_ERR_STOP) return -5;
    passed++;

    /* 6. REG 0x33 decoder & REG 0x43 STAT2 masks */
    if (xring_sc6601a_decode_vindpm_mv(xring_sc6601a_encode_vindpm(4300u, 0x20u)) != 4300u ||
        xring_sc6601a_decode_vindpm_vbat_trk(0x23u) != 1u ||
        xring_sc6601a_decode_vindpm_mv(0x0Au) != 8200u ||
        XRING_SC_REG_CHG_INT_STAT2 != 0x43u) {
        return -6;
    }
    passed++;

    if (out_passed != NULL) *out_passed = passed;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_BUCK_CTRL_CORE_H */
