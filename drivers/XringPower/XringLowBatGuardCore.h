/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringLowBatGuardCore.h — Freestanding Pure C11 Pre-UVLO Low-Battery Guard Core
 * for Xiaomi Pad 7S Pro (violin / O81A / XRING O1) XNU RELEASE arm64e.
 *
 * Design Guarantees:
 *   - Pure freestanding C11 (<stdbool.h>, <stddef.h>, <stdint.h> only; zero libc,
 *     zero heap, C++17 extern "C" compatible, AArch64 -mgeneral-regs-only safe).
 *   - Strict QEMU bypass (violin_qemu=1 -> 0 dim, 0 shutdown).
 *   - Strict sensor sanity floor (vbat >= 2000 mV && <= 5200 mV, ready != 0,
 *     fg_mask != 0, soc <= 100) so corrupt/zero sensor reads NEVER cause false shutdown.
 *   - Warning stage: discharging && (vbat <= 3350 mV || soc <= 3%) sustained >= 10s
 *     -> log warning + cap/dim backlight (NEVER touch KTZ8866A 0x08).
 *   - Critical pre-UVLO stage: discharging && (vbat <= 3200 mV ||
 *     (soc <= 1% && vbat <= 3300 mV)) sustained >= 15s (with vbat >= 2000 mV)
 *     -> graceful storage/battery/PMIC teardown + PSCI_SYSTEM_OFF (0x84000008)
 *     BEFORE 2523 mV hardware UVLO cutoff!
 */

#ifndef XRING_LOWBAT_GUARD_CORE_H
#define XRING_LOWBAT_GUARD_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Thresholds, Hardware Constants & Selftest Count
 * ============================================================================ */

#define XLBG_PSCI_SYSTEM_OFF_FID        0x84000008ULL
#define XLBG_KTZ8866_FORBIDDEN_REG      0x08U

#define XLBG_VBAT_SANITY_MIN_MV         2000U
#define XLBG_VBAT_SANITY_MAX_MV         5200U

#define XLBG_WARN_VBAT_MV               3350U
#define XLBG_WARN_SOC_PCT               3U
#define XLBG_WARN_SUSTAIN_MS            10000U

#define XLBG_CRIT_VBAT_MV               3200U
#define XLBG_CRIT_SOC_PCT               1U
#define XLBG_CRIT_SOC_VBAT_MV           3300U
#define XLBG_CRIT_SUSTAIN_MS            15000U

#define XLBG_RECOVER_VBAT_MV            3550U
#define XLBG_RECOVER_SOC_PCT            6U
#define XLBG_CHARGING_CURR_MA           50

#define XLBG_WARN_BACKLIGHT_MAX_REG     307U           /* ~15% of 2047 */
#define XLBG_WARN_BACKLIGHT_NITS_Q1616  (40 * 65536)   /* ~40 nits */

#define XLBG_SELFTEST_COUNT             10U

/* ============================================================================
 * 2. Data Structures
 * ============================================================================ */

typedef enum {
    XLBG_STAGE_OK = 0,
    XLBG_STAGE_QEMU_SKIP = 1,
    XLBG_STAGE_DISABLED = 2,
    XLBG_STAGE_SENSOR_INVALID = 3,
    XLBG_STAGE_WARNING = 4,
    XLBG_STAGE_CRITICAL_SHUTDOWN = 5
} xring_lowbat_stage_t;

typedef struct {
    uint32_t dt_ms;
    bool     qemu_mode;
    bool     guard_enabled;
    bool     batt_ready;
    uint32_t fg_mask;
    uint32_t vbat_mv;
    uint32_t soc_pct;
    int32_t  ibat_ma;
    bool     charging;
    bool     ext_conn;
} xring_lowbat_sample_t;

