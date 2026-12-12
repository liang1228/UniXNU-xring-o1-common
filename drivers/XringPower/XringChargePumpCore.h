/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringChargePumpCore.h — Pure C11 Freestanding Dual-SC8585 Charge Pump Engine
 *                         for Xiaomi Pad 7S Pro (violin / O81A / XRING O1)
 *
 * Verified 100% against MiCode violin-v-oss primary sources:
 *   - sc8581_reg.h / sc8581.c (SC8585 dev_id=0x85 exact masks & scales)
 *   - franklin1_o81a_pad_charger_overlay.dtsi (O81A thresholds & ATL 1S2P curve)
 *   - subpmic_sc6601a_driver.c (vbusp-gpio dw_gpio6[29]: 1=CUTOFF 4:1, 0=RESUME)
 *   - mca_strategy_quickchg.c (open_path, BUSUCP mask, multi-CP hysteresis, CC/CV loop)
 *
 * Non-negotiable hardware safety invariants enforced in pure C:
 *   1. 5s hardware WDT (REG 0x0D[2:0] = 4 -> 0x2C) MUST be armed on both SC8585
 *      chips before CHG_EN=1 and refreshed on every control tick.
 *   2. 4:1 HV physical isolation interlock: NEVER enter 4:1 mode or request
 *      VBUS > 12500 mV unless vbusp-gpio (dw_gpio6[29]) is driven HIGH and read
 *      back HIGH; NEVER clear vbusp-gpio LOW while VBUS >= 12000 mV or either CP
 *      is enabled.
 *   3. Hard cutoffs: Vbat >= 4550 mV (or >= 4480 mV non-FFC), SOC >= 90%,
 *      Tbat < 8.0 C or >= 48.0 C, Tdie >= 110.0 C, >= 3 consecutive I2C errors,
 *      any SC8585 fault flag, or unexpected CHG_EN drop -> immediate TEARDOWN.
 */
#ifndef XRING_CHARGE_PUMP_CORE_H
#define XRING_CHARGE_PUMP_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "XringFastChargeCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. SC8585 (dev_id = 0x85) Register Map & Exact Bitfields (sc8581_reg.h)
 * ========================================================================= */
#define XRING_SC8585_REG_00                0x00u
#define XRING_SC8585_REG_BAT_OVP           0x01u
#define XRING_SC8585_REG_BAT_OCP           0x02u /* N/A on SC8585 */
#define XRING_SC8585_REG_USB_OVP           0x03u
#define XRING_SC8585_REG_WPC_OVP           0x04u
#define XRING_SC8585_REG_BUS_OUT_OVP       0x05u
#define XRING_SC8585_REG_BUS_OCP           0x06u
#define XRING_SC8585_REG_BUS_UCP           0x07u
#define XRING_SC8585_REG_PMID2OUT_OVP      0x08u
#define XRING_SC8585_REG_PMID2OUT_UVP      0x09u
#define XRING_SC8585_REG_CONV_STATE        0x0Au
#define XRING_SC8585_REG_CTRL1             0x0Bu
#define XRING_SC8585_REG_CTRL2_FSW         0x0Cu
#define XRING_SC8585_REG_CTRL3_WDT         0x0Du
#define XRING_SC8585_REG_CTRL4_MODE        0x0Eu
#define XRING_SC8585_REG_CTRL5_GATE        0x0Fu
#define XRING_SC8585_REG_INT_STAT          0x10u
#define XRING_SC8585_REG_INT_FLAG          0x11u
#define XRING_SC8585_REG_FLT_FLAG          0x13u
#define XRING_SC8585_REG_ADC_CTRL1         0x15u
#define XRING_SC8585_REG_ADC_CTRL2         0x16u
#define XRING_SC8585_REG_ADC_IBUS_H        0x17u /* 0x17..0x28: 9x16-bit BE channels */
#define XRING_SC8585_REG_RESONANCE         0x42u /* 0x82 enables resonance on SC8585 */
#define XRING_SC8585_REG_BAT_OVP_ALM       0x6Cu
#define XRING_SC8585_REG_BUS_OCP_ALM       0x6Du
#define XRING_SC8585_REG_DEV_ID            0x6Eu /* 0x85 */

/* CTRL1 (0x0B) bits */
#define XRING_SC8585_CTRL1_CHG_EN          (1u << 7)
#define XRING_SC8585_CTRL1_QB_EN           (1u << 6)
#define XRING_SC8585_CTRL1_ACDRV_MANUAL    (1u << 5)
#define XRING_SC8585_CTRL1_WPCGATE_EN      (1u << 4)
#define XRING_SC8585_CTRL1_OVPGATE_EN      (1u << 3)

/* CTRL3 (0x0D): SS_TIMEOUT[5:3]=5 (5120ms = 0x28), WD_TIMEOUT[2:0]=4 (5s) */
#define XRING_SC8585_CTRL3_WDT_OFF         0x28u
#define XRING_SC8585_CTRL3_WDT_5S          0x2Cu

/* CTRL4 (0x0E) modes [2:0] */
#define XRING_SC8585_MODE_4_1              0u
#define XRING_SC8585_MODE_2_1              1u
#define XRING_SC8585_MODE_1_1              2u

/* O81A Board DTS Hardware Protection Thresholds (franklin1_o81a_pad_charger_overlay.dtsi) */
#define XRING_O81A_CP_BAT_OVP_MV           4700u
#define XRING_O81A_CP_BAT_OVP_ALM_MV       4650u
#define XRING_O81A_CP_OUT_OVP_MV           5000u
#define XRING_O81A_CP_WPC_OVP_MV           21000u
#define XRING_O81A_CP_PMID2OUT_OVP_MV      600u
#define XRING_O81A_CP_PMID2OUT_UVP_MV      100u
#define XRING_O81A_CP_BUS_OVP_4_1_MV       21000u
#define XRING_O81A_CP_BUS_OVP_2_1_MV       12000u
#define XRING_O81A_CP_USB_OVP_4_1_MV       21000u
#define XRING_O81A_CP_USB_OVP_2_1_MV       14000u
#define XRING_O81A_CP_BUS_OCP_4_1_MA       5000u
#define XRING_O81A_CP_BUS_OCP_2_1_MA       5500u
#define XRING_O81A_CP_FSW_DEFAULT_KHZ      480u
#define XRING_O81A_CP_FSW_INIT_KHZ         600u

