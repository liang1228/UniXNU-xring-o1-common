/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringBatteryV2FixCore.h — Pure C11 Freestanding Combo v2 Read-Only Battery Fix
 *
 * Fixes the real-hardware false-positive charging indicator on Xiaomi Pad 7S Pro
 * (violin / O81A) without writing any register on SC6601A or BQ27Z561:
 *
 *   Root Cause (verified in live-test-2 + Android wireless ADB RO baseline):
 *     - XringBattery.cpp is strictly read-only on SC6601A (@ I2C6 0x61).
 *     - SC6601A VBUS_ADC (0x13) and/or HK_INT_STAT (0x09) / CHG_STAT0..1 (0x41..0x42)
 *       require active ADC trigger / interrupt handling to refresh cleanly; in read-only
 *       XNU they can remain stale/latched from UEFI boot-time PC USB.
 *     - XringBatteryCore.h:239,309-311 treated stale VBUS_ADC >= 3800 mV and latched
 *       sc_charging as external_connected=1, is_charging=1 even after unplugging when
 *       dual bq27z561 fuel gauges measured -510 .. -3143 mA live discharge and main
 *       PMIC PCTRL_STATUS3 reported chg_det=0.
 *
 *   Combo v2 Read-Only Refinement Policy (strictly zero I2C writes):
 *     - When qemu_mode == true or fg_mask == 0: preserve XringBatteryCore.h snapshot verbatim.
 *     - When !qemu_mode and at least one live bq27z561 fuel gauge is present (fg_mask != 0):
 *       1. Decode SC6601A status-only bits (0x09 / 0x41 / 0x42); NEVER let stale VBUS_ADC
 *          (0x13) alone force external_connected=true.
 *       2. Net charging (current_ma > +50 mA):
 *          external_connected = true, external_charge_capable = true,
 *          is_charging = !fully_charged.
 *       3. Net discharging (current_ma < -100 mA):
 *          is_charging = false ALWAYS (physically losing charge).
 *          external_connected = pmic_chg_det (prevents stale SC6601A latch from showing a
 *          fake charging bolt after unplugging or on insufficient 5V PC USB).
 *       4. Maintenance / near-zero band (-100 mA <= current_ma <= +50 mA):
 *          - If pmic_chg_det: external_connected = true.
 *          - Else if sc_stat_vbus && (!all_fg_dsg || current_ma >= -20):
 *              external_connected = true (supports 100% full/float on charger).
 *          - Else: external_connected = false.
 *          - is_charging = external_connected && !fully_charged &&
 *                          !(current_ma < 0 && all_fg_dsg) &&
 *                          (current_ma > 20 || (sc_stat_charging && current_ma >= -50)).
 *       5. Recompute external_charge_capable, at_warn, at_critical, and adapter_mv/ma/watts
 *          consistently with the refined external_connected flag.
 */
#ifndef XRING_BATTERY_V2_FIX_CORE_H
#define XRING_BATTERY_V2_FIX_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringBatteryCore.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_BATT_V2_CHG_POS_MA        50
#define XRING_BATT_V2_CHG_TRICKLE_MA    20
#define XRING_BATT_V2_FLOAT_NEG_MA     (-20)
#define XRING_BATT_V2_MAINT_NEG_MA     (-50)
#define XRING_BATT_V2_DISCHG_HARD_MA   (-100)

typedef struct {
    bool sc_valid;
    bool sc_stat_vbus;
    bool sc_stat_charging;
    bool sc_stat_term;
    bool all_fg_dsg;
    uint32_t sc_vbus_mv;
    uint32_t sc_ibus_ma;
} xring_batt_v2_diag_t;

/*
 * PR #166-aligned read-only cached battery & charger diagnostic snapshot
 * exposed via `sysctl -n kern.unixnu_charger_diag` (zero I2C/MMIO on read).
 */
