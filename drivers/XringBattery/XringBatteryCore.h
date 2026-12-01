/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringBatteryCore.h — Pure C11 Dual-FG (bq27z561 x 2) + SC6601A Read-Only Combiner
 *
 * Verified verbatim against references/violin-v-oss/xiaomi-modules/mca/:
 *   - bq27z561.h/.c: 16-bit LE standard SBS commands (0x06..0x3C),
 *     raw int16_t current >0 charging / <0 discharging (matches Apple IOPMPowerSource!),
 *     raw temp in 0.1 K -> centi-Celsius = (raw - 2730) * 10.
 *   - subpmic.h + subpmic_sc6601a_driver.c:
 *     0x00 DEV_ID (high nibble 0x6), 0x09 HK_INT_STAT (bit1 VBUS_PRESENT, bit0 VAC_PRESENT),
 *     0x11 IBUS_ADC (BE16, 2.5 mA/LSB), 0x13 VBUS_ADC (BE16, 3.75 mV/LSB),
 *     0x19 VBAT_ADC (BE16, 1.25 mV/LSB), 0x41 CHG_STAT0 (bit0 VBUS_GOOD),
 *     0x42 CHG_STAT1 bits [7:5] CHG_STAT (0=NO_CHG, 1..4=CHARGING, 5=TERM/FULL).
 *   - Live Android O81A pack: 10610 mAh parallel 2-cell pack (2 x 5305 mAh).
 */
#ifndef XRING_BATTERY_CORE_H
#define XRING_BATTERY_CORE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_BQ27Z561_ADDR7             0x55u
#define XRING_BQ_REG_TEMP                0x06u
#define XRING_BQ_REG_VOLT                0x08u
#define XRING_BQ_REG_FLAGS               0x0Au
#define XRING_BQ_REG_CURR                0x0Cu
#define XRING_BQ_REG_RM                  0x10u
#define XRING_BQ_REG_FCC                 0x12u
#define XRING_BQ_REG_AI                  0x14u
#define XRING_BQ_REG_TTE                 0x16u
#define XRING_BQ_REG_TTF                 0x18u
#define XRING_BQ_REG_CC                  0x2Au
#define XRING_BQ_REG_SOC                 0x2Cu
#define XRING_BQ_REG_DC                  0x3Cu

#define XRING_BQ_FLAG_FC                 (1u << 5)
#define XRING_BQ_FLAG_DSG                (1u << 6)

#define XRING_SC6601A_ADDR7              0x61u
#define XRING_SC_REG_DEV_ID              0x00u
#define XRING_SC_REG_HK_INT_STAT         0x09u
#define XRING_SC_REG_IBUS_ADC            0x11u
#define XRING_SC_REG_VBUS_ADC            0x13u
#define XRING_SC_REG_VBAT_ADC            0x19u
#define XRING_SC_REG_CHG_INT_STAT0       0x41u
#define XRING_SC_REG_CHG_INT_STAT1       0x42u

#define XRING_SC_HK_VAC_PRESENT          (1u << 0)
#define XRING_SC_HK_VBUS_PRESENT         (1u << 1)
#define XRING_SC_CHG_VBUS_GOOD           (1u << 0)

#define XRING_SC_CHG_STATE_NO_CHG        0u
#define XRING_SC_CHG_STATE_TRICKLE       1u
#define XRING_SC_CHG_STATE_PRECHG        2u
#define XRING_SC_CHG_STATE_CC            3u
#define XRING_SC_CHG_STATE_CV            4u
#define XRING_SC_CHG_STATE_TERM          5u

#define XRING_VIOLIN_DESIGN_CAP_MAH      10610u
#define XRING_VIOLIN_SINGLE_CELL_DC_MAH  5305u

/* Non-secure PERI_IOM pinmux offsets for I2C9 (PAD_GPIO_205/206, func 1 = I2C9) */
#define XRING_PERI_IOM_NS_LIMIT          0x800u
#define XRING_PERI_IOM_GPIO205_MUX       0x190u /* 400 < 0x800 NON-SECURE */
#define XRING_PERI_IOM_GPIO206_MUX       0x194u /* 404 < 0x800 NON-SECURE */
#define XRING_PERI_IOM_FUNC_I2C9         1u