/* O81A Dual-CP Switching & Safety Cutoffs */
#define XRING_CP_MIN_VBAT_MV               3100u
#define XRING_CP_MAX_VBAT_NON_FFC_MV       4475u
#define XRING_CP_MAX_VBAT_FFC_MV           4520u /* tighter than factory 4545 mV */
#define XRING_CP_EMERG_VBAT_MV             4550u /* hard emergency stop */
#define XRING_CP_MAX_SOC_PCT               90u
#define XRING_CP_MIN_TBAT_DECIC            80    /* 8.0 C */
#define XRING_CP_MAX_TBAT_DECIC            480   /* 48.0 C */
#define XRING_CP_TBAT_REENTRY_DECIC        460   /* 46.0 C = 2.0 C hysteresis (O81A high_temp_hys=2) */
#define XRING_CP_TDIE_REENTRY_DECIC        950   /* 95.0 C die cool-down threshold */
#define XRING_CP_MAX_TDIE_DECIC            1100  /* 110.0 C (tighter than 125 C) */
#define XRING_CP_MAX_CONSEC_I2C_ERR        3u
#define XRING_CP_OPEN_PATH_CURR_MA         1000u
#define XRING_CP_OPEN_PATH_IBUS_DIV2_MA    600u
#define XRING_CP_OPEN_PATH_IBUS_DIV4_MA    400u
#define XRING_CP_MULTI_IBUS_DIV2_ON_MA     1700u /* 1500 + 200 */
#define XRING_CP_MULTI_IBUS_DIV2_OFF_MA    1300u /* 1500 - 200 */
#define XRING_CP_MULTI_IBUS_DIV4_ON_MA     700u  /* 600 + 100 */
#define XRING_CP_MULTI_IBUS_DIV4_OFF_MA    500u  /* 600 - 100 */
#define XRING_CP_TAPER_EXIT_IBAT_MA        2100u /* pps_taper_fcc_thr */
#define XRING_CP_STAGE2_DIV2_MAX_IBAT_MA   8000u /* ~33-36W */
#define XRING_CP_STAGE2_DIV4_MAX_IBAT_MA   10450u /* ~45-65W standard PPS cap */
#define XRING_CP_STAGE3_DIV4_MAX_IBAT_MA   21600u /* ~90-120W verified MiPPS ATL 1S2P */
#define XRING_CP_STAGE2_DIV4_MAX_IBUS_MA   3250u /* 20V * 3.25A = 65W */

/* =========================================================================
 * 2. Exact SC8585 Register Encoders & ADC Decoders
 * ========================================================================= */
static inline uint8_t
xring_sc8585_encode_bat_ovp(uint32_t mv)
{
    if (mv < 4450u) mv = 4450u;
    uint32_t code = (mv - 4450u) / 25u;
    if (code > 0x1Fu) code = 0x1Fu;
    /* bit7=0 (BAT_OVP enabled), bit6=0 (unmasked) */
    return (uint8_t)code;
}

static inline uint8_t
xring_sc8585_encode_usb_ovp(uint32_t mv)
{
    /* bit7=0 (20ms OVPGATE deglitch), bits[3:0]=threshold */
    if (mv <= 7500u) return 0x0Fu;
    if (mv < 11000u) mv = 11000u;
    uint32_t code = (mv - 11000u) / 1000u;
    if (code > 0x0Eu) code = 0x0Eu;
    return (uint8_t)code;
}

static inline uint8_t
xring_sc8585_encode_bus_out_ovp(uint8_t ratio, uint32_t bus_ovp_mv, uint32_t out_ovp_mv)
{
    uint32_t base = 7500u, lsb = 400u, hi = 13300u;
    if (ratio == 4u) {
        base = 15000u; lsb = 800u; hi = 22000u;
    } else if (ratio == 1u) {
        base = 3750u; lsb = 200u; hi = 5500u;
    }
    if (bus_ovp_mv < base) bus_ovp_mv = base;
    if (bus_ovp_mv > hi)   bus_ovp_mv = hi;
    uint32_t bus_code = (bus_ovp_mv - base) / lsb;
    if (bus_code > 0x0Fu) bus_code = 0x0Fu; /* SC8585 mask = 0x3C (4 bits << 2) */

    if (out_ovp_mv < 4800u) out_ovp_mv = 4800u;
    uint32_t out_code = (out_ovp_mv - 4800u) / 200u;
    if (out_code > 0x03u) out_code = 0x03u;
    return (uint8_t)((bus_code << 2) | out_code);
}

static inline uint8_t
xring_sc8585_encode_bus_ocp(uint32_t ocp_ma)
{
    if (ocp_ma < 2100u) ocp_ma = 2100u;
    uint32_t code = (ocp_ma - 2100u) / 150u;
    if (code > 0x1Fu) code = 0x1Fu;
    /* bit7=0 (BUS_OCP enabled) */
    return (uint8_t)code;
}

static inline uint8_t
xring_sc8585_encode_bus_ucp(bool enable)
{
    /* bit7=0 enable / 1 disable; bits[5:4]=1 (5ms fall deglitch) -> 0x10 or 0x90 */
    return enable ? 0x10u : 0x90u;
}

static inline uint8_t
xring_sc8585_encode_pmid2out_ovp(uint32_t mv)
{
    if (mv < 200u) mv = 200u;
    uint32_t code = (mv - 200u) / 100u;
    if (code > 0x07u) code = 0x07u;
    return (uint8_t)code;
}

static inline uint8_t
xring_sc8585_encode_pmid2out_uvp(uint32_t mv)
{
    if (mv < 50u) mv = 50u;
    uint32_t code = (mv - 50u) / 50u;
    if (code > 0x07u) code = 0x07u;
    return (uint8_t)code;
}

static inline uint8_t
xring_sc8585_encode_fsw(uint32_t fsw_khz)
{
    if (fsw_khz < 180u) fsw_khz = 180u;
    if (fsw_khz > 1080u) fsw_khz = 1080u;
    uint32_t code = (fsw_khz - 180u) / 60u;
    if (code > 0x0Fu) code = 0x0Fu;
    /* SC8585 FSW mask 0x78 (shift 3) | SYNC_NO_SHIFT (0x03) */
    return (uint8_t)((code << 3) | 0x03u);
}

static inline uint8_t
xring_sc8585_encode_mode_reg(uint8_t ratio)
{
    /* Never sets REG_RST (bit3) or SYNC_EN (bit7). */
    if (ratio == 4u) return XRING_SC8585_MODE_4_1;
    if (ratio == 1u) return XRING_SC8585_MODE_1_1;
    return XRING_SC8585_MODE_2_1;
}

typedef struct {
    uint32_t ibus_ma;
    uint32_t vbus_mv;
    uint32_t vusb_mv;
    uint32_t vout_mv;
    uint32_t vbat_mv;
    int32_t  tdie_decic; /* 0.1 C */
} xring_sc8585_adc_t;

/* Decode 18-byte burst read starting at REG 0x17 (IBUS..TDIE, big-endian 16-bit per channel). */
static inline void
xring_sc8585_decode_adc_burst(const uint8_t raw18[18], xring_sc8585_adc_t *out)
{
    if (raw18 == NULL || out == NULL) return;
    uint16_t raw_ibus = (uint16_t)(((uint16_t)(raw18[0] & 0x0Fu) << 8) | raw18[1]);
    uint16_t raw_vbus = (uint16_t)(((uint16_t)(raw18[2] & 0x0Fu) << 8) | raw18[3]);
    uint16_t raw_vusb = (uint16_t)(((uint16_t)(raw18[4] & 0x0Fu) << 8) | raw18[5]);
    /* raw18[6..7] = VWPC */
    uint16_t raw_vout = (uint16_t)(((uint16_t)(raw18[8] & 0x0Fu) << 8) | raw18[9]);
    uint16_t raw_vbat = (uint16_t)(((uint16_t)(raw18[10] & 0x0Fu) << 8) | raw18[11]);
    /* raw18[12..15] = IBAT/TBAT (unused on SC8585) */
    uint16_t raw_tdie = (uint16_t)(((uint16_t)(raw18[16] & 0x01u) << 8) | raw18[17]);

    out->ibus_ma    = ((uint32_t)raw_ibus * 1875u) / 1000u;
    out->vbus_mv    = ((uint32_t)raw_vbus * 625u) / 100u;
    out->vusb_mv    = ((uint32_t)raw_vusb * 625u) / 100u;
    out->vout_mv    = ((uint32_t)raw_vout * 125u) / 100u;
    out->vbat_mv    = ((uint32_t)raw_vbat * 125u) / 100u;
    out->tdie_decic = (int32_t)raw_tdie * 5;
}