typedef struct {
    uint32_t sample_count;
    uint32_t qemu_mode;
    uint32_t fg_mask;
    uint32_t soc_pct;
    uint32_t voltage_mv;
    int32_t  current_ma;
    int32_t  temp_centi_c;
    uint32_t ext_conn;
    uint32_t is_charging;
    uint32_t fully_charged;
    uint32_t pmic_chg_det;
    uint32_t fg_m_flags;
    uint32_t fg_s_flags;
    uint32_t sc_valid;
    uint32_t sc_dev_id;
    uint32_t sc_hk;
    uint32_t sc_s0;
    uint32_t sc_s1;
    uint32_t sc_vbus_mv;
    uint32_t sc_ibus_ma;
    uint32_t sc_vbat_mv;
    uint32_t state_transitions;
    uint32_t v2_selftest_ok;
} xring_charger_diag_cache_t;

static inline void
xring_battery_v2_decode_diag(const xring_fg_sample_t *fg_m,
                             const xring_fg_sample_t *fg_s,
                             const xring_sc6601a_sample_t *chg,
                             xring_batt_v2_diag_t *out)
{
    if (out == NULL) {
        return;
    }
    out->sc_valid = false;
    out->sc_stat_vbus = false;
    out->sc_stat_charging = false;
    out->sc_stat_term = false;
    out->all_fg_dsg = false;
    out->sc_vbus_mv = 0u;
    out->sc_ibus_ma = 0u;

    bool m_ok = xring_fg_sample_is_plausible(fg_m);
    bool s_ok = xring_fg_sample_is_plausible(fg_s);
    if (m_ok && s_ok) {
        out->all_fg_dsg = ((fg_m->flags & XRING_BQ_FLAG_DSG) != 0u) &&
                          ((fg_s->flags & XRING_BQ_FLAG_DSG) != 0u);
    } else if (m_ok) {
        out->all_fg_dsg = ((fg_m->flags & XRING_BQ_FLAG_DSG) != 0u);
    } else if (s_ok) {
        out->all_fg_dsg = ((fg_s->flags & XRING_BQ_FLAG_DSG) != 0u);
    }

    if (chg != NULL && chg->valid && xring_sc6601a_id_valid(chg->dev_id)) {
        out->sc_valid = true;
        out->sc_stat_vbus =
            ((chg->hk_int_stat & (XRING_SC_HK_VBUS_PRESENT | XRING_SC_HK_VAC_PRESENT)) != 0u) ||
            ((chg->chg_stat0 & XRING_SC_CHG_VBUS_GOOD) != 0u);
        uint8_t cstat = (uint8_t)((chg->chg_stat1 >> 5) & 0x7u);
        out->sc_stat_charging =
            (cstat >= XRING_SC_CHG_STATE_TRICKLE && cstat <= XRING_SC_CHG_STATE_CV);
        out->sc_stat_term = (cstat == XRING_SC_CHG_STATE_TERM);
        out->sc_vbus_mv = xring_sc6601a_adc_to_mv(chg->vbus_adc_be, 3750u);
        out->sc_ibus_ma = xring_sc6601a_adc_to_mv(chg->ibus_adc_be, 2500u);
    }
}

static inline void
xring_battery_v2_refine_snapshot(const xring_fg_sample_t *fg_m,
                                 const xring_fg_sample_t *fg_s,
                                 const xring_sc6601a_sample_t *chg,
                                 bool pmic_chg_det,
                                 bool qemu_mode,
                                 xring_battery_snapshot_t *snap)
{
    if (snap == NULL || qemu_mode || snap->fg_mask == 0u) {
        return;
    }

    xring_batt_v2_diag_t diag;
    xring_battery_v2_decode_diag(fg_m, fg_s, chg, &diag);

    bool ext = false;
    bool chg_active = false;
    const int32_t ma = snap->current_ma;

    if (ma > XRING_BATT_V2_CHG_POS_MA) {
        /* Unambiguous net positive current into the dual-cell pack */
        ext = true;
        chg_active = !snap->fully_charged;
    } else if (ma < XRING_BATT_V2_DISCHG_HARD_MA) {
        /* Active net battery discharge: NEVER report fake is_charging=true */
        ext = pmic_chg_det;
        chg_active = false;
    } else {
        /* Maintenance / near-zero band [-100 mA .. +50 mA]: status bits only (ignore stale VBUS_ADC) */
        if (pmic_chg_det) {
            ext = true;
        } else if (diag.sc_stat_vbus && (!diag.all_fg_dsg || ma >= XRING_BATT_V2_FLOAT_NEG_MA)) {
            ext = true;
        } else {
            ext = false;
        }

        if (ext && !snap->fully_charged) {
            if (ma < 0 && diag.all_fg_dsg) {
                chg_active = false;
            } else {
                chg_active = (ma > XRING_BATT_V2_CHG_TRICKLE_MA) ||
                             (diag.sc_stat_charging && ma >= XRING_BATT_V2_MAINT_NEG_MA);
            }
        }
    }

    snap->external_connected = ext;
    snap->external_charge_capable = ext;
    snap->is_charging = chg_active;
    snap->at_warn = (!ext) && (snap->soc_pct <= 20u);
    snap->at_critical = (!ext) && (snap->soc_pct <= 5u);

    if (ext) {
        snap->adapter_mv = (diag.sc_vbus_mv >= 3800u) ? diag.sc_vbus_mv : 5000u;
        snap->adapter_ma = (diag.sc_ibus_ma >= 100u) ? diag.sc_ibus_ma : 2000u;
        uint32_t mw = (snap->adapter_mv * snap->adapter_ma) / 1000u;
        snap->adapter_watts = (mw >= 1000u) ? (mw / 1000u) : 5u;
    } else {
        snap->adapter_mv = 0u;
        snap->adapter_ma = 0u;
        snap->adapter_watts = 0u;
    }
}