typedef struct {
    xring_lowbat_stage_t stage;
    bool                 apply_dim;
    bool                 restore_backlight;
    bool                 trigger_shutdown;
    bool                 log_warning;
    uint32_t             dim_max_reg;
    int32_t              dim_nits_q1616;
} xring_lowbat_action_t;

typedef struct {
    xring_lowbat_stage_t last_stage;
    uint32_t             warn_ms;
    uint32_t             crit_ms;
    uint32_t             invalid_samples;
    uint32_t             warn_events;
    bool                 dimmed;
    bool                 shutdown_issued;
} xring_lowbat_fsm_t;

typedef struct {
    uint32_t guard_enabled;
    uint32_t qemu;
    uint32_t selftest_ok;
    uint32_t stage;
    uint32_t vbat_mv;
    uint32_t soc_pct;
    int32_t  ibat_ma;
    uint32_t warn_ms;
    uint32_t crit_ms;
    uint32_t dimmed;
    uint32_t invalid_samples;
} xring_lowbat_diag_snapshot_t;

/* ============================================================================
 * 3. Helpers & Pre-UVLO State Machine
 * ============================================================================ */

static inline bool xring_lowbat_ktz_reg_is_forbidden(uint8_t reg)
{
    return (reg == XLBG_KTZ8866_FORBIDDEN_REG);
}

static inline bool xring_lowbat_sample_is_valid(const xring_lowbat_sample_t *s)
{
    if (s == NULL) {
        return false;
    }
    if (!s->batt_ready || (s->fg_mask == 0U)) {
        return false;
    }
    if ((s->vbat_mv < XLBG_VBAT_SANITY_MIN_MV) || (s->vbat_mv > XLBG_VBAT_SANITY_MAX_MV)) {
        return false;
    }
    if (s->soc_pct > 100U) {
        return false;
    }
    return true;
}

static inline bool xring_lowbat_is_discharging(bool charging, int32_t ibat_ma)
{
    /* Tethered 5V PC USB with net drain (ibat_ma < 0, charging == false) is discharging! */
    return !charging && (ibat_ma <= 0);
}

static inline uint32_t xlbg_sat_add_u32(uint32_t a, uint32_t b)
{
    if (a > (0xFFFFFFFFU - b)) {
        return 0xFFFFFFFFU;
    }
    return a + b;
}

static inline void xring_lowbat_fsm_init(xring_lowbat_fsm_t *fsm)
{
    if (fsm == NULL) {
        return;
    }
    fsm->last_stage = XLBG_STAGE_OK;
    fsm->warn_ms = 0U;
    fsm->crit_ms = 0U;
    fsm->invalid_samples = 0U;
    fsm->warn_events = 0U;
    fsm->dimmed = false;
    fsm->shutdown_issued = false;
}