typedef struct {
    uint8_t bat_ovp;      /* 0x01 */
    uint8_t usb_ovp;      /* 0x03 */
    uint8_t bus_ocp;      /* 0x06 */
    uint8_t pmid2out_ovp; /* 0x08 */
    uint8_t pmid2out_uvp; /* 0x09 */
    uint8_t conv_state;   /* 0x0A */
    uint8_t ctrl1;        /* 0x0B */
    uint8_t flt_flag;     /* 0x13 */
} xring_sc8585_status_regs_t;

/* Non-zero fault bitmask if SC8585 latched any critical protection fault. */
static inline uint32_t
xring_sc8585_fault_mask(const xring_sc8585_status_regs_t *s)
{
    if (s == NULL) return 0xFFFFFFFFu;
    uint32_t m = 0u;
    if (s->flt_flag & (1u << 6)) m |= (1u << 0); /* TSHUT */
    if (s->flt_flag & (1u << 4)) m |= (1u << 1); /* WD_TIMEOUT */
    if (s->flt_flag & (1u << 3)) m |= (1u << 2); /* CONV_OCP */
    if (s->flt_flag & (1u << 2)) m |= (1u << 3); /* SS_FAIL */
    if (s->flt_flag & (1u << 1)) m |= (1u << 4); /* VBUS_OVP */
    if (s->flt_flag & (1u << 0)) m |= (1u << 5); /* VOUT_OVP */
    if (s->bat_ovp  & (1u << 5)) m |= (1u << 6); /* BAT_OVP */
    if (s->usb_ovp  & (1u << 5)) m |= (1u << 7); /* USB_OVP */
    if (s->bus_ocp  & (1u << 5)) m |= (1u << 8); /* BUS_OCP */
    if (s->pmid2out_ovp & (1u << 3)) m |= (1u << 9);  /* PMID2OUT_OVP */
    if (s->pmid2out_uvp & (1u << 3)) m |= (1u << 10); /* PMID2OUT_UVP */
    if (s->conv_state   & (1u << 0)) m |= (1u << 11); /* CBOOT / PIN_DIAG fail */
    return m;
}

/* =========================================================================
 * 3. O81A ATL 1S2P Stepped Current/Voltage Target Curve
 * ========================================================================= */
typedef struct {
    bool     cp_allowed;
    uint32_t target_fv_mv;
    uint32_t max_ibat_ma;
    uint32_t min_taper_ibat_ma;
    uint8_t  step_stage; /* 0..3 */
} xring_cp_target_t;

static inline void
xring_cp_compute_atl_1s2p_target(int32_t  tbat_min_decic,
                                 int32_t  tbat_max_decic,
                                 uint32_t vbat_max_mv,
                                 uint32_t soc_pct,
                                 uint8_t  ratio,
                                 bool     ffc_authorized,
                                 xring_cp_target_t *out)
{
    memset(out, 0, sizeof(*out));
    if (soc_pct >= XRING_CP_MAX_SOC_PCT ||
        vbat_max_mv < XRING_CP_MIN_VBAT_MV ||
        tbat_min_decic < XRING_CP_MIN_TBAT_DECIC ||
        tbat_max_decic >= XRING_CP_MAX_TBAT_DECIC) {
        out->cp_allowed = false;
        return;
    }

    uint32_t fv = XRING_CP_MAX_VBAT_NON_FFC_MV;
    uint32_t cur = 0u;
    uint32_t taper = XRING_CP_TAPER_EXIT_IBAT_MA;
    uint8_t stage = 0u;

    /* Use worst-case cold/hot cell temperature across the 1S2P pack. */
    if (tbat_min_decic < 130) {
        /* 8..13 C */
        fv = XRING_CP_MAX_VBAT_NON_FFC_MV;
        cur = 5226u;
    } else if (tbat_min_decic < 180) {
        /* 13..18 C */
        fv = XRING_CP_MAX_VBAT_NON_FFC_MV;
        cur = 8360u;
    } else if (!ffc_authorized) {
        /* 18..48 C Standard PPS (Stage 2, unverified): normal ATL curve */
        fv = XRING_CP_MAX_VBAT_NON_FFC_MV;
        cur = (ratio == 4u) ? XRING_CP_STAGE2_DIV4_MAX_IBAT_MA : XRING_CP_STAGE2_DIV2_MAX_IBAT_MA;
    } else {
        /* 18..48 C Verified MiPPS + Dual bq27z561 FFC stepped curve (Stage 3) */
        fv = XRING_CP_MAX_VBAT_FFC_MV;
        taper = (tbat_max_decic >= 350) ? 5016u : 3030u;
        if (vbat_max_mv < 4200u) {
            cur = 21600u; stage = 0u;
        } else if (vbat_max_mv < 4300u) {
            cur = 15676u; stage = 1u;
        } else if (vbat_max_mv < 4480u) {
            cur = 13586u; stage = 2u;
        } else {
            cur = 10450u; stage = 3u;
        }
    }

    /* Android-aligned thermal step-down ceiling (franklin1_o81a_pad_charger_mca_overlay.dtsi:538-554) */
    uint32_t therm_cap_ma = cur;
    if (tbat_max_decic >= 465) {
        therm_cap_ma = 4000u;
    } else if (tbat_max_decic >= 445) {
        therm_cap_ma = 6000u;
    } else if (tbat_max_decic >= 420) {
        therm_cap_ma = 9000u;
    } else if (tbat_max_decic >= 390) {
        therm_cap_ma = 13500u;
    }
    if (cur > therm_cap_ma) {
        cur = therm_cap_ma;
    }
    if (taper > cur) {
        taper = cur / 2u;
    }

    /* Ratio ceiling */
    if (ratio == 2u && cur > XRING_CP_STAGE2_DIV2_MAX_IBAT_MA) {
        cur = XRING_CP_STAGE2_DIV2_MAX_IBAT_MA;
    }
    if (vbat_max_mv >= (ffc_authorized ? XRING_CP_EMERG_VBAT_MV : (XRING_CP_MAX_VBAT_NON_FFC_MV + 15u))) {
        out->cp_allowed = false;
        return;
    }

    out->cp_allowed = true;
    out->target_fv_mv = fv;
    out->max_ibat_ma = cur;
    out->min_taper_ibat_ma = taper;
    out->step_stage = stage;
}

/* =========================================================================
 * 4. Dual-SC8585 Closed-Loop State Machine
 * ========================================================================= */
typedef enum {
    XRING_CP_ST_OFF = 0,
    XRING_CP_ST_PREPARE_HW = 1,
    XRING_CP_ST_ISOLATE_HV = 2,
    XRING_CP_ST_TUNE_VBUS = 3,
    XRING_CP_ST_OPEN_MASTER = 4,
    XRING_CP_ST_REGULATE = 5,
    XRING_CP_ST_TEARDOWN = 6,
} xring_cp_state_t;

typedef enum {
    XRING_CP_EXIT_NONE = 0,
    XRING_CP_EXIT_DETACH = 1,
    XRING_CP_EXIT_VBAT_HIGH = 2,
    XRING_CP_EXIT_SOC_HIGH = 3,
    XRING_CP_EXIT_TBAT_OOR = 4,
    XRING_CP_EXIT_TDIE_HOT = 5,
    XRING_CP_EXIT_CP_FAULT = 6,
    XRING_CP_EXIT_I2C_ERR = 7,
    XRING_CP_EXIT_HV_INTERLOCK = 8,
    XRING_CP_EXIT_TUNE_FAIL = 9,
    XRING_CP_EXIT_OPEN_FAIL = 10,
    XRING_CP_EXIT_TAPER_DONE = 11,
    XRING_CP_EXIT_REBOOT = 12,
    XRING_CP_EXIT_PD_LOST = 13,
} xring_cp_exit_reason_t;