/*
 * In-kernel / QEMU deterministic selftest (zero I2C MMIO).
 * Returns 0 if all 6 checks pass, or a negative error code on failure.
 */
static inline int
xring_battery_v2_run_selftest(uint32_t *out_passed)
{
    uint32_t passed = 0u;
    xring_fg_sample_t fg_m, fg_s;
    xring_sc6601a_sample_t sc;
    xring_battery_snapshot_t snap;

    memset(&fg_m, 0, sizeof(fg_m));
    memset(&fg_s, 0, sizeof(fg_s));
    memset(&sc, 0, sizeof(sc));

    fg_m.valid = true;
    fg_m.voltage_mv = 3690u;
    fg_m.rsoc_pct = 13u;
    fg_m.raw_temp_0p1k = 3108u; /* 37.8 C */
    fg_m.rm_mah = 700u;
    fg_m.fcc_mah = 5050u;
    fg_m.dc_mah = 5305u;
    fg_m.flags = XRING_BQ_FLAG_DSG;
    fg_s = fg_m;

    /* Stale boot-time SC6601A fixture (VBUS_PRESENT + VBUS_GOOD + CC + 5000 mV ADC) */
    sc.valid = true;
    sc.dev_id = 0x62u;
    sc.hk_int_stat = XRING_SC_HK_VBUS_PRESENT | XRING_SC_HK_VAC_PRESENT;
    sc.chg_stat0 = XRING_SC_CHG_VBUS_GOOD;
    sc.chg_stat1 = (uint8_t)(XRING_SC_CHG_STATE_CC << 5);
    sc.vbus_adc_be = 1333u; /* ~5000 mV */
    sc.ibus_adc_be = 200u;  /* 500 mA */

    /* 1. Unplugged heavy discharge (-3143 mA) with stale SC6601A -> ext=0, chg=0, warn=1 */
    fg_m.current_ma = -1600;
    fg_s.current_ma = -1543;
    xring_battery_combine(&fg_m, &fg_s, &sc, false, &snap);
    xring_battery_v2_refine_snapshot(&fg_m, &fg_s, &sc, false, false, &snap);
    if (snap.external_connected || snap.is_charging || snap.adapter_mv != 0u || !snap.at_warn) {
        return -1;
    }
    passed++;

    /* 2. Real charging (+4000 mA) even if pmic_chg_det=0 -> ext=1, chg=1 */
    fg_m.current_ma = 2000;
    fg_s.current_ma = 2000;
    fg_m.flags = 0u;
    fg_s.flags = 0u;
    xring_battery_combine(&fg_m, &fg_s, &sc, false, &snap);
    xring_battery_v2_refine_snapshot(&fg_m, &fg_s, &sc, false, false, &snap);
    if (!snap.external_connected || !snap.is_charging || snap.adapter_mv < 3800u || snap.at_warn) {
        return -2;
    }
    passed++;

    /* 3. Full charge on charger (100%, 0 mA, FC+DSG set, sc_stat_vbus=1) -> ext=1, chg=0, full=1 */
    fg_m.rsoc_pct = 100u;
    fg_s.rsoc_pct = 100u;
    fg_m.current_ma = 0;
    fg_s.current_ma = 0;
    fg_m.flags = XRING_BQ_FLAG_FC | XRING_BQ_FLAG_DSG;
    fg_s.flags = XRING_BQ_FLAG_FC | XRING_BQ_FLAG_DSG;
    sc.chg_stat1 = (uint8_t)(XRING_SC_CHG_STATE_TERM << 5);
    xring_battery_combine(&fg_m, &fg_s, &sc, false, &snap);
    xring_battery_v2_refine_snapshot(&fg_m, &fg_s, &sc, false, false, &snap);
    if (!snap.external_connected || snap.is_charging || !snap.fully_charged) {
        return -3;
    }
    passed++;

    /* 4. Stale VBUS_ADC=5000mV with cleared SC status bits & 0 mA -> ext=0, chg=0 */
    sc.hk_int_stat = 0u;
    sc.chg_stat0 = 0u;
    sc.chg_stat1 = 0u;
    fg_m.rsoc_pct = 50u;
    fg_s.rsoc_pct = 50u;
    fg_m.flags = XRING_BQ_FLAG_DSG;
    fg_s.flags = XRING_BQ_FLAG_DSG;
    xring_battery_combine(&fg_m, &fg_s, &sc, false, &snap);
    xring_battery_v2_refine_snapshot(&fg_m, &fg_s, &sc, false, false, &snap);
    if (snap.external_connected || snap.is_charging || snap.adapter_mv != 0u) {
        return -4;
    }
    passed++;

    /* 5. pmic_chg_det=1 under heavy discharge (-600 mA) -> ext=1, chg=0 (connected, not charging) */
    fg_m.current_ma = -300;
    fg_s.current_ma = -300;
    xring_battery_combine(&fg_m, &fg_s, &sc, true, &snap);
    xring_battery_v2_refine_snapshot(&fg_m, &fg_s, &sc, true, false, &snap);
    if (!snap.external_connected || snap.is_charging) {
        return -5;
    }
    passed++;

    /* 6. QEMU synthetic snapshot stays 100% untouched */
    xring_battery_make_qemu_synthetic(&snap);
    xring_battery_v2_refine_snapshot(NULL, NULL, NULL, false, true, &snap);
    if (snap.soc_pct != 100u || !snap.external_connected || snap.is_charging || !snap.fully_charged) {
        return -6;
    }
    passed++;

    if (out_passed != NULL) {
        *out_passed = passed;
    }
    return 0;
}