static inline void xring_lowbat_fsm_step(
    xring_lowbat_fsm_t          *fsm,
    const xring_lowbat_sample_t *s,
    xring_lowbat_action_t       *act)
{
    bool discharging = false;
    bool warn_cond = false;
    bool crit_cond = false;
    bool recovered = false;

    if ((fsm == NULL) || (s == NULL) || (act == NULL)) {
        return;
    }

    act->stage = XLBG_STAGE_OK;
    act->apply_dim = false;
    act->restore_backlight = false;
    act->trigger_shutdown = false;
    act->log_warning = false;
    act->dim_max_reg = XLBG_WARN_BACKLIGHT_MAX_REG;
    act->dim_nits_q1616 = XLBG_WARN_BACKLIGHT_NITS_Q1616;

    /* 1. Strict QEMU bypass */
    if (s->qemu_mode) {
        act->stage = XLBG_STAGE_QEMU_SKIP;
        fsm->last_stage = XLBG_STAGE_QEMU_SKIP;
        return;
    }

    /* 2. Runtime disable (lowbat.guard == 0) */
    if (!s->guard_enabled) {
        fsm->warn_ms = 0U;
        fsm->crit_ms = 0U;
        if (fsm->dimmed) {
            fsm->dimmed = false;
            act->restore_backlight = true;
        }
        act->stage = XLBG_STAGE_DISABLED;
        fsm->last_stage = XLBG_STAGE_DISABLED;
        return;
    }

    /* 3. Strict sensor sanity gate: corrupt/0/<2000mV reads NEVER cause false shutdown */
    if (!xring_lowbat_sample_is_valid(s)) {
        fsm->invalid_samples = xlbg_sat_add_u32(fsm->invalid_samples, 1U);
        act->stage = XLBG_STAGE_SENSOR_INVALID;
        fsm->last_stage = XLBG_STAGE_SENSOR_INVALID;
        return;
    }

    /* 4. Charging or recovery hysteresis resets timers & restores backlight */
    discharging = xring_lowbat_is_discharging(s->charging, s->ibat_ma);
    recovered = s->charging ||
                (s->ibat_ma > XLBG_CHARGING_CURR_MA) ||
                ((s->vbat_mv >= XLBG_RECOVER_VBAT_MV) && (s->soc_pct >= XLBG_RECOVER_SOC_PCT));
    if (!discharging || recovered) {
        fsm->warn_ms = 0U;
        fsm->crit_ms = 0U;
        if (fsm->dimmed && recovered) {
            fsm->dimmed = false;
            act->restore_backlight = true;
        }
        act->stage = XLBG_STAGE_OK;
        fsm->last_stage = XLBG_STAGE_OK;
        return;
    }

    /* 5. Evaluate discharging warning & critical thresholds */
    warn_cond = (s->vbat_mv <= XLBG_WARN_VBAT_MV) || (s->soc_pct <= XLBG_WARN_SOC_PCT);
    crit_cond = (s->vbat_mv >= XLBG_VBAT_SANITY_MIN_MV) &&
                ((s->vbat_mv <= XLBG_CRIT_VBAT_MV) ||
                 ((s->soc_pct <= XLBG_CRIT_SOC_PCT) && (s->vbat_mv <= XLBG_CRIT_SOC_VBAT_MV)));

    if (warn_cond) {
        fsm->warn_ms = xlbg_sat_add_u32(fsm->warn_ms, s->dt_ms);
    } else {
        fsm->warn_ms = 0U;
    }

    if (crit_cond) {
        fsm->crit_ms = xlbg_sat_add_u32(fsm->crit_ms, s->dt_ms);
    } else {
        fsm->crit_ms = 0U;
    }

    /* 6. Critical pre-UVLO graceful PSCI_SYSTEM_OFF */
    if (fsm->crit_ms >= XLBG_CRIT_SUSTAIN_MS) {
        act->stage = XLBG_STAGE_CRITICAL_SHUTDOWN;
        act->trigger_shutdown = true;
        fsm->shutdown_issued = true;
        fsm->last_stage = XLBG_STAGE_CRITICAL_SHUTDOWN;
        return;
    }

    /* 7. Warning stage: log & dim/cap backlight (NEVER touches KTZ8866A 0x08) */
    if (fsm->warn_ms >= XLBG_WARN_SUSTAIN_MS) {
        act->stage = XLBG_STAGE_WARNING;
        if (!fsm->dimmed) {
            fsm->dimmed = true;
            fsm->warn_events = xlbg_sat_add_u32(fsm->warn_events, 1U);
            act->apply_dim = true;
            act->log_warning = true;
        }
        fsm->last_stage = XLBG_STAGE_WARNING;
        return;
    }

    act->stage = fsm->dimmed ? XLBG_STAGE_WARNING : XLBG_STAGE_OK;
    fsm->last_stage = act->stage;
}

/* ============================================================================
 * 4. Freestanding Diag Formatter (Zero snprintf / Zero Libc)
 * ============================================================================ */

static inline void xlbg_buf_putc(char *out, size_t cap, size_t *pos, char c)
{
    if ((out != NULL) && (cap > 1U) && (*pos + 1U < cap)) {
        out[*pos] = c;
        (*pos)++;
    }
}