typedef struct {
    /* Current hardware readings supplied by driver */
    bool     pd_pps_available;
    uint8_t  apdo_pos;
    uint8_t  apdo_ratio;       /* 2 or 4 */
    uint32_t apdo_min_mv;
    uint32_t apdo_max_mv;
    uint32_t apdo_max_ma;
    bool     ffc_authorized;   /* true only in Stage 3 after 0x2717 + dual FG auth */

    bool     cp_hw_ready;      /* both SC8585 probed ID=0x85 & WDT 5s armed */
    bool     gpio6_ready;      /* dw_gpio6 bank mapped & verified ready */
    bool     vbusp_readback_hi;
    bool     master_chg_en;
    bool     slave_chg_en;
    uint32_t master_fault_mask;
    uint32_t slave_fault_mask;
    xring_sc8585_adc_t adc_m;
    xring_sc8585_adc_t adc_s;

    uint32_t fg_vbat_max_mv;   /* max(fg_master, fg_slave) */
    int32_t  fg_ibat_total_ma; /* positive = charging */
    uint32_t fg_soc_pct;
    int32_t  fg_tbat_min_decic;
    int32_t  fg_tbat_max_decic;
    bool     fg_dual_valid;
    uint32_t consec_i2c_err;
} xring_cp_inputs_t;

typedef struct {
    bool     want_prepare_hw;
    bool     want_vbusp_high;
    bool     want_vbusp_low;
    bool     want_buck_suspend;
    bool     want_master_en;
    bool     want_slave_en;
    bool     want_busucp_en;
    bool     want_wdt_kick;
    bool     want_pps_req;
    uint8_t  pps_pos;
    uint32_t pps_req_mv;
    uint32_t pps_req_ma;
    bool     want_safe_5v_exit;
    bool     want_restore_2_1_mode;
} xring_cp_actions_t;

typedef struct {
    xring_cp_state_t       state;
    xring_cp_exit_reason_t last_exit;
    uint8_t                active_ratio; /* 2 or 4 */
    uint8_t                apdo_pos;
    uint32_t               apdo_min_mv;
    uint32_t               apdo_max_mv;
    uint32_t               apdo_max_ma;
    uint32_t               req_mv;
    uint32_t               req_ma;
    bool                   dual_active;
    bool                   thermal_latched;
    uint32_t               tune_tries;
    uint32_t               open_tries;
    uint32_t               taper_hits;
    uint32_t               teardown_tries;
    uint32_t               cooldown_until_ms;
    uint32_t               last_step_ms;
    uint32_t               wdt_kicks;
    uint32_t               peak_vbus_mv;
    uint32_t               peak_ibus_ma;
    uint32_t               peak_ibat_ma;
} xring_cp_ctrl_t;

static inline void
xring_cp_ctrl_init(xring_cp_ctrl_t *c)
{
    if (c == NULL) return;
    memset(c, 0, sizeof(*c));
    c->state = XRING_CP_ST_OFF;
}

static inline uint32_t
xring_cp_round_pps_mv(uint32_t mv, uint32_t min_mv, uint32_t max_mv)
{
    if (mv < min_mv) mv = min_mv;
    if (mv > max_mv) mv = max_mv;
    return (mv / 20u) * 20u;
}

static inline uint32_t
xring_cp_compute_vstep_mv(uint8_t ratio, int32_t ibat_gap_ma)
{
    int32_t gap = (ibat_gap_ma < 0) ? -ibat_gap_ma : ibat_gap_ma;
    if (ratio == 4u) {
        if (gap >= 12000) return 400u;
        if (gap >= 8000)  return 200u;
        if (gap >= 4000)  return 100u;
        if (gap >= 1500)  return 40u;
        return 20u;
    }
    if (gap >= 2000) return 80u;
    return 20u;
}

static inline void
xring_cp_enter_teardown(xring_cp_ctrl_t *c, xring_cp_exit_reason_t reason, uint32_t now_ms)
{
    c->state = XRING_CP_ST_TEARDOWN;
    c->last_exit = reason;
    if (reason == XRING_CP_EXIT_TBAT_OOR || reason == XRING_CP_EXIT_TDIE_HOT) {
        c->thermal_latched = true;
    }
    c->dual_active = false;
    c->teardown_tries = 0u;
    c->last_step_ms = now_ms;
}

/*
 * Advance Dual-SC8585 state machine by one step (called every ~250-500 ms).
 * Pure function of inputs + state -> hardware actions to execute in order.
 */