/* Freestanding decimal/hex writer for read-only kern.unixnu_charger_diag (zero libc snprintf dep) */
static inline void
xring_cdiag_putc(char *out, size_t cap, size_t *pos, char ch)
{
    if (*pos + 1u < cap) {
        out[*pos] = ch;
        (*pos)++;
    }
}

static inline void
xring_cdiag_puts(char *out, size_t cap, size_t *pos, const char *s)
{
    while (s != NULL && *s != '\0') {
        xring_cdiag_putc(out, cap, pos, *s++);
    }
}

static inline void
xring_cdiag_putu(char *out, size_t cap, size_t *pos, uint32_t v)
{
    char tmp[12];
    size_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && n < sizeof(tmp));
    while (n > 0u) {
        xring_cdiag_putc(out, cap, pos, tmp[--n]);
    }
}

static inline void
xring_cdiag_puti(char *out, size_t cap, size_t *pos, int32_t v)
{
    uint32_t uv;
    if (v < 0) {
        xring_cdiag_putc(out, cap, pos, '-');
        uv = (uint32_t)(-(int64_t)v);
    } else {
        uv = (uint32_t)v;
    }
    xring_cdiag_putu(out, cap, pos, uv);
}

static inline void
xring_cdiag_putx(char *out, size_t cap, size_t *pos, uint32_t v)
{
    static const char kHex[] = "0123456789abcdef";
    char tmp[10];
    size_t n = 0u;
    do {
        tmp[n++] = kHex[v & 0xFu];
        v >>= 4;
    } while (v != 0u && n < sizeof(tmp));
    while (n > 0u) {
        xring_cdiag_putc(out, cap, pos, tmp[--n]);
    }
}