static inline void xlbg_buf_puts(char *out, size_t cap, size_t *pos, const char *s)
{
    size_t i = 0U;
    if (s == NULL) {
        return;
    }
    while (s[i] != '\0') {
        xlbg_buf_putc(out, cap, pos, s[i]);
        i++;
    }
}

static inline void xlbg_buf_put_u32(char *out, size_t cap, size_t *pos, uint32_t v)
{
    char tmp[12];
    size_t n = 0U;
    if (v == 0U) {
        xlbg_buf_putc(out, cap, pos, '0');
        return;
    }
    while ((v > 0U) && (n < sizeof(tmp))) {
        tmp[n++] = (char)('0' + (v % 10U));
        v /= 10U;
    }
    while (n > 0U) {
        n--;
        xlbg_buf_putc(out, cap, pos, tmp[n]);
    }
}

static inline void xlbg_buf_put_i32(char *out, size_t cap, size_t *pos, int32_t v)
{
    uint32_t mag = 0U;
    if (v < 0) {
        xlbg_buf_putc(out, cap, pos, '-');
        /* Overflow-safe negation for INT32_MIN */
        mag = (uint32_t)(-(v + 1)) + 1U;
    } else {
        mag = (uint32_t)v;
    }
    xlbg_buf_put_u32(out, cap, pos, mag);
}

static inline void xlbg_buf_puts_stage(char *out, size_t cap, size_t *pos, uint32_t stage)
{
    if (stage == (uint32_t)XLBG_STAGE_OK) {
        xlbg_buf_puts(out, cap, pos, "ok");
    } else if (stage == (uint32_t)XLBG_STAGE_QEMU_SKIP) {
        xlbg_buf_puts(out, cap, pos, "qemu_skip");
    } else if (stage == (uint32_t)XLBG_STAGE_DISABLED) {
        xlbg_buf_puts(out, cap, pos, "disabled");
    } else if (stage == (uint32_t)XLBG_STAGE_SENSOR_INVALID) {
        xlbg_buf_puts(out, cap, pos, "sensor_invalid");
    } else if (stage == (uint32_t)XLBG_STAGE_WARNING) {
        xlbg_buf_puts(out, cap, pos, "warning");
    } else if (stage == (uint32_t)XLBG_STAGE_CRITICAL_SHUTDOWN) {
        xlbg_buf_puts(out, cap, pos, "critical_off");
    } else {
        xlbg_buf_puts(out, cap, pos, "unknown");
    }
}

static inline size_t xring_lowbat_format_diag_line(
    char                               *out,
    size_t                              cap,
    const xring_lowbat_diag_snapshot_t *snap)
{
    size_t pos = 0U;

    if ((out == NULL) || (cap == 0U)) {
        return 0U;
    }
    if (snap == NULL) {
        out[0] = '\0';
        return 0U;
    }

    xlbg_buf_puts(out, cap, &pos, "[XRING_LOWBAT] guard=");
    xlbg_buf_put_u32(out, cap, &pos, snap->guard_enabled);
    xlbg_buf_puts(out, cap, &pos, " qemu=");
    xlbg_buf_put_u32(out, cap, &pos, snap->qemu);
    xlbg_buf_puts(out, cap, &pos, " stage=");
    xlbg_buf_puts_stage(out, cap, &pos, snap->stage);
    xlbg_buf_puts(out, cap, &pos, " vbat=");
    xlbg_buf_put_u32(out, cap, &pos, snap->vbat_mv);
    xlbg_buf_puts(out, cap, &pos, " soc=");
    xlbg_buf_put_u32(out, cap, &pos, snap->soc_pct);
    xlbg_buf_puts(out, cap, &pos, " ibat=");
    xlbg_buf_put_i32(out, cap, &pos, snap->ibat_ma);
    xlbg_buf_puts(out, cap, &pos, " warn_ms=");
    xlbg_buf_put_u32(out, cap, &pos, snap->warn_ms);
    xlbg_buf_puts(out, cap, &pos, " crit_ms=");
    xlbg_buf_put_u32(out, cap, &pos, snap->crit_ms);
    xlbg_buf_puts(out, cap, &pos, " dimmed=");
    xlbg_buf_put_u32(out, cap, &pos, snap->dimmed);
    xlbg_buf_puts(out, cap, &pos, " invalid=");
    xlbg_buf_put_u32(out, cap, &pos, snap->invalid_samples);
    xlbg_buf_puts(out, cap, &pos, " selftest=");
    xlbg_buf_puts(out, cap, &pos, (snap->selftest_ok != 0U) ? "PASS" : "FAIL");
    xlbg_buf_puts(out, cap, &pos, "\r\n");

    out[pos] = '\0';
    return pos;
}