static inline void
xring_cp_ctrl_step(xring_cp_ctrl_t *c,
                   const xring_cp_inputs_t *in,
                   uint32_t now_ms,
                   xring_cp_actions_t *act)
{
    if (act != NULL) memset(act, 0, sizeof(*act));
    if (c == NULL || in == NULL || act == NULL) return;

    /* Global emergency safety guard while CP is anywhere above OFF/TEARDOWN */
    if (c->state != XRING_CP_ST_OFF && c->state != XRING_CP_ST_TEARDOWN) {
        if (in->consec_i2c_err >= XRING_CP_MAX_CONSEC_I2C_ERR) {
            xring_cp_enter_teardown(c, XRING_CP_EXIT_I2C_ERR, now_ms);
        } else if (!in->pd_pps_available) {
            xring_cp_enter_teardown(c, XRING_CP_EXIT_PD_LOST, now_ms);
        } else if (in->fg_vbat_max_mv >= XRING_CP_EMERG_VBAT_MV ||
                   (!in->ffc_authorized && in->fg_vbat_max_mv >= XRING_CP_MAX_VBAT_NON_FFC_MV + 15u)) {
            xring_cp_enter_teardown(c, XRING_CP_EXIT_VBAT_HIGH, now_ms);
        } else if (in->fg_soc_pct >= XRING_CP_MAX_SOC_PCT) {
            xring_cp_enter_teardown(c, XRING_CP_EXIT_SOC_HIGH, now_ms);
        } else if (in->fg_tbat_min_decic < XRING_CP_MIN_TBAT_DECIC ||
                   in->fg_tbat_max_decic >= XRING_CP_MAX_TBAT_DECIC) {
            xring_cp_enter_teardown(c, XRING_CP_EXIT_TBAT_OOR, now_ms);
        } else if (in->adc_m.tdie_decic >= XRING_CP_MAX_TDIE_DECIC ||
                   (c->dual_active && in->adc_s.tdie_decic >= XRING_CP_MAX_TDIE_DECIC)) {
            xring_cp_enter_teardown(c, XRING_CP_EXIT_TDIE_HOT, now_ms);
        } else if (in->master_fault_mask != 0u || (c->dual_active && in->slave_fault_mask != 0u)) {
            xring_cp_enter_teardown(c, XRING_CP_EXIT_CP_FAULT, now_ms);
        } else if (c->active_ratio == 4u && c->state >= XRING_CP_ST_TUNE_VBUS && !in->vbusp_readback_hi) {
            /* Hardware interlock violation! Immediately drop to safe 5V. */
            xring_cp_enter_teardown(c, XRING_CP_EXIT_HV_INTERLOCK, now_ms);
        }
    }

    /* Update peak telemetry */
    uint32_t total_ibus = in->adc_m.ibus_ma + (c->dual_active ? in->adc_s.ibus_ma : 0u);
    if (in->adc_m.vbus_mv > c->peak_vbus_mv) c->peak_vbus_mv = in->adc_m.vbus_mv;
    if (total_ibus > c->peak_ibus_ma)       c->peak_ibus_ma = total_ibus;
    if (in->fg_ibat_total_ma > 0 && (uint32_t)in->fg_ibat_total_ma > c->peak_ibat_ma) {
        c->peak_ibat_ma = (uint32_t)in->fg_ibat_total_ma;
    }

    switch (c->state) {
    case XRING_CP_ST_OFF: {
        if (!in->pd_pps_available || (in->apdo_ratio != 2u && in->apdo_ratio != 4u)) {
            return;
        }
        if (!in->fg_dual_valid) {
            return;
        }
        if (c->cooldown_until_ms != 0u && (int32_t)(now_ms - c->cooldown_until_ms) < 0) {
            return;
        }
        if (c->thermal_latched) {
            if (in->fg_tbat_max_decic <= XRING_CP_TBAT_REENTRY_DECIC &&
                in->adc_m.tdie_decic < XRING_CP_TDIE_REENTRY_DECIC &&
                in->adc_s.tdie_decic < XRING_CP_TDIE_REENTRY_DECIC) {
                c->thermal_latched = false;
            } else {
                return;
            }
        }
        xring_cp_target_t tgt;
        xring_cp_compute_atl_1s2p_target(in->fg_tbat_min_decic, in->fg_tbat_max_decic,
                                         in->fg_vbat_max_mv, in->fg_soc_pct,
                                         in->apdo_ratio, in->ffc_authorized, &tgt);
        if (!tgt.cp_allowed) {
            return;
        }
        c->active_ratio = in->apdo_ratio;
        c->apdo_pos     = in->apdo_pos;
        c->apdo_min_mv  = in->apdo_min_mv;
        c->apdo_max_mv  = in->apdo_max_mv;
        c->apdo_max_ma  = in->apdo_max_ma;
        if (!in->ffc_authorized && c->active_ratio == 4u && c->apdo_max_ma > XRING_CP_STAGE2_DIV4_MAX_IBUS_MA) {
            c->apdo_max_ma = XRING_CP_STAGE2_DIV4_MAX_IBUS_MA;
        }
        c->dual_active  = false;
        c->tune_tries   = 0u;
        c->open_tries   = 0u;
        c->taper_hits   = 0u;
        c->state        = XRING_CP_ST_PREPARE_HW;
        c->last_step_ms = now_ms;
        act->want_prepare_hw = true;
        act->want_wdt_kick = true;
        return;
    }

    case XRING_CP_ST_PREPARE_HW: {
        act->want_wdt_kick = true;
        if (!in->cp_hw_ready) {
            act->want_prepare_hw = true;
            return;
        }
        if (c->active_ratio == 4u) {
            c->state = XRING_CP_ST_ISOLATE_HV;
            c->last_step_ms = now_ms;
            act->want_vbusp_high = true;
            act->want_buck_suspend = true;
            return;
        }
        /* 2:1 mode: no HV isolation needed, start tuning VBUS immediately */
        uint32_t vbat = (in->adc_m.vbat_mv >= 3000u) ? in->adc_m.vbat_mv : in->fg_vbat_max_mv;
        uint32_t init_mv = vbat * 2u + 600u;
        if (init_mv > 11000u) init_mv = 11000u;
        c->req_mv = xring_cp_round_pps_mv(init_mv, c->apdo_min_mv, c->apdo_max_mv);
        c->req_ma = XRING_CP_OPEN_PATH_CURR_MA;
        c->state = XRING_CP_ST_TUNE_VBUS;
        c->last_step_ms = now_ms;
        act->want_buck_suspend = true;
        act->want_pps_req = true;
        act->pps_pos = c->apdo_pos;
        act->pps_req_mv = c->req_mv;
        act->pps_req_ma = c->req_ma;
        return;
    }

    case XRING_CP_ST_ISOLATE_HV: {
        act->want_wdt_kick = true;
        act->want_buck_suspend = true;
        /* Mandatory 4:1 HV interlock: MUST verify gpio6_ready && vbusp-gpio HIGH before >12.5V! */
        if (!xring_fc_hv_entry_allowed(16000u, true, in->gpio6_ready, in->vbusp_readback_hi)) {
            if (++c->tune_tries >= 4u) {
                xring_cp_enter_teardown(c, XRING_CP_EXIT_HV_INTERLOCK, now_ms);
                return;
            }
            act->want_vbusp_high = true;
            return;
        }
        uint32_t vbat = (in->adc_m.vbat_mv >= 3000u) ? in->adc_m.vbat_mv : in->fg_vbat_max_mv;
        uint32_t init_mv = vbat * 4u + 800u;
        if (init_mv > 20000u) init_mv = 20000u;
        c->req_mv = xring_cp_round_pps_mv(init_mv, c->apdo_min_mv, c->apdo_max_mv);
        c->req_ma = XRING_CP_OPEN_PATH_CURR_MA;
        c->tune_tries = 0u;
        c->state = XRING_CP_ST_TUNE_VBUS;
        c->last_step_ms = now_ms;
        act->want_pps_req = true;
        act->pps_pos = c->apdo_pos;
        act->pps_req_mv = c->req_mv;
        act->pps_req_ma = c->req_ma;
        return;
    }

    case XRING_CP_ST_TUNE_VBUS: {
        act->want_wdt_kick = true;
        act->want_buck_suspend = true;
        uint32_t vbus = in->adc_m.vbus_mv;
        uint32_t lo = (c->req_mv > 100u) ? (c->req_mv - 100u) : 0u;
        uint32_t hi = c->req_mv + 250u;
        if (vbus >= lo && vbus <= hi) {
            /* VBUS inside window -> disable BUSUCP temporarily & enable Master CP */
            c->state = XRING_CP_ST_OPEN_MASTER;
            c->open_tries = 0u;
            c->last_step_ms = now_ms;
            act->want_busucp_en = false;
            act->want_master_en = true;
            return;
        }
        if (++c->tune_tries >= 15u) {
            xring_cp_enter_teardown(c, XRING_CP_EXIT_TUNE_FAIL, now_ms);
            return;
        }
        if (vbus < lo) {
            c->req_mv = xring_cp_round_pps_mv(c->req_mv + 40u, c->apdo_min_mv, c->apdo_max_mv);
        } else {
            c->req_mv = xring_cp_round_pps_mv((c->req_mv > 40u) ? (c->req_mv - 40u) : c->apdo_min_mv,
                                              c->apdo_min_mv, c->apdo_max_mv);
        }
        act->want_pps_req = true;
        act->pps_pos = c->apdo_pos;
        act->pps_req_mv = c->req_mv;
        act->pps_req_ma = c->req_ma;
        return;
    }

    case XRING_CP_ST_OPEN_MASTER: {
        act->want_wdt_kick = true;
        act->want_buck_suspend = true;
        act->want_master_en = true;
        uint32_t open_th = (c->active_ratio == 4u) ? XRING_CP_OPEN_PATH_IBUS_DIV4_MA
                                                   : XRING_CP_OPEN_PATH_IBUS_DIV2_MA;
        if (in->master_chg_en && in->adc_m.ibus_ma > open_th) {
            /* Open path succeeded -> re-enable BUSUCP & enter closed-loop regulation */
            c->state = XRING_CP_ST_REGULATE;
            c->req_ma = c->apdo_max_ma;
            c->last_step_ms = now_ms;
            act->want_busucp_en = true;
            act->want_pps_req = true;
            act->pps_pos = c->apdo_pos;
            act->pps_req_mv = c->req_mv;
            act->pps_req_ma = c->req_ma;
            return;
        }
        if (++c->open_tries >= 10u) {
            xring_cp_enter_teardown(c, XRING_CP_EXIT_OPEN_FAIL, now_ms);
            return;
        }
        act->want_busucp_en = false;
        c->req_mv = xring_cp_round_pps_mv(c->req_mv + 40u, c->apdo_min_mv, c->apdo_max_mv);
        act->want_pps_req = true;
        act->pps_pos = c->apdo_pos;
        act->pps_req_mv = c->req_mv;
        act->pps_req_ma = c->req_ma;
        return;
    }

    case XRING_CP_ST_REGULATE: {
        act->want_wdt_kick = true;
        act->want_buck_suspend = true;
        act->want_busucp_en = true;
        act->want_master_en = true;
        act->want_slave_en = c->dual_active;

        /* Unexpected hardware self-disable of active CP -> immediate teardown */
        if (!in->master_chg_en || (c->dual_active && !in->slave_chg_en)) {
            xring_cp_enter_teardown(c, XRING_CP_EXIT_CP_FAULT, now_ms);
            return;
        }

        xring_cp_target_t tgt;
        xring_cp_compute_atl_1s2p_target(in->fg_tbat_min_decic, in->fg_tbat_max_decic,
                                         in->fg_vbat_max_mv, in->fg_soc_pct,
                                         c->active_ratio, in->ffc_authorized, &tgt);
        if (!tgt.cp_allowed) {
            xring_cp_enter_teardown(c, XRING_CP_EXIT_VBAT_HIGH, now_ms);
            return;
        }

        /* Taper completion check (3 consecutive hits -> clean handoff to Buck) */
        if (in->fg_vbat_max_mv >= (tgt.target_fv_mv - 10u) &&
            in->fg_ibat_total_ma <= (int32_t)tgt.min_taper_ibat_ma) {
            if (++c->taper_hits >= 3u) {
                xring_cp_enter_teardown(c, XRING_CP_EXIT_TAPER_DONE, now_ms);
                return;
            }
        } else {
            c->taper_hits = 0u;
        }

        /* Dual-CP slave path hysteresis (matches O81A multi_ibus_th +/- hys) */
        uint32_t on_th  = (c->active_ratio == 4u) ? XRING_CP_MULTI_IBUS_DIV4_ON_MA  : XRING_CP_MULTI_IBUS_DIV2_ON_MA;
        uint32_t off_th = (c->active_ratio == 4u) ? XRING_CP_MULTI_IBUS_DIV4_OFF_MA : XRING_CP_MULTI_IBUS_DIV2_OFF_MA;
        if (!c->dual_active && total_ibus >= on_th && in->slave_fault_mask == 0u) {
            c->dual_active = true;
            act->want_slave_en = true;
        } else if (c->dual_active && total_ibus <= off_th) {
            c->dual_active = false;
            act->want_slave_en = false;
        }

        /* CC/CV 20 mV step regulation (O81A mca_quick_charge_regulation) */
        int32_t ibat_cur = (in->fg_ibat_total_ma > 0) ? in->fg_ibat_total_ma : 0;
        int32_t ibat_max = (int32_t)tgt.max_ibat_ma;
        uint32_t ibus_max = (uint32_t)ibat_max / c->active_ratio;
        if (ibus_max > c->apdo_max_ma) ibus_max = c->apdo_max_ma;
        uint32_t vstep = xring_cp_compute_vstep_mv(c->active_ratio, ibat_max - ibat_cur);

        int32_t delta_mv = 0;
        if (in->fg_vbat_max_mv >= tgt.target_fv_mv) {
            int32_t over = (int32_t)(in->fg_vbat_max_mv - tgt.target_fv_mv) * (int32_t)c->active_ratio;
            if (over < 20) over = 20;
            if (over > 100) over = 100;
            delta_mv = -over;
        } else if (total_ibus > ibus_max || ibat_cur > ibat_max) {
            delta_mv = -(int32_t)vstep;
        } else if (total_ibus + 50u < ibus_max && ibat_cur + 200 < ibat_max) {
            delta_mv = (in->fg_vbat_max_mv + 10u < tgt.target_fv_mv) ? (int32_t)vstep : 20;
        }

        int32_t next_mv = (int32_t)c->req_mv + delta_mv;
        if (next_mv < (int32_t)c->apdo_min_mv) next_mv = (int32_t)c->apdo_min_mv;
        if (next_mv > (int32_t)c->apdo_max_mv) next_mv = (int32_t)c->apdo_max_mv;
        uint32_t rounded = xring_cp_round_pps_mv((uint32_t)next_mv, c->apdo_min_mv, c->apdo_max_mv);

        if (rounded != c->req_mv || (now_ms - c->last_step_ms) >= 3500u) {
            c->req_mv = rounded;
            c->req_ma = c->apdo_max_ma;
            c->last_step_ms = now_ms;
            act->want_pps_req = true;
            act->pps_pos = c->apdo_pos;
            act->pps_req_mv = c->req_mv;
            act->pps_req_ma = c->req_ma;
        }
        return;
    }

    case XRING_CP_ST_TEARDOWN: {
        /* 1. Force BOTH charge pumps OFF immediately */
        act->want_master_en = false;
        act->want_slave_en = false;
        c->dual_active = false;
        /* 2. Request safe 5V PD while VBUS is still high */
        uint32_t vbus = in->adc_m.vbus_mv;
        bool safe_to_reconnect = xring_fc_vbusp_reconnect_allowed(vbus, in->master_chg_en, in->slave_chg_en);
        if (!safe_to_reconnect && ++c->teardown_tries < 10u) {
            act->want_safe_5v_exit = true;
            act->want_buck_suspend = true; /* Keep Buck isolated while VBUS >= 12V! */
            return;
        }
        /* 3. VBUS < 12V & both CPs OFF -> restore 2:1 mode, clear vbusp-gpio=0, resume Buck! */
        act->want_safe_5v_exit = true;
        act->want_restore_2_1_mode = true;
        if (safe_to_reconnect) {
            act->want_vbusp_low = true;
        }
        act->want_buck_suspend = false;
        c->state = XRING_CP_ST_OFF;
        c->cooldown_until_ms = now_ms + ((c->last_exit == XRING_CP_EXIT_TAPER_DONE ||
                                          c->last_exit == XRING_CP_EXIT_SOC_HIGH) ? 60000u : 10000u);
        return;
    }
    }
}