typedef struct {
    bool valid;
    uint16_t raw_temp_0p1k;
    uint16_t voltage_mv;
    int16_t current_ma;
    int16_t avg_current_ma;
    uint16_t flags;
    uint16_t rm_mah;
    uint16_t fcc_mah;
    uint16_t dc_mah;
    uint16_t cycle_count;
    uint16_t rsoc_pct;
    uint16_t tte_min;
    uint16_t ttf_min;
} xring_fg_sample_t;

typedef struct {
    bool valid;
    uint8_t dev_id;
    uint8_t hk_int_stat;
    uint8_t chg_stat0;
    uint8_t chg_stat1;
    uint16_t vbus_adc_be;
    uint16_t ibus_adc_be;
    uint16_t vbat_adc_be;
} xring_sc6601a_sample_t;

typedef struct {
    uint32_t soc_pct;                 /* 0..100 -> IOPMPowerSource CurrentCapacity (MaxCapacity=100) */
    uint32_t raw_rm_mah;              /* AppleRawCurrentCapacity */
    uint32_t raw_fcc_mah;             /* AppleRawMaxCapacity / NominalChargeCapacity */
    uint32_t design_cap_mah;          /* DesignCapacity */
    uint32_t voltage_mv;              /* Voltage (mV) */
    int32_t current_ma;               /* Amperage / InstantAmperage (>0 charging, <0 discharging) */
    int32_t temp_centi_c;             /* Temperature (0.01 degC, e.g. 2500 = 25.00 C) */
    uint32_t cycle_count;             /* CycleCount */
    int32_t time_remaining_min;       /* TimeRemaining (minutes, -1 unknown) */
    bool battery_installed;
    bool external_connected;
    bool external_charge_capable;
    bool is_charging;
    bool fully_charged;
    bool at_warn;
    bool at_critical;
    uint32_t adapter_mv;              /* AdapterDetails.AdapterVoltage (mV) */
    uint32_t adapter_ma;              /* AdapterDetails.Current (mA) */
    uint32_t adapter_watts;           /* AdapterDetails.Watts (W) */
    uint32_t fg_mask;                 /* bit0=master(I2C20), bit1=slave(I2C9) */
    bool charger_ic_present;
} xring_battery_snapshot_t;

static inline bool
xring_peri_iom_offset_is_ns_safe(uint32_t off)
{
    return (off < XRING_PERI_IOM_NS_LIMIT) && ((off & 3u) == 0u);
}

static inline int32_t
xring_bq_raw_temp_to_centi_c(uint16_t raw_0p1k)
{
    /* Match bq27z561.c:994 (value - 2730 in 0.1 C) scaled x10 to Apple 0.01 C */
    return ((int32_t)raw_0p1k - 2730) * 10;
}

static inline bool
xring_fg_sample_is_plausible(const xring_fg_sample_t *s)
{
    if (s == NULL || !s->valid) {
        return false;
    }
    if (s->voltage_mv < 2500u || s->voltage_mv > 5200u) {
        return false;
    }
    if (s->rsoc_pct > 100u) {
        return false;
    }
    /* -50 C (2230) .. +90 C (3630) */
    if (s->raw_temp_0p1k < 2230u || s->raw_temp_0p1k > 3630u) {
        return false;
    }
    return true;
}

static inline bool
xring_sc6601a_id_valid(uint8_t dev_id)
{
    return (dev_id & 0xF0u) == 0x60u;
}

static inline uint32_t
xring_sc6601a_adc_to_mv(uint16_t raw_be16, uint32_t step_uv)
{
    return (uint32_t)(((uint64_t)raw_be16 * (uint64_t)step_uv) / 1000ULL);
}

static inline uint32_t
xring_ocv_mv_to_soc_est(uint32_t vbat_mv)
{
    if (vbat_mv <= 3400u) return 0u;
    if (vbat_mv >= 4350u) return 100u;
    return ((vbat_mv - 3400u) * 100u) / (4350u - 3400u);
}

static inline void
xring_battery_make_qemu_synthetic(xring_battery_snapshot_t *out)
{
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    out->soc_pct = 100u;
    out->raw_rm_mah = XRING_VIOLIN_DESIGN_CAP_MAH;
    out->raw_fcc_mah = XRING_VIOLIN_DESIGN_CAP_MAH;
    out->design_cap_mah = XRING_VIOLIN_DESIGN_CAP_MAH;
    out->voltage_mv = 4300u;
    out->current_ma = 0;
    out->temp_centi_c = 2500;
    out->cycle_count = 1u;
    out->time_remaining_min = -1;
    out->battery_installed = true;
    out->external_connected = true;
    out->external_charge_capable = true;
    out->is_charging = false;
    out->fully_charged = true;
    out->at_warn = false;
    out->at_critical = false;
    out->adapter_mv = 5000u;
    out->adapter_ma = 2000u;
    out->adapter_watts = 10u;
    out->fg_mask = 0u;
    out->charger_ic_present = false;
}