static inline size_t
xring_charger_diag_format_text(const xring_charger_diag_cache_t *c, char *out, size_t cap)
{
    if (out == NULL || cap < 2u) {
        return 0u;
    }
    if (c == NULL) {
        out[0] = '\0';
        return 0u;
    }
    size_t pos = 0u;
    xring_cdiag_puts(out, cap, &pos, "version=1 samples=");
    xring_cdiag_putu(out, cap, &pos, c->sample_count);
    xring_cdiag_puts(out, cap, &pos, " qemu=");
    xring_cdiag_putu(out, cap, &pos, c->qemu_mode);
    xring_cdiag_puts(out, cap, &pos, " v2_st=");
    xring_cdiag_putu(out, cap, &pos, c->v2_selftest_ok);
    xring_cdiag_puts(out, cap, &pos, " trans=");
    xring_cdiag_putu(out, cap, &pos, c->state_transitions);
    xring_cdiag_puts(out, cap, &pos, "\nbattery: fg=0x");
    xring_cdiag_putx(out, cap, &pos, c->fg_mask);
    xring_cdiag_puts(out, cap, &pos, " soc=");
    xring_cdiag_putu(out, cap, &pos, c->soc_pct);
    xring_cdiag_puts(out, cap, &pos, " mv=");
    xring_cdiag_putu(out, cap, &pos, c->voltage_mv);
    xring_cdiag_puts(out, cap, &pos, " ma=");
    xring_cdiag_puti(out, cap, &pos, c->current_ma);
    xring_cdiag_puts(out, cap, &pos, " temp_cC=");
    xring_cdiag_puti(out, cap, &pos, c->temp_centi_c);
    xring_cdiag_puts(out, cap, &pos, " ext=");
    xring_cdiag_putu(out, cap, &pos, c->ext_conn);
    xring_cdiag_puts(out, cap, &pos, " chg=");
    xring_cdiag_putu(out, cap, &pos, c->is_charging);
    xring_cdiag_puts(out, cap, &pos, " full=");
    xring_cdiag_putu(out, cap, &pos, c->fully_charged);
    xring_cdiag_puts(out, cap, &pos, " fgf=0x");
    xring_cdiag_putx(out, cap, &pos, c->fg_m_flags);
    xring_cdiag_puts(out, cap, &pos, "/0x");
    xring_cdiag_putx(out, cap, &pos, c->fg_s_flags);
    xring_cdiag_puts(out, cap, &pos, "\ncharger: sc=");
    xring_cdiag_putu(out, cap, &pos, c->sc_valid);
    xring_cdiag_puts(out, cap, &pos, " id=0x");
    xring_cdiag_putx(out, cap, &pos, c->sc_dev_id);
    xring_cdiag_puts(out, cap, &pos, " hk=0x");
    xring_cdiag_putx(out, cap, &pos, c->sc_hk);
    xring_cdiag_puts(out, cap, &pos, " s0=0x");
    xring_cdiag_putx(out, cap, &pos, c->sc_s0);
    xring_cdiag_puts(out, cap, &pos, " s1=0x");
    xring_cdiag_putx(out, cap, &pos, c->sc_s1);
    xring_cdiag_puts(out, cap, &pos, " vbus_mv=");
    xring_cdiag_putu(out, cap, &pos, c->sc_vbus_mv);
    xring_cdiag_puts(out, cap, &pos, " ibus_ma=");
    xring_cdiag_putu(out, cap, &pos, c->sc_ibus_ma);
    xring_cdiag_puts(out, cap, &pos, " vbat_mv=");
    xring_cdiag_putu(out, cap, &pos, c->sc_vbat_mv);
    xring_cdiag_puts(out, cap, &pos, " pmic_chg=");
    xring_cdiag_putu(out, cap, &pos, c->pmic_chg_det);
    xring_cdiag_puts(out, cap, &pos, "\n");
    out[pos] = '\0';
    return pos;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_BATTERY_V2_FIX_CORE_H */