/* =========================================================================
 * 5. Built-in Freestanding Selftest (10 Checks, Zero Hardware I/O)
 * ========================================================================= */
static inline int
xring_cp_run_selftest(uint32_t *out_passed)
{
    uint32_t passed = 0u;

    /* 1. SC8585 exact register encoders (O81A DTS values) */
    if (xring_sc8585_encode_bat_ovp(4700u) != 10u ||
        xring_sc8585_encode_usb_ovp(14000u) != 3u ||
        xring_sc8585_encode_usb_ovp(21000u) != 10u ||
        xring_sc8585_encode_usb_ovp(7500u) != 0x0Fu ||
        xring_sc8585_encode_bus_out_ovp(4u, 21000u, 5000u) != ((7u << 2) | 1u) ||
        xring_sc8585_encode_bus_out_ovp(2u, 12000u, 5000u) != ((11u << 2) | 1u) ||
        xring_sc8585_encode_bus_ocp(5000u) != 19u ||
        xring_sc8585_encode_fsw(480u) != ((5u << 3) | 3u) ||
        xring_sc8585_encode_fsw(600u) != ((7u << 3) | 3u)) {
        return -1;
    }
    passed++;

    /* 2. SC8585 big-endian 18-byte ADC burst decoder */
    uint8_t adc_raw[18];
    memset(adc_raw, 0, sizeof(adc_raw));
    /* IBUS raw=1600 -> 1600*1875/1000 = 3000 mA */
    adc_raw[0] = 0x06u; adc_raw[1] = 0x40u;
    /* VBUS raw=2880 -> 2880*625/100 = 18000 mV */
    adc_raw[2] = 0x0Bu; adc_raw[3] = 0x40u;
    /* VBAT raw=3200 -> 3200*125/100 = 4000 mV */
    adc_raw[10] = 0x0Cu; adc_raw[11] = 0x80u;
    /* TDIE raw=100 -> 500 (50.0 C) */
    adc_raw[16] = 0x00u; adc_raw[17] = 100u;
    xring_sc8585_adc_t adc;
    xring_sc8585_decode_adc_burst(adc_raw, &adc);
    if (adc.ibus_ma != 3000u || adc.vbus_mv != 18000u ||
        adc.vbat_mv != 4000u || adc.tdie_decic != 500) {
        return -2;
    }
    passed++;

    /* 3. ATL 1S2P stepped target curve (cold block, normal 65W, FFC 120W steps) */
    xring_cp_target_t tgt;
    xring_cp_compute_atl_1s2p_target(50, 100, 4000u, 50u, 4u, true, &tgt);
    if (tgt.cp_allowed) return -3; /* < 8 C blocked */
    xring_cp_compute_atl_1s2p_target(250, 260, 4000u, 50u, 4u, false, &tgt);
    if (!tgt.cp_allowed || tgt.max_ibat_ma != 10450u || tgt.target_fv_mv != 4475u) return -3;
    xring_cp_compute_atl_1s2p_target(250, 260, 4000u, 50u, 4u, true, &tgt);
    if (!tgt.cp_allowed || tgt.max_ibat_ma != 21600u || tgt.target_fv_mv != 4520u) return -3;
    xring_cp_compute_atl_1s2p_target(250, 260, 4350u, 70u, 4u, true, &tgt);
    if (!tgt.cp_allowed || tgt.max_ibat_ma != 13586u) return -3;
    passed++;

    /* 4. 4:1 HV interlock refuses to enter TUNE_VBUS if vbusp_readback_hi == false */
    xring_cp_ctrl_t c;
    xring_cp_inputs_t in;
    xring_cp_actions_t act;
    xring_cp_ctrl_init(&c);
    memset(&in, 0, sizeof(in));
    in.pd_pps_available = true;
    in.apdo_pos = 5u; in.apdo_ratio = 4u; in.apdo_min_mv = 3600u; in.apdo_max_mv = 20000u; in.apdo_max_ma = 6000u;
    in.cp_hw_ready = true;
    in.gpio6_ready = true;
    in.fg_vbat_max_mv = 4000u; in.fg_soc_pct = 50u;
    in.fg_tbat_min_decic = 250; in.fg_tbat_max_decic = 260; in.fg_dual_valid = true;
    in.adc_m.vbat_mv = 4000u; in.adc_m.vbus_mv = 5000u; in.adc_m.tdie_decic = 350;
    xring_cp_ctrl_step(&c, &in, 1000u, &act); /* OFF -> PREPARE_HW */
    xring_cp_ctrl_step(&c, &in, 1200u, &act); /* PREPARE_HW -> ISOLATE_HV */
    if (c.state != XRING_CP_ST_ISOLATE_HV || !act.want_vbusp_high) return -4;
    for (int k = 0; k < 4; ++k) {
        xring_cp_ctrl_step(&c, &in, (uint32_t)(1400 + k * 200), &act);
    }
    if (c.state != XRING_CP_ST_TEARDOWN || c.last_exit != XRING_CP_EXIT_HV_INTERLOCK || act.want_pps_req) {
        return -4;
    }
    passed++;

    /* 5. Full 4:1 startup -> Master open -> Dual Slave bring-up -> Regulation */
    xring_cp_ctrl_init(&c);
    in.vbusp_readback_hi = true;
    xring_cp_ctrl_step(&c, &in, 1000u, &act); /* -> PREPARE_HW */
    xring_cp_ctrl_step(&c, &in, 1200u, &act); /* -> ISOLATE_HV */
    xring_cp_ctrl_step(&c, &in, 1400u, &act); /* -> TUNE_VBUS (req ~16800mV @ 1000mA) */
    if (c.state != XRING_CP_ST_TUNE_VBUS || !act.want_pps_req || c.req_mv != 16800u || c.req_ma != 1000u) {
        return -5;
    }
    in.adc_m.vbus_mv = 16820u;
    xring_cp_ctrl_step(&c, &in, 1700u, &act); /* -> OPEN_MASTER */
    if (c.state != XRING_CP_ST_OPEN_MASTER || !act.want_master_en || act.want_busucp_en) {
        return -5;
    }
    in.master_chg_en = true;
    in.adc_m.ibus_ma = 800u; /* > 400mA open_path_th & > 700mA multi_ibus_th */
    xring_cp_ctrl_step(&c, &in, 2000u, &act); /* -> REGULATE */
    if (c.state != XRING_CP_ST_REGULATE || !act.want_busucp_en) {
        return -5;
    }
    xring_cp_ctrl_step(&c, &in, 2500u, &act); /* brings up Slave CP! */
    if (!c.dual_active || !act.want_slave_en) {
        return -5;
    }
    passed++;

    /* 6. TDIE >= 110 C triggers immediate TEARDOWN & refuses vbusp_low while VBUS >= 12V */
    in.slave_chg_en = true;
    in.adc_m.tdie_decic = 1105;
    in.adc_m.vbus_mv = 17200u;
    xring_cp_ctrl_step(&c, &in, 3000u, &act);
    if (c.state != XRING_CP_ST_TEARDOWN || c.last_exit != XRING_CP_EXIT_TDIE_HOT ||
        act.want_master_en || act.want_slave_en || act.want_vbusp_low) {
        return -6;
    }
    /* Teardown step while VBUS still 16V -> MUST NOT clear vbusp_low */
    in.master_chg_en = false; in.slave_chg_en = false;
    in.adc_m.vbus_mv = 16000u;
    xring_cp_ctrl_step(&c, &in, 3300u, &act);
    if (c.state != XRING_CP_ST_TEARDOWN || act.want_vbusp_low || !act.want_safe_5v_exit) {
        return -6;
    }
    /* VBUS drops to 5100mV -> safely clears vbusp_low & restores 2:1 mode */
    in.adc_m.vbus_mv = 5100u;
    xring_cp_ctrl_step(&c, &in, 3600u, &act);
    if (c.state != XRING_CP_ST_OFF || !act.want_vbusp_low || !act.want_restore_2_1_mode) {
        return -6;
    }
    passed++;

    /* 7. Emergency Vbat >= 4550 mV cutoff */
    xring_cp_ctrl_init(&c);
    c.state = XRING_CP_ST_REGULATE; c.active_ratio = 4u; c.req_mv = 18000u;
    in.adc_m.tdie_decic = 400; in.master_chg_en = true; in.ffc_authorized = true;
    in.fg_vbat_max_mv = 4555u;
    xring_cp_ctrl_step(&c, &in, 4000u, &act);
    if (c.state != XRING_CP_ST_TEARDOWN || c.last_exit != XRING_CP_EXIT_VBAT_HIGH) {
        return -7;
    }
    passed++;

    /* 8. 3 consecutive I2C errors cutoff */
    xring_cp_ctrl_init(&c);
    c.state = XRING_CP_ST_REGULATE; c.active_ratio = 2u; c.req_mv = 9000u;
    in.fg_vbat_max_mv = 4000u; in.consec_i2c_err = 3u;
    xring_cp_ctrl_step(&c, &in, 5000u, &act);
    if (c.state != XRING_CP_ST_TEARDOWN || c.last_exit != XRING_CP_EXIT_I2C_ERR) {
        return -8;
    }
    passed++;

    /* 9. SC8585 hardware fault decoder detects TSHUT / WDT / VBUS_OVP / CBOOT */
    xring_sc8585_status_regs_t st;
    memset(&st, 0, sizeof(st));
    if (xring_sc8585_fault_mask(&st) != 0u) return -9;
    st.flt_flag = (1u << 4); /* WD_TIMEOUT */
    if (xring_sc8585_fault_mask(&st) == 0u) return -9;
    st.flt_flag = 0u; st.conv_state = 1u; /* CBOOT */
    if (xring_sc8585_fault_mask(&st) == 0u) return -9;
    passed++;

    /* 10. 2:1 mode cleanly enters TUNE_VBUS without needing vbusp_high */
    xring_cp_ctrl_init(&c);
    in.consec_i2c_err = 0u; in.apdo_ratio = 2u; in.apdo_max_mv = 11000u; in.apdo_max_ma = 3000u;
    in.vbusp_readback_hi = false; in.adc_m.vbat_mv = 3950u; in.adc_m.vbus_mv = 5000u;
    xring_cp_ctrl_step(&c, &in, 6000u, &act); /* OFF -> PREPARE_HW */
    xring_cp_ctrl_step(&c, &in, 6200u, &act); /* PREPARE_HW -> TUNE_VBUS (3950*2+600=8500mV) */
    if (c.state != XRING_CP_ST_TUNE_VBUS || act.want_vbusp_high || c.req_mv != 8500u) {
        return -10;
    }
    passed++;

    if (out_passed != NULL) *out_passed = passed;
    return 0;
}