static inline void
xring_battery_combine(const xring_fg_sample_t *fg_m,
                      const xring_fg_sample_t *fg_s,
                      const xring_sc6601a_sample_t *chg,
                      bool pmic_chg_det,
                      xring_battery_snapshot_t *out)
{
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));

    bool m_ok = xring_fg_sample_is_plausible(fg_m);
    bool s_ok = xring_fg_sample_is_plausible(fg_s);
    bool chg_ok = (chg != NULL && chg->valid && xring_sc6601a_id_valid(chg->dev_id));

    out->fg_mask = (m_ok ? 1u : 0u) | (s_ok ? 2u : 0u);
    out->charger_ic_present = chg_ok;
    out->battery_installed = true;
    out->time_remaining_min = -1;

    /* Decode SC6601A read-only status & ADC */
    bool sc_vbus = false;
    bool sc_charging = false;
    bool sc_term = false;
    uint32_t sc_vbus_mv = 0u;
    uint32_t sc_ibus_ma = 0u;
    uint32_t sc_vbat_mv = 0u;
    if (chg_ok) {
        sc_vbus = ((chg->hk_int_stat & (XRING_SC_HK_VBUS_PRESENT | XRING_SC_HK_VAC_PRESENT)) != 0u) ||
                  ((chg->chg_stat0 & XRING_SC_CHG_VBUS_GOOD) != 0u);
        uint8_t cstat = (uint8_t)((chg->chg_stat1 >> 5) & 0x7u);
        sc_charging = (cstat >= XRING_SC_CHG_STATE_TRICKLE && cstat <= XRING_SC_CHG_STATE_CV);
        sc_term = (cstat == XRING_SC_CHG_STATE_TERM);
        sc_vbus_mv = xring_sc6601a_adc_to_mv(chg->vbus_adc_be, 3750u);
        sc_ibus_ma = xring_sc6601a_adc_to_mv(chg->ibus_adc_be, 2500u);
        sc_vbat_mv = xring_sc6601a_adc_to_mv(chg->vbat_adc_be, 1250u);
        if (sc_vbus_mv >= 3800u) {
            sc_vbus = true;
        }
    }

    if (m_ok && s_ok) {
        /* Parallel 2-cell combination matching Xiaomi MCA_FG_TYPE_PARALLEL */
        uint32_t fcc_m = fg_m->fcc_mah ? fg_m->fcc_mah : XRING_VIOLIN_SINGLE_CELL_DC_MAH;
        uint32_t fcc_s = fg_s->fcc_mah ? fg_s->fcc_mah : XRING_VIOLIN_SINGLE_CELL_DC_MAH;
        uint32_t fcc_sum = fcc_m + fcc_s;
        uint32_t soc_num = (uint32_t)fg_m->rsoc_pct * fcc_m + (uint32_t)fg_s->rsoc_pct * fcc_s;
        out->soc_pct = (soc_num + (fcc_sum / 2u)) / fcc_sum;
        if (out->soc_pct > 100u) out->soc_pct = 100u;

        out->raw_rm_mah = (uint32_t)fg_m->rm_mah + (uint32_t)fg_s->rm_mah;
        out->raw_fcc_mah = fcc_sum;
        uint32_t dc_sum = (uint32_t)fg_m->dc_mah + (uint32_t)fg_s->dc_mah;
        out->design_cap_mah = (dc_sum >= 2000u) ? dc_sum : XRING_VIOLIN_DESIGN_CAP_MAH;
        out->voltage_mv = (fg_m->voltage_mv >= fg_s->voltage_mv) ? fg_m->voltage_mv : fg_s->voltage_mv;
        out->current_ma = (int32_t)fg_m->current_ma + (int32_t)fg_s->current_ma;
        int32_t tm = xring_bq_raw_temp_to_centi_c(fg_m->raw_temp_0p1k);
        int32_t ts = xring_bq_raw_temp_to_centi_c(fg_s->raw_temp_0p1k);
        out->temp_centi_c = (tm >= ts) ? tm : ts;
        out->cycle_count = (fg_m->cycle_count >= fg_s->cycle_count) ? fg_m->cycle_count : fg_s->cycle_count;

        bool both_fc = ((fg_m->flags & XRING_BQ_FLAG_FC) != 0u) && ((fg_s->flags & XRING_BQ_FLAG_FC) != 0u);
        out->fully_charged = both_fc || (out->soc_pct >= 100u && sc_term);

        if (out->current_ma < -10 && fg_m->tte_min < 0xFFFFu && fg_s->tte_min < 0xFFFFu) {
            out->time_remaining_min = (int32_t)(((uint32_t)fg_m->tte_min + (uint32_t)fg_s->tte_min) / 2u);
        } else if (out->current_ma > 10 && fg_m->ttf_min < 0xFFFFu && fg_s->ttf_min < 0xFFFFu) {
            out->time_remaining_min = (int32_t)((fg_m->ttf_min >= fg_s->ttf_min) ? fg_m->ttf_min : fg_s->ttf_min);
        }
    } else if (m_ok || s_ok) {
        /* Graceful single-FG fallback (e.g. if HSS2_IOM I2C20 is unmuxed while I2C9 slave is live!) */
        const xring_fg_sample_t *fg = m_ok ? fg_m : fg_s;
        out->soc_pct = (fg->rsoc_pct <= 100u) ? fg->rsoc_pct : 100u;
        out->raw_rm_mah = fg->rm_mah;
        out->raw_fcc_mah = fg->fcc_mah ? fg->fcc_mah : XRING_VIOLIN_SINGLE_CELL_DC_MAH;
        out->design_cap_mah = fg->dc_mah ? fg->dc_mah : XRING_VIOLIN_SINGLE_CELL_DC_MAH;
        out->voltage_mv = fg->voltage_mv;
        out->current_ma = (int32_t)fg->current_ma;
        out->temp_centi_c = xring_bq_raw_temp_to_centi_c(fg->raw_temp_0p1k);
        out->cycle_count = fg->cycle_count;
        out->fully_charged = ((fg->flags & XRING_BQ_FLAG_FC) != 0u) || (out->soc_pct >= 100u && sc_term);
        if (out->current_ma < -10 && fg->tte_min < 0xFFFFu) {
            out->time_remaining_min = (int32_t)fg->tte_min;
        } else if (out->current_ma > 10 && fg->ttf_min < 0xFFFFu) {
            out->time_remaining_min = (int32_t)fg->ttf_min;
        }
    } else if (chg_ok) {
        /* SC6601A-only fallback (no fuel gauge responding yet) */
        out->voltage_mv = (sc_vbat_mv >= 2500u && sc_vbat_mv <= 5200u) ? sc_vbat_mv : 4200u;
        out->soc_pct = xring_ocv_mv_to_soc_est(out->voltage_mv);
        out->design_cap_mah = XRING_VIOLIN_DESIGN_CAP_MAH;
        out->raw_fcc_mah = XRING_VIOLIN_DESIGN_CAP_MAH;
        out->raw_rm_mah = (XRING_VIOLIN_DESIGN_CAP_MAH * out->soc_pct) / 100u;
        out->current_ma = sc_charging ? (int32_t)(sc_ibus_ma ? sc_ibus_ma : 500u) : 0;
        out->temp_centi_c = 2500;
        out->cycle_count = 0u;
        out->fully_charged = sc_term || (sc_vbus && !sc_charging && out->soc_pct >= 99u);
    } else {
        /* Safe fallback if no I2C battery IC responds */
        xring_battery_make_qemu_synthetic(out);
        out->external_connected = pmic_chg_det;
        out->external_charge_capable = pmic_chg_det;
        out->fully_charged = pmic_chg_det;
        return;
    }

    out->external_connected = sc_vbus || pmic_chg_det || (out->current_ma > 50);
    out->external_charge_capable = out->external_connected;
    out->is_charging = out->external_connected && !out->fully_charged && (sc_charging || out->current_ma > 20);
    out->at_warn = (!out->external_connected) && (out->soc_pct <= 20u);
    out->at_critical = (!out->external_connected) && (out->soc_pct <= 5u);

    if (out->external_connected) {
        out->adapter_mv = (sc_vbus_mv >= 3800u) ? sc_vbus_mv : 5000u;
        out->adapter_ma = (sc_ibus_ma >= 100u) ? sc_ibus_ma : 2000u;
        uint32_t mw = (out->adapter_mv * out->adapter_ma) / 1000u;
        out->adapter_watts = (mw >= 1000u) ? (mw / 1000u) : 5u;
    }
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_BATTERY_CORE_H */