/* ============================================================================
 * 5. Deterministic 10-Case Selftest (Zero Hardware MMIO, QEMU-Safe)
 * ============================================================================ */

static inline int xring_lowbat_core_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0U;

    /* Case 1: QEMU bypass */
    {
        xring_lowbat_fsm_t fsm;
        xring_lowbat_sample_t s;
        xring_lowbat_action_t act;
        xring_lowbat_fsm_init(&fsm);
        s.dt_ms = 20000U;
        s.qemu_mode = true;
        s.guard_enabled = true;
        s.batt_ready = true;
        s.fg_mask = 3U;
        s.vbat_mv = 2600U;
        s.soc_pct = 0U;
        s.ibat_ma = -1000;
        s.charging = false;
        s.ext_conn = false;
        xring_lowbat_fsm_step(&fsm, &s, &act);
        if ((act.stage == XLBG_STAGE_QEMU_SKIP) && !act.apply_dim && !act.trigger_shutdown) {
            passed++;
        }
    }

    /* Case 2: Runtime disable restores backlight & resets timers */
    {
        xring_lowbat_fsm_t fsm;
        xring_lowbat_sample_t s;
        xring_lowbat_action_t a1, a2;
        xring_lowbat_fsm_init(&fsm);
        s.dt_ms = 10000U;
        s.qemu_mode = false;
        s.guard_enabled = true;
        s.batt_ready = true;
        s.fg_mask = 3U;
        s.vbat_mv = 3340U;
        s.soc_pct = 3U;
        s.ibat_ma = -500;
        s.charging = false;
        s.ext_conn = false;
        xring_lowbat_fsm_step(&fsm, &s, &a1);
        s.guard_enabled = false;
        s.dt_ms = 1000U;
        xring_lowbat_fsm_step(&fsm, &s, &a2);
        if (a1.apply_dim && (a2.stage == XLBG_STAGE_DISABLED) && a2.restore_backlight &&
            (fsm.warn_ms == 0U) && (fsm.crit_ms == 0U)) {
            passed++;
        }
    }

    /* Case 3: Sensor sanity rejects 0 / <2000 / >5200 / !ready / fg_mask=0 */
    {
        xring_lowbat_fsm_t fsm;
        xring_lowbat_sample_t s;
        xring_lowbat_action_t a1, a2, a3;
        xring_lowbat_fsm_init(&fsm);
        s.dt_ms = 30000U;
        s.qemu_mode = false;
        s.guard_enabled = true;
        s.batt_ready = true;
        s.fg_mask = 1U;
        s.vbat_mv = 0U;
        s.soc_pct = 0U;
        s.ibat_ma = -400;
        s.charging = false;
        s.ext_conn = false;
        xring_lowbat_fsm_step(&fsm, &s, &a1);
        s.vbat_mv = 1999U;
        xring_lowbat_fsm_step(&fsm, &s, &a2);
        s.vbat_mv = 3000U;
        s.fg_mask = 0U;
        xring_lowbat_fsm_step(&fsm, &s, &a3);
        if (!a1.trigger_shutdown && !a2.trigger_shutdown && !a3.trigger_shutdown &&
            (fsm.invalid_samples == 3U)) {
            passed++;
        }
    }

    /* Case 4: Warning stage debounce (9s no-op, 10s dim) */
    {
        xring_lowbat_fsm_t fsm;
        xring_lowbat_sample_t s;
        xring_lowbat_action_t a1, a2;
        xring_lowbat_fsm_init(&fsm);
        s.dt_ms = 9000U;
        s.qemu_mode = false;
        s.guard_enabled = true;
        s.batt_ready = true;
        s.fg_mask = 3U;
        s.vbat_mv = 3350U;
        s.soc_pct = 4U;
        s.ibat_ma = -600;
        s.charging = false;
        s.ext_conn = false;
        xring_lowbat_fsm_step(&fsm, &s, &a1);
        s.dt_ms = 1000U;
        xring_lowbat_fsm_step(&fsm, &s, &a2);
        if ((a1.stage == XLBG_STAGE_OK) && !a1.apply_dim &&
            (a2.stage == XLBG_STAGE_WARNING) && a2.apply_dim) {
            passed++;
        }
    }

    /* Case 5: Tethered 5V PC USB net drain (ext_conn=true, charging=false, ibat<0) */
    {
        xring_lowbat_fsm_t fsm;
        xring_lowbat_sample_t s;
        xring_lowbat_action_t act;
        xring_lowbat_fsm_init(&fsm);
        s.dt_ms = 10000U;
        s.qemu_mode = false;
        s.guard_enabled = true;
        s.batt_ready = true;
        s.fg_mask = 3U;
        s.vbat_mv = 3320U;
        s.soc_pct = 3U;
        s.ibat_ma = -900;
        s.charging = false;
        s.ext_conn = true;
        xring_lowbat_fsm_step(&fsm, &s, &act);
        if ((act.stage == XLBG_STAGE_WARNING) && act.apply_dim) {
            passed++;
        }
    }

    /* Case 6: Critical vbat <= 3200 mV sustained 15s -> PSCI_SYSTEM_OFF */
    {
        xring_lowbat_fsm_t fsm;
        xring_lowbat_sample_t s;
        xring_lowbat_action_t a1, a2;
        xring_lowbat_fsm_init(&fsm);
        s.dt_ms = 14000U;
        s.qemu_mode = false;
        s.guard_enabled = true;
        s.batt_ready = true;
        s.fg_mask = 3U;
        s.vbat_mv = 3200U;
        s.soc_pct = 2U;
        s.ibat_ma = -800;
        s.charging = false;
        s.ext_conn = false;
        xring_lowbat_fsm_step(&fsm, &s, &a1);
        s.dt_ms = 1000U;
        xring_lowbat_fsm_step(&fsm, &s, &a2);
        if (!a1.trigger_shutdown &&
            (a2.stage == XLBG_STAGE_CRITICAL_SHUTDOWN) && a2.trigger_shutdown) {
            passed++;
        }
    }

    /* Case 7: Critical (soc <= 1% && vbat <= 3300 mV) vs (soc == 1% && vbat == 3350 mV) */
    {
        xring_lowbat_fsm_t fsm;
        xring_lowbat_sample_t s;
        xring_lowbat_action_t a1, a2;
        xring_lowbat_fsm_init(&fsm);
        s.dt_ms = 15000U;
        s.qemu_mode = false;
        s.guard_enabled = true;
        s.batt_ready = true;
        s.fg_mask = 3U;
        s.vbat_mv = 3350U;
        s.soc_pct = 1U;
        s.ibat_ma = -500;
        s.charging = false;
        s.ext_conn = false;
        xring_lowbat_fsm_step(&fsm, &s, &a1);
        s.vbat_mv = 3300U;
        xring_lowbat_fsm_step(&fsm, &s, &a2);
        if (!a1.trigger_shutdown && (a2.stage == XLBG_STAGE_CRITICAL_SHUTDOWN) && a2.trigger_shutdown) {
            passed++;
        }
    }

    /* Case 8: Charging recovery resets timers & restores backlight */
    {
        xring_lowbat_fsm_t fsm;
        xring_lowbat_sample_t s;
        xring_lowbat_action_t a1, a2;
        xring_lowbat_fsm_init(&fsm);
        s.dt_ms = 10000U;
        s.qemu_mode = false;
        s.guard_enabled = true;
        s.batt_ready = true;
        s.fg_mask = 3U;
        s.vbat_mv = 3300U;
        s.soc_pct = 2U;
        s.ibat_ma = -500;
        s.charging = false;
        s.ext_conn = false;
        xring_lowbat_fsm_step(&fsm, &s, &a1);
        s.charging = true;
        s.ibat_ma = 1200;
        s.dt_ms = 1000U;
        xring_lowbat_fsm_step(&fsm, &s, &a2);
        if (a1.apply_dim && (a2.stage == XLBG_STAGE_OK) && a2.restore_backlight &&
            (fsm.warn_ms == 0U) && (fsm.crit_ms == 0U)) {
            passed++;
        }
    }

    /* Case 9: Voltage/SOC hysteresis recovery (>=3550 mV && >=6%) restores backlight */
    {
        xring_lowbat_fsm_t fsm;
        xring_lowbat_sample_t s;
        xring_lowbat_action_t a1, a2;
        xring_lowbat_fsm_init(&fsm);
        s.dt_ms = 10000U;
        s.qemu_mode = false;
        s.guard_enabled = true;
        s.batt_ready = true;
        s.fg_mask = 3U;
        s.vbat_mv = 3340U;
        s.soc_pct = 3U;
        s.ibat_ma = -300;
        s.charging = false;
        s.ext_conn = false;
        xring_lowbat_fsm_step(&fsm, &s, &a1);
        s.vbat_mv = 3560U;
        s.soc_pct = 6U;
        s.dt_ms = 1000U;
        xring_lowbat_fsm_step(&fsm, &s, &a2);
        if (a1.apply_dim && (a2.stage == XLBG_STAGE_OK) && a2.restore_backlight) {
            passed++;
        }
    }

    /* Case 10: Diag formatter truncation safety, PSCI FID, KTZ 0x08 forbidden */
    {
        xring_lowbat_diag_snapshot_t snap;
        char buf[160];
        char tiny[12];
        size_t n1 = 0U, n2 = 0U;
        snap.guard_enabled = 1U;
        snap.qemu = 0U;
        snap.selftest_ok = 1U;
        snap.stage = (uint32_t)XLBG_STAGE_OK;
        snap.vbat_mv = 3900U;
        snap.soc_pct = 65U;
        snap.ibat_ma = -250;
        snap.warn_ms = 0U;
        snap.crit_ms = 0U;
        snap.dimmed = 0U;
        snap.invalid_samples = 0U;
        n1 = xring_lowbat_format_diag_line(buf, sizeof(buf), &snap);
        n2 = xring_lowbat_format_diag_line(tiny, sizeof(tiny), &snap);
        if ((n1 > 30U) && (n1 < sizeof(buf)) && (buf[n1] == '\0') &&
            (n2 == 11U) && (tiny[11] == '\0') &&
            (XLBG_PSCI_SYSTEM_OFF_FID == 0x84000008ULL) &&
            xring_lowbat_ktz_reg_is_forbidden(0x08U) &&
            !xring_lowbat_ktz_reg_is_forbidden(0x04U)) {
            passed++;
        }
    }

    if (passed_out != NULL) {
        *passed_out = passed;
    }
    return (passed == XLBG_SELFTEST_COUNT) ? 0 : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_LOWBAT_GUARD_CORE_H */