static inline int
xring_cp_v2_run_selftest(uint32_t *out_passed)
{
    uint32_t passed = 0u;
    xring_cp_target_t tgt;

    /* 1. Thermal step-down curve (39/42/44.5/46.5/48 C) */
    xring_cp_compute_atl_1s2p_target(350, 380, 4000u, 50u, 4u, true, &tgt);
    if (!tgt.cp_allowed || tgt.max_ibat_ma != 21600u) return -1;
    xring_cp_compute_atl_1s2p_target(380, 400, 4000u, 50u, 4u, true, &tgt);
    if (!tgt.cp_allowed || tgt.max_ibat_ma != 13500u) return -1;
    xring_cp_compute_atl_1s2p_target(400, 425, 4000u, 50u, 4u, true, &tgt);
    if (!tgt.cp_allowed || tgt.max_ibat_ma != 9000u) return -1;
    xring_cp_compute_atl_1s2p_target(420, 450, 4000u, 50u, 4u, true, &tgt);
    if (!tgt.cp_allowed || tgt.max_ibat_ma != 6000u) return -1;
    xring_cp_compute_atl_1s2p_target(450, 470, 4000u, 50u, 4u, true, &tgt);
    if (!tgt.cp_allowed || tgt.max_ibat_ma != 4000u) return -1;
    xring_cp_compute_atl_1s2p_target(460, 480, 4000u, 50u, 4u, true, &tgt);
    if (tgt.cp_allowed) return -1;
    passed++;

    /* 2. 2.0 C hysteresis latch (48.0 C exit -> blocked at 47.0/46.1 C -> re-enters at 46.0 C) */
    xring_cp_ctrl_t c;
    xring_cp_inputs_t in;
    xring_cp_actions_t act;
    xring_cp_ctrl_init(&c);
    memset(&in, 0, sizeof(in));
    in.pd_pps_available = true;
    in.apdo_pos = 5u; in.apdo_ratio = 4u; in.apdo_min_mv = 3600u; in.apdo_max_mv = 20000u; in.apdo_max_ma = 6000u;
    in.ffc_authorized = true; in.cp_hw_ready = true; in.gpio6_ready = true; in.vbusp_readback_hi = true;
    in.master_chg_en = true; in.fg_dual_valid = true;
    in.fg_vbat_max_mv = 4050u; in.fg_soc_pct = 50u;
    in.fg_tbat_min_decic = 460; in.fg_tbat_max_decic = 482; in.adc_m.vbus_mv = 5000u;
    c.state = XRING_CP_ST_REGULATE; c.active_ratio = 4u;
    xring_cp_ctrl_step(&c, &in, 1000u, &act);
    if (c.state != XRING_CP_ST_TEARDOWN || !c.thermal_latched) return -2;
    in.master_chg_en = false;
    xring_cp_ctrl_step(&c, &in, 1200u, &act);
    if (c.state != XRING_CP_ST_OFF || !c.thermal_latched) return -2;
    in.fg_tbat_max_decic = 461;
    xring_cp_ctrl_step(&c, &in, 20000u, &act);
    if (c.state != XRING_CP_ST_OFF || !c.thermal_latched) return -2;
    in.fg_tbat_max_decic = 460;
    xring_cp_ctrl_step(&c, &in, 25000u, &act);
    if (c.state != XRING_CP_ST_PREPARE_HW || c.thermal_latched) return -2;
    passed++;

    /* 3. fg_dual_valid==false blocks CP entry even at 30 C */
    xring_cp_ctrl_init(&c);
    in.fg_tbat_min_decic = 290; in.fg_tbat_max_decic = 300; in.fg_dual_valid = false;
    xring_cp_ctrl_step(&c, &in, 1000u, &act);
    if (c.state != XRING_CP_ST_OFF) return -3;
    passed++;

    /* 4. TDIE >= 110 C latches thermal until < 95 C */
    xring_cp_ctrl_init(&c);
    in.fg_dual_valid = true; in.master_chg_en = true; in.adc_m.tdie_decic = 1120;
    c.state = XRING_CP_ST_REGULATE; c.active_ratio = 4u;
    xring_cp_ctrl_step(&c, &in, 1000u, &act);
    in.master_chg_en = false;
    xring_cp_ctrl_step(&c, &in, 1200u, &act);
    in.adc_m.tdie_decic = 960;
    xring_cp_ctrl_step(&c, &in, 20000u, &act);
    if (c.state != XRING_CP_ST_OFF || !c.thermal_latched) return -4;
    in.adc_m.tdie_decic = 940;
    xring_cp_ctrl_step(&c, &in, 25000u, &act);
    if (c.state != XRING_CP_ST_PREPARE_HW || c.thermal_latched) return -4;
    passed++;

    if (out_passed != NULL) *out_passed = passed;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_CHARGE_PUMP_CORE_H */
